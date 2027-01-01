/*
 * JES-68K — Little-endian SDRAM access and split-virtqueue helpers
 * for the VirtIO-MMIO devices (jes68k_virtio.c).
 */
#ifndef JES68K_VIRTQ_H
#define JES68K_VIRTQ_H

#include "jes68k_emu.h"

#define VIRTIO_MAGIC          0x74726976u /* "virt" */
#define VIRTIO_VERSION        0x00000002u
#define VIRTIO_VENDOR         0x4A455368u /* "JES", 68h */
#define VIRTIO_FEAT_HI        0x00000001u /* VIRTIO_F_VERSION_1 */
#define VIRTIO_QUEUE_MAX      64u

#define VRING_DESC_F_NEXT     1u
#define VRING_DESC_F_WRITE    2u

static inline uint32_t bswap32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}

static inline uint16_t ram_rd_le16(const jes68k_emu_t *emu, uint32_t addr) {
    if (addr > JES68K_EMU_RAM_SIZE - 2u) return 0u;
    return (uint16_t)((uint16_t)emu->ram[addr] | ((uint16_t)emu->ram[addr + 1u] << 8));
}

static inline uint32_t ram_rd_le32(const jes68k_emu_t *emu, uint32_t addr) {
    if (addr > JES68K_EMU_RAM_SIZE - 4u) return 0u;
    return (uint32_t)emu->ram[addr] |
           ((uint32_t)emu->ram[addr + 1u] << 8) |
           ((uint32_t)emu->ram[addr + 2u] << 16) |
           ((uint32_t)emu->ram[addr + 3u] << 24);
}

static inline void ram_wr_le16(jes68k_emu_t *emu, uint32_t addr, uint16_t v) {
    if (addr > JES68K_EMU_RAM_SIZE - 2u) return;
    emu->ram[addr]      = (uint8_t)(v & 0xFFu);
    emu->ram[addr + 1u] = (uint8_t)(v >> 8);
}

static inline void ram_wr_le32(jes68k_emu_t *emu, uint32_t addr, uint32_t v) {
    if (addr > JES68K_EMU_RAM_SIZE - 4u) return;
    emu->ram[addr]      = (uint8_t)(v & 0xFFu);
    emu->ram[addr + 1u] = (uint8_t)((v >> 8) & 0xFFu);
    emu->ram[addr + 2u] = (uint8_t)((v >> 16) & 0xFFu);
    emu->ram[addr + 3u] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void virtq_push_used(jes68k_emu_t *emu, jes68k_virtq_t *q, uint16_t head_id, uint32_t total_len) {
    if (q->num == 0u) return;
    uint16_t slot = (uint16_t)(q->used_idx & (q->num - 1u));
    uint32_t ent  = q->used_lo + 4u + (uint32_t)slot * 8u;
    ram_wr_le32(emu, ent + 0u, (uint32_t)head_id);
    ram_wr_le32(emu, ent + 4u, total_len);
    q->used_idx++;
    ram_wr_le16(emu, q->used_lo + 2u, q->used_idx);
}

#endif
