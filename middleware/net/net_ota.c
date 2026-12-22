#include "net_ota.h"

#include <string.h>

#include "sbsfu_layout.h"
#include "sbsfu_receipt.h"

#define NET_OTA_MAX_TOTAL_BYTES   (SBSFU_DOWNLOAD_BYTES - SBSFU_NATIVE_TRAILER_BYTES)
#define NET_OTA_MIN_PAYLOAD_BYTES 10U
#define NET_OTA_MIN_TOTAL_BYTES   (SBSFU_IMAGE_OFFSET + NET_OTA_MIN_PAYLOAD_BYTES)
#define NET_OTA_VERIFY_CHUNK      256U

#define SFU_OFF_MAGIC             0U
#define SFU_OFF_PROTO_VER         4U
#define SFU_OFF_FW_VER            6U
#define SFU_OFF_FW_SIZE           8U
#define SFU_OFF_PARTIAL_OFF       12U
#define SFU_OFF_PARTIAL_SIZE      16U
#define SFU_OFF_FW_TAG            20U
#define SFU_OFF_PARTIAL_TAG       52U
#define SFU_OFF_RESERVED          84U
#define SFU_RESERVED_LEN          44U
#define SFU_OFF_HEADER_SIG        128U
#define SFU_TAG_LEN               32U

_Static_assert(NET_OTA_SECTOR_BYTES == SBSFU_TRAILER_SECTOR_BYTES, "Sector size mismatch");
_Static_assert(NET_OTA_PREBUF_BYTES == SBSFU_IMAGE_OFFSET + 8U, "Prebuffer size mismatch");
_Static_assert(NET_OTA_SIG_BYTES == 64U, "Signature size mismatch");
_Static_assert(SBSFU_RECEIPT_RECORD_BYTES == 80U, "Receipt record size mismatch");
_Static_assert((SBSFU_DOWNLOAD_BYTES % SBSFU_TRAILER_SECTOR_BYTES) == 0U,
               "Download slot must be sector-aligned");
_Static_assert(SBSFU_TRAILER_QSPI_OFFSET ==
                   SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_DOWNLOAD_BYTES - SBSFU_TRAILER_SECTOR_BYTES,
               "Trailer sector offset mismatch");

static const uint8_t k_receipt_marker[8] = { 'S', 'F', 'R', 'C', 'P', 'T', '1', 0 };

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8U));
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8U) |
           ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static void write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
    p[2] = (uint8_t)((v >> 16U) & 0xFFU);
    p[3] = (uint8_t)((v >> 24U) & 0xFFU);
}

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n;

    if (dst == NULL || cap == 0U) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    n = strlen(src);
    if (n >= cap) {
        n = cap - 1U;
    }
    if (n > 0U) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

static bool buf_append_bytes(char *dst, size_t cap, size_t *pos,
                             const char *src, size_t len)
{
    if (*pos + len >= cap) {
        return false;
    }
    if (len > 0U) {
        memcpy(dst + *pos, src, len);
        *pos += len;
    }
    dst[*pos] = '\0';
    return true;
}

static bool buf_append_str(char *dst, size_t cap, size_t *pos, const char *s)
{
    return buf_append_bytes(dst, cap, pos, s, strlen(s));
}

static bool buf_append_u32(char *dst, size_t cap, size_t *pos, uint32_t value)
{
    char tmp[10];
    size_t n = 0U;

    if (value == 0U) {
        tmp[n++] = '0';
    } else {
        while (value > 0U) {
            tmp[n++] = (char)('0' + (value % 10U));
            value /= 10U;
        }
    }
    if (*pos + n >= cap) {
        return false;
    }
    while (n > 0U) {
        dst[*pos] = tmp[--n];
        (*pos)++;
    }
    dst[*pos] = '\0';
    return true;
}

static void format_error_json(char *out, size_t cap, const char *msg)
{
    size_t pos = 0U;

    if (out == NULL || cap == 0U) {
        return;
    }
    out[0] = '\0';
    if (!buf_append_str(out, cap, &pos, "{\"ok\":false,\"err\":\"")) {
        return;
    }
    (void)buf_append_str(out, cap, &pos, (msg != NULL && msg[0] != '\0') ? msg : "ota error");
    (void)buf_append_str(out, cap, &pos, "\"}");
}

static void notify_progress(NetOta *ota, const char *status)
{
    if (ota->io.on_progress != NULL) {
        ota->io.on_progress(ota->io_ctx, ota->received, ota->total_bytes, status);
    }
}

static void release_quiesce_if_held(NetOta *ota)
{
    if (ota->quiesced) {
        ota->quiesced = false;
        if (ota->io.release_quiesce != NULL) {
            ota->io.release_quiesce(ota->io_ctx);
        }
    }
}

static int fail_ota(NetOta *ota, int http_status, const char *msg,
                    char *err_out, size_t err_cap)
{
    release_quiesce_if_held(ota);
    ota->busy_qspi = false;
    ota->state = NET_OTA_ERROR;
    copy_str(ota->last_error, sizeof(ota->last_error), msg);
    copy_str(err_out, err_cap, msg);
    notify_progress(ota, "ERROR");
    return http_status;
}

static bool span_inside(uint32_t off, size_t len, uint32_t base, uint32_t end)
{
    return len > 0U &&
           off >= base &&
           off < end &&
           len <= (size_t)(end - off);
}

static bool is_download_span(uint32_t off, size_t len)
{
    return span_inside(off, len,
                       SBSFU_DOWNLOAD_QSPI_OFFSET,
                       SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_DOWNLOAD_BYTES);
}

static bool is_receipt_span(uint32_t off, size_t len)
{
    return span_inside(off, len,
                       SBSFU_RECEIPT_QSPI_OFFSET,
                       SBSFU_RECEIPT_QSPI_OFFSET + SBSFU_TRAILER_SECTOR_BYTES);
}

static bool is_erase_allowed(uint32_t off)
{
    if ((off & (SBSFU_TRAILER_SECTOR_BYTES - 1U)) != 0U) {
        return false;
    }
    return is_download_span(off, SBSFU_TRAILER_SECTOR_BYTES) ||
           off == SBSFU_RECEIPT_QSPI_OFFSET;
}

static bool is_write_allowed(uint32_t off, size_t len)
{
    return is_download_span(off, len) || is_receipt_span(off, len);
}

static bool is_read_allowed(uint32_t off, size_t len)
{
    return is_download_span(off, len) || is_receipt_span(off, len);
}

static bool buf_is_all_ff(const uint8_t *buf, size_t len)
{
    size_t i;

    for (i = 0U; i < len; i++) {
        if (buf[i] != 0xFFU) {
            return false;
        }
    }
    return true;
}

static bool qspi_read_checked(NetOta *ota, uint32_t off, uint8_t *dst, size_t len)
{
    bool ok;

    if (ota->io.read == NULL || !is_read_allowed(off, len)) {
        return false;
    }
    ota->busy_qspi = true;
    ok = ota->io.read(ota->io_ctx, off, dst, len);
    ota->busy_qspi = false;
    return ok;
}

static bool qspi_erase_checked(NetOta *ota, uint32_t off)
{
    bool ok;

    if (!ota->quiesced || ota->io.erase_4k == NULL || !is_erase_allowed(off)) {
        return false;
    }
    ota->busy_qspi = true;
    ok = ota->io.erase_4k(ota->io_ctx, off);
    ota->busy_qspi = false;
    return ok;
}

static bool qspi_write_checked(NetOta *ota, uint32_t off, const uint8_t *src, size_t len)
{
    bool ok;

    if (!ota->quiesced || ota->io.write == NULL || !is_write_allowed(off, len)) {
        return false;
    }
    ota->busy_qspi = true;
    ok = ota->io.write(ota->io_ctx, off, src, len);
    ota->busy_qspi = false;
    return ok;
}

static bool qspi_is_erased_range(NetOta *ota, uint32_t off, size_t len, bool *erased_out)
{
    uint8_t chunk[NET_OTA_VERIFY_CHUNK];
    size_t done = 0U;

    *erased_out = true;
    while (done < len) {
        size_t take = len - done;
        if (take > sizeof(chunk)) {
            take = sizeof(chunk);
        }
        if (!qspi_read_checked(ota, off + (uint32_t)done, chunk, take)) {
            *erased_out = false;
            return false;
        }
        if (!buf_is_all_ff(chunk, take)) {
            *erased_out = false;
            return true;
        }
        done += take;
    }
    return true;
}

static bool qspi_verify_bytes(NetOta *ota, uint32_t off, const uint8_t *expected, size_t len)
{
    uint8_t chunk[NET_OTA_VERIFY_CHUNK];
    size_t done = 0U;

    while (done < len) {
        size_t take = len - done;
        if (take > sizeof(chunk)) {
            take = sizeof(chunk);
        }
        if (!qspi_read_checked(ota, off + (uint32_t)done, chunk, take)) {
            return false;
        }
        if (memcmp(chunk, expected + done, take) != 0) {
            return false;
        }
        done += take;
    }
    return true;
}

static bool clear_receipt(NetOta *ota)
{
    bool erased = false;

    if (!qspi_is_erased_range(ota, SBSFU_RECEIPT_QSPI_OFFSET,
                              SBSFU_RECEIPT_RECORD_BYTES, &erased)) {
        return false;
    }
    if (erased) {
        return true;
    }
    if (!qspi_erase_checked(ota, SBSFU_RECEIPT_QSPI_OFFSET)) {
        return false;
    }
    if (!qspi_is_erased_range(ota, SBSFU_RECEIPT_QSPI_OFFSET,
                              SBSFU_RECEIPT_RECORD_BYTES, &erased)) {
        return false;
    }
    return erased;
}

static bool commit_receipt(NetOta *ota)
{
    uint8_t record[SBSFU_RECEIPT_RECORD_BYTES];
    bool erased = false;

    if (!qspi_is_erased_range(ota, SBSFU_RECEIPT_QSPI_OFFSET,
                              SBSFU_RECEIPT_RECORD_BYTES, &erased) || !erased) {
        return false;
    }
    memcpy(record, ota->header_sig, NET_OTA_SIG_BYTES);
    write_le32(record + 64U, ota->total_bytes);
    write_le32(record + 68U, ~ota->total_bytes);
    memcpy(record + 72U, k_receipt_marker, sizeof(k_receipt_marker));

    if (!qspi_write_checked(ota, SBSFU_RECEIPT_QSPI_OFFSET, record, 72U)) {
        return false;
    }
    if (!qspi_write_checked(ota, SBSFU_RECEIPT_QSPI_OFFSET + 72U, record + 72U, 8U)) {
        return false;
    }
    return qspi_verify_bytes(ota, SBSFU_RECEIPT_QSPI_OFFSET, record, sizeof(record));
}

static bool flush_sector(NetOta *ota, uint32_t off, const uint8_t *data, size_t len)
{
    bool sector_erased = false;
    bool tail_erased = false;

    if (len == 0U || len > NET_OTA_SECTOR_BYTES) {
        return false;
    }
    if (!qspi_is_erased_range(ota, off, NET_OTA_SECTOR_BYTES, &sector_erased)) {
        return false;
    }
    if (!sector_erased) {
        if (!qspi_erase_checked(ota, off)) {
            return false;
        }
    }
    if (!(sector_erased && buf_is_all_ff(data, len))) {
        if (!qspi_write_checked(ota, off, data, len)) {
            return false;
        }
    }
    if (!qspi_verify_bytes(ota, off, data, len)) {
        return false;
    }
    if (len < NET_OTA_SECTOR_BYTES) {
        if (!qspi_is_erased_range(ota, off + (uint32_t)len,
                                  NET_OTA_SECTOR_BYTES - len, &tail_erased) ||
            !tail_erased) {
            return false;
        }
    }
    return true;
}

static bool sweep_tail_sectors(NetOta *ota)
{
    uint32_t off = ota->sector_off;
    uint32_t end = SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_DOWNLOAD_BYTES;

    while (off < end) {
        bool erased = false;
        if (!qspi_is_erased_range(ota, off, NET_OTA_SECTOR_BYTES, &erased)) {
            return false;
        }
        if (!erased) {
            if (!qspi_erase_checked(ota, off)) {
                return false;
            }
            if (!qspi_is_erased_range(ota, off, NET_OTA_SECTOR_BYTES, &erased) ||
                !erased) {
                return false;
            }
        }
        off += NET_OTA_SECTOR_BYTES;
    }
    return true;
}

static bool validate_sfu_header(const uint8_t *hdr, uint32_t expected_total,
                                uint16_t *fw_version_out, uint32_t *fw_size_out,
                                const char **err_msg)
{
    uint16_t proto;
    uint16_t fw_ver;
    uint32_t fw_size;
    uint32_t partial_off;
    uint32_t partial_size;
    size_t i;

    if (memcmp(hdr + SFU_OFF_MAGIC, "SFU1", 4U) != 0) {
        *err_msg = "bad sfu magic";
        return false;
    }
    proto = read_le16(hdr + SFU_OFF_PROTO_VER);
    if (proto != 1U) {
        *err_msg = "bad protocol version";
        return false;
    }
    fw_ver = read_le16(hdr + SFU_OFF_FW_VER);
    if (fw_ver == 0U) {
        *err_msg = "invalid fw version";
        return false;
    }
    fw_size = read_le32(hdr + SFU_OFF_FW_SIZE);
    if (fw_size < NET_OTA_MIN_PAYLOAD_BYTES || fw_size > SBSFU_PAYLOAD_MAX) {
        *err_msg = "fw size out of bounds";
        return false;
    }
    if ((fw_size & 3U) != 0U) {
        *err_msg = "fw size unaligned";
        return false;
    }
    if (fw_size + SBSFU_IMAGE_OFFSET != expected_total) {
        *err_msg = "fw size mismatch";
        return false;
    }
    partial_off = read_le32(hdr + SFU_OFF_PARTIAL_OFF);
    partial_size = read_le32(hdr + SFU_OFF_PARTIAL_SIZE);
    if (partial_off != 0U || partial_size != fw_size) {
        *err_msg = "partial fw unsupported";
        return false;
    }
    if (memcmp(hdr + SFU_OFF_PARTIAL_TAG, hdr + SFU_OFF_FW_TAG, SFU_TAG_LEN) != 0) {
        *err_msg = "partial fw tag mismatch";
        return false;
    }
    for (i = 0U; i < SFU_RESERVED_LEN; i++) {
        if (hdr[SFU_OFF_RESERVED + i] != 0U) {
            *err_msg = "nonzero header reserved";
            return false;
        }
    }

    *fw_version_out = fw_ver;
    *fw_size_out = fw_size;
    return true;
}

static bool validate_vectors(const uint8_t *vec, uint32_t fw_size, const char **err_msg)
{
    uint32_t sp = read_le32(vec);
    uint32_t pc = read_le32(vec + 4U);
    uint32_t entry = pc & ~UINT32_C(1);

    if ((sp & 7U) != 0U || sp <= SBSFU_SRAM_BASE || sp > SBSFU_SRAM_STACK_LIMIT) {
        *err_msg = "invalid sp vector";
        return false;
    }
    if ((pc & 1U) == 0U || entry < SBSFU_VECTOR_BASE + 8U ||
        (entry - SBSFU_VECTOR_BASE) >= fw_size) {
        *err_msg = "invalid pc vector";
        return false;
    }
    return true;
}

static bool acquire_quiesce(NetOta *ota, const char **err_msg)
{
    uint32_t attempt;

    if (ota->io.request_quiesce == NULL || ota->io.is_quiesced == NULL) {
        *err_msg = "quiesce unavailable";
        return false;
    }
    if (!ota->io.request_quiesce(ota->io_ctx)) {
        *err_msg = "quiesce rejected";
        return false;
    }
    for (attempt = 0U; attempt < NET_OTA_QUIESCE_MAX_POLLS; attempt++) {
        if (ota->io.is_quiesced(ota->io_ctx)) {
            ota->quiesced = true;
            return true;
        }
        if (ota->io.wait_quiesce_step != NULL) {
            ota->io.wait_quiesce_step(ota->io_ctx);
        }
    }
    if (ota->io.release_quiesce != NULL) {
        ota->io.release_quiesce(ota->io_ctx);
    }
    *err_msg = "quiesce timeout";
    return false;
}

static void reset_session_fields(NetOta *ota)
{
    ota->state = NET_OTA_IDLE;
    ota->total_bytes = 0U;
    ota->received = 0U;
    ota->sector_off = SBSFU_DOWNLOAD_QSPI_OFFSET;
    ota->prebuf_len = 0U;
    ota->sector_fill = 0U;
    ota->fw_version = 0U;
    ota->receipt_cleared = false;
    ota->busy_qspi = false;
    ota->reboot_pending = false;
    ota->reboot_fired = false;
    ota->reboot_start_ms = 0U;
    memset(ota->header_sig, 0, sizeof(ota->header_sig));
    memset(ota->prebuf, 0, sizeof(ota->prebuf));
    memset(ota->sector_buf, 0xFF, sizeof(ota->sector_buf));
}

void net_ota_init(NetOta *ota, const NetOtaIo *io, void *io_ctx)
{
    if (ota == NULL) {
        return;
    }
    memset(ota, 0, sizeof(*ota));
    if (io != NULL) {
        ota->io = *io;
    }
    ota->io_ctx = io_ctx;
    reset_session_fields(ota);
}

int net_ota_begin(NetOta *ota, uint32_t total_bytes, char *err_out, size_t err_cap)
{
    copy_str(err_out, err_cap, "");
    if (ota == NULL) {
        copy_str(err_out, err_cap, "ota unavailable");
        return 500;
    }
    if (ota->state == NET_OTA_HEADER || ota->state == NET_OTA_STAGING ||
        ota->state == NET_OTA_REBOOT_PENDING) {
        copy_str(err_out, err_cap, "ota busy");
        return 409;
    }
    if (ota->io.is_usb_msc_active != NULL && ota->io.is_usb_msc_active(ota->io_ctx)) {
        copy_str(err_out, err_cap, "usb msc active");
        return 409;
    }
    if (total_bytes > NET_OTA_MAX_TOTAL_BYTES) {
        copy_str(err_out, err_cap, "firmware too large");
        return 413;
    }
    if (total_bytes < NET_OTA_MIN_TOTAL_BYTES) {
        copy_str(err_out, err_cap, "firmware too small");
        return 400;
    }
    if ((total_bytes & 3U) != 0U) {
        copy_str(err_out, err_cap, "firmware size unaligned");
        return 400;
    }

    reset_session_fields(ota);
    ota->last_error[0] = '\0';
    ota->total_bytes = total_bytes;
    ota->state = NET_OTA_HEADER;
    notify_progress(ota, "HEADER");
    return 200;
}

int net_ota_write(NetOta *ota, const uint8_t *data, size_t len,
                  char *err_out, size_t err_cap)
{
    copy_str(err_out, err_cap, "");
    if (ota == NULL) {
        copy_str(err_out, err_cap, "ota unavailable");
        return 500;
    }
    if (ota->state != NET_OTA_HEADER && ota->state != NET_OTA_STAGING) {
        copy_str(err_out, err_cap, "ota not active");
        return 409;
    }
    if (len == 0U) {
        return 200;
    }
    if (data == NULL) {
        return fail_ota(ota, 400, "null payload", err_out, err_cap);
    }
    if (len > (size_t)(ota->total_bytes - ota->received)) {
        return fail_ota(ota, 400, "payload exceeds length", err_out, err_cap);
    }

    if (ota->state == NET_OTA_HEADER) {
        size_t need = NET_OTA_PREBUF_BYTES - ota->prebuf_len;
        size_t take = (len > need) ? need : len;
        uint16_t fw_ver = 0U;
        uint32_t fw_size = 0U;
        const char *msg = "invalid header";

        memcpy(ota->prebuf + ota->prebuf_len, data, take);
        ota->prebuf_len += take;
        ota->received += (uint32_t)take;
        data += take;
        len -= take;

        if (ota->prebuf_len < NET_OTA_PREBUF_BYTES) {
            return 200;
        }
        if (!validate_sfu_header(ota->prebuf, ota->total_bytes,
                                 &fw_ver, &fw_size, &msg)) {
            return fail_ota(ota, 400, msg, err_out, err_cap);
        }
        if (!validate_vectors(ota->prebuf + SBSFU_IMAGE_OFFSET, fw_size, &msg)) {
            return fail_ota(ota, 400, msg, err_out, err_cap);
        }
        if (!acquire_quiesce(ota, &msg)) {
            return fail_ota(ota, 503, msg, err_out, err_cap);
        }
        if (!clear_receipt(ota)) {
            return fail_ota(ota, 500, "receipt clear failed", err_out, err_cap);
        }

        ota->fw_version = fw_ver;
        memcpy(ota->header_sig, ota->prebuf + SFU_OFF_HEADER_SIG, NET_OTA_SIG_BYTES);
        ota->receipt_cleared = true;
        ota->state = NET_OTA_STAGING;
        ota->sector_off = SBSFU_DOWNLOAD_QSPI_OFFSET;
        memcpy(ota->sector_buf, ota->prebuf, NET_OTA_PREBUF_BYTES);
        ota->sector_fill = NET_OTA_PREBUF_BYTES;
        notify_progress(ota, "STAGING");
    }

    while (len > 0U) {
        size_t space = NET_OTA_SECTOR_BYTES - ota->sector_fill;
        size_t take = (len > space) ? space : len;

        memcpy(ota->sector_buf + ota->sector_fill, data, take);
        ota->sector_fill += take;
        ota->received += (uint32_t)take;
        data += take;
        len -= take;

        if (ota->sector_fill == NET_OTA_SECTOR_BYTES) {
            if (!flush_sector(ota, ota->sector_off, ota->sector_buf, NET_OTA_SECTOR_BYTES)) {
                return fail_ota(ota, 500, "qspi write failed", err_out, err_cap);
            }
            ota->sector_off += NET_OTA_SECTOR_BYTES;
            ota->sector_fill = 0U;
            memset(ota->sector_buf, 0xFF, sizeof(ota->sector_buf));
            notify_progress(ota, "STAGING");
        }
    }

    return 200;
}

int net_ota_finish(NetOta *ota, uint32_t now_ms, char *resp_json, size_t resp_cap)
{
    uint8_t hdr[NET_OTA_HDR_BYTES];
    uint16_t readback_ver = 0U;
    uint32_t readback_size = 0U;
    const char *msg = "ota finish failed";
    size_t pos = 0U;

    if (resp_json != NULL && resp_cap > 0U) {
        resp_json[0] = '\0';
    }
    if (ota == NULL) {
        format_error_json(resp_json, resp_cap, "ota unavailable");
        return 500;
    }
    if (ota->state != NET_OTA_HEADER && ota->state != NET_OTA_STAGING) {
        format_error_json(resp_json, resp_cap, "ota not active");
        return 409;
    }
    if (ota->state != NET_OTA_STAGING || ota->received != ota->total_bytes ||
        !ota->quiesced || !ota->receipt_cleared) {
        (void)fail_ota(ota, 400, "incomplete upload", NULL, 0U);
        format_error_json(resp_json, resp_cap, "incomplete upload");
        return 400;
    }

    if (ota->sector_fill > 0U) {
        if (!flush_sector(ota, ota->sector_off, ota->sector_buf, ota->sector_fill)) {
            (void)fail_ota(ota, 500, "qspi tail write failed", NULL, 0U);
            format_error_json(resp_json, resp_cap, "qspi tail write failed");
            return 500;
        }
        ota->sector_off += NET_OTA_SECTOR_BYTES;
        ota->sector_fill = 0U;
        memset(ota->sector_buf, 0xFF, sizeof(ota->sector_buf));
    }

    if (!sweep_tail_sectors(ota)) {
        (void)fail_ota(ota, 500, "qspi tail sweep failed", NULL, 0U);
        format_error_json(resp_json, resp_cap, "qspi tail sweep failed");
        return 500;
    }

    if (!qspi_read_checked(ota, SBSFU_DOWNLOAD_QSPI_OFFSET, hdr, sizeof(hdr))) {
        (void)fail_ota(ota, 500, "header readback failed", NULL, 0U);
        format_error_json(resp_json, resp_cap, "header readback failed");
        return 500;
    }
    if (!validate_sfu_header(hdr, ota->total_bytes, &readback_ver, &readback_size, &msg) ||
        readback_ver != ota->fw_version ||
        memcmp(hdr + SFU_OFF_HEADER_SIG, ota->header_sig, NET_OTA_SIG_BYTES) != 0) {
        (void)fail_ota(ota, 500, "header verify failed", NULL, 0U);
        format_error_json(resp_json, resp_cap, "header verify failed");
        return 500;
    }

    if (!commit_receipt(ota)) {
        (void)fail_ota(ota, 500, "receipt commit failed", NULL, 0U);
        format_error_json(resp_json, resp_cap, "receipt commit failed");
        return 500;
    }

    ota->state = NET_OTA_REBOOT_PENDING;
    ota->reboot_pending = true;
    ota->reboot_fired = false;
    ota->reboot_start_ms = now_ms;
    ota->last_error[0] = '\0';
    notify_progress(ota, "REBOOT_PENDING");

    if (resp_json != NULL && resp_cap > 0U) {
        resp_json[0] = '\0';
        (void)buf_append_str(resp_json, resp_cap, &pos,
                             "{\"ok\":true,\"state\":\"REBOOT_PENDING\",\"fwVersion\":");
        (void)buf_append_u32(resp_json, resp_cap, &pos, (uint32_t)ota->fw_version);
        (void)buf_append_str(resp_json, resp_cap, &pos, ",\"bytes\":");
        (void)buf_append_u32(resp_json, resp_cap, &pos, ota->total_bytes);
        (void)buf_append_str(resp_json, resp_cap, &pos, "}");
    }
    return 200;
}

void net_ota_abort(NetOta *ota)
{
    NetOtaState prev;

    if (ota == NULL) {
        return;
    }
    if (ota->state == NET_OTA_REBOOT_PENDING) {
        return;
    }
    prev = ota->state;
    release_quiesce_if_held(ota);
    reset_session_fields(ota);
    if (prev != NET_OTA_IDLE) {
        notify_progress(ota, "IDLE");
    }
}

void net_ota_tick(NetOta *ota, uint32_t now_ms)
{
    if (ota == NULL || !ota->reboot_pending || ota->reboot_fired) {
        return;
    }
    if ((uint32_t)(now_ms - ota->reboot_start_ms) >= NET_OTA_REBOOT_DELAY_MS) {
        ota->reboot_fired = true;
        if (ota->io.reboot != NULL) {
            ota->io.reboot(ota->io_ctx);
        }
    }
}

void net_ota_get_status(const NetOta *ota, NetOtaStatus *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (ota == NULL) {
        return;
    }
    out->state = ota->state;
    out->received = ota->received;
    out->total = ota->total_bytes;
    if (ota->total_bytes > 0U) {
        uint32_t pct = (ota->received * 100U) / ota->total_bytes;
        if (pct > 100U) {
            pct = 100U;
        }
        out->pct = (uint8_t)pct;
    }
    out->fw_version = ota->fw_version;
    out->reboot_pending = ota->reboot_pending;
    copy_str(out->last_error, sizeof(out->last_error), ota->last_error);
}

bool net_ota_is_busy_qspi(const NetOta *ota)
{
    return ota != NULL && ota->busy_qspi;
}

const char *net_ota_state_name(NetOtaState state)
{
    switch (state) {
    case NET_OTA_IDLE:           return "IDLE";
    case NET_OTA_HEADER:         return "HEADER";
    case NET_OTA_STAGING:        return "STAGING";
    case NET_OTA_REBOOT_PENDING: return "REBOOT_PENDING";
    case NET_OTA_ERROR:          return "ERROR";
    default:                     return "ERROR";
    }
}
