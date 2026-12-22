#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_ota.h"
#include "sbsfu_layout.h"
#include "sbsfu_receipt.h"

#define TEST_META_BASE   SBSFU_RECEIPT_QSPI_OFFSET
#define TEST_META_BYTES  4096U
#define TEST_MAX_TOTAL   (SBSFU_DOWNLOAD_BYTES - SBSFU_NATIVE_TRAILER_BYTES)
#define TEST_FW_VERSION  8U
#define TEST_SP          UINT32_C(0x20040000)
#define TEST_PC          (SBSFU_VECTOR_BASE + UINT32_C(9))
#define TEST_PAYLOAD_LEN 12288U
#define TEST_SFB_LEN     (SBSFU_IMAGE_OFFSET + TEST_PAYLOAD_LEN)

typedef struct {
    uint8_t download[SBSFU_DOWNLOAD_BYTES];
    uint8_t receipt[TEST_META_BYTES];
    uint32_t erase_count;
    uint32_t write_count;
    uint32_t read_count;
    uint32_t quiesce_req_count;
    uint32_t quiesce_release_count;
    uint32_t wait_step_count;
    uint32_t reboot_count;
    uint32_t progress_count;
    uint32_t last_progress_rx;
    uint32_t last_progress_total;
    char last_progress_status[32];

    uint32_t last_receipt_write_off[4];
    size_t last_receipt_write_len[4];
    uint32_t receipt_write_count;

    bool quiesce_req_ok;
    bool quiesced;
    int quiesced_after_polls;
    bool usb_msc_active;
    bool fail_erase;
    bool fail_write;
    uint32_t fail_write_at;
    bool corrupt_hdr_on_readback;
    bool saw_busy_in_io;

    const NetOta *ota_ptr;
} FakeOtaEnv;

static uint8_t s_sfb_buf[TEST_SFB_LEN + 4096U];
static FakeOtaEnv s_env;
static NetOta s_ota;

static void write_le16(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8U) & 0xFFU);
}

static void write_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8U) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16U) & 0xFFU);
    dst[3] = (uint8_t)((v >> 24U) & 0xFFU);
}

static uint8_t *resolve_qspi(FakeOtaEnv *env, uint32_t off, size_t len)
{
    if (off >= SBSFU_DOWNLOAD_QSPI_OFFSET &&
        off < SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_DOWNLOAD_BYTES &&
        len <= (size_t)(SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_DOWNLOAD_BYTES - off)) {
        return env->download + (off - SBSFU_DOWNLOAD_QSPI_OFFSET);
    }
    if (off >= TEST_META_BASE &&
        off < TEST_META_BASE + TEST_META_BYTES &&
        len <= (size_t)(TEST_META_BASE + TEST_META_BYTES - off)) {
        return env->receipt + (off - TEST_META_BASE);
    }
    assert(0 && "QSPI access outside allowed OTA/receipt partitions");
    return NULL;
}

static bool qspi_read(void *ctx, uint32_t off, uint8_t *dst, size_t len)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    uint8_t *src = resolve_qspi(env, off, len);
    env->read_count++;
    if (env->ota_ptr != NULL && net_ota_is_busy_qspi(env->ota_ptr)) {
        env->saw_busy_in_io = true;
    }
    memcpy(dst, src, len);
    if (env->corrupt_hdr_on_readback &&
        off == SBSFU_DOWNLOAD_QSPI_OFFSET && len == 320U) {
        dst[128U] ^= 0xFFU;
    }
    return true;
}

static bool qspi_erase_4k(void *ctx, uint32_t off)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    uint8_t *dst;
    assert((off & 4095U) == 0U);
    assert(env->quiesced);
    dst = resolve_qspi(env, off, 4096U);
    env->erase_count++;
    if (env->ota_ptr != NULL) {
        assert(net_ota_is_busy_qspi(env->ota_ptr));
        env->saw_busy_in_io = true;
    }
    if (env->fail_erase) {
        return false;
    }
    memset(dst, 0xFF, 4096U);
    return true;
}

static bool qspi_write(void *ctx, uint32_t off, const uint8_t *src, size_t len)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    uint8_t *dst;
    size_t i;
    assert(len > 0U);
    assert(env->quiesced);
    dst = resolve_qspi(env, off, len);
    env->write_count++;
    if (env->ota_ptr != NULL) {
        assert(net_ota_is_busy_qspi(env->ota_ptr));
        env->saw_busy_in_io = true;
    }
    if (off >= TEST_META_BASE && off < TEST_META_BASE + TEST_META_BYTES &&
        env->receipt_write_count < 4U) {
        env->last_receipt_write_off[env->receipt_write_count] = off;
        env->last_receipt_write_len[env->receipt_write_count] = len;
        env->receipt_write_count++;
    }
    if (env->fail_write ||
        (env->fail_write_at > 0U && env->write_count == env->fail_write_at)) {
        return false;
    }
    /* NOR flash rule: programming can only clear bits (1 -> 0). */
    for (i = 0U; i < len; i++) {
        assert((dst[i] & src[i]) == src[i]);
        dst[i] &= src[i];
    }
    return true;
}

static bool fake_request_quiesce(void *ctx)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    env->quiesce_req_count++;
    if (!env->quiesce_req_ok) {
        return false;
    }
    if (env->quiesced_after_polls == 0) {
        env->quiesced = true;
    }
    return true;
}

static bool fake_is_quiesced(void *ctx)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    if (env->quiesced) {
        return true;
    }
    if (env->quiesced_after_polls > 0 && env->quiesce_req_count > 0U) {
        env->quiesced_after_polls--;
        if (env->quiesced_after_polls == 0) {
            env->quiesced = true;
        }
    }
    return env->quiesced;
}

static void fake_release_quiesce(void *ctx)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    env->quiesce_release_count++;
    env->quiesced = false;
}

static bool fake_usb_msc_active(void *ctx)
{
    const FakeOtaEnv *env = (const FakeOtaEnv *)ctx;
    return env->usb_msc_active;
}

static void fake_on_progress(void *ctx, uint32_t received, uint32_t total,
                             const char *status)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    env->progress_count++;
    env->last_progress_rx = received;
    env->last_progress_total = total;
    if (status != NULL) {
        size_t n = strlen(status);
        if (n >= sizeof(env->last_progress_status)) {
            n = sizeof(env->last_progress_status) - 1U;
        }
        memcpy(env->last_progress_status, status, n);
        env->last_progress_status[n] = '\0';
    }
}

static void fake_reboot(void *ctx)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    env->reboot_count++;
}

static void fake_wait_step(void *ctx)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    env->wait_step_count++;
}

static bool rcpt_read(void *ctx, uint32_t off, uint8_t *dst, size_t len)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    uint8_t *src = resolve_qspi(env, off, len);
    memcpy(dst, src, len);
    return true;
}

static bool rcpt_erase(void *ctx, uint32_t off)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    uint8_t *dst = resolve_qspi(env, off, 4096U);
    memset(dst, 0xFF, 4096U);
    return true;
}

static bool rcpt_write(void *ctx, uint32_t off, const uint8_t *src, size_t len)
{
    FakeOtaEnv *env = (FakeOtaEnv *)ctx;
    uint8_t *dst = resolve_qspi(env, off, len);
    size_t i;
    for (i = 0U; i < len; i++) {
        assert((dst[i] & src[i]) == src[i]);
        dst[i] &= src[i];
    }
    return true;
}

static SbsfuVersionIo make_receipt_io(FakeOtaEnv *env)
{
    SbsfuVersionIo io;
    io.context = env;
    io.read = rcpt_read;
    io.erase = rcpt_erase;
    io.write = rcpt_write;
    return io;
}

static NetOtaIo make_ota_io(bool with_wait_step)
{
    NetOtaIo io;
    memset(&io, 0, sizeof(io));
    io.read = qspi_read;
    io.erase_4k = qspi_erase_4k;
    io.write = qspi_write;
    io.request_quiesce = fake_request_quiesce;
    io.is_quiesced = fake_is_quiesced;
    io.release_quiesce = fake_release_quiesce;
    io.is_usb_msc_active = fake_usb_msc_active;
    io.on_progress = fake_on_progress;
    io.reboot = fake_reboot;
    if (with_wait_step) {
        io.wait_quiesce_step = fake_wait_step;
    }
    return io;
}

static void reset_env(uint8_t fill_byte, bool with_wait_step)
{
    NetOtaIo io = make_ota_io(with_wait_step);
    memset(&s_env, 0, sizeof(s_env));
    memset(s_env.download, fill_byte, sizeof(s_env.download));
    memset(s_env.receipt, fill_byte, sizeof(s_env.receipt));
    s_env.quiesce_req_ok = true;
    s_env.ota_ptr = &s_ota;
    net_ota_init(&s_ota, &io, &s_env);
}

static void build_valid_sfb(uint8_t *dst, uint16_t fw_version,
                            uint32_t fw_size, uint32_t sp, uint32_t pc)
{
    size_t i;
    memset(dst, 0xFF, SBSFU_IMAGE_OFFSET + fw_size);
    memset(dst, 0x00, 320U);

    memcpy(dst + 0U, "SFU1", 4U);
    write_le16(dst + 4U, 1U);
    write_le16(dst + 6U, fw_version);
    write_le32(dst + 8U, fw_size);
    write_le32(dst + 12U, 0U);
    write_le32(dst + 16U, fw_size);
    memset(dst + 20U, 0x5AU, 32U);
    memset(dst + 52U, 0x5AU, 32U);
    /* Reserved[44] at 84..127 stays 0. */
    for (i = 0U; i < 64U; i++) {
        dst[128U + i] = (uint8_t)(0x10U + i);
    }

    write_le32(dst + SBSFU_IMAGE_OFFSET + 0U, sp);
    write_le32(dst + SBSFU_IMAGE_OFFSET + 4U, pc);
    for (i = 8U; i < fw_size; i++) {
        dst[SBSFU_IMAGE_OFFSET + i] = (uint8_t)((i * 37U + 11U) & 0xFFU);
    }
}

static void stream_irregular(const uint8_t *src, size_t total,
                             const size_t *chunks, size_t n_chunks)
{
    char err[96];
    size_t off = 0U;
    size_t ci = 0U;
    while (off < total) {
        size_t take = chunks[ci % n_chunks];
        int rc;
        if (take > total - off) {
            take = total - off;
        }
        err[0] = '\0';
        rc = net_ota_write(&s_ota, src + off, take, err, sizeof(err));
        assert(rc == 200);
        off += take;
        ci++;
    }
}

static void test_valid_stream_and_receipt(void)
{
    static const size_t chunks[] = { 137U, 1460U, 512U, 19U, 1024U, 777U };
    char err[96];
    char resp[256];
    NetOtaStatus st;
    SbsfuVersionIo rcpt_io;
    size_t i;

    reset_env(0xFF, true);
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);

    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 200);
    stream_irregular(s_sfb_buf, TEST_SFB_LEN, chunks, sizeof(chunks) / sizeof(chunks[0]));
    assert(!net_ota_is_busy_qspi(&s_ota));
    assert(s_env.saw_busy_in_io);

    /* Exact clean 13312 B upload on all-0xFF flash should skip tail erases (only 4 sectors erased? No, 0!). */
    assert(s_env.erase_count == 0U);

    resp[0] = '\0';
    assert(net_ota_finish(&s_ota, 1000U, resp, sizeof(resp)) == 200);
    assert(strstr(resp, "\"ok\":true") != NULL);
    assert(strstr(resp, "\"fwVersion\":8") != NULL);
    assert(strstr(resp, "\"bytes\":13312") != NULL);

    /* Every byte staged verbatim. */
    assert(memcmp(s_env.download, s_sfb_buf, TEST_SFB_LEN) == 0);
    for (i = TEST_SFB_LEN; i < SBSFU_DOWNLOAD_BYTES; i++) {
        assert(s_env.download[i] == 0xFFU);
    }

    /* Two-phase receipt commit: 0..71 then 72..79. */
    assert(s_env.receipt_write_count == 2U);
    assert(s_env.last_receipt_write_off[0] == SBSFU_RECEIPT_QSPI_OFFSET);
    assert(s_env.last_receipt_write_len[0] == 72U);
    assert(s_env.last_receipt_write_off[1] == SBSFU_RECEIPT_QSPI_OFFSET + 72U);
    assert(s_env.last_receipt_write_len[1] == 8U);

    /* Real boot/sbsfu_receipt.c compatibility check. */
    rcpt_io = make_receipt_io(&s_env);
    assert(sbsfu_receipt_match(&rcpt_io, s_sfb_buf + 128U, TEST_SFB_LEN) == SBSFU_RECEIPT_OK);

    net_ota_get_status(&s_ota, &st);
    assert(st.state == NET_OTA_REBOOT_PENDING);
    assert(st.received == TEST_SFB_LEN);
    assert(st.total == TEST_SFB_LEN);
    assert(st.pct == 100U);
    assert(st.fw_version == TEST_FW_VERSION);
    assert(st.reboot_pending);

    /* Cannot begin or finish another OTA while reboot is pending. */
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 409);
    assert(net_ota_finish(&s_ota, 1001U, resp, sizeof(resp)) == 409);
    net_ota_get_status(&s_ota, &st);
    assert(st.state == NET_OTA_REBOOT_PENDING && st.reboot_pending);

    /* Deferred reboot fires exactly once at +350 ms. */
    net_ota_tick(&s_ota, 1349U);
    assert(s_env.reboot_count == 0U);
    net_ota_tick(&s_ota, 1350U);
    assert(s_env.reboot_count == 1U);
    net_ota_tick(&s_ota, 2000U);
    assert(s_env.reboot_count == 1U);

    /* Wraparound-safe 32-bit tick check. */
    reset_env(0xFF, true);
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 200);
    stream_irregular(s_sfb_buf, TEST_SFB_LEN, chunks, sizeof(chunks) / sizeof(chunks[0]));
    assert(net_ota_finish(&s_ota, UINT32_C(0xFFFFFF00), resp, sizeof(resp)) == 200);
    net_ota_tick(&s_ota, UINT32_C(0x0000005D));
    assert(s_env.reboot_count == 0U);
    net_ota_tick(&s_ota, UINT32_C(0x0000005E));
    assert(s_env.reboot_count == 1U);
}

static void test_dirty_qspi_tail_sweep(void)
{
    static const size_t chunks[] = { 137U, 1460U, 512U };
    char err[96];
    char resp[256];
    SbsfuVersionIo rcpt_io;
    size_t i;

    reset_env(0xA5, true);
    build_valid_sfb(s_sfb_buf, 9U, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);

    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 200);
    stream_irregular(s_sfb_buf, TEST_SFB_LEN, chunks, sizeof(chunks) / sizeof(chunks[0]));
    assert(net_ota_finish(&s_ota, 500U, resp, sizeof(resp)) == 200);

    assert(memcmp(s_env.download, s_sfb_buf, TEST_SFB_LEN) == 0);
    for (i = TEST_SFB_LEN; i < SBSFU_DOWNLOAD_BYTES; i++) {
        assert(s_env.download[i] == 0xFFU);
    }

    rcpt_io = make_receipt_io(&s_env);
    assert(sbsfu_receipt_match(&rcpt_io, s_sfb_buf + 128U, TEST_SFB_LEN) == SBSFU_RECEIPT_OK);

    /* Exact 4 KiB multiple upload with dirty tail. */
    reset_env(0xA5, true);
    build_valid_sfb(s_sfb_buf, 10U, 3072U, TEST_SP, TEST_PC);
    assert(net_ota_begin(&s_ota, 4096U, err, sizeof(err)) == 200);
    stream_irregular(s_sfb_buf, 4096U, chunks, sizeof(chunks) / sizeof(chunks[0]));
    assert(net_ota_finish(&s_ota, 800U, resp, sizeof(resp)) == 200);
    assert(memcmp(s_env.download, s_sfb_buf, 4096U) == 0);
    for (i = 4096U; i < SBSFU_DOWNLOAD_BYTES; i++) {
        assert(s_env.download[i] == 0xFFU);
    }
    rcpt_io = make_receipt_io(&s_env);
    assert(sbsfu_receipt_match(&rcpt_io, s_sfb_buf + 128U, 4096U) == SBSFU_RECEIPT_OK);
}

static void assert_header_rejected(const uint8_t *bad_sfb, uint32_t content_len)
{
    char err[96];
    reset_env(0xFF, true);
    assert(net_ota_begin(&s_ota, content_len, err, sizeof(err)) == 200);
    assert(net_ota_write(&s_ota, bad_sfb, 500U, err, sizeof(err)) == 200);
    assert(net_ota_write(&s_ota, bad_sfb + 500U, 600U, err, sizeof(err)) == 400);
    assert(s_env.erase_count == 0U);
    assert(s_env.write_count == 0U);
    assert(s_env.quiesce_req_count == 0U);
    assert(s_env.quiesce_release_count == 0U);
    net_ota_abort(&s_ota);
}

static void test_invalid_inputs_before_qspi(void)
{
    char err[96];

    /* USB MSC active -> 409 */
    reset_env(0xFF, true);
    s_env.usb_msc_active = true;
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 409);
    assert(s_env.erase_count == 0U && s_env.write_count == 0U && s_env.quiesce_req_count == 0U);

    /* Oversized Content-Length > 0x000C1000 - 672 -> 413 */
    reset_env(0xFF, true);
    assert(net_ota_begin(&s_ota, TEST_MAX_TOTAL + 1U, err, sizeof(err)) == 413);
    assert(s_env.erase_count == 0U && s_env.write_count == 0U && s_env.quiesce_req_count == 0U);

    /* Undersized Content-Length -> 400 */
    reset_env(0xFF, true);
    assert(net_ota_begin(&s_ota, SBSFU_IMAGE_OFFSET + 9U, err, sizeof(err)) == 400);
    assert(s_env.erase_count == 0U && s_env.write_count == 0U && s_env.quiesce_req_count == 0U);

    /* Unaligned Content-Length (SBSFU requires 4-byte aligned payload) -> 400 */
    reset_env(0xFF, true);
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN + 1U, err, sizeof(err)) == 400);
    assert(s_env.erase_count == 0U && s_env.write_count == 0U && s_env.quiesce_req_count == 0U);
    reset_env(0xFF, true);
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN + 2U, err, sizeof(err)) == 400);
    assert(s_env.erase_count == 0U && s_env.write_count == 0U && s_env.quiesce_req_count == 0U);
    reset_env(0xFF, true);
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN + 3U, err, sizeof(err)) == 400);
    assert(s_env.erase_count == 0U && s_env.write_count == 0U && s_env.quiesce_req_count == 0U);

    /* Bad magic */
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);
    s_sfb_buf[3] = '2';
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);

    /* Bad ProtocolVersion */
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);
    write_le16(s_sfb_buf + 4U, 2U);
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);

    /* FwVersion == 0 */
    build_valid_sfb(s_sfb_buf, 0U, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);

    /* FwSize mismatch with Content-Length */
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN + 16U);

    /* FwSize > SBSFU_PAYLOAD_MAX (even when Content-Length <= 0x000C1000 - 672) */
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, 2048U, TEST_SP, TEST_PC);
    write_le32(s_sfb_buf + 8U, SBSFU_PAYLOAD_MAX + 4U);
    write_le32(s_sfb_buf + 16U, SBSFU_PAYLOAD_MAX + 4U);
    assert_header_rejected(s_sfb_buf, SBSFU_IMAGE_OFFSET + SBSFU_PAYLOAD_MAX + 4U);

    /* Non-zero PartialFwOffset */
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);
    write_le32(s_sfb_buf + 12U, 16U);
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);

    /* PartialFwSize != FwSize */
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);
    write_le32(s_sfb_buf + 16U, TEST_PAYLOAD_LEN - 4U);
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);

    /* PartialFwTag != FwTag */
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);
    s_sfb_buf[52U] ^= 0x01U;
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);

    /* Non-zero Reserved */
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);
    s_sfb_buf[127U] = 1U;
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);

    /* Invalid SP vectors */
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, SBSFU_SRAM_BASE, TEST_PC);
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, SBSFU_SRAM_STACK_LIMIT + 8U, TEST_PC);
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP + 4U, TEST_PC);
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);

    /* Non-Thumb / out-of-range PC vectors */
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC & ~UINT32_C(1));
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, UINT32_C(0x08000001));
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP,
                    SBSFU_VECTOR_BASE + TEST_PAYLOAD_LEN + 1U);
    assert_header_rejected(s_sfb_buf, TEST_SFB_LEN);
}

static void test_mid_transfer_abort_and_retry(void)
{
    static const size_t chunks[] = { 137U, 1460U, 512U };
    char err[96];
    char resp[256];
    NetOtaStatus st;
    SbsfuVersionIo rcpt_io;
    size_t i;

    reset_env(0xA5, true);
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);

    /* Abort during HEADER before quiesce. */
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 200);
    assert(net_ota_write(&s_ota, s_sfb_buf, 200U, err, sizeof(err)) == 200);
    net_ota_abort(&s_ota);
    assert(s_env.quiesce_req_count == 0U);
    assert(s_env.quiesce_release_count == 0U);
    assert(s_env.erase_count == 0U && s_env.write_count == 0U);

    /* Abort after writing 8 KiB during STAGING. */
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 200);
    assert(net_ota_write(&s_ota, s_sfb_buf, 8192U, err, sizeof(err)) == 200);
    net_ota_abort(&s_ota);

    rcpt_io = make_receipt_io(&s_env);
    assert(sbsfu_receipt_match(&rcpt_io, s_sfb_buf + 128U, TEST_SFB_LEN) == SBSFU_RECEIPT_MISSING);
    assert(s_env.quiesce_release_count == 1U);

    net_ota_get_status(&s_ota, &st);
    assert(st.state == NET_OTA_IDLE);

    /* Subsequent clean upload succeeds and sweeps leftover tail bytes. */
    build_valid_sfb(s_sfb_buf, 11U, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 200);
    stream_irregular(s_sfb_buf, TEST_SFB_LEN, chunks, sizeof(chunks) / sizeof(chunks[0]));
    assert(net_ota_finish(&s_ota, 2000U, resp, sizeof(resp)) == 200);
    assert(memcmp(s_env.download, s_sfb_buf, TEST_SFB_LEN) == 0);
    for (i = TEST_SFB_LEN; i < SBSFU_DOWNLOAD_BYTES; i++) {
        assert(s_env.download[i] == 0xFFU);
    }
    assert(sbsfu_receipt_match(&rcpt_io, s_sfb_buf + 128U, TEST_SFB_LEN) == SBSFU_RECEIPT_OK);
}

static void test_quiesce_timeout_and_delayed_ready(void)
{
    static const size_t chunks[] = { 1460U, 512U };
    char err[96];
    char resp[256];

    /* Quiesce timeout -> 503 without erasing QSPI. */
    reset_env(0xA5, true);
    s_env.quiesced_after_polls = 10000;
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);

    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 200);
    assert(net_ota_write(&s_ota, s_sfb_buf, 1460U, err, sizeof(err)) == 503);
    assert(s_env.erase_count == 0U);
    assert(s_env.write_count == 0U);
    assert(s_env.wait_step_count > 0U);
    assert(s_env.quiesce_release_count == 1U);

    /* request_quiesce returning false -> 503 without erasing QSPI. */
    reset_env(0xA5, true);
    s_env.quiesce_req_ok = false;
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 200);
    assert(net_ota_write(&s_ota, s_sfb_buf, 1460U, err, sizeof(err)) == 503);
    assert(s_env.erase_count == 0U && s_env.write_count == 0U);

    /* Delayed quiesce succeeds on 3rd poll. */
    reset_env(0xFF, true);
    s_env.quiesced_after_polls = 3;
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 200);
    stream_irregular(s_sfb_buf, TEST_SFB_LEN, chunks, sizeof(chunks) / sizeof(chunks[0]));
    assert(net_ota_finish(&s_ota, 100U, resp, sizeof(resp)) == 200);
    assert(s_env.wait_step_count == 2U);
}

static void test_io_fault_releases_quiesce_and_blocks_receipt(void)
{
    static const size_t chunks[] = { 1460U, 512U };
    char err[96];
    char resp[256];
    SbsfuVersionIo rcpt_io;

    /* Write failure mid-upload releases quiesce and leaves receipt missing. */
    reset_env(0xFF, false);
    s_env.fail_write_at = 2U;
    build_valid_sfb(s_sfb_buf, TEST_FW_VERSION, TEST_PAYLOAD_LEN, TEST_SP, TEST_PC);

    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 200);
    assert(net_ota_write(&s_ota, s_sfb_buf, 8192U, err, sizeof(err)) == 500);
    assert(s_env.quiesce_release_count == 1U);
    net_ota_abort(&s_ota);
    assert(s_env.quiesce_release_count == 1U); /* idempotent */

    rcpt_io = make_receipt_io(&s_env);
    assert(sbsfu_receipt_match(&rcpt_io, s_sfb_buf + 128U, TEST_SFB_LEN) == SBSFU_RECEIPT_MISSING);

    /* Corrupted header on final readback prevents receipt commit. */
    reset_env(0xFF, false);
    s_env.corrupt_hdr_on_readback = true;
    assert(net_ota_begin(&s_ota, TEST_SFB_LEN, err, sizeof(err)) == 200);
    stream_irregular(s_sfb_buf, TEST_SFB_LEN, chunks, sizeof(chunks) / sizeof(chunks[0]));
    assert(net_ota_finish(&s_ota, 100U, resp, sizeof(resp)) == 500);
    assert(strstr(resp, "\"ok\":false") != NULL);
    assert(s_env.quiesce_release_count == 1U);
    assert(sbsfu_receipt_match(&rcpt_io, s_sfb_buf + 128U, TEST_SFB_LEN) == SBSFU_RECEIPT_MISSING);
}

int main(void)
{
    test_valid_stream_and_receipt();
    test_dirty_qspi_tail_sweep();
    test_invalid_inputs_before_qspi();
    test_mid_transfer_abort_and_retry();
    test_quiesce_timeout_and_delayed_ready();
    test_io_fault_releases_quiesce_and_blocks_receipt();
    puts("PASS: net_ota staging, tail sweep, header validation, abort, quiesce, and receipt compatibility");
    return 0;
}
