#ifndef JES16_NET_H
#define JES16_NET_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * JES-16 (jes68k) — Dual-100M VirtIO-Net Virtual Switch, L2/L3/L4 Gateway &
 *                   Host WebSocket NAT Bridge Frame Ring
 * ============================================================================
 * Port 0 (eth0 / vioif0): LAN0 10.16.0.0/24  GW 10.16.0.254  MAC 02:4A:45:53:00:FE
 * Port 1 (eth1 / vioif1): LAN1 10.16.1.0/24  GW 10.16.1.254  MAC 02:4A:45:53:01:FE
 *
 * Modes:
 *   JES16_NET_MODE_GATEWAY (0): Built-in ARP, DHCP, ICMP, Cross-NIC L3 router
 *       (10.16.0.x <-> 10.16.1.x), local DNS (jes68k.local), built-in HTTP/1.0
 *       status server on 10.16.x.254:80, plus optional Host WebSocket NAT bridge
 *       for real-world Internet DNS / ICMP / TCP / UDP!
 *   JES16_NET_MODE_PATCH   (1): Direct virtual Cat5e patch cable (Port 0 <-> Port 1).
 * ============================================================================ */

#define JES16_NET_MODE_GATEWAY     0u
#define JES16_NET_MODE_PATCH       1u

#define JES16_NET_HOST_TX_SLOTS    64u
#define JES16_NET_MAX_FRAME_SZ     2048u
#define JES16_NET_LOCAL_TCP_SLOTS  8u

struct jes16_emu;

typedef struct {
    uint8_t  nic_idx;
    uint16_t len;
    uint8_t  data[JES16_NET_MAX_FRAME_SZ];
} jes16_net_host_pkt_t;

typedef struct {
    bool     active;
    bool     responded;
    uint8_t  nic_idx;
    uint8_t  client_mac[6];
    uint32_t client_ip;
    uint32_t gw_ip;
    uint16_t client_port;
    uint16_t gw_port;
    uint32_t srv_seq;
    uint32_t cli_seq;
} jes16_net_local_tcp_t;

typedef struct {
    uint32_t              mode; /* JES16_NET_MODE_GATEWAY or JES16_NET_MODE_PATCH */
    bool                  host_bridge_connected;
    uint32_t              guest_ip[2];
    uint32_t              gw_ip[2];
    uint32_t              dhcp_ip[2];
    uint8_t               gw_mac[2][6];
    uint16_t              ip_id;
    uint32_t              tcp_isn;
    jes16_net_local_tcp_t tcp[JES16_NET_LOCAL_TCP_SLOTS];

    /* External guest TX frames queued for the browser WebSocket /net NAT bridge */
    jes16_net_host_pkt_t  host_tx[JES16_NET_HOST_TX_SLOTS];
    uint8_t               host_tx_head;
    uint8_t               host_tx_tail;
    uint8_t               host_tx_cnt;

    /* Live telemetry counters */
    uint32_t              gw_replies;
    uint32_t              routed_packets;
    uint32_t              bridged_tx;
    uint32_t              bridged_rx;
} jes16_net_gw_t;

void     jes16_net_init(jes16_net_gw_t *gw);
void     jes16_net_reset(jes16_net_gw_t *gw);
void     jes16_net_handle_guest_tx(struct jes16_emu *emu, int nic_idx, const uint8_t *frame, uint16_t len);
uint32_t jes16_net_host_drain_tx(jes16_net_gw_t *gw, uint8_t *out, uint32_t max_len);
bool     jes16_net_host_inject_rx(struct jes16_emu *emu, int nic_idx, const uint8_t *frame, uint16_t len);

#ifdef __cplusplus
}
#endif

#endif /* JES16_NET_H */
