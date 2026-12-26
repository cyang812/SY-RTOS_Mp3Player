#ifndef NET_SERVICE_H
#define NET_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool eth_ready;
    bool link_up;
    uint32_t speed_mbps;
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    uint8_t mac[6];
    const char *dhcp_state;
    const char *ota_state;
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t eth_errors;
    uint32_t http_requests;
    uint32_t console_clients;
    const char *sntp_state;
    uint32_t ntp_server_ip;
} NetServiceDiagnostics;

typedef struct {
    uint8_t mode;
    bool enabled;
    uint32_t sample_rate;
    uint8_t fill_pct;
    uint32_t packets_rx;
    uint32_t packets_lost;
    uint32_t underruns;
    int32_t drift_samples;
    uint8_t radio_state;
    char title[96];
    char artist[64];
    char source[32];
    char radio_url[256];
    char radio_station[96];
    char radio_err[48];
} NetServiceAudioStatus;

typedef struct {
    bool mounted;
    uint32_t free_mb;
    uint32_t total_mb;
    const char *state;
    uint32_t received;
    uint32_t total;
} NetServiceSdStatus;

bool net_service_init(void);
bool net_service_enable_task_sync(void);
void net_service_poll(uint32_t now_ms);
bool net_service_active_fast_poll(void);
void net_service_get_diagnostics(NetServiceDiagnostics *out);
int net_service_format_status(char *buf, size_t cap);
void net_service_get_audio_status(NetServiceAudioStatus *out);
void net_service_get_sd_status(NetServiceSdStatus *out);
void net_service_set_audio_enabled(bool enabled);
void net_service_stop_audio(void);
bool net_service_radio_play(const char *url, char *err_out, size_t err_cap);
void net_service_set_pending_ntp_ip(uint32_t ntp_server_ip);
void net_service_request_time_sync(void);
void net_service_on_manual_time_set(void);

#ifdef TEST_NET_SERVICE
typedef struct {
    void (*wait_quiesce_step)(void *ctx);
    void (*reboot)(void *ctx);
    uint32_t (*now_ms)(void *ctx);
    void *ctx;
} NetServiceTestHooks;

void net_service_test_set_hooks(const NetServiceTestHooks *hooks);
#endif

#endif /* NET_SERVICE_H */
