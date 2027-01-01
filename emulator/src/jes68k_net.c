/*
 * JES-68K — Dual-100M Ethernet Virtual Router, Gateway & Host Bridge
 *
 * Works 100% standalone inside WebAssembly (zero backend required) AND bridges
 * external Internet traffic seamlessly over a WebSocket NAT server when active:
 *   - ARP Responder (10.16.0.254 on Port 0, 10.16.1.254 on Port 1)
 *   - DHCP Server (UDP 67->68: leases 10.16.0.10/24 on Port 0, 10.16.1.10/24 on Port 1)
 *   - ICMP Echo Responder (ping 10.16.0.254, ping 10.16.1.254)
 *   - Cross-NIC L3 IPv4 Router (routes 10.16.0.0/24 <-> 10.16.1.0/24 with TTL decrement)
 *   - Built-In Local DNS (jes68k.local / gw.jes68k.local / gateway -> 10.16.x.254)
 *   - Built-In HTTP/1.0 Status Server (http://10.16.0.254/ & http://10.16.1.254/)
 *   - Host Bridge TX Queue (forwards external DNS/ICMP/TCP/UDP frames to JS WebSocket)
 */
#include "jes68k_emu.h"

#include <stdio.h>
#include <string.h>

static inline uint16_t rd_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static inline uint32_t rd_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static inline void wr_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static inline void wr_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint16_t inet_csum_fold(uint32_t sum) {
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16_t)(~sum & 0xFFFFu);
}

static uint32_t inet_csum_add(uint32_t sum, const uint8_t *buf, uint32_t len) {
    uint32_t i = 0u;
    while (i + 1u < len) {
        sum += (uint32_t)(((uint16_t)buf[i] << 8) | buf[i + 1u]);
        i += 2u;
    }
    if (i < len) {
        sum += (uint32_t)((uint16_t)buf[i] << 8);
    }
    return sum;
}

static uint16_t inet_csum(const uint8_t *buf, uint32_t len) {
    return inet_csum_fold(inet_csum_add(0u, buf, len));
}

static uint16_t l4_csum(uint32_t src_ip, uint32_t dst_ip, uint8_t proto,
                        const uint8_t *seg, uint16_t len) {
    uint32_t sum = 0u;
    sum += (src_ip >> 16) & 0xFFFFu;
    sum += src_ip & 0xFFFFu;
    sum += (dst_ip >> 16) & 0xFFFFu;
    sum += dst_ip & 0xFFFFu;
    sum += (uint32_t)proto;
    sum += (uint32_t)len;
    sum = inet_csum_add(sum, seg, len);
    return inet_csum_fold(sum);
}

static bool ascii_ieq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
        if (ca != cb) return false;
    }
    return *a == '\0' && *b == '\0';
}

void jes68k_net_init(jes68k_net_gw_t *gw) {
    memset(gw, 0, sizeof(*gw));
    gw->mode                  = JES68K_NET_MODE_GATEWAY;
    gw->host_bridge_connected = false;
    gw->gw_ip[0]              = 0x0A1000FEu; /* 10.16.0.254 */
    gw->gw_ip[1]              = 0x0A1001FEu; /* 10.16.1.254 */
    gw->dhcp_ip[0]            = 0x0A10000Au; /* 10.16.0.10  */
    gw->dhcp_ip[1]            = 0x0A10010Au; /* 10.16.1.10  */
    gw->guest_ip[0]           = 0x0A100001u; /* 10.16.0.1   */
    gw->guest_ip[1]           = 0x0A100101u; /* 10.16.1.1   */
    const uint8_t m0[6]       = { 0x02, 0x4A, 0x45, 0x53, 0x00, 0xFE };
    const uint8_t m1[6]       = { 0x02, 0x4A, 0x45, 0x53, 0x01, 0xFE };
    memcpy(gw->gw_mac[0], m0, 6u);
    memcpy(gw->gw_mac[1], m1, 6u);
    gw->ip_id   = 0x1600u;
    gw->tcp_isn = 0x16030000u;
}

void jes68k_net_reset(jes68k_net_gw_t *gw) {
    uint32_t saved_mode   = gw->mode;
    bool     saved_bridge = gw->host_bridge_connected;
    jes68k_net_init(gw);
    gw->mode                  = saved_mode;
    gw->host_bridge_connected = saved_bridge;
}

static void net_inject_padded(jes68k_emu_t *emu, int nic_idx, uint8_t *frame, uint16_t len) {
    if (len < 60u) {
        memset(frame + len, 0, 60u - len);
        len = 60u;
    }
    if (len <= JES68K_NET_MAX_FRAME) {
        if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
            if (nic_idx == 0) jes68k_sun3x_lance_rx(emu, frame, len);
        } else if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
            if (nic_idx == 0) jes68k_mvme147_lance_rx(emu, frame, len);
        } else {
            (void)jes68k_virtio_net_inject_rx(emu, nic_idx, frame, len);
        }
    }
}

static void net_send_ipv4(jes68k_emu_t *emu, int nic_idx,
                          const uint8_t dst_mac[6], const uint8_t src_mac[6],
                          uint32_t src_ip, uint32_t dst_ip, uint8_t proto,
                          const uint8_t *payload, uint16_t payload_len) {
    if ((uint32_t)payload_len + 34u > JES68K_NET_MAX_FRAME) return;
    uint8_t buf[JES68K_NET_MAX_FRAME];
    memcpy(buf + 0u, dst_mac, 6u);
    memcpy(buf + 6u, src_mac, 6u);
    wr_be16(buf + 12u, 0x0800u);

    uint8_t *ip = buf + 14u;
    uint16_t total_len = (uint16_t)(20u + payload_len);
    ip[0] = 0x45u;
    ip[1] = 0x00u;
    wr_be16(ip + 2u, total_len);
    wr_be16(ip + 4u, emu->net_gw.ip_id++);
    wr_be16(ip + 6u, 0x4000u); /* DF */
    ip[8] = 64u;
    ip[9] = proto;
    wr_be16(ip + 10u, 0u);
    wr_be32(ip + 12u, src_ip);
    wr_be32(ip + 16u, dst_ip);
    wr_be16(ip + 10u, inet_csum(ip, 20u));

    if (payload_len > 0u) {
        memcpy(ip + 20u, payload, payload_len);
    }
    net_inject_padded(emu, nic_idx, buf, (uint16_t)(14u + total_len));
}

static void net_send_udp(jes68k_emu_t *emu, int nic_idx,
                         const uint8_t dst_mac[6], const uint8_t src_mac[6],
                         uint32_t src_ip, uint32_t dst_ip,
                         uint16_t src_port, uint16_t dst_port,
                         const uint8_t *data, uint16_t data_len) {
    if ((uint32_t)data_len + 8u + 34u > JES68K_NET_MAX_FRAME) return;
    uint8_t udp[JES68K_NET_MAX_FRAME - 34u];
    uint16_t udp_len = (uint16_t)(8u + data_len);
    wr_be16(udp + 0u, src_port);
    wr_be16(udp + 2u, dst_port);
    wr_be16(udp + 4u, udp_len);
    wr_be16(udp + 6u, 0u);
    if (data_len > 0u) {
        memcpy(udp + 8u, data, data_len);
    }
    uint16_t csum = l4_csum(src_ip, dst_ip, 17u, udp, udp_len);
    if (csum == 0u) csum = 0xFFFFu;
    wr_be16(udp + 6u, csum);
    net_send_ipv4(emu, nic_idx, dst_mac, src_mac, src_ip, dst_ip, 17u, udp, udp_len);
}

static void net_send_tcp(jes68k_emu_t *emu, int nic_idx,
                         const uint8_t dst_mac[6], const uint8_t src_mac[6],
                         uint32_t src_ip, uint32_t dst_ip,
                         uint16_t src_port, uint16_t dst_port,
                         uint32_t seq, uint32_t ack, uint8_t flags,
                         const uint8_t *opts, uint8_t opts_len,
                         const uint8_t *data, uint16_t data_len) {
    uint16_t hdr_len = (uint16_t)(20u + opts_len);
    uint16_t tcp_len = (uint16_t)(hdr_len + data_len);
    if ((uint32_t)tcp_len + 34u > JES68K_NET_MAX_FRAME) return;

    uint8_t tcp[JES68K_NET_MAX_FRAME - 34u];
    memset(tcp, 0, hdr_len);
    wr_be16(tcp + 0u, src_port);
    wr_be16(tcp + 2u, dst_port);
    wr_be32(tcp + 4u, seq);
    wr_be32(tcp + 8u, ack);
    tcp[12] = (uint8_t)((hdr_len / 4u) << 4);
    tcp[13] = flags;
    wr_be16(tcp + 14u, 8192u); /* Receive window */
    wr_be16(tcp + 16u, 0u);
    wr_be16(tcp + 18u, 0u);
    if (opts_len > 0u && opts) {
        memcpy(tcp + 20u, opts, opts_len);
    }
    if (data_len > 0u && data) {
        memcpy(tcp + hdr_len, data, data_len);
    }
    wr_be16(tcp + 16u, l4_csum(src_ip, dst_ip, 6u, tcp, tcp_len));
    net_send_ipv4(emu, nic_idx, dst_mac, src_mac, src_ip, dst_ip, 6u, tcp, tcp_len);
}

static void net_send_icmp_unreach(jes68k_emu_t *emu, int nic_idx,
                                  const uint8_t dst_mac[6], uint32_t dst_ip,
                                  const uint8_t *orig_ip, uint16_t orig_ip_len) {
    uint16_t copy_len = orig_ip_len;
    if (copy_len > 28u) copy_len = 28u;
    uint8_t icmp[64];
    memset(icmp, 0, sizeof(icmp));
    icmp[0] = 3u; /* Destination Unreachable */
    icmp[1] = 0u; /* Net Unreachable */
    memcpy(icmp + 8u, orig_ip, copy_len);
    uint16_t ilen = (uint16_t)(8u + copy_len);
    wr_be16(icmp + 2u, inet_csum(icmp, ilen));
    net_send_ipv4(emu, nic_idx, dst_mac, emu->net_gw.gw_mac[nic_idx],
                  emu->net_gw.gw_ip[nic_idx], dst_ip, 1u, icmp, ilen);
    emu->net_gw.gw_replies++;
}

static bool net_queue_host_tx(jes68k_net_gw_t *gw, int nic_idx, const uint8_t *frame, uint16_t len) {
    if (!gw->host_bridge_connected || len == 0u || len > JES68K_NET_MAX_FRAME_SZ) return false;
    if (gw->host_tx_cnt >= JES68K_NET_HOST_TX_SLOTS) return false;
    jes68k_net_host_pkt_t *slot = &gw->host_tx[gw->host_tx_tail];
    slot->nic_idx = (uint8_t)nic_idx;
    slot->len     = len;
    memcpy(slot->data, frame, len);
    gw->host_tx_tail = (uint8_t)((gw->host_tx_tail + 1u) % JES68K_NET_HOST_TX_SLOTS);
    gw->host_tx_cnt++;
    gw->bridged_tx++;
    return true;
}

uint32_t jes68k_net_host_drain_tx(jes68k_net_gw_t *gw, uint8_t *out, uint32_t max_len) {
    if (!gw || !out || max_len < 2u || gw->host_tx_cnt == 0u) return 0u;
    jes68k_net_host_pkt_t *slot = &gw->host_tx[gw->host_tx_head];
    uint32_t needed = 1u + (uint32_t)slot->len;
    if (needed > max_len) return 0u;
    out[0] = slot->nic_idx;
    memcpy(out + 1u, slot->data, slot->len);
    gw->host_tx_head = (uint8_t)((gw->host_tx_head + 1u) % JES68K_NET_HOST_TX_SLOTS);
    gw->host_tx_cnt--;
    return needed;
}

bool jes68k_net_host_inject_rx(jes68k_emu_t *emu, int nic_idx, const uint8_t *frame, uint16_t len) {
    if (!emu || nic_idx < 0 || nic_idx > 1 || !frame || len < 14u || len > JES68K_NET_MAX_FRAME) {
        return false;
    }
    emu->net_gw.bridged_rx++;
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        if (nic_idx == 0) {
            jes68k_sun3x_lance_rx(emu, frame, len);
            return true;
        }
        return false;
    }
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        if (nic_idx == 0) {
            jes68k_mvme147_lance_rx(emu, frame, len);
            return true;
        }
        return false;
    }
    return jes68k_virtio_net_inject_rx(emu, nic_idx, frame, len);
}

/* ----------------------------------------------------------------------------
 * 1. ARP Responder (EtherType 0x0806)
 * ---------------------------------------------------------------------------- */
static void handle_arp(jes68k_emu_t *emu, int nic_idx, const uint8_t *frame, uint16_t len) {
    if (len < 42u) return;
    const uint8_t *arp = frame + 14u;
    uint16_t htype = rd_be16(arp + 0u);
    uint16_t ptype = rd_be16(arp + 2u);
    uint8_t  hlen  = arp[4];
    uint8_t  plen  = arp[5];
    uint16_t op    = rd_be16(arp + 6u);
    if (htype != 1u || ptype != 0x0800u || hlen != 6u || plen != 4u) return;

    uint32_t sender_ip = rd_be32(arp + 14u);
    uint32_t target_ip = rd_be32(arp + 24u);
    if (sender_ip != 0u && sender_ip != emu->net_gw.gw_ip[nic_idx]) {
        emu->net_gw.guest_ip[nic_idx] = sender_ip;
    }

    if (op != 1u) return; /* Only respond to ARP Request */
    if (target_ip != emu->net_gw.gw_ip[nic_idx]) return;

    uint8_t rep[64];
    memset(rep, 0, sizeof(rep));
    memcpy(rep + 0u, arp + 8u, 6u);                   /* Ethernet dst = requester MAC */
    memcpy(rep + 6u, emu->net_gw.gw_mac[nic_idx], 6u);/* Ethernet src = gateway MAC */
    wr_be16(rep + 12u, 0x0806u);

    uint8_t *ra = rep + 14u;
    wr_be16(ra + 0u, 1u);
    wr_be16(ra + 2u, 0x0800u);
    ra[4] = 6u;
    ra[5] = 4u;
    wr_be16(ra + 6u, 2u);                             /* ARP Reply */
    memcpy(ra + 8u, emu->net_gw.gw_mac[nic_idx], 6u);
    wr_be32(ra + 14u, emu->net_gw.gw_ip[nic_idx]);
    memcpy(ra + 18u, arp + 8u, 6u);
    wr_be32(ra + 24u, sender_ip);

    net_inject_padded(emu, nic_idx, rep, 42u);
    emu->net_gw.gw_replies++;
}

/* ----------------------------------------------------------------------------
 * 2. Built-In DHCP Server (UDP 67 -> 68) for NetBSD dhcpcd & Linux udhcpc
 * ---------------------------------------------------------------------------- */
static void handle_dhcp(jes68k_emu_t *emu, int nic_idx, const uint8_t *src_mac,
                        const uint8_t *bootp, uint16_t bootp_len) {
    if (bootp_len < 241u) return;
    if (bootp[0] != 1u || bootp[1] != 1u || bootp[2] != 6u) return; /* BOOTREQUEST, Ethernet */
    if (bootp[236] != 0x63u || bootp[237] != 0x82u ||
        bootp[238] != 0x53u || bootp[239] != 0x63u) return;

    uint8_t msg_type = 0u;
    uint16_t pos = 240u;
    while (pos < bootp_len) {
        uint8_t opt = bootp[pos++];
        if (opt == 0u) continue;
        if (opt == 255u) break;
        if (pos >= bootp_len) break;
        uint8_t olen = bootp[pos++];
        if (pos + olen > bootp_len) break;
        if (opt == 53u && olen >= 1u) {
            msg_type = bootp[pos];
        }
        pos = (uint16_t)(pos + olen);
    }

    uint8_t reply_type = 0u;
    if (msg_type == 1u)      reply_type = 2u; /* DISCOVER -> OFFER */
    else if (msg_type == 3u) reply_type = 5u; /* REQUEST  -> ACK   */
    else return;

    uint32_t gw_ip    = emu->net_gw.gw_ip[nic_idx];
    uint32_t offer_ip = emu->net_gw.dhcp_ip[nic_idx];
    uint32_t bcast_ip = (gw_ip & 0xFFFFFF00u) | 0x000000FFu;
    uint16_t flags    = rd_be16(bootp + 10u);

    uint8_t rep[320];
    memset(rep, 0, sizeof(rep));
    rep[0] = 2u; /* BOOTREPLY */
    rep[1] = 1u; /* Ethernet */
    rep[2] = 6u; /* HLEN */
    rep[3] = 0u;
    memcpy(rep + 4u, bootp + 4u, 4u);    /* xid */
    wr_be16(rep + 10u, flags);           /* flags */
    wr_be32(rep + 16u, offer_ip);        /* yiaddr */
    wr_be32(rep + 20u, gw_ip);           /* siaddr */
    memcpy(rep + 28u, bootp + 28u, 16u); /* chaddr */

    rep[236] = 0x63u; rep[237] = 0x82u; rep[238] = 0x53u; rep[239] = 0x63u;
    uint16_t o = 240u;
    /* Option 53: DHCP Message Type */
    rep[o++] = 53u; rep[o++] = 1u; rep[o++] = reply_type;
    /* Option 54: Server Identifier */
    rep[o++] = 54u; rep[o++] = 4u; wr_be32(rep + o, gw_ip); o += 4u;
    /* Option 51: Lease Time = 86400s */
    rep[o++] = 51u; rep[o++] = 4u; wr_be32(rep + o, 86400u); o += 4u;
    /* Option 1: Subnet Mask = 255.255.255.0 */
    rep[o++] = 1u;  rep[o++] = 4u; wr_be32(rep + o, 0xFFFFFF00u); o += 4u;
    /* Option 3: Default Router */
    rep[o++] = 3u;  rep[o++] = 4u; wr_be32(rep + o, gw_ip); o += 4u;
    /* Option 6: DNS Server */
    rep[o++] = 6u;  rep[o++] = 4u; wr_be32(rep + o, gw_ip); o += 4u;
    /* Option 28: Broadcast Address */
    rep[o++] = 28u; rep[o++] = 4u; wr_be32(rep + o, bcast_ip); o += 4u;
    /* Option 15: Domain Name "jes68k.local" */
    const char *dom = "jes68k.local";
    uint8_t dlen = (uint8_t)strlen(dom);
    rep[o++] = 15u; rep[o++] = dlen; memcpy(rep + o, dom, dlen); o = (uint16_t)(o + dlen);
    /* Option 255: End */
    rep[o++] = 255u;
    if (o < 300u) o = 300u;

    const uint8_t ff_mac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    bool bcast = (flags & 0x8000u) != 0u;
    const uint8_t *dst_mac = bcast ? ff_mac : src_mac;
    uint32_t dst_ip = bcast ? 0xFFFFFFFFu : offer_ip;

    if (reply_type == 5u) {
        emu->net_gw.guest_ip[nic_idx] = offer_ip;
    }
    net_send_udp(emu, nic_idx, dst_mac, emu->net_gw.gw_mac[nic_idx],
                 gw_ip, dst_ip, 67u, 68u, rep, o);
    emu->net_gw.gw_replies++;
}

/* ----------------------------------------------------------------------------
 * 3. Built-In Local DNS Resolver (jes68k.local / gw.jes68k.local -> 10.16.x.254)
 *    Returns true if handled locally; false if caller should forward to host!
 * ---------------------------------------------------------------------------- */
static bool handle_local_dns(jes68k_emu_t *emu, int nic_idx, const uint8_t *src_mac,
                             uint32_t src_ip, uint32_t dst_ip, uint16_t src_port,
                             const uint8_t *dns, uint16_t dns_len) {
    if (dns_len < 17u) return false;
    if ((dns[2] & 0x80u) != 0u) return true; /* Ignore responses */
    uint16_t qdcount = rd_be16(dns + 4u);
    if (qdcount == 0u) return false;

    /* Decode QNAME labels into dotted ASCII */
    char qname[256];
    uint16_t qpos = 12u;
    uint16_t nout = 0u;
    while (qpos < dns_len) {
        uint8_t lab = dns[qpos++];
        if (lab == 0u) break;
        if ((lab & 0xC0u) != 0u || qpos + lab > dns_len) return false;
        if (nout > 0u && nout + 1u < sizeof(qname)) qname[nout++] = '.';
        for (uint8_t i = 0u; i < lab; i++) {
            if (nout + 1u < sizeof(qname)) qname[nout++] = (char)dns[qpos];
            qpos++;
        }
    }
    qname[nout] = '\0';
    if (qpos + 4u > dns_len) return false;
    uint16_t qtype  = rd_be16(dns + qpos);
    uint16_t qclass = rd_be16(dns + qpos + 2u);
    uint16_t q_end  = (uint16_t)(qpos + 4u);

    uint32_t resolved_ip = 0u;
    bool is_local = false;
    if (ascii_ieq(qname, "jes68k.local") || ascii_ieq(qname, "gw.jes68k.local") ||
        ascii_ieq(qname, "gateway.jes68k.local") || ascii_ieq(qname, "gateway")) {
        resolved_ip = emu->net_gw.gw_ip[nic_idx];
        is_local = true;
    } else if (ascii_ieq(qname, "gw0.jes68k.local")) {
        resolved_ip = emu->net_gw.gw_ip[0];
        is_local = true;
    } else if (ascii_ieq(qname, "gw1.jes68k.local")) {
        resolved_ip = emu->net_gw.gw_ip[1];
        is_local = true;
    } else if (ascii_ieq(qname, "lan0.jes68k.local")) {
        resolved_ip = emu->net_gw.guest_ip[0];
        is_local = true;
    } else if (ascii_ieq(qname, "lan1.jes68k.local")) {
        resolved_ip = emu->net_gw.guest_ip[1];
        is_local = true;
    }

    if (!is_local) {
        if (emu->net_gw.host_bridge_connected) {
            return false; /* Let host WebSocket bridge resolve real Internet DNS! */
        }
        /* Offline: respond NXDOMAIN immediately instead of timing out */
        if (q_end > 512u) return true;
        uint8_t rep[512];
        memcpy(rep, dns, q_end);
        rep[2] = (uint8_t)(0x81u | (dns[2] & 0x01u)); /* QR=1, RD copied */
        rep[3] = 0x83u;                               /* RA=1, RCODE=3 (NXDOMAIN) */
        wr_be16(rep + 4u, 1u);
        wr_be16(rep + 6u, 0u);
        wr_be16(rep + 8u, 0u);
        wr_be16(rep + 10u, 0u);
        net_send_udp(emu, nic_idx, src_mac, emu->net_gw.gw_mac[nic_idx],
                     dst_ip, src_ip, 53u, src_port, rep, q_end);
        emu->net_gw.gw_replies++;
        return true;
    }

    if (q_end + 16u > 512u) return true;
    uint8_t rep[512];
    memcpy(rep, dns, q_end);
    rep[2] = (uint8_t)(0x85u | (dns[2] & 0x01u)); /* QR=1, AA=1, RD copied */
    rep[3] = 0x80u;                               /* RA=1, NOERROR */
    wr_be16(rep + 4u, 1u);                        /* QDCOUNT = 1 */
    wr_be16(rep + 8u, 0u);
    wr_be16(rep + 10u, 0u);

    uint16_t out_len = q_end;
    if (qtype == 1u && qclass == 1u) {            /* A IN */
        wr_be16(rep + 6u, 1u);                    /* ANCOUNT = 1 */
        wr_be16(rep + out_len + 0u, 0xC00Cu);     /* Name pointer -> offset 12 */
        wr_be16(rep + out_len + 2u, 1u);          /* TYPE A */
        wr_be16(rep + out_len + 4u, 1u);          /* CLASS IN */
        wr_be32(rep + out_len + 6u, 300u);        /* TTL 300s */
        wr_be16(rep + out_len + 10u, 4u);         /* RDLENGTH 4 */
        wr_be32(rep + out_len + 12u, resolved_ip);
        out_len = (uint16_t)(out_len + 16u);
    } else {
        /* AAAA or other type on local name -> empty NOERROR so resolvers immediately use A */
        wr_be16(rep + 6u, 0u);
    }

    net_send_udp(emu, nic_idx, src_mac, emu->net_gw.gw_mac[nic_idx],
                 dst_ip, src_ip, 53u, src_port, rep, out_len);
    emu->net_gw.gw_replies++;
    return true;
}

/* ----------------------------------------------------------------------------
 * 4. Built-In HTTP/1.0 Status Server on 10.16.0.254:80 & 10.16.1.254:80
 *    Works 100% offline in WASM (`wget -qO- http://10.16.0.254/`, `ftp -o - ...`)
 * ---------------------------------------------------------------------------- */
static void handle_local_tcp(jes68k_emu_t *emu, int nic_idx, const uint8_t *src_mac,
                             uint32_t src_ip, uint32_t dst_ip,
                             const uint8_t *tcp, uint16_t tcp_len) {
    if (tcp_len < 20u) return;
    uint16_t src_port = rd_be16(tcp + 0u);
    uint16_t dst_port = rd_be16(tcp + 2u);
    uint32_t seq      = rd_be32(tcp + 4u);
    uint32_t ack      = rd_be32(tcp + 8u);
    uint8_t  hdr_len  = (uint8_t)((tcp[12] >> 4) * 4u);
    uint8_t  flags    = tcp[13];
    if (hdr_len < 20u || hdr_len > tcp_len) return;
    uint16_t data_len = (uint16_t)(tcp_len - hdr_len);

    const uint8_t *gw_mac = emu->net_gw.gw_mac[nic_idx];
    if (dst_port != 80u) {
        if ((flags & 0x04u) == 0u) {
            uint32_t r_seq = (flags & 0x10u) ? ack : 0u;
            uint32_t r_ack = seq + data_len + ((flags & 0x02u) ? 1u : 0u) + ((flags & 0x01u) ? 1u : 0u);
            net_send_tcp(emu, nic_idx, src_mac, gw_mac, dst_ip, src_ip,
                         dst_port, src_port, r_seq, r_ack, 0x14u /* RST|ACK */, NULL, 0u, NULL, 0u);
            emu->net_gw.gw_replies++;
        }
        return;
    }

    jes68k_net_gw_t *gw = &emu->net_gw;
    jes68k_net_local_tcp_t *conn = NULL;
    for (uint32_t i = 0u; i < JES68K_NET_LOCAL_TCP_SLOTS; i++) {
        jes68k_net_local_tcp_t *c = &gw->tcp[i];
        if (c->active && c->nic_idx == (uint8_t)nic_idx &&
            c->client_ip == src_ip && c->client_port == src_port && c->gw_ip == dst_ip) {
            conn = c;
            break;
        }
    }

    if (flags & 0x04u) { /* RST */
        if (conn) conn->active = false;
        return;
    }

    if (flags & 0x02u) { /* SYN */
        if (!conn) {
            for (uint32_t i = 0u; i < JES68K_NET_LOCAL_TCP_SLOTS; i++) {
                if (!gw->tcp[i].active) { conn = &gw->tcp[i]; break; }
            }
            if (!conn) conn = &gw->tcp[0]; /* Recycle oldest slot */
        }
        memset(conn, 0, sizeof(*conn));
        conn->active      = true;
        conn->responded   = false;
        conn->nic_idx     = (uint8_t)nic_idx;
        memcpy(conn->client_mac, src_mac, 6u);
        conn->client_ip   = src_ip;
        conn->gw_ip       = dst_ip;
        conn->client_port = src_port;
        conn->gw_port     = dst_port;
        conn->cli_seq     = seq + 1u;
        conn->srv_seq     = gw->tcp_isn;
        gw->tcp_isn      += 65536u;

        const uint8_t mss_opt[4] = { 0x02u, 0x04u, 0x05u, 0x78u }; /* MSS = 1400 */
        net_send_tcp(emu, nic_idx, src_mac, gw_mac, dst_ip, src_ip,
                     dst_port, src_port, conn->srv_seq, conn->cli_seq,
                     0x12u /* SYN|ACK */, mss_opt, 4u, NULL, 0u);
        conn->srv_seq += 1u;
        gw->gw_replies++;
        return;
    }

    if (!conn) return;

    if (data_len > 0u && !conn->responded) {
        conn->cli_seq = seq + data_len + ((flags & 0x01u) ? 1u : 0u);
        conn->responded = true;

        char body[768];
        int blen = snprintf(body, sizeof(body),
            "JES-68K Dual-100M Ethernet Virtual Gateway\n"
            "==========================================\n"
            "Port 0 (eth0/vioif0): 10.16.0.0/24  GW 10.16.0.254  TX=%u RX=%u\n"
            "Port 1 (eth1/vioif1): 10.16.1.0/24  GW 10.16.1.254  TX=%u RX=%u\n"
            "Host Internet Bridge: %s\n"
            "L3 Routed / GW Reply: %u / %u\n"
            "MC68030 Total Cycles: %.0f\n",
            emu->net[0].tx_packets, emu->net[0].rx_packets,
            emu->net[1].tx_packets, emu->net[1].rx_packets,
            gw->host_bridge_connected ? "CONNECTED (WS /net)" : "LOCAL GATEWAY ONLY",
            gw->routed_packets, gw->gw_replies,
            (double)emu->total_cycles);
        if (blen < 0) blen = 0;
        if (blen >= (int)sizeof(body)) blen = (int)sizeof(body) - 1;

        char resp[1024];
        int rlen = snprintf(resp, sizeof(resp),
            "HTTP/1.0 200 OK\r\n"
            "Content-Type: text/plain; charset=utf-8\r\n"
            "Connection: close\r\n"
            "Content-Length: %d\r\n"
            "\r\n"
            "%s",
            blen, body);
        if (rlen > 0 && rlen < (int)sizeof(resp)) {
            net_send_tcp(emu, nic_idx, src_mac, gw_mac, dst_ip, src_ip,
                         dst_port, src_port, conn->srv_seq, conn->cli_seq,
                         0x19u /* FIN|PSH|ACK */, NULL, 0u,
                         (const uint8_t *)resp, (uint16_t)rlen);
            conn->srv_seq += (uint32_t)rlen + 1u;
            gw->gw_replies++;
        }
        if (flags & 0x01u) conn->active = false;
        return;
    }

    if (flags & 0x01u) { /* FIN */
        conn->cli_seq = seq + data_len + 1u;
        net_send_tcp(emu, nic_idx, src_mac, gw_mac, dst_ip, src_ip,
                     dst_port, src_port, conn->srv_seq, conn->cli_seq,
                     0x10u /* ACK */, NULL, 0u, NULL, 0u);
        conn->active = false;
        gw->gw_replies++;
    }
}

/* ----------------------------------------------------------------------------
 * 5. Main Guest TX Ethernet Frame Entrypoint (from virtio_net_process_tx)
 * ---------------------------------------------------------------------------- */
void jes68k_net_handle_guest_tx(jes68k_emu_t *emu, int nic_idx, const uint8_t *frame, uint16_t len) {
    if (!emu || nic_idx < 0 || nic_idx > 1 || !frame || len < 14u) return;

    jes68k_net_gw_t *gw = &emu->net_gw;
    uint16_t ethertype = rd_be16(frame + 12u);

    if (ethertype == 0x0806u) { /* ARP */
        handle_arp(emu, nic_idx, frame, len);
        return;
    }

    if (ethertype != 0x0800u) return; /* Ignore IPv6/non-IPv4 silently */
    if (len < 34u) return;

    const uint8_t *ip = frame + 14u;
    if ((ip[0] >> 4) != 4u) return;
    uint16_t ihl = (uint16_t)((ip[0] & 0x0Fu) * 4u);
    uint16_t ip_total = rd_be16(ip + 2u);
    if (ihl < 20u || ip_total < ihl || (uint32_t)14u + ip_total > len) return;

    uint8_t  ttl    = ip[8];
    uint8_t  proto  = ip[9];
    uint32_t src_ip = rd_be32(ip + 12u);
    uint32_t dst_ip = rd_be32(ip + 16u);
    const uint8_t *src_mac = frame + 6u;
    const uint8_t *l4 = ip + ihl;
    uint16_t l4_len = (uint16_t)(ip_total - ihl);

    if (src_ip != 0u && src_ip != gw->gw_ip[nic_idx]) {
        gw->guest_ip[nic_idx] = src_ip;
    }

    /* A. DHCP Broadcast / Unicast (UDP 68 -> 67) */
    if (proto == 17u && l4_len >= 8u) {
        uint16_t sport = rd_be16(l4 + 0u);
        uint16_t dport = rd_be16(l4 + 2u);
        uint16_t ulen  = rd_be16(l4 + 4u);
        if (dport == 67u && sport == 68u && ulen >= 8u && ulen <= l4_len) {
            handle_dhcp(emu, nic_idx, src_mac, l4 + 8u, (uint16_t)(ulen - 8u));
            return;
        }
    }

    /* B. Traffic destined for either Virtual Gateway IP (10.16.0.254 or 10.16.1.254) */
    if (dst_ip == gw->gw_ip[0] || dst_ip == gw->gw_ip[1]) {
        if (proto == 1u && l4_len >= 8u && l4[0] == 8u && l4[1] == 0u) {
            /* ICMP Echo Request -> Instant Echo Reply! */
            uint8_t icmp[JES68K_NET_MAX_FRAME - 34u];
            if (l4_len <= sizeof(icmp)) {
                memcpy(icmp, l4, l4_len);
                icmp[0] = 0u; /* Echo Reply */
                icmp[1] = 0u;
                wr_be16(icmp + 2u, 0u);
                wr_be16(icmp + 2u, inet_csum(icmp, l4_len));
                net_send_ipv4(emu, nic_idx, src_mac, gw->gw_mac[nic_idx],
                              dst_ip, src_ip, 1u, icmp, l4_len);
                gw->gw_replies++;
            }
            return;
        }
        if (proto == 17u && l4_len >= 8u) {
            uint16_t sport = rd_be16(l4 + 0u);
            uint16_t dport = rd_be16(l4 + 2u);
            uint16_t ulen  = rd_be16(l4 + 4u);
            if (dport == 53u && ulen >= 8u && ulen <= l4_len) {
                if (handle_local_dns(emu, nic_idx, src_mac, src_ip, dst_ip, sport,
                                     l4 + 8u, (uint16_t)(ulen - 8u))) {
                    return;
                }
                /* External domain DNS query -> forward to Host WebSocket NAT bridge! */
                (void)net_queue_host_tx(gw, nic_idx, frame, len);
                return;
            }
        }
        if (proto == 6u) {
            handle_local_tcp(emu, nic_idx, src_mac, src_ip, dst_ip, l4, l4_len);
            return;
        }
        return;
    }

    /* C. Cross-NIC L3 IPv4 Routing: LAN0 (10.16.0.0/24) <-> LAN1 (10.16.1.0/24) */
    int other = nic_idx ^ 1;
    uint32_t other_net = gw->gw_ip[other] & 0xFFFFFF00u;
    if ((dst_ip & 0xFFFFFF00u) == other_net && (dst_ip & 0xFFu) != 0xFFu && (dst_ip & 0xFFu) != 0x00u) {
        if (ttl > 1u && len <= JES68K_NET_MAX_FRAME) {
            uint8_t fwd[JES68K_NET_MAX_FRAME];
            memcpy(fwd, frame, len);
            memcpy(fwd + 0u, emu->net[other].mac, 6u);
            memcpy(fwd + 6u, gw->gw_mac[other], 6u);
            fwd[14u + 8u] = (uint8_t)(ttl - 1u);
            wr_be16(fwd + 14u + 10u, 0u);
            wr_be16(fwd + 14u + 10u, inet_csum(fwd + 14u, ihl));
            net_inject_padded(emu, other, fwd, len);
            gw->routed_packets++;
        }
        return;
    }

    /* D. Ignore local subnet broadcasts/multicasts */
    uint32_t my_net = gw->gw_ip[nic_idx] & 0xFFFFFF00u;
    if ((dst_ip & 0xFFFFFF00u) == my_net || dst_ip == 0xFFFFFFFFu || (dst_ip >> 28) == 0xEu) {
        return;
    }

    /* E. External Internet / LAN Traffic -> Forward to Host WebSocket NAT Bridge! */
    if (gw->host_bridge_connected) {
        (void)net_queue_host_tx(gw, nic_idx, frame, len);
        return;
    }

    /* F. Offline Fail-Fast: don't leave guest commands hanging when bridge isn't running */
    if (proto == 6u && l4_len >= 20u) {
        uint16_t sport = rd_be16(l4 + 0u);
        uint16_t dport = rd_be16(l4 + 2u);
        uint32_t seq   = rd_be32(l4 + 4u);
        uint32_t ack   = rd_be32(l4 + 8u);
        uint8_t  flags = l4[13];
        if ((flags & 0x04u) == 0u) {
            uint32_t r_seq = (flags & 0x10u) ? ack : 0u;
            uint32_t r_ack = seq + ((flags & 0x02u) ? 1u : 0u);
            net_send_tcp(emu, nic_idx, src_mac, gw->gw_mac[nic_idx], dst_ip, src_ip,
                         dport, sport, r_seq, r_ack, 0x14u /* RST|ACK */, NULL, 0u, NULL, 0u);
            gw->gw_replies++;
        }
    } else if (proto == 1u || proto == 17u) {
        net_send_icmp_unreach(emu, nic_idx, src_mac, src_ip, ip, ip_total);
    }
}
