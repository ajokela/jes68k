#include "jes68k_bootinfo.h"
#include <string.h>

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint16_t get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static bool append_u32(uint8_t *dst, size_t cap, size_t *pos, uint16_t tag, uint32_t val) {
    if (*pos + 8u > cap) return false;
    put_be16(dst + *pos + 0, tag);
    put_be16(dst + *pos + 2, 8u);
    put_be32(dst + *pos + 4, val);
    *pos += 8u;
    return true;
}

static bool append_u32x2(uint8_t *dst, size_t cap, size_t *pos, uint16_t tag, uint32_t a, uint32_t b) {
    if (*pos + 12u > cap) return false;
    put_be16(dst + *pos + 0, tag);
    put_be16(dst + *pos + 2, 12u);
    put_be32(dst + *pos + 4, a);
    put_be32(dst + *pos + 8, b);
    *pos += 12u;
    return true;
}

static bool append_str(uint8_t *dst, size_t cap, size_t *pos, uint16_t tag, const char *s) {
    size_t slen = strlen(s) + 1u; /* include NUL */
    size_t rec_size = (4u + slen + 3u) & ~3u; /* 4-byte aligned per m68k bootinfo spec */
    if (*pos + rec_size > cap || rec_size > 0xFFFFu) return false;
    memset(dst + *pos, 0, rec_size);
    put_be16(dst + *pos + 0, tag);
    put_be16(dst + *pos + 2, (uint16_t)rec_size);
    memcpy(dst + *pos + 4, s, slen);
    *pos += rec_size;
    return true;
}

size_t jes68k_build_virt68k_bootinfo(uint8_t *dst, size_t cap, const jes68k_boot_params_t *params) {
    if (!dst || !params || params->sdram_size == 0u) return 0u;
    size_t pos = 0u;
    const char *cmd = params->cmdline ? params->cmdline : "root=ld0a console=tty0";

    if (!append_u32(dst, cap, &pos, BI_MACHTYPE, MACH_VIRT)) return 0u;
    if (!append_u32(dst, cap, &pos, BI_CPUTYPE, CPU_68030)) return 0u;
    if (!append_u32(dst, cap, &pos, BI_FPUTYPE, params->fpu_type)) return 0u;
    if (!append_u32(dst, cap, &pos, BI_MMUTYPE, MMU_68030)) return 0u;
    if (!append_u32x2(dst, cap, &pos, BI_MEMCHUNK, params->sdram_base, params->sdram_size)) return 0u;
    if (!append_str(dst, cap, &pos, BI_COMMAND_LINE, cmd)) return 0u;

    /* NetBSD/virt68k Goldfish + VirtIO-MMIO hardware topology (matches QEMU hw/m68k/virt.c) */
    if (!append_u32(dst, cap, &pos, BI_VIRT_QEMU_VERSION, 0x09000000u)) return 0u;
    if (!append_u32x2(dst, cap, &pos, BI_VIRT_GF_PIC_BASE, JES68K_GFPIC_BASE, 1u)) return 0u;
    if (!append_u32x2(dst, cap, &pos, BI_VIRT_GF_RTC_BASE, JES68K_GFRTC_BASE, 168u)) return 0u; /* PIC #6, IRQ 1 */
    if (!append_u32x2(dst, cap, &pos, BI_VIRT_GF_TTY_BASE, JES68K_GFTTY_BASE, 39u)) return 0u;  /* PIC #1, IRQ 32 */
    if (!append_u32x2(dst, cap, &pos, BI_VIRT_VIRTIO_BASE, JES68K_VIRTIO_BASE, 40u)) return 0u; /* PIC #2..5 */
    if (!append_u32x2(dst, cap, &pos, BI_VIRT_CTRL_BASE, JES68K_CTRL_BASE, 8u)) return 0u;      /* PIC #1, IRQ 1 */

    /* Optional BI_RAMDISK (inst-ramdisk.fs at top of 128 MB SDRAM) */
    if (params->ramdisk_size > 0u) {
        if (!append_u32x2(dst, cap, &pos, BI_RAMDISK, params->ramdisk_addr, params->ramdisk_size)) return 0u;
    }

    /* 32-byte entropy seed (BI_RNG_SEED: uint16 len + 32 bytes, padded to 4B) */
    if (pos + 40u <= cap) {
        memset(dst + pos, 0, 40u);
        put_be16(dst + pos + 0, BI_RNG_SEED);
        put_be16(dst + pos + 2, 40u);
        put_be16(dst + pos + 4, 32u);
        for (uint32_t i = 0u; i < 32u; i++) {
            dst[pos + 6u + i] = (uint8_t)(0xA5u ^ (i * 19u + 7u));
        }
        pos += 40u;
    }

    /* BI_LAST terminator (4 bytes: tag=0, size=0) */
    if (pos + 4u > cap) return 0u;
    put_be16(dst + pos + 0, BI_LAST);
    put_be16(dst + pos + 2, 0u);
    pos += 4u;
    return pos;
}

bool jes68k_validate_virt68k_bootinfo(const uint8_t *buf, size_t len,
                                     uint32_t *out_machtype,
                                     uint32_t *out_cputype,
                                     uint32_t *out_mem_size,
                                     uint32_t *out_virtio_base) {
    if (!buf || len < 4u) return false;
    size_t pos = 0u;
    bool saw_last = false, saw_mach = false, saw_cpu = false, saw_mem = false, saw_vio = false;

    while (pos + 4u <= len) {
        uint16_t tag = get_be16(buf + pos);
        uint16_t sz  = get_be16(buf + pos + 2);
        if (tag == BI_LAST) {
            saw_last = true;
            break;
        }
        if (sz < 4u || (sz & 3u) != 0u || pos + sz > len) return false;
        if (tag == BI_MACHTYPE && sz == 8u) {
            saw_mach = true;
            if (out_machtype) *out_machtype = get_be32(buf + pos + 4);
        } else if (tag == BI_CPUTYPE && sz == 8u) {
            saw_cpu = true;
            if (out_cputype) *out_cputype = get_be32(buf + pos + 4);
        } else if (tag == BI_MEMCHUNK && sz == 12u) {
            saw_mem = true;
            if (out_mem_size) *out_mem_size = get_be32(buf + pos + 8);
        } else if (tag == BI_VIRT_VIRTIO_BASE && sz == 12u) {
            saw_vio = true;
            if (out_virtio_base) *out_virtio_base = get_be32(buf + pos + 4);
        }
        pos += sz;
    }
    return saw_last && saw_mach && saw_cpu && saw_mem && saw_vio;
}

size_t jes68k_build_68030_bringup_rom(uint8_t *dst, size_t cap) {
    /*
     * Hand-assembled Motorola MC68030 Day-1 bring-up ROM (128 bytes):
     *   0x0000: Initial SSP = 0x07FFFFF0 (top of 128 MB SDRAM)
     *   0x0004: Initial PC  = 0x00000040
     *   0x0040: lea.l  (msg,pc), a0    -> 0x41FA 0x001E  (0x0042 + 0x001E = 0x0060)
     *   0x0044: movea.l #0xFF008000, a1-> 0x227C 0xFF00 0x8000 (Goldfish TTY TX)
     *   0x004A: moveq  #0, d0          -> 0x7000
     *   0x004C: move.b (a0)+, d0       -> 0x1018
     *   0x004E: beq.s  done (+6)       -> 0x6706  (0x0050 + 6 = 0x0056)
     *   0x0050: move.l d0, (a1)        -> 0x2280  (32-bit write to Goldfish TTY TX)
     *   0x0052: bra.s  loop (-8)       -> 0x60F8  (0x0054 - 8 = 0x004C)
     *   0x0054: nop                    -> 0x4E71
     *   0x0056: stop   #0x2700         -> 0x4E72 0x2700 (Halt cleanly w/ IRQs masked)
     *   0x005A: bra.s  -6              -> 0x60FA
     *   0x0060: "JES-68K M68030 OK\r\n\0"
     */
    static const uint16_t code_words[] = {
        0x41FA, 0x001E,
        0x227C, 0xFF00, 0x8000,
        0x7000,
        0x1018,
        0x6706,
        0x2280,
        0x60F8,
        0x4E71,
        0x4E72, 0x2700,
        0x60FA
    };
    static const char banner[] = "JES-68K M68030 OK\r\n";

    if (!dst || cap < 128u) return 0u;
    memset(dst, 0, 128u);

    /* MC68030 Exception Vector 0 (SSP) & Vector 1 (Reset PC) */
    put_be32(dst + 0x00, 0x07FFFFF0u);
    put_be32(dst + 0x04, 0x00000040u);

    for (size_t i = 0; i < sizeof(code_words) / sizeof(code_words[0]); i++) {
        put_be16(dst + 0x40 + i * 2u, code_words[i]);
    }
    memcpy(dst + 0x60, banner, sizeof(banner));
    return 128u;
}
