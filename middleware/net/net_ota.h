#ifndef NET_OTA_H
#define NET_OTA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NET_OTA_HDR_BYTES         320U
#define NET_OTA_PREBUF_BYTES      1032U
#define NET_OTA_SECTOR_BYTES      4096U
#define NET_OTA_SIG_BYTES         64U
#define NET_OTA_ERR_MAX           64U
#define NET_OTA_REBOOT_DELAY_MS   350U
#define NET_OTA_QUIESCE_MAX_POLLS 200U

typedef enum {
    NET_OTA_IDLE = 0,
    NET_OTA_HEADER,
    NET_OTA_STAGING,
    NET_OTA_REBOOT_PENDING,
    NET_OTA_ERROR
} NetOtaState;

typedef struct {
    bool (*read)(void *ctx, uint32_t off, uint8_t *dst, size_t len);
    bool (*erase_4k)(void *ctx, uint32_t off);
    bool (*write)(void *ctx, uint32_t off, const uint8_t *src, size_t len);
    bool (*request_quiesce)(void *ctx);
    bool (*is_quiesced)(void *ctx);
    void (*release_quiesce)(void *ctx);
    bool (*is_usb_msc_active)(void *ctx);
    void (*on_progress)(void *ctx, uint32_t received, uint32_t total, const char *status);
    void (*reboot)(void *ctx);
    /* Optional yield/delay step called between is_quiesced() polls. */
    void (*wait_quiesce_step)(void *ctx);
} NetOtaIo;

typedef struct {
    NetOtaState state;
    uint32_t received;
    uint32_t total;
    uint8_t pct;
    uint16_t fw_version;
    bool reboot_pending;
    char last_error[NET_OTA_ERR_MAX];
} NetOtaStatus;

typedef struct {
    NetOtaIo io;
    void *io_ctx;
    NetOtaState state;
    uint32_t total_bytes;
    uint32_t received;
    uint32_t sector_off;
    size_t prebuf_len;
    size_t sector_fill;
    uint16_t fw_version;
    bool quiesced;
    bool receipt_cleared;
    bool busy_qspi;
    bool reboot_pending;
    bool reboot_fired;
    uint32_t reboot_start_ms;
    uint8_t header_sig[NET_OTA_SIG_BYTES];
    uint8_t prebuf[NET_OTA_PREBUF_BYTES];
    uint8_t sector_buf[NET_OTA_SECTOR_BYTES];
    char last_error[NET_OTA_ERR_MAX];
} NetOta;

void net_ota_init(NetOta *ota, const NetOtaIo *io, void *io_ctx);
int net_ota_begin(NetOta *ota, uint32_t total_bytes, char *err_out, size_t err_cap);
int net_ota_write(NetOta *ota, const uint8_t *data, size_t len, char *err_out, size_t err_cap);
int net_ota_finish(NetOta *ota, uint32_t now_ms, char *resp_json, size_t resp_cap);
void net_ota_abort(NetOta *ota);
void net_ota_tick(NetOta *ota, uint32_t now_ms);
void net_ota_get_status(const NetOta *ota, NetOtaStatus *out);
bool net_ota_is_busy_qspi(const NetOta *ota);
const char *net_ota_state_name(NetOtaState state);

#endif /* NET_OTA_H */
