/*
 * JES-16 (jes68k) — OASIS VirtIO-MMIO v2 Block (ld0) & Dual Ethernet (vioif0 / vioif1)
 * Mirrors rtl/jes16_virtio_blk_sd.v & rtl/jes16_virtio_net_mmio.v register-for-register,
 * including OASIS LE-swapped MMIO registers on Big-Endian MC68030 bus, split virtqueue
 * scatter-gather DMA, 12-byte virtio_net_hdr_v1, and internal dual-NIC patch cable!
 */
#include "jes16_emu.h"

#include <stdlib.h>
#include <string.h>

#define VIRTIO_MAGIC          0x74726976u /* "virt" */
#define VIRTIO_VERSION        0x00000002u
#define VIRTIO_DEV_NET        0x00000001u
#define VIRTIO_DEV_BLK        0x00000002u
#define VIRTIO_VENDOR         0x4A455316u /* "JES16" */

#define VBLK_FEAT_LO          0x00000244u /* VIRTIO_BLK_F_SEG_MAX | VIRTIO_BLK_F_BLK_SIZE | VIRTIO_BLK_F_FLUSH */
#define VNET_FEAT_LO          0x00010020u /* VIRTIO_NET_F_MAC | VIRTIO_NET_F_STATUS */
#define VIRTIO_FEAT_HI        0x00000001u /* VIRTIO_F_VERSION_1 */
#define VIRTIO_QUEUE_MAX      64u
#define VNET_HDR_LEN          12u

#define VRING_DESC_F_NEXT     1u
#define VRING_DESC_F_WRITE    2u

#define VBLK_T_IN             0u
#define VBLK_T_OUT            1u
#define VBLK_T_FLUSH          4u
#define VBLK_T_GET_ID         8u
#define VBLK_S_OK             0u
#define VBLK_S_IOERR          1u
#define VBLK_S_UNSUPP         2u

static inline uint32_t bswap32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}

static inline uint16_t ram_rd_le16(const jes16_emu_t *emu, uint32_t addr) {
    if (addr + 1u >= JES16_EMU_RAM_SIZE) return 0u;
    return (uint16_t)((uint16_t)emu->ram[addr] | ((uint16_t)emu->ram[addr + 1u] << 8));
}

static inline uint32_t ram_rd_le32(const jes16_emu_t *emu, uint32_t addr) {
    if (addr + 3u >= JES16_EMU_RAM_SIZE) return 0u;
    return (uint32_t)emu->ram[addr] |
           ((uint32_t)emu->ram[addr + 1u] << 8) |
           ((uint32_t)emu->ram[addr + 2u] << 16) |
           ((uint32_t)emu->ram[addr + 3u] << 24);
}

static inline void ram_wr_le16(jes16_emu_t *emu, uint32_t addr, uint16_t v) {
    if (addr + 1u >= JES16_EMU_RAM_SIZE) return;
    emu->ram[addr]      = (uint8_t)(v & 0xFFu);
    emu->ram[addr + 1u] = (uint8_t)(v >> 8);
}

static inline void ram_wr_le32(jes16_emu_t *emu, uint32_t addr, uint32_t v) {
    if (addr + 3u >= JES16_EMU_RAM_SIZE) return;
    emu->ram[addr]      = (uint8_t)(v & 0xFFu);
    emu->ram[addr + 1u] = (uint8_t)((v >> 8) & 0xFFu);
    emu->ram[addr + 2u] = (uint8_t)((v >> 16) & 0xFFu);
    emu->ram[addr + 3u] = (uint8_t)((v >> 24) & 0xFFu);
}

static void virtq_push_used(jes16_emu_t *emu, jes16_virtq_t *q, uint16_t head_id, uint32_t total_len) {
    if (q->num == 0u) return;
    uint16_t slot = (uint16_t)(q->used_idx & (q->num - 1u));
    uint32_t ent  = q->used_lo + 4u + (uint32_t)slot * 8u;
    ram_wr_le32(emu, ent + 0u, (uint32_t)head_id);
    ram_wr_le32(emu, ent + 4u, total_len);
    q->used_idx++;
    ram_wr_le16(emu, q->used_lo + 2u, q->used_idx);
}

/* ============================================================================
 * 1. VirtIO-MMIO v2 Block Device (ld0 @ 0xFF01_0000) — Sparse 64 KB Paged Disk
 * ============================================================================ */
void jes16_virtio_blk_free_disk(jes16_virtio_blk_t *blk) {
    if (!blk) return;
    if (blk->disk_chunks) {
        for (uint32_t i = 0u; i < blk->disk_num_chunks; i++) {
            free(blk->disk_chunks[i]);
        }
        free(blk->disk_chunks);
    }
    blk->disk_chunks       = NULL;
    blk->disk_num_chunks   = 0u;
    blk->disk_alloc_chunks = 0u;
    blk->disk_sectors      = 0ull;
}

bool jes16_virtio_blk_alloc_sparse(jes16_virtio_blk_t *blk, uint64_t sectors) {
    if (!blk || sectors == 0ull) return false;
    uint64_t total_bytes = sectors * 512ull;
    uint64_t nchunks64   = (total_bytes + JES16_DISK_CHUNK_SIZE - 1ull) >> JES16_DISK_CHUNK_SHIFT;
    if (nchunks64 == 0ull || nchunks64 > JES16_DISK_MAX_CHUNKS) return false;

    jes16_virtio_blk_free_disk(blk);
    uint8_t **tbl = (uint8_t **)calloc((size_t)nchunks64, sizeof(uint8_t *));
    if (!tbl) return false;

    blk->disk_chunks       = tbl;
    blk->disk_num_chunks   = (uint32_t)nchunks64;
    blk->disk_alloc_chunks = 0u;
    blk->disk_sectors      = sectors;
    return true;
}

static bool buf_is_all_zero(const uint8_t *p, uint32_t len) {
    for (uint32_t i = 0u; i < len; i++) {
        if (p[i] != 0u) return false;
    }
    return true;
}

bool jes16_virtio_blk_read_bytes(const jes16_virtio_blk_t *blk, uint64_t byte_off, uint8_t *dst, uint32_t len) {
    if (!blk || !blk->disk_chunks || !dst) return false;
    uint64_t cap_bytes = blk->disk_sectors * 512ull;
    if (byte_off > cap_bytes || (uint64_t)len > cap_bytes - byte_off) return false;

    uint32_t done = 0u;
    while (done < len) {
        uint64_t cur   = byte_off + done;
        uint32_t cidx  = (uint32_t)(cur >> JES16_DISK_CHUNK_SHIFT);
        uint32_t coff  = (uint32_t)(cur & (JES16_DISK_CHUNK_SIZE - 1u));
        uint32_t take  = JES16_DISK_CHUNK_SIZE - coff;
        if (take > len - done) take = len - done;

        const uint8_t *chunk = blk->disk_chunks[cidx];
        if (chunk) {
            memcpy(dst + done, chunk + coff, take);
        } else {
            memset(dst + done, 0, take);
        }
        done += take;
    }
    return true;
}

bool jes16_virtio_blk_write_bytes(jes16_virtio_blk_t *blk, uint64_t byte_off, const uint8_t *src, uint32_t len) {
    if (!blk || !blk->disk_chunks || !src) return false;
    uint64_t cap_bytes = blk->disk_sectors * 512ull;
    if (byte_off > cap_bytes || (uint64_t)len > cap_bytes - byte_off) return false;

    uint32_t done = 0u;
    while (done < len) {
        uint64_t cur   = byte_off + done;
        uint32_t cidx  = (uint32_t)(cur >> JES16_DISK_CHUNK_SHIFT);
        uint32_t coff  = (uint32_t)(cur & (JES16_DISK_CHUNK_SIZE - 1u));
        uint32_t take  = JES16_DISK_CHUNK_SIZE - coff;
        if (take > len - done) take = len - done;

        uint8_t *chunk = blk->disk_chunks[cidx];
        if (!chunk) {
            /* Keep untouched zero regions completely sparse! */
            if (buf_is_all_zero(src + done, take)) {
                done += take;
                continue;
            }
            chunk = (uint8_t *)calloc(1u, JES16_DISK_CHUNK_SIZE);
            if (!chunk) return false;
            blk->disk_chunks[cidx] = chunk;
            blk->disk_alloc_chunks++;
        }
        memcpy(chunk + coff, src + done, take);
        done += take;
    }
    return true;
}

void jes16_virtio_blk_reset(jes16_virtio_blk_t *blk) {
    uint8_t **chunks = blk->disk_chunks;
    uint32_t  nch    = blk->disk_num_chunks;
    uint32_t  ach    = blk->disk_alloc_chunks;
    uint64_t  secs   = blk->disk_sectors;
    memset(blk, 0, sizeof(*blk));
    blk->disk_chunks       = chunks;
    blk->disk_num_chunks   = nch;
    blk->disk_alloc_chunks = ach;
    blk->disk_sectors      = secs;
}

static void virtio_blk_process_queue(jes16_emu_t *emu) {
    jes16_virtio_blk_t *b = &emu->blk;
    jes16_virtq_t *q = &b->q;
    if (!(b->status & 0x04u) || !q->ready || q->num == 0u) return;

    uint16_t avail_idx = ram_rd_le16(emu, q->avail_lo + 2u);
    bool did_any = false;
    while (q->last_avail != avail_idx) {
        uint16_t slot = (uint16_t)(q->last_avail & (q->num - 1u));
        uint16_t head = ram_rd_le16(emu, q->avail_lo + 4u + (uint32_t)slot * 2u);
        q->last_avail++;

        /* Desc 0: 16-byte virtio_blk_req header */
        uint32_t d0 = q->desc_lo + (uint32_t)head * 16u;
        uint32_t h_addr  = ram_rd_le32(emu, d0 + 0u);
        uint16_t d_flags = ram_rd_le16(emu, d0 + 12u);
        uint16_t d_next  = ram_rd_le16(emu, d0 + 14u);

        uint32_t req_type = ram_rd_le32(emu, h_addr + 0u);
        uint64_t byte_off = ((uint64_t)ram_rd_le32(emu, h_addr + 8u) |
                             ((uint64_t)ram_rd_le32(emu, h_addr + 12u) << 32)) * 512ull;

        uint8_t  status_byte = VBLK_S_OK;
        uint32_t written_len = 0u;
        uint32_t status_addr = 0u;
        bool     have_status = false;

        uint16_t cur = d_next;
        uint32_t chain_guard = 0u;
        while ((d_flags & VRING_DESC_F_NEXT) && chain_guard++ < 128u) {
            uint32_t da = q->desc_lo + (uint32_t)cur * 16u;
            uint32_t buf_addr = ram_rd_le32(emu, da + 0u);
            uint32_t buf_len  = ram_rd_le32(emu, da + 8u);
            d_flags           = ram_rd_le16(emu, da + 12u);
            cur               = ram_rd_le16(emu, da + 14u);

            bool is_last = (d_flags & VRING_DESC_F_NEXT) == 0u;
            if (is_last && buf_len == 1u && (d_flags & VRING_DESC_F_WRITE)) {
                status_addr = buf_addr;
                have_status = true;
                break;
            }

            if (req_type == VBLK_T_IN) {
                if (buf_addr + buf_len > JES16_EMU_RAM_SIZE ||
                    !jes16_virtio_blk_read_bytes(b, byte_off, emu->ram + buf_addr, buf_len)) {
                    status_byte = VBLK_S_IOERR;
                } else {
                    b->sectors_read += (buf_len + 511u) / 512u;
                    byte_off += buf_len;
                    written_len += buf_len;
                }
            } else if (req_type == VBLK_T_OUT) {
                if (buf_addr + buf_len > JES16_EMU_RAM_SIZE ||
                    !jes16_virtio_blk_write_bytes(b, byte_off, emu->ram + buf_addr, buf_len)) {
                    status_byte = VBLK_S_IOERR;
                } else {
                    b->sectors_written += (buf_len + 511u) / 512u;
                    byte_off += buf_len;
                }
            } else if (req_type == VBLK_T_FLUSH) {
                status_byte = VBLK_S_OK;
            } else if (req_type == VBLK_T_GET_ID) {
                const char *id = "JES68K-SDHC-512M";
                uint32_t n = (buf_len < 16u) ? buf_len : 16u;
                if (buf_addr + buf_len <= JES16_EMU_RAM_SIZE) {
                    memset(emu->ram + buf_addr, 0, buf_len);
                    memcpy(emu->ram + buf_addr, id, n);
                    written_len += buf_len;
                }
            } else {
                status_byte = VBLK_S_UNSUPP;
            }
        }

        if (have_status && status_addr < JES16_EMU_RAM_SIZE) {
            emu->ram[status_addr] = status_byte;
            written_len += 1u;
        }
        virtq_push_used(emu, q, head, written_len);
        did_any = true;
    }

    if (did_any) {
        b->irq_status |= 0x01u;
        jes16_emu_update_irqs(emu);
    }
}

uint32_t jes16_virtio_blk_read(jes16_emu_t *emu, uint32_t off) {
    jes16_virtio_blk_t *b = &emu->blk;
    if (off >= 0x100u) {
        uint64_t cap = b->disk_sectors ? b->disk_sectors : 62914560ull;
        switch (off & 0x1FCu) {
            case 0x100u: return bswap32((uint32_t)(cap & 0xFFFFFFFFu));
            case 0x104u: return bswap32((uint32_t)(cap >> 32));
            case 0x10Cu: return bswap32(32u); /* seg_max: 32 scatter-gather segments */
            case 0x114u: return bswap32(512u);
            default:     return 0u;
        }
    }
    uint32_t v = 0u;
    switch (off & 0xFCu) {
        case 0x000u: v = VIRTIO_MAGIC; break;
        case 0x004u: v = VIRTIO_VERSION; break;
        case 0x008u: v = VIRTIO_DEV_BLK; break;
        case 0x00Cu: v = VIRTIO_VENDOR; break;
        case 0x010u: v = b->dev_feat_sel ? VIRTIO_FEAT_HI : VBLK_FEAT_LO; break;
        case 0x034u: v = (b->queue_sel == 0u) ? VIRTIO_QUEUE_MAX : 0u; break;
        case 0x044u: v = (b->queue_sel == 0u && b->q.ready) ? 1u : 0u; break;
        case 0x060u: v = b->irq_status; break;
        case 0x070u: v = b->status; break;
        case 0x0FCu: v = 0u; break;
        default:     v = 0u; break;
    }
    return bswap32(v);
}

void jes16_virtio_blk_write(jes16_emu_t *emu, uint32_t off, uint32_t raw_val) {
    jes16_virtio_blk_t *b = &emu->blk;
    uint32_t val = bswap32(raw_val);
    if (off >= 0x100u) return;

    switch (off & 0xFCu) {
        case 0x014u: b->dev_feat_sel = val; break;
        case 0x020u:
            if (b->drv_feat_sel) b->drv_feat_hi = val;
            else                 b->drv_feat_lo = val;
            break;
        case 0x024u: b->drv_feat_sel = val; break;
        case 0x030u: b->queue_sel = val; break;
        case 0x038u: if (b->queue_sel == 0u) b->q.num = (uint16_t)val; break;
        case 0x044u: if (b->queue_sel == 0u) b->q.ready = (val & 1u) != 0u; break;
        case 0x050u: /* QueueNotify */
            if (val == 0u) virtio_blk_process_queue(emu);
            break;
        case 0x064u: /* InterruptACK */
            b->irq_status &= (uint8_t)(~val);
            jes16_emu_update_irqs(emu);
            break;
        case 0x070u:
            if ((val & 0xFFu) == 0u) {
                jes16_virtio_blk_reset(b);
                jes16_emu_update_irqs(emu);
            } else {
                b->status = (uint8_t)(val & 0xFFu);
            }
            break;
        case 0x080u: if (b->queue_sel == 0u) b->q.desc_lo  = val; break;
        case 0x084u: if (b->queue_sel == 0u) b->q.desc_hi  = val; break;
        case 0x090u: if (b->queue_sel == 0u) b->q.avail_lo = val; break;
        case 0x094u: if (b->queue_sel == 0u) b->q.avail_hi = val; break;
        case 0x0A0u: if (b->queue_sel == 0u) b->q.used_lo  = val; break;
        case 0x0A4u: if (b->queue_sel == 0u) b->q.used_hi  = val; break;
        default: break;
    }
}

/* ============================================================================
 * 2. VirtIO-MMIO v2 Dual Ethernet (vioif0 @ 0xFF01_0200, vioif1 @ 0xFF01_0400)
 * ============================================================================ */
void jes16_virtio_net_reset(jes16_virtio_net_t *net, const uint8_t mac[6]) {
    memset(net, 0, sizeof(*net));
    memcpy(net->mac, mac, 6u);
    net->link_up = true;
}

static void virtio_net_deliver_rx(jes16_emu_t *emu, int idx) {
    jes16_virtio_net_t *n = &emu->net[idx];
    jes16_virtq_t *q = &n->q[0]; /* RXQ = Queue 0 */
    if (!(n->status & 0x04u) || !q->ready || q->num == 0u) return;

    bool did_any = false;
    while (n->rx_cnt > 0u) {
        uint16_t avail_idx = ram_rd_le16(emu, q->avail_lo + 2u);
        if (q->last_avail == avail_idx) break;

        uint16_t slot = (uint16_t)(q->last_avail & (q->num - 1u));
        uint16_t head = ram_rd_le16(emu, q->avail_lo + 4u + (uint32_t)slot * 2u);
        q->last_avail++;

        const uint8_t *frame = n->rx_ring[n->rx_head];
        uint16_t flen = n->rx_len[n->rx_head];
        n->rx_head = (uint8_t)((n->rx_head + 1u) % JES16_NET_RX_SLOTS);
        n->rx_cnt--;

        /* Prepend 12-byte zeroed virtio_net_hdr_v1, then Ethernet payload across scatter-gather chain */
        uint32_t total_src = VNET_HDR_LEN + (uint32_t)flen;
        uint32_t pos = 0u;
        uint16_t cur = head;
        uint32_t guard = 0u;
        while (pos < total_src && guard++ < 32u) {
            uint32_t da = q->desc_lo + (uint32_t)cur * 16u;
            uint32_t buf_addr = ram_rd_le32(emu, da + 0u);
            uint32_t buf_len  = ram_rd_le32(emu, da + 8u);
            uint16_t d_flags  = ram_rd_le16(emu, da + 12u);
            uint16_t d_next   = ram_rd_le16(emu, da + 14u);

            for (uint32_t k = 0u; k < buf_len && pos < total_src; k++, pos++) {
                uint8_t b = (pos < VNET_HDR_LEN) ? 0u : frame[pos - VNET_HDR_LEN];
                if (buf_addr + k < JES16_EMU_RAM_SIZE) {
                    emu->ram[buf_addr + k] = b;
                }
            }
            if ((d_flags & VRING_DESC_F_NEXT) == 0u) break;
            cur = d_next;
        }

        virtq_push_used(emu, q, head, pos);
        n->rx_packets++;
        did_any = true;
    }

    if (did_any) {
        n->irq_status |= 0x01u;
        jes16_emu_update_irqs(emu);
    }
}

bool jes16_virtio_net_inject_rx(jes16_emu_t *emu, int idx, const uint8_t *frame, uint16_t len) {
    if (idx < 0 || idx > 1 || !frame || len == 0u || len > JES16_NET_MAX_FRAME) return false;
    jes16_virtio_net_t *n = &emu->net[idx];
    if (n->rx_cnt >= JES16_NET_RX_SLOTS) return false;
    memcpy(n->rx_ring[n->rx_tail], frame, len);
    n->rx_len[n->rx_tail] = len;
    n->rx_tail = (uint8_t)((n->rx_tail + 1u) % JES16_NET_RX_SLOTS);
    n->rx_cnt++;
    virtio_net_deliver_rx(emu, idx);
    return true;
}

static void virtio_net_process_tx(jes16_emu_t *emu, int idx) {
    jes16_virtio_net_t *n = &emu->net[idx];
    jes16_virtq_t *q = &n->q[1]; /* TXQ = Queue 1 */
    if (!(n->status & 0x04u) || !q->ready || q->num == 0u) return;

    uint16_t avail_idx = ram_rd_le16(emu, q->avail_lo + 2u);
    bool did_any = false;
    while (q->last_avail != avail_idx) {
        uint16_t slot = (uint16_t)(q->last_avail & (q->num - 1u));
        uint16_t head = ram_rd_le16(emu, q->avail_lo + 4u + (uint32_t)slot * 2u);
        q->last_avail++;

        uint8_t  pkt[JES16_NET_MAX_FRAME];
        uint32_t raw_pos = 0u;
        uint16_t pkt_len = 0u;
        uint16_t cur = head;
        uint32_t guard = 0u;
        while (guard++ < 32u) {
            uint32_t da = q->desc_lo + (uint32_t)cur * 16u;
            uint32_t buf_addr = ram_rd_le32(emu, da + 0u);
            uint32_t buf_len  = ram_rd_le32(emu, da + 8u);
            uint16_t d_flags  = ram_rd_le16(emu, da + 12u);
            uint16_t d_next   = ram_rd_le16(emu, da + 14u);

            for (uint32_t k = 0u; k < buf_len; k++, raw_pos++) {
                uint8_t b = (buf_addr + k < JES16_EMU_RAM_SIZE) ? emu->ram[buf_addr + k] : 0u;
                if (raw_pos >= VNET_HDR_LEN && pkt_len < JES16_NET_MAX_FRAME) {
                    pkt[pkt_len++] = b;
                }
            }
            if ((d_flags & VRING_DESC_F_NEXT) == 0u) break;
            cur = d_next;
        }

        virtq_push_used(emu, q, head, 0u);
        n->tx_packets++;
        did_any = true;

        /* Route TX Ethernet frame: direct patch cable (Port 0 <-> Port 1) or Virtual Gateway + Host Bridge */
        if (pkt_len > 0u) {
            if (emu->nic_patch_cable || emu->net_gw.mode == JES16_NET_MODE_PATCH) {
                jes16_virtio_net_inject_rx(emu, idx ^ 1, pkt, pkt_len);
            } else {
                jes16_net_handle_guest_tx(emu, idx, pkt, pkt_len);
            }
        }
    }

    if (did_any) {
        n->irq_status |= 0x01u;
        jes16_emu_update_irqs(emu);
    }
}

uint32_t jes16_virtio_net_read(jes16_emu_t *emu, int idx, uint32_t off) {
    jes16_virtio_net_t *n = &emu->net[idx];
    if (off >= 0x100u) {
        uint16_t st_le = n->link_up ? 0x0001u : 0x0000u;
        switch (off & 0x1FCu) {
            case 0x100u:
                return ((uint32_t)n->mac[0] << 24) | ((uint32_t)n->mac[1] << 16) |
                       ((uint32_t)n->mac[2] << 8)  | (uint32_t)n->mac[3];
            case 0x104u:
                return ((uint32_t)n->mac[4] << 24) | ((uint32_t)n->mac[5] << 16) |
                       ((uint32_t)(st_le & 0xFFu) << 8) | (uint32_t)(st_le >> 8);
            default:
                return 0u;
        }
    }

    bool sel_ok = (n->queue_sel < 2u);
    uint32_t v = 0u;
    switch (off & 0xFCu) {
        case 0x000u: v = VIRTIO_MAGIC; break;
        case 0x004u: v = VIRTIO_VERSION; break;
        case 0x008u: v = VIRTIO_DEV_NET; break;
        case 0x00Cu: v = VIRTIO_VENDOR; break;
        case 0x010u: v = n->dev_feat_sel ? VIRTIO_FEAT_HI : VNET_FEAT_LO; break;
        case 0x034u: v = sel_ok ? VIRTIO_QUEUE_MAX : 0u; break;
        case 0x044u: v = (sel_ok && n->q[n->queue_sel].ready) ? 1u : 0u; break;
        case 0x060u: v = n->irq_status; break;
        case 0x070u: v = n->status; break;
        case 0x0FCu: v = n->config_gen; break;
        default:     v = 0u; break;
    }
    return bswap32(v);
}

void jes16_virtio_net_write(jes16_emu_t *emu, int idx, uint32_t off, uint32_t raw_val) {
    jes16_virtio_net_t *n = &emu->net[idx];
    uint32_t val = bswap32(raw_val);
    if (off >= 0x100u) return;

    bool sel_ok = (n->queue_sel < 2u);
    switch (off & 0xFCu) {
        case 0x014u: n->dev_feat_sel = val; break;
        case 0x020u:
            if (n->drv_feat_sel) n->drv_feat_hi = val;
            else                 n->drv_feat_lo = val;
            break;
        case 0x024u: n->drv_feat_sel = val; break;
        case 0x030u: n->queue_sel = val; break;
        case 0x038u: if (sel_ok) n->q[n->queue_sel].num = (uint16_t)val; break;
        case 0x044u: if (sel_ok) n->q[n->queue_sel].ready = (val & 1u) != 0u; break;
        case 0x050u: /* QueueNotify */
            if (val == 0u) virtio_net_deliver_rx(emu, idx);
            if (val == 1u) virtio_net_process_tx(emu, idx);
            break;
        case 0x064u: /* InterruptACK */
            n->irq_status &= (uint8_t)(~val);
            jes16_emu_update_irqs(emu);
            break;
        case 0x070u:
            if ((val & 0xFFu) == 0u) {
                uint8_t saved_mac[6];
                memcpy(saved_mac, n->mac, 6u);
                jes16_virtio_net_reset(n, saved_mac);
                jes16_emu_update_irqs(emu);
            } else {
                n->status = (uint8_t)(val & 0xFFu);
                if (n->status & 0x04u) virtio_net_deliver_rx(emu, idx);
            }
            break;
        case 0x080u: if (sel_ok) n->q[n->queue_sel].desc_lo  = val; break;
        case 0x084u: if (sel_ok) n->q[n->queue_sel].desc_hi  = val; break;
        case 0x090u: if (sel_ok) n->q[n->queue_sel].avail_lo = val; break;
        case 0x094u: if (sel_ok) n->q[n->queue_sel].avail_hi = val; break;
        case 0x0A0u: if (sel_ok) n->q[n->queue_sel].used_lo  = val; break;
        case 0x0A4u: if (sel_ok) n->q[n->queue_sel].used_hi  = val; break;
        default: break;
    }
}
