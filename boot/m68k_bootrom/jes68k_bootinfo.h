#ifndef JES68K_BOOTINFO_H
#define JES68K_BOOTINFO_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/*
 * Standard m68k / NetBSD/virt68k Big-Endian Bootinfo Tags
 * Matches QEMU hw/m68k/virt.c & NetBSD/virt68k / Linux <asm/bootinfo-virt.h>
 */
#define BI_LAST               0x0000u
#define BI_MACHTYPE           0x0001u
#define BI_CPUTYPE            0x0002u
#define BI_FPUTYPE            0x0003u
#define BI_MMUTYPE            0x0004u
#define BI_MEMCHUNK           0x0005u
#define BI_RAMDISK            0x0006u
#define BI_COMMAND_LINE       0x0007u
#define BI_RNG_SEED           0x0008u

#define BI_VIRT_QEMU_VERSION  0x8000u
#define BI_VIRT_GF_PIC_BASE   0x8001u
#define BI_VIRT_GF_RTC_BASE   0x8002u
#define BI_VIRT_GF_TTY_BASE   0x8003u
#define BI_VIRT_VIRTIO_BASE   0x8004u
#define BI_VIRT_CTRL_BASE     0x8005u

#define MACH_VIRT             14u
#define CPU_68030             0x0002u
#define FPU_NONE              0x0000u
#define FPU_68882             0x0002u
#define MMU_68030             0x0002u

/* JES-68K Rev 0.1 Physical Memory & MMIO Map (matches jes68k_m68030_virt68k_bridge.v) */
#define JES68K_SDRAM_BASE      0x00000000u
#define JES68K_SDRAM_SIZE      0x08000000u /* 128 MB (2x AS4C32M16SB-7TCN) */
#define JES68K_GFPIC_BASE      0xFF000000u
#define JES68K_GFRTC_BASE      0xFF006000u
#define JES68K_GFTTY_BASE      0xFF008000u
#define JES68K_CTRL_BASE       0xFF009000u
#define JES68K_VIRTIO_BASE     0xFF010000u

typedef struct {
    uint32_t sdram_base;
    uint32_t sdram_size;
    uint32_t fpu_type;
    const char *cmdline;
    uint32_t ramdisk_addr;
    uint32_t ramdisk_size;
} jes68k_boot_params_t;

/* Build Big-Endian NetBSD/virt68k bootinfo TLV stream into dst. Returns bytes written (0 on error). */
size_t jes68k_build_virt68k_bootinfo(uint8_t *dst, size_t cap, const jes68k_boot_params_t *params);

/* Validate a Big-Endian bootinfo stream and extract key parsed fields. */
bool jes68k_validate_virt68k_bootinfo(const uint8_t *buf, size_t len,
                                     uint32_t *out_machtype,
                                     uint32_t *out_cputype,
                                     uint32_t *out_mem_size,
                                     uint32_t *out_virtio_base);

/*
 * Emit a standalone MC68030 Day-1 hardware bring-up ROM image (vector table + 68030 opcodes):
 *   - Initial SSP = 0x07FFFFF0, Initial PC = 0x00000040
 *   - Writes "JES-68K M68030 OK\r\n" to Goldfish TTY (0xFF008000) then idles cleanly
 */
size_t jes68k_build_68030_bringup_rom(uint8_t *dst, size_t cap);

#endif /* JES68K_BOOTINFO_H */
