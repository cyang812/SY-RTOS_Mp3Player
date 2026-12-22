#ifndef ETH_NET_H
#define ETH_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool ready;
    bool link_up;
    uint32_t speed_mbps;
    bool full_duplex;
    uint32_t hal_status;
    uint32_t hal_error;
    uint32_t phy_id;
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t rx_drops;
    uint32_t tx_errors;
    uint32_t irq_count;
} EthNetDiagnostics;

bool eth_net_init(void);
bool eth_net_enable_task_sync(void);
void eth_net_get_mac(uint8_t mac[6]);
bool eth_net_poll_link(bool *changed_out);
size_t eth_net_rx_frame(uint8_t *dst, size_t cap);
bool eth_net_tx_frame(const uint8_t *frame, size_t len);
void eth_net_irq(void);
void eth_net_get_diagnostics(EthNetDiagnostics *out);

#endif
