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

bool net_service_init(void);
bool net_service_enable_task_sync(void);
void net_service_poll(uint32_t now_ms);
bool net_service_active_fast_poll(void);
void net_service_get_diagnostics(NetServiceDiagnostics *out);
int net_service_format_status(char *buf, size_t cap);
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
