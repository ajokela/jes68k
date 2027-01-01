#include "jes68k_bootinfo.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t rd_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

int main(void) {
    uint8_t bi[512];
    jes68k_boot_params_t p = {
        .sdram_base = JES68K_SDRAM_BASE,
        .sdram_size = JES68K_SDRAM_SIZE,
        .fpu_type   = FPU_NONE,
        .cmdline    = "root=ld0a console=tty0"
    };

    size_t n = jes68k_build_virt68k_bootinfo(bi, sizeof(bi), &p);
    assert(n > 64u && (n & 3u) == 0u);

    uint32_t mach = 0, cpu = 0, mem = 0, vio = 0;
    assert(jes68k_validate_virt68k_bootinfo(bi, n, &mach, &cpu, &mem, &vio));
    assert(mach == MACH_VIRT);
    assert(cpu  == CPU_68030);
    assert(mem  == 128u * 1024u * 1024u);
    assert(vio  == 0xFF010000u);

    /* Corrupt alignment check must fail validation */
    bi[3] = 7u; /* non-4-byte aligned size */
    assert(!jes68k_validate_virt68k_bootinfo(bi, n, NULL, NULL, NULL, NULL));
    printf("  [PASS] NetBSD/virt68k Big-Endian bootinfo TLV generation & validation verified (%zu B)\n", n);

    /* Verify MC68030 Day-1 bring-up ROM vector table & banner */
    uint8_t rom[128];
    size_t rlen = jes68k_build_68030_bringup_rom(rom, sizeof(rom));
    assert(rlen == 128u);
    assert(rd_be32(rom + 0x00) == 0x07FFFFF0u);
    assert(rd_be32(rom + 0x04) == 0x00000040u);
    assert(rd_be32(rom + 0x46) == 0xFF008000u); /* Goldfish TTY TX address inside movea.l */
    assert(strcmp((const char *)(rom + 0x60), "JES-68K M68030 OK\r\n") == 0);
    printf("  [PASS] MC68030 Day-1 bring-up diagnostic ROM (SSP/PC vectors + TTY banner) verified\n");

    printf("ALL JES-68K NETBSD/VIRT68K BOOTINFO & MC68030 ROM TESTS PASSED!\n");
    return 0;
}
