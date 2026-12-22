#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "app_version.h"
#include "audio_eq.h"
#include "board.h"
#include "display.h"
#include "eth_net.h"
#include "net_core.h"
#include "net_dhcp.h"
#include "net_ota.h"
#include "net_service.h"
#include "net_tcp.h"
#include "net_webui_asset.h"
#include "os.h"
#include "player.h"
#include "player_ui.h"
#include "playlist.h"
#include "sbsfu_layout.h"
#include "sbsfu_receipt.h"

#define TEST_CLIENT_IP     0xC0A80164U /* 192.168.1.100 */
#define TEST_BOARD_IP      0xC0A8012AU /* 192.168.1.42 */
#define TEST_SUBNET_MASK   0xFFFFFF00U
#define TEST_GW_IP         0xC0A80101U
#define TEST_CLIENT_PORT   49152U
#define TEST_SFB_PAYLOAD   8192U
#define TEST_SFB_TOTAL     (SBSFU_IMAGE_OFFSET + TEST_SFB_PAYLOAD)

static const uint8_t k_board_mac[6] = { 0x02U, 0x12U, 0x34U, 0x56U, 0x78U, 0x9AU };
static const uint8_t k_client_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU };

/* ---- Fake ETH frame queues ---- */
#define RX_QUEUE_MAX 32U
#define TX_STREAM_MAX 65536U

static uint8_t s_rx_q[RX_QUEUE_MAX][NET_FRAME_MAX];
static size_t s_rx_len[RX_QUEUE_MAX];
static size_t s_rx_head;
static size_t s_rx_tail;

static uint8_t s_last_tx[NET_FRAME_MAX];
static size_t s_last_tx_len;
static uint32_t s_tx_count;

static bool s_eth_init_ok;
static bool s_eth_sync_ok;
static bool s_eth_link_up;
static bool s_eth_link_changed;
static uint32_t s_eth_speed;
static uint32_t s_eth_rx_drops;
static uint32_t s_eth_tx_errors;

static uint32_t s_client_seq;
static uint32_t s_board_seq;
static bool s_capture_tcp;
static uint8_t s_tcp_rx_buf[TX_STREAM_MAX];
static size_t s_tcp_rx_len;
static bool s_saw_syn_ack;
static bool s_saw_fin;
static bool s_saw_rst;
static uint16_t s_active_client_port;

/* ---- Fake player / UI / QSPI / OS state ---- */
static PlayerDiagnostics s_player;
static PlayerLibrary s_lib;
static PlayerUiTrackSummary s_track_summary;
static PlayerUiNetSummary s_last_net_summary;
static uint32_t s_net_summary_calls;
static PlayerUiOtaState s_last_ota_ui;
static uint32_t s_ota_ui_calls;
static bool s_ui_ota_quiesced;
static bool s_qspi_ota_quiesced;
static int s_quiesce_after_polls;
static int s_quiesce_polls_seen;
static bool s_backlight_on;

static uint32_t s_player_req_calls;
static PlayerCommand s_last_player_cmd;
static char s_last_player_path[PLAYER_PATH_CAPACITY];
static uint32_t s_last_player_val;
static PlayerControlResult s_next_player_res;
static uint32_t s_scan_calls;

static uint32_t s_ui_action_calls;
static PlayerUiActionKind s_last_ui_action;
static uint32_t s_last_ui_val;
static bool s_next_ui_action_ok;

static uint32_t s_reboot_calls;
static uint32_t s_wait_step_calls;
static uint32_t s_receipt_write_delay_ms;

static uint8_t s_qspi_dwl[SBSFU_DOWNLOAD_BYTES];
static uint8_t s_qspi_receipt[4096];
static uint32_t s_qspi_erases;
static uint32_t s_qspi_writes;

static uint8_t s_sfb_buf[TEST_SFB_TOTAL];

static const char *const k_tracks[4] = {
    "0:/Music/Alpha/Moon \"Song\"\t1.flac",
    "0:/Pop/\xE5\xA4\x9C\xE6\x9B\xB2/Moonlight.mp3",
    "0:/Jazz/Miles/Blue.wav",
    "0:/Rock/Band/Thunder.m4a"
};

/* ---- Fake platform implementations ---- */
uint64_t playlist_path_hash(const char *path)
{
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    if (path == NULL || path[0] == '\0') {
        return 0ULL;
    }
    while (*path != '\0') {
        unsigned char c = (unsigned char)*path++;
        if (c == '\\') {
            c = '/';
        } else if (c >= 'A' && c <= 'Z') {
            c = (unsigned char)(c + ('a' - 'A'));
        }
        h ^= (uint64_t)c;
        h *= UINT64_C(0x100000001B3);
    }
    return h;
}

bool eth_net_init(void)
{
    return s_eth_init_ok;
}

bool eth_net_enable_task_sync(void)
{
    return s_eth_sync_ok;
}

void eth_net_get_mac(uint8_t mac[6])
{
    memcpy(mac, k_board_mac, 6U);
}

bool eth_net_poll_link(bool *changed_out)
{
    if (changed_out != NULL) {
        *changed_out = s_eth_link_changed;
    }
    s_eth_link_changed = false;
    return s_eth_link_up;
}

size_t eth_net_rx_frame(uint8_t *dst, size_t cap)
{
    size_t len;
    if (s_rx_tail == s_rx_head) {
        return 0U;
    }
    len = s_rx_len[s_rx_tail];
    if (len > cap) {
        len = cap;
    }
    memcpy(dst, s_rx_q[s_rx_tail], len);
    s_rx_tail = (s_rx_tail + 1U) % RX_QUEUE_MAX;
    return len;
}

static uint32_t s_dhcp_xid_seen;
static bool s_auto_dhcp_reply;
static uint32_t s_now_ms;

static void enqueue_rx(const uint8_t *frame, size_t len)
{
    size_t next = (s_rx_head + 1U) % RX_QUEUE_MAX;
    assert(next != s_rx_tail);
    assert(len <= NET_FRAME_MAX);
    memcpy(s_rx_q[s_rx_head], frame, len);
    s_rx_len[s_rx_head] = len;
    s_rx_head = next;
}

static void build_ipv4_udp_frame(uint8_t *out, size_t *out_len,
                                 const uint8_t dst_mac[6], const uint8_t src_mac[6],
                                 uint32_t src_ip, uint32_t dst_ip,
                                 uint16_t src_port, uint16_t dst_port,
                                 const uint8_t *payload, size_t payload_len)
{
    size_t udp_len = NET_UDP_HDR_LEN + payload_len;
    size_t ip_len = NET_IPV4_HDR_LEN + udp_len;
    uint8_t *ip = out + NET_ETH_HDR_LEN;
    uint8_t *udp = ip + NET_IPV4_HDR_LEN;
    uint16_t csum;

    memcpy(out + 0U, dst_mac, 6U);
    memcpy(out + 6U, src_mac, 6U);
    net_put_be16(out + 12U, NET_ETH_TYPE_IPV4);

    memset(ip, 0, NET_IPV4_HDR_LEN);
    ip[0] = 0x45U;
    net_put_be16(ip + 2U, (uint16_t)ip_len);
    ip[8] = 64U;
    ip[9] = NET_IP_PROTO_UDP;
    net_put_be32(ip + 12U, src_ip);
    net_put_be32(ip + 16U, dst_ip);
    csum = net_ipv4_checksum(ip, NET_IPV4_HDR_LEN);
    net_put_be16(ip + 10U, csum);

    net_put_be16(udp + 0U, src_port);
    net_put_be16(udp + 2U, dst_port);
    net_put_be16(udp + 4U, (uint16_t)udp_len);
    net_put_be16(udp + 6U, 0U);
    memcpy(udp + NET_UDP_HDR_LEN, payload, payload_len);
    csum = net_transport_checksum(src_ip, dst_ip, NET_IP_PROTO_UDP, udp, udp_len);
    net_put_be16(udp + 6U, csum == 0U ? 0xFFFFU : csum);
    *out_len = NET_ETH_HDR_LEN + ip_len;
}

static void reply_dhcp(uint8_t msg_type, uint32_t xid)
{
    uint8_t pkt[300];
    uint8_t frame[NET_FRAME_MAX];
    size_t flen = 0U;
    size_t pos = 240U;
    static const uint8_t bcast_mac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

    memset(pkt, 0, sizeof pkt);
    pkt[0] = 2U; /* BOOTREPLY */
    pkt[1] = 1U;
    pkt[2] = 6U;
    net_put_be32(pkt + 4U, xid);
    net_put_be32(pkt + 16U, TEST_BOARD_IP);
    memcpy(pkt + 28U, k_board_mac, 6U);
    net_put_be32(pkt + 236U, NET_DHCP_MAGIC_COOKIE);

    pkt[pos++] = 53U; pkt[pos++] = 1U; pkt[pos++] = msg_type;
    pkt[pos++] = 54U; pkt[pos++] = 4U; net_put_be32(pkt + pos, TEST_GW_IP); pos += 4U;
    pkt[pos++] = 1U;  pkt[pos++] = 4U; net_put_be32(pkt + pos, TEST_SUBNET_MASK); pos += 4U;
    pkt[pos++] = 3U;  pkt[pos++] = 4U; net_put_be32(pkt + pos, TEST_GW_IP); pos += 4U;
    pkt[pos++] = 51U; pkt[pos++] = 4U; net_put_be32(pkt + pos, 3600U); pos += 4U;
    pkt[pos++] = 255U;

    build_ipv4_udp_frame(frame, &flen, bcast_mac, k_client_mac,
                         TEST_GW_IP, 0xFFFFFFFFU,
                         NET_DHCP_SERVER_PORT, NET_DHCP_CLIENT_PORT,
                         pkt, sizeof pkt);
    enqueue_rx(frame, flen);
}

bool eth_net_tx_frame(const uint8_t *frame, size_t len)
{
    uint16_t eth_type;
    assert(frame != NULL && len >= NET_ETH_HDR_LEN && len <= NET_FRAME_MAX);
    memcpy(s_last_tx, frame, len);
    s_last_tx_len = len;
    s_tx_count++;

    eth_type = net_be16(frame + 12U);
    if (eth_type == NET_ETH_TYPE_IPV4 && len >= NET_ETH_HDR_LEN + NET_IPV4_HDR_LEN) {
        const uint8_t *ip = frame + NET_ETH_HDR_LEN;
        uint8_t proto = ip[9];
        size_t ihl = (size_t)(ip[0] & 0x0FU) * 4U;
        uint16_t ip_tot = net_be16(ip + 2U);
        if (proto == NET_IP_PROTO_UDP && ip_tot >= ihl + NET_UDP_HDR_LEN && s_auto_dhcp_reply) {
            const uint8_t *udp = ip + ihl;
            uint16_t dst_port = net_be16(udp + 2U);
            if (dst_port == NET_DHCP_SERVER_PORT && ip_tot >= ihl + NET_UDP_HDR_LEN + 244U) {
                const uint8_t *dhcp = udp + NET_UDP_HDR_LEN;
                uint32_t xid = net_be32(dhcp + 4U);
                uint8_t mtype = dhcp[242U];
                s_dhcp_xid_seen = xid;
                if (mtype == 1U) { /* DISCOVER -> OFFER */
                    reply_dhcp(2U, xid);
                } else if (mtype == 3U) { /* REQUEST -> ACK */
                    reply_dhcp(5U, xid);
                }
            }
        } else if (proto == NET_IP_PROTO_TCP && s_capture_tcp && ip_tot >= ihl + NET_TCP_HDR_LEN) {
            const uint8_t *tcp = ip + ihl;
            uint16_t dst_port = net_be16(tcp + 2U);
            uint32_t seq = net_be32(tcp + 4U);
            size_t thlen = (size_t)((tcp[12] >> 4) & 0x0FU) * 4U;
            uint8_t flags = tcp[13];
            if (dst_port == s_active_client_port && thlen >= NET_TCP_HDR_LEN &&
                ip_tot >= ihl + thlen) {
                size_t plen = (size_t)ip_tot - ihl - thlen;
                if ((flags & 0x04U) != 0U) {
                    s_saw_rst = true;
                }
                if ((flags & 0x12U) == 0x12U) {
                    s_saw_syn_ack = true;
                    s_board_seq = seq + 1U;
                }
                if (plen > 0U) {
                    assert(s_tcp_rx_len + plen <= sizeof s_tcp_rx_buf);
                    memcpy(s_tcp_rx_buf + s_tcp_rx_len, tcp + thlen, plen);
                    s_tcp_rx_len += plen;
                    s_board_seq = seq + (uint32_t)plen;
                }
                if ((flags & 0x01U) != 0U) {
                    s_saw_fin = true;
                    s_board_seq = seq + (uint32_t)plen + 1U;
                }
            }
        }
    }
    return true;
}

void eth_net_get_diagnostics(EthNetDiagnostics *out)
{
    memset(out, 0, sizeof *out);
    out->ready = s_eth_init_ok;
    out->link_up = s_eth_link_up;
    out->speed_mbps = s_eth_speed;
    out->full_duplex = true;
    out->rx_drops = s_eth_rx_drops;
    out->tx_errors = s_eth_tx_errors;
}

uint32_t os_stack_count(void)
{
    return 2U;
}

bool os_stack_usage(uint32_t index, OsStackUsage *usage)
{
    if (usage == NULL || index >= 2U) {
        return false;
    }
    if (index == 0U) {
        usage->name = "audio";
        usage->stack_bytes = 16384U;
        usage->used_bytes = 1024U;
        usage->free_bytes = 15360U;
    } else {
        usage->name = "status";
        usage->stack_bytes = 16384U;
        usage->used_bytes = 2048U;
        usage->free_bytes = 14336U;
    }
    return true;
}

bool board_msp_stack_usage(uint32_t *used_bytes, uint32_t *total_bytes)
{
    if (used_bytes == NULL || total_bytes == NULL) {
        return false;
    }
    *used_bytes = 512U;
    *total_bytes = 4096U;
    return true;
}

void os_delay_ms(uint32_t milliseconds)
{
    s_now_ms += milliseconds;
}

void player_get_diagnostics(PlayerDiagnostics *snapshot)
{
    *snapshot = s_player;
}

void player_get_library(PlayerLibrary *snapshot)
{
    *snapshot = s_lib;
}

bool player_library_path(uint32_t index, char *path, size_t capacity)
{
    size_t len;
    if (path == NULL || index >= s_lib.count || index >= 4U) {
        return false;
    }
    len = strlen(k_tracks[index]);
    if (len + 1U > capacity) {
        return false;
    }
    memcpy(path, k_tracks[index], len + 1U);
    return true;
}

PlayerControlResult player_request(PlayerCommand command, const char *path, uint32_t value)
{
    s_player_req_calls++;
    s_last_player_cmd = command;
    s_last_player_val = value;
    if (path != NULL) {
        size_t len = strlen(path);
        assert(len < sizeof s_last_player_path);
        memcpy(s_last_player_path, path, len + 1U);
    } else {
        s_last_player_path[0] = '\0';
    }
    if (s_next_player_res == PLAYER_CONTROL_OK && command == PLAYER_COMMAND_STOP) {
        s_player.state = PLAYER_STOPPED;
    }
    return s_next_player_res;
}

PlayerControlResult player_scan_library(void)
{
    s_scan_calls++;
    return s_next_player_res;
}

bool player_ui_request_action(PlayerUiActionKind kind, uint32_t value)
{
    s_ui_action_calls++;
    s_last_ui_action = kind;
    s_last_ui_val = value;
    return s_next_ui_action_ok;
}

void player_ui_set_ota_state(const PlayerUiOtaState *state)
{
    s_ota_ui_calls++;
    if (state != NULL) {
        s_last_ota_ui = *state;
    } else {
        memset(&s_last_ota_ui, 0, sizeof s_last_ota_ui);
    }
}

bool player_ui_is_ota_quiesced(void)
{
    return s_ui_ota_quiesced;
}

void player_ui_set_net_summary(const PlayerUiNetSummary *summary)
{
    s_net_summary_calls++;
    if (summary != NULL) {
        s_last_net_summary = *summary;
    }
}

void player_ui_get_track_summary(PlayerUiTrackSummary *out)
{
    if (out != NULL) {
        *out = s_track_summary;
    }
}

bool player_ui_is_track_favorite(uint64_t path_hash)
{
    return path_hash == playlist_path_hash(k_tracks[0]) ||
           path_hash == playlist_path_hash(k_tracks[1]);
}

void display_set_backlight(bool on)
{
    s_backlight_on = on;
}

bool display_backlight_enabled(void)
{
    return s_backlight_on;
}

bool display_qspi_ota_quiesced(void)
{
    return s_qspi_ota_quiesced;
}

static uint8_t *resolve_qspi(uint32_t off, size_t len)
{
    if (off >= SBSFU_DOWNLOAD_QSPI_OFFSET &&
        off < SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_DOWNLOAD_BYTES &&
        len <= (size_t)(SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_DOWNLOAD_BYTES - off)) {
        return s_qspi_dwl + (off - SBSFU_DOWNLOAD_QSPI_OFFSET);
    }
    if (off >= SBSFU_RECEIPT_QSPI_OFFSET &&
        off < SBSFU_RECEIPT_QSPI_OFFSET + sizeof s_qspi_receipt &&
        len <= (size_t)(SBSFU_RECEIPT_QSPI_OFFSET + sizeof s_qspi_receipt - off)) {
        return s_qspi_receipt + (off - SBSFU_RECEIPT_QSPI_OFFSET);
    }
    return NULL;
}

bool display_qspi_ota_read(uint32_t offset, uint8_t *data, size_t bytes)
{
    uint8_t *src = resolve_qspi(offset, bytes);
    if (!s_qspi_ota_quiesced || src == NULL || data == NULL) {
        return false;
    }
    memcpy(data, src, bytes);
    return true;
}

bool display_qspi_ota_erase_4k(uint32_t offset)
{
    uint8_t *dst = resolve_qspi(offset, 4096U);
    if (!s_qspi_ota_quiesced || dst == NULL || (offset & 0xFFFU) != 0U) {
        return false;
    }
    memset(dst, 0xFF, 4096U);
    s_qspi_erases++;
    return true;
}

bool display_qspi_ota_write(uint32_t offset, const uint8_t *data, size_t bytes)
{
    uint8_t *dst = resolve_qspi(offset, bytes);
    size_t i;
    if (!s_qspi_ota_quiesced || dst == NULL || data == NULL) {
        return false;
    }
    for (i = 0U; i < bytes; ++i) {
        dst[i] &= data[i];
    }
    if (s_receipt_write_delay_ms > 0U && offset == SBSFU_RECEIPT_QSPI_OFFSET) {
        s_now_ms += s_receipt_write_delay_ms;
        s_receipt_write_delay_ms = 0U;
    }
    s_qspi_writes++;
    return true;
}

static void hook_wait_quiesce_step(void *ctx)
{
    (void)ctx;
    s_wait_step_calls++;
    s_quiesce_polls_seen++;
    if (s_quiesce_after_polls >= 0 && s_quiesce_polls_seen >= s_quiesce_after_polls &&
        s_last_ota_ui.active) {
        s_ui_ota_quiesced = true;
        s_qspi_ota_quiesced = true;
    }
}

static void hook_reboot(void *ctx)
{
    (void)ctx;
    s_reboot_calls++;
}

static uint32_t hook_now_ms(void *ctx)
{
    (void)ctx;
    return s_now_ms;
}

static void inject_arp_reply(uint32_t spa, const uint8_t sha[6])
{
    uint8_t frame[NET_ETH_MIN_FRAME];
    uint8_t *arp = frame + NET_ETH_HDR_LEN;
    memset(frame, 0, sizeof frame);
    memcpy(frame + 0U, k_board_mac, 6U);
    memcpy(frame + 6U, sha, 6U);
    net_put_be16(frame + 12U, NET_ETH_TYPE_ARP);
    net_put_be16(arp + 0U, 1U);
    net_put_be16(arp + 2U, NET_ETH_TYPE_IPV4);
    arp[4] = 6U;
    arp[5] = 4U;
    net_put_be16(arp + 6U, 2U);
    memcpy(arp + 8U, sha, 6U);
    net_put_be32(arp + 14U, spa);
    memcpy(arp + 18U, k_board_mac, 6U);
    net_put_be32(arp + 24U, TEST_BOARD_IP);
    enqueue_rx(frame, sizeof frame);
}

static void inject_tcp(uint16_t src_port, uint32_t seq, uint32_t ack,
                       uint8_t flags, const uint8_t *payload, size_t payload_len)
{
    uint8_t frame[NET_FRAME_MAX];
    size_t tcp_len = NET_TCP_HDR_LEN + payload_len;
    size_t ip_len = NET_IPV4_HDR_LEN + tcp_len;
    uint8_t *ip = frame + NET_ETH_HDR_LEN;
    uint8_t *tcp = ip + NET_IPV4_HDR_LEN;
    uint16_t csum;

    memcpy(frame + 0U, k_board_mac, 6U);
    memcpy(frame + 6U, k_client_mac, 6U);
    net_put_be16(frame + 12U, NET_ETH_TYPE_IPV4);

    memset(ip, 0, NET_IPV4_HDR_LEN);
    ip[0] = 0x45U;
    net_put_be16(ip + 2U, (uint16_t)ip_len);
    ip[8] = 64U;
    ip[9] = NET_IP_PROTO_TCP;
    net_put_be32(ip + 12U, TEST_CLIENT_IP);
    net_put_be32(ip + 16U, TEST_BOARD_IP);
    csum = net_ipv4_checksum(ip, NET_IPV4_HDR_LEN);
    net_put_be16(ip + 10U, csum);

    memset(tcp, 0, NET_TCP_HDR_LEN);
    net_put_be16(tcp + 0U, src_port);
    net_put_be16(tcp + 2U, 80U);
    net_put_be32(tcp + 4U, seq);
    net_put_be32(tcp + 8U, ack);
    tcp[12] = 0x50U;
    tcp[13] = flags;
    net_put_be16(tcp + 14U, 16384U);
    if (payload_len > 0U) {
        memcpy(tcp + NET_TCP_HDR_LEN, payload, payload_len);
    }
    csum = net_transport_checksum(TEST_CLIENT_IP, TEST_BOARD_IP, NET_IP_PROTO_TCP, tcp, tcp_len);
    net_put_be16(tcp + 16U, csum);
    enqueue_rx(frame, NET_ETH_HDR_LEN + ip_len);
}

static void pump_ms(uint32_t step_ms)
{
    s_now_ms += step_ms;
    net_service_poll(s_now_ms);
}

static void ack_pending_tx(uint16_t port)
{
    int guard;
    uint32_t last_acked = s_board_seq;
    for (guard = 0; guard < 12; ++guard) {
        inject_tcp(port, s_client_seq, s_board_seq, 0x10U, NULL, 0U);
        pump_ms(1U);
        if (s_saw_fin || s_saw_rst || s_board_seq == last_acked) {
            break;
        }
        last_acked = s_board_seq;
    }
}

static uint16_t s_next_port = TEST_CLIENT_PORT;

static uint16_t open_conn(void)
{
    uint16_t port = s_next_port++;
    s_active_client_port = port;
    s_capture_tcp = true;
    s_tcp_rx_len = 0U;
    s_saw_syn_ack = false;
    s_saw_fin = false;
    s_saw_rst = false;
    s_client_seq = 1000U;
    s_board_seq = 0U;
    inject_tcp(port, s_client_seq, 0U, 0x02U, NULL, 0U);
    pump_ms(1U);
    assert(s_saw_syn_ack);
    s_client_seq++;
    inject_tcp(port, s_client_seq, s_board_seq, 0x10U, NULL, 0U);
    pump_ms(1U);
    return port;
}

static void close_conn_drain(uint16_t port)
{
    if (s_saw_fin) {
        inject_tcp(port, s_client_seq, s_board_seq, 0x11U, NULL, 0U);
        pump_ms(1U);
        s_client_seq++;
    }
    pump_ms(2100U);
    s_capture_tcp = false;
}

static void send_http_raw(uint16_t port, const char *req)
{
    size_t len = strlen(req);
    size_t off = 0U;
    while (off < len) {
        size_t take = len - off;
        if (take > 1000U) {
            take = 1000U;
        }
        inject_tcp(port, s_client_seq, s_board_seq, 0x18U, (const uint8_t *)(req + off), take);
        s_client_seq += (uint32_t)take;
        off += take;
        pump_ms(1U);
    }
    ack_pending_tx(port);
}

static const char *http_get(const char *path)
{
    static char req[512];
    static char resp[TX_STREAM_MAX + 1U];
    uint16_t port = open_conn();
    int n = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: mp3player.local\r\n\r\n", path);
    assert(n > 0 && (size_t)n < sizeof req);
    send_http_raw(port, req);
    assert(s_tcp_rx_len < sizeof resp);
    memcpy(resp, s_tcp_rx_buf, s_tcp_rx_len);
    resp[s_tcp_rx_len] = '\0';
    close_conn_drain(port);
    return resp;
}

static const char *http_post_json(const char *path, const char *body)
{
    static char req[1024];
    static char resp[TX_STREAM_MAX + 1U];
    uint16_t port = open_conn();
    int n = snprintf(req, sizeof req,
                     "POST %s HTTP/1.1\r\nHost: mp3player.local\r\n"
                     "Content-Type: application/json\r\nContent-Length: %u\r\n\r\n%s",
                     path, (unsigned)strlen(body), body);
    assert(n > 0 && (size_t)n < sizeof req);
    send_http_raw(port, req);
    assert(s_tcp_rx_len < sizeof resp);
    memcpy(resp, s_tcp_rx_buf, s_tcp_rx_len);
    resp[s_tcp_rx_len] = '\0';
    close_conn_drain(port);
    return resp;
}

static void reset_env(bool init_ok)
{
    NetServiceTestHooks hooks = { hook_wait_quiesce_step, hook_reboot, hook_now_ms, NULL };

    s_rx_head = 0U;
    s_rx_tail = 0U;
    s_last_tx_len = 0U;
    s_tx_count = 0U;
    s_eth_init_ok = init_ok;
    s_eth_sync_ok = init_ok;
    s_eth_link_up = init_ok;
    s_eth_link_changed = init_ok;
    s_eth_speed = 100U;
    s_eth_rx_drops = init_ok ? 1U : 0U;
    s_eth_tx_errors = init_ok ? 2U : 0U;
    s_auto_dhcp_reply = true;
    s_capture_tcp = false;
    s_now_ms = 1000U;

    memset(&s_player, 0, sizeof s_player);
    s_player.state = PLAYER_PLAYING;
    s_player.volume = 65U;
    s_player.muted = true;
    s_player.eq_preset = AUDIO_EQ_ROCK;
    s_player.output_route = AUDIO_ROUTE_BOTH;
    s_player.sample_rate = 48000U;
    s_player.source_sample_rate = 44100U;
    s_player.max_bitrate = 320000U;
    s_player.consumed_frames = 480000ULL;
    s_player.duration_ms = 240000U;
    s_player.seekable = true;
    s_player.codec = TRACK_CODEC_FLAC;
    s_player.underruns = 3U;
    s_player.decoder_errors = 4U;
    s_player.storage_errors = 5U;

    memset(&s_lib, 0, sizeof s_lib);
    s_lib.status = LIBRARY_READY;
    s_lib.count = 4U;

    memset(&s_track_summary, 0, sizeof s_track_summary);
    s_track_summary.play_mode = 3U; /* shuffle */
    s_track_summary.is_favorite = true;
    s_track_summary.track_index = 1;
    memcpy(s_track_summary.title, "A \"Quote\" \\ \xE5\xA4\x9C\xE6\x9B\xB2\t!",
           sizeof("A \"Quote\" \\ \xE5\xA4\x9C\xE6\x9B\xB2\t!"));
    memcpy(s_track_summary.artist, "Chopin", sizeof("Chopin"));
    memcpy(s_track_summary.album, "Nocturnes", sizeof("Nocturnes"));

    memset(&s_last_net_summary, 0, sizeof s_last_net_summary);
    s_net_summary_calls = 0U;
    memset(&s_last_ota_ui, 0, sizeof s_last_ota_ui);
    s_ota_ui_calls = 0U;
    s_ui_ota_quiesced = false;
    s_qspi_ota_quiesced = false;
    s_quiesce_after_polls = 2;
    s_quiesce_polls_seen = 0;
    s_backlight_on = true;

    s_player_req_calls = 0U;
    s_last_player_cmd = PLAYER_COMMAND_PLAY;
    s_last_player_path[0] = '\0';
    s_last_player_val = 0U;
    s_next_player_res = PLAYER_CONTROL_OK;
    s_scan_calls = 0U;

    s_ui_action_calls = 0U;
    s_last_ui_action = PLAYER_UI_ACTION_NONE;
    s_last_ui_val = 0U;
    s_next_ui_action_ok = true;

    s_reboot_calls = 0U;
    s_wait_step_calls = 0U;
    s_receipt_write_delay_ms = 0U;
    memset(s_qspi_dwl, 0xFF, sizeof s_qspi_dwl);
    memset(s_qspi_receipt, 0xFF, sizeof s_qspi_receipt);
    s_qspi_erases = 0U;
    s_qspi_writes = 0U;

    net_service_test_set_hooks(&hooks);
}

static void bring_up_dhcp(void)
{
    assert(net_service_init());
    assert(net_service_enable_task_sync());
    /* First poll detects link up, sends DISCOVER; fake replies OFFER; second poll handles OFFER -> REQUEST -> ACK. */
    pump_ms(0U);
    pump_ms(10U);
    pump_ms(10U);
    inject_arp_reply(TEST_CLIENT_IP, k_client_mac);
    pump_ms(10U);

    {
        NetServiceDiagnostics d;
        net_service_get_diagnostics(&d);
        assert(d.eth_ready && d.link_up && d.speed_mbps == 100U);
        assert(d.ip == TEST_BOARD_IP && d.mask == TEST_SUBNET_MASK && d.gw == TEST_GW_IP);
        assert(strcmp(d.dhcp_state, "BOUND") == 0);
        assert(strcmp(d.ota_state, "IDLE") == 0);
        assert(net_service_active_fast_poll());
        assert(s_net_summary_calls > 0U);
        assert(s_last_net_summary.link_up && strcmp(s_last_net_summary.ip, "192.168.1.42") == 0);
        assert(strcmp(s_last_net_summary.state, "BOUND") == 0);
    }
}

static void build_test_sfb(uint16_t fw_ver)
{
    uint32_t sp = UINT32_C(0x20040000);
    uint32_t pc = SBSFU_VECTOR_BASE + UINT32_C(9);
    size_t i;

    memset(s_sfb_buf, 0, sizeof s_sfb_buf);
    memcpy(s_sfb_buf, "SFU1", 4U);
    s_sfb_buf[4] = 1U; s_sfb_buf[5] = 0U; /* proto ver */
    s_sfb_buf[6] = (uint8_t)(fw_ver & 0xFFU);
    s_sfb_buf[7] = (uint8_t)(fw_ver >> 8U);
    s_sfb_buf[8] = (uint8_t)(TEST_SFB_PAYLOAD & 0xFFU);
    s_sfb_buf[9] = (uint8_t)((TEST_SFB_PAYLOAD >> 8U) & 0xFFU);
    s_sfb_buf[10] = (uint8_t)((TEST_SFB_PAYLOAD >> 16U) & 0xFFU);
    s_sfb_buf[11] = (uint8_t)((TEST_SFB_PAYLOAD >> 24U) & 0xFFU);
    /* partial off = 0, partial size = TEST_SFB_PAYLOAD */
    memcpy(s_sfb_buf + 16U, s_sfb_buf + 8U, 4U);
    /* fw tag and partial tag match */
    memset(s_sfb_buf + 20U, 0x3AU, 32U);
    memset(s_sfb_buf + 52U, 0x3AU, 32U);
    /* signature bytes */
    for (i = 0U; i < 64U; ++i) {
        s_sfb_buf[128U + i] = (uint8_t)(0xA0U + i);
    }
    /* ARM vector table at SBSFU_IMAGE_OFFSET */
    s_sfb_buf[SBSFU_IMAGE_OFFSET + 0] = (uint8_t)(sp & 0xFFU);
    s_sfb_buf[SBSFU_IMAGE_OFFSET + 1] = (uint8_t)((sp >> 8U) & 0xFFU);
    s_sfb_buf[SBSFU_IMAGE_OFFSET + 2] = (uint8_t)((sp >> 16U) & 0xFFU);
    s_sfb_buf[SBSFU_IMAGE_OFFSET + 3] = (uint8_t)((sp >> 24U) & 0xFFU);
    s_sfb_buf[SBSFU_IMAGE_OFFSET + 4] = (uint8_t)(pc & 0xFFU);
    s_sfb_buf[SBSFU_IMAGE_OFFSET + 5] = (uint8_t)((pc >> 8U) & 0xFFU);
    s_sfb_buf[SBSFU_IMAGE_OFFSET + 6] = (uint8_t)((pc >> 16U) & 0xFFU);
    s_sfb_buf[SBSFU_IMAGE_OFFSET + 7] = (uint8_t)((pc >> 24U) & 0xFFU);
    for (i = 8U; i < TEST_SFB_PAYLOAD; ++i) {
        s_sfb_buf[SBSFU_IMAGE_OFFSET + i] = (uint8_t)(i & 0xFFU);
    }
}

static void test_init_failure_non_fatal(void)
{
    char line[256];
    NetServiceDiagnostics d;
    int n;

    reset_env(false);
    assert(!net_service_init());
    assert(!net_service_enable_task_sync());
    assert(!net_service_active_fast_poll());
    pump_ms(100U);
    net_service_get_diagnostics(&d);
    assert(!d.eth_ready && !d.link_up && d.ip == 0U);
    assert(strcmp(d.dhcp_state, "IDLE") == 0);
    assert(strcmp(d.ota_state, "IDLE") == 0);
    n = net_service_format_status(line, sizeof line);
    assert(n > 0 && strcmp(line,
        "[net] link=0 speed=0 ip=0.0.0.0 dhcp=IDLE rx=0 tx=0 http=0 ota=IDLE err=0\r\n") == 0);
    assert(net_service_format_status(NULL, 10U) < 0);
    assert(net_service_format_status(line, 0U) < 0);
    puts("PASS: non-fatal Ethernet init failure and status formatting");
}

static void test_rest_get_endpoints(void)
{
    const char *r;
    const char *body;
    char status_line[256];

    reset_env(true);
    bring_up_dhcp();

    /* GET / serves gzipped Web UI asset */
    r = http_get("/");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r);
    assert(strstr(r, "Content-Encoding: gzip\r\n") != NULL);
    body = strstr(r, "\r\n\r\n");
    assert(body != NULL);
    body += 4;
    assert(s_tcp_rx_len == (size_t)(body - r) + NET_WEBUI_HTML_GZ_LEN);
    assert(memcmp(body, net_webui_html_gz, NET_WEBUI_HTML_GZ_LEN) == 0);

    /* GET /api/status */
    r = http_get("/api/status");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r);
    assert(strstr(r, "\"state\":\"PLAYING\"") != NULL);
    assert(strstr(r, "\"index\":1") != NULL);
    assert(strstr(r, "\"title\":\"A \\\"Quote\\\" \\\\ \xE5\xA4\x9C\xE6\x9B\xB2\\t!\"") != NULL);
    assert(strstr(r, "\"artist\":\"Chopin\"") != NULL);
    assert(strstr(r, "\"album\":\"Nocturnes\"") != NULL);
    assert(strstr(r, "\"format\":\"flac\"") != NULL);
    assert(strstr(r, "\"sampleRate\":44100") != NULL);
    assert(strstr(r, "\"bitrate\":320") != NULL);
    assert(strstr(r, "\"posMs\":10000") != NULL);
    assert(strstr(r, "\"durMs\":240000") != NULL);
    assert(strstr(r, "\"volume\":65") != NULL);
    assert(strstr(r, "\"mute\":true") != NULL);
    assert(strstr(r, "\"fav\":true") != NULL);
    assert(strstr(r, "\"mode\":\"shuffle\"") != NULL);
    assert(strstr(r, "\"route\":\"both\"") != NULL);
    assert(strstr(r, "\"eqPreset\":\"rock\"") != NULL);
    assert(strstr(r, "\"eq\":[4,1,-2,2,4]") != NULL);
    assert(strstr(r, "\"screen\":true") != NULL);
    assert(strstr(r, "\"link\":true") != NULL);
    assert(strstr(r, "\"ip\":\"192.168.1.42\"") != NULL);
    assert(strstr(r, "\"fw\":\"1.0.0\"") != NULL);
    assert(strstr(r, "\"sec\":0") != NULL);
    assert(strstr(r, "\"ota\":\"IDLE\"") != NULL);

    /* GET /api/tracks filtered by fmt+fav+q */
    r = http_get("/api/tracks?fmt=flac&fav=1&q=moon&off=0&lim=2");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r);
    assert(strstr(r, "\"total\":1") != NULL);
    assert(strstr(r, "\"i\":0") != NULL);
    assert(strstr(r, "\"fmt\":\"flac\"") != NULL);
    assert(strstr(r, "\"fav\":true") != NULL);
    assert(strstr(r, "\"title\":\"Moon \\\"Song\\\"\\t1\"") != NULL);
    assert(strstr(r, "\"artist\":\"Alpha\"") != NULL);
    assert(strstr(r, "Moonlight") == NULL);

    /* GET /api/tracks CJK UTF-8 search + pagination */
    r = http_get("/api/tracks?fmt=all&fav=1&q=%E5%A4%9C%E6%9B%B2&off=0&lim=16");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r);
    assert(strstr(r, "\"total\":1") != NULL);
    assert(strstr(r, "\"i\":1") != NULL);
    assert(strstr(r, "\"artist\":\"\xE5\xA4\x9C\xE6\x9B\xB2\"") != NULL);

    r = http_get("/api/tracks?fmt=all&fav=0&off=1&lim=2");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r);
    assert(strstr(r, "\"total\":4") != NULL);
    assert(strstr(r, "\"i\":1") != NULL);
    assert(strstr(r, "\"i\":2") != NULL);
    assert(strstr(r, "\"i\":0") == NULL);
    assert(strstr(r, "\"i\":3") == NULL);

    /* GET /api/stats */
    r = http_get("/api/stats");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r);
    assert(strstr(r, "\"fw\":\"1.0.0\"") != NULL);
    assert(strstr(r, "\"sec\":0") != NULL);
    assert(strstr(r, "\"link\":true") != NULL);
    assert(strstr(r, "\"speed\":100") != NULL);
    assert(strstr(r, "\"ip\":\"192.168.1.42\"") != NULL);
    assert(strstr(r, "\"dhcp\":\"BOUND\"") != NULL);
    assert(strstr(r, "\"ethErr\":3") != NULL);
    assert(strstr(r, "\"underrun\":3") != NULL);
    assert(strstr(r, "\"decErr\":4") != NULL);
    assert(strstr(r, "\"sdErr\":5") != NULL);
    assert(strstr(r, "\"stacks\":[") != NULL);
    assert(strstr(r, "\"name\":\"audio\",\"used\":1024,\"total\":16384") != NULL);
    assert(strstr(r, "\"name\":\"msp\",\"used\":512,\"total\":4096") != NULL);

    /* GET /api/ota/status */
    r = http_get("/api/ota/status");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r);
    assert(strstr(r, "\"state\":\"IDLE\"") != NULL);
    assert(strstr(r, "\"pct\":0") != NULL);
    assert(strstr(r, "\"fw\":\"1.0.0\"") != NULL);

    assert(net_service_format_status(status_line, sizeof status_line) > 0);
    assert(strstr(status_line, "[net] link=1 speed=100 ip=192.168.1.42 dhcp=BOUND ") == status_line);
    assert(strstr(status_line, "ota=IDLE err=3\r\n") != NULL);
    puts("PASS: REST GET endpoints (/ /api/status /api/tracks /api/stats /api/ota/status)");
}

static void test_control_dispatch(void)
{
    const char *r;

    reset_env(true);
    bring_up_dhcp();

    r = http_post_json("/api/control", "{\"cmd\":\"play\",\"index\":2}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r);
    assert(s_last_player_cmd == PLAYER_COMMAND_PLAY);
    assert(strcmp(s_last_player_path, k_tracks[2]) == 0);
    assert(s_last_player_val == 0U);

    r = http_post_json("/api/control", "{\"cmd\":\"play\",\"index\":99}");
    assert(strstr(r, "HTTP/1.1 404 Not Found\r\n") == r);

    r = http_post_json("/api/control", "{\"cmd\":\"pause\"}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_player_cmd == PLAYER_COMMAND_PAUSE);

    r = http_post_json("/api/control", "{\"cmd\":\"resume\"}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_player_cmd == PLAYER_COMMAND_RESUME);

    r = http_post_json("/api/control", "{\"cmd\":\"seek\",\"ms\":12345}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_player_cmd == PLAYER_COMMAND_SEEK &&
           s_last_player_val == 12345U);

    r = http_post_json("/api/control", "{\"cmd\":\"seek\",\"ms\":-5}");
    assert(strstr(r, "HTTP/1.1 400 Bad Request\r\n") == r);

    r = http_post_json("/api/control", "{\"cmd\":\"volume\",\"value\":80}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_player_cmd == PLAYER_COMMAND_VOLUME &&
           s_last_player_val == 80U);

    r = http_post_json("/api/control", "{\"cmd\":\"volume\",\"value\":101}");
    assert(strstr(r, "HTTP/1.1 400 Bad Request\r\n") == r);

    r = http_post_json("/api/control", "{\"cmd\":\"mute\",\"value\":0}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_player_cmd == PLAYER_COMMAND_MUTE &&
           s_last_player_val == 0U);

    r = http_post_json("/api/control", "{\"cmd\":\"route\",\"value\":\"spk\"}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_player_cmd == PLAYER_COMMAND_ROUTE &&
           s_last_player_val == (uint32_t)AUDIO_ROUTE_SPEAKER);

    r = http_post_json("/api/control", "{\"cmd\":\"eq\",\"preset\":\"bass\"}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_player_cmd == PLAYER_COMMAND_EQ &&
           s_last_player_val == (uint32_t)AUDIO_EQ_BASS);

    r = http_post_json("/api/control", "{\"cmd\":\"eq\",\"preset\":\"pop\"}");
    assert(strstr(r, "HTTP/1.1 400 Bad Request\r\n") == r);

    r = http_post_json("/api/control", "{\"cmd\":\"eq_band\",\"band\":2,\"value\":-5}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_player_cmd == PLAYER_COMMAND_EQ_BAND &&
           s_last_player_val == ((2U << 8U) | 7U));

    r = http_post_json("/api/control", "{\"cmd\":\"eq_band\",\"band\":5,\"value\":0}");
    assert(strstr(r, "HTTP/1.1 400 Bad Request\r\n") == r);

    r = http_post_json("/api/control", "{\"cmd\":\"next\"}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_ui_action == PLAYER_UI_ACTION_NEXT);

    r = http_post_json("/api/control", "{\"cmd\":\"prev\"}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_ui_action == PLAYER_UI_ACTION_PREV);

    r = http_post_json("/api/control", "{\"cmd\":\"mode\",\"value\":\"repeat_one\"}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_ui_action == PLAYER_UI_ACTION_PLAY_MODE &&
           s_last_ui_val == 2U);

    r = http_post_json("/api/control", "{\"cmd\":\"fav\",\"index\":3}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_ui_action == PLAYER_UI_ACTION_TOGGLE_FAV &&
           s_last_ui_val == 3U);

    r = http_post_json("/api/control", "{\"cmd\":\"screen\",\"value\":0}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && !s_backlight_on);

    r = http_post_json("/api/control", "{\"cmd\":\"screen\",\"value\":1}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_backlight_on);

    r = http_post_json("/api/control", "{\"cmd\":\"rescan\"}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_scan_calls == 1U);

    r = http_post_json("/api/control", "{\"cmd\":\"stop\"}");
    assert(strstr(r, "HTTP/1.1 200 OK\r\n") == r && s_last_player_cmd == PLAYER_COMMAND_STOP);

    s_next_player_res = PLAYER_CONTROL_BUSY;
    r = http_post_json("/api/control", "{\"cmd\":\"pause\"}");
    assert(strstr(r, "HTTP/1.1 409 Conflict\r\n") == r);

    r = http_post_json("/api/control", "{\"cmd\":\"unknown\"}");
    assert(strstr(r, "HTTP/1.1 400 Bad Request\r\n") == r);
    puts("PASS: POST /api/control dispatches to player, UI, and display");
}

static void test_ota_upload_and_link_drop(void)
{
    uint16_t port;
    char hdr[256];
    char resp[TX_STREAM_MAX + 1U];
    size_t off;
    const char *ctrl_r;

    /* Full OTA upload with Expect: 100-continue */
    reset_env(true);
    bring_up_dhcp();
    build_test_sfb(7U);

    port = open_conn();
    snprintf(hdr, sizeof hdr,
             "POST /api/ota HTTP/1.1\r\nHost: mp3player.local\r\n"
             "Content-Type: application/octet-stream\r\n"
             "Content-Length: %u\r\nExpect: 100-continue\r\n\r\n",
             (unsigned)TEST_SFB_TOTAL);
    send_http_raw(port, hdr);
    assert(s_tcp_rx_len >= 25U);
    assert(memcmp(s_tcp_rx_buf, "HTTP/1.1 100 Continue\r\n\r\n", 25U) == 0);
    s_tcp_rx_len = 0U;

    for (off = 0U; off < TEST_SFB_TOTAL; ) {
        size_t take = TEST_SFB_TOTAL - off;
        if (take > 1400U) {
            take = 1400U;
        }
        inject_tcp(port, s_client_seq, s_board_seq, 0x18U, s_sfb_buf + off, take);
        s_client_seq += (uint32_t)take;
        off += take;
        pump_ms(2U);
        if (off == 1400U) {
            /* Mid-OTA: quiesce ran, player stopped, control rejected */
            assert(s_wait_step_calls >= 1U);
            assert(s_ui_ota_quiesced && s_qspi_ota_quiesced);
            assert(s_player.state == PLAYER_STOPPED);
            assert(s_last_ota_ui.active);
        }
    }
    ack_pending_tx(port);
    memcpy(resp, s_tcp_rx_buf, s_tcp_rx_len);
    resp[s_tcp_rx_len] = '\0';
    assert(strstr(resp, "HTTP/1.1 200 OK\r\n") == resp);
    assert(strstr(resp, "\"ok\":true,\"state\":\"REBOOT_PENDING\",\"fwVersion\":7") != NULL);
    assert(s_reboot_calls == 0U);
    close_conn_drain(port);

    /* Reboot timer fires after 350ms */
    pump_ms(360U);
    assert(s_reboot_calls == 1U);

    /* Receipt was written to QSPI */
    assert(memcmp(s_qspi_receipt + 72U, "SFRCPT1\0", 8U) == 0);

    /* Mid-OTA link drop aborts without writing receipt and restores UI quiesce */
    reset_env(true);
    bring_up_dhcp();
    build_test_sfb(8U);

    port = open_conn();
    snprintf(hdr, sizeof hdr,
             "POST /api/ota HTTP/1.1\r\nHost: mp3player.local\r\n"
             "Content-Type: application/octet-stream\r\nContent-Length: %u\r\n\r\n",
             (unsigned)TEST_SFB_TOTAL);
    send_http_raw(port, hdr);
    inject_tcp(port, s_client_seq, s_board_seq, 0x18U, s_sfb_buf, 1400U);
    s_client_seq += 1400U;
    pump_ms(2U);
    assert(s_ui_ota_quiesced && s_last_ota_ui.active);

    /* Control rejected during active OTA */
    ctrl_r = http_post_json("/api/control", "{\"cmd\":\"resume\"}");
    assert(strstr(ctrl_r, "HTTP/1.1 409 Conflict\r\n") == ctrl_r);

    /* Drop PHY link */
    s_eth_link_up = false;
    s_eth_link_changed = true;
    pump_ms(500U);
    assert(!s_last_ota_ui.active);
    assert(s_qspi_receipt[72U] == 0xFFU);
    assert(s_reboot_calls == 0U);
    assert(!net_service_active_fast_poll());
    puts("PASS: OTA upload, Expect 100-continue, reboot timer, and link-drop abort");
}

static void test_unbound_ui_summary_and_pre_init_guards(void)
{
    NetServiceDiagnostics d;
    char line[256];

    /* Pre-init guards must not dereference uninitialized .sdram buffers. */
    net_service_get_diagnostics(&d);
    assert(d.dhcp_state != NULL && strcmp(d.dhcp_state, "IDLE") == 0);
    assert(d.ota_state != NULL && strcmp(d.ota_state, "IDLE") == 0);
    assert(net_service_format_status(line, sizeof line) > 0);

    /* Link up before DHCP ACK must publish empty ip string (gold acquiring UI). */
    reset_env(true);
    s_auto_dhcp_reply = false;
    assert(net_service_init());
    pump_ms(0U);
    assert(s_net_summary_calls > 0U);
    assert(s_last_net_summary.link_up);
    assert(s_last_net_summary.ip[0] == '\0');
    assert(strcmp(s_last_net_summary.state, "SELECTING") == 0);
    puts("PASS: pre-init guards and empty IP while DHCP SELECTING");
}

static void test_ota_slow_sweep_preserves_reboot_grace(void)
{
    uint16_t port;
    char hdr[256];
    size_t off;

    reset_env(true);
    bring_up_dhcp();
    build_test_sfb(9U);
    s_receipt_write_delay_ms = 500U;

    port = open_conn();
    snprintf(hdr, sizeof hdr,
             "POST /api/ota HTTP/1.1\r\nHost: mp3player.local\r\n"
             "Content-Type: application/octet-stream\r\nContent-Length: %u\r\n\r\n",
             (unsigned)TEST_SFB_TOTAL);
    send_http_raw(port, hdr);

    for (off = 0U; off < TEST_SFB_TOTAL; ) {
        size_t take = TEST_SFB_TOTAL - off;
        if (take > 1400U) {
            take = 1400U;
        }
        inject_tcp(port, s_client_seq, s_board_seq, 0x18U, s_sfb_buf + off, take);
        s_client_seq += (uint32_t)take;
        off += take;
        pump_ms(2U);
    }

    /* Even though QSPI finish jumped s_now_ms by +500 ms, reboot must NOT fire yet. */
    assert(s_receipt_write_delay_ms == 0U);
    assert(s_reboot_calls == 0U);
    pump_ms(340U);
    assert(s_reboot_calls == 0U);
    pump_ms(20U);
    assert(s_reboot_calls == 1U);
    s_capture_tcp = false;
    puts("PASS: post-commit 350 ms reboot grace preserved across 500 ms QSPI sweep");
}

int main(void)
{
#ifdef _WIN32
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
    test_unbound_ui_summary_and_pre_init_guards();
    test_init_failure_non_fatal();
    test_rest_get_endpoints();
    test_control_dispatch();
    test_ota_upload_and_link_drop();
    test_ota_slow_sweep_preserves_reboot_grace();
    puts("PASS: net_service integration");
    return 0;
}
