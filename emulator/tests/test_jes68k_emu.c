/*
 * JES-68K — Full-System MC68030 + ECP5 C11 Emulator Lock-Step Unit Tests
 * Executes real Motorola MC68030 machine code on Musashi v4.60 against the exact
 * JES-68K hardware map and verifies parity with rtl/ Verilog testbenches.
 */
#include "jes68k_mac_scsi_drv.h"
#include "jes68k_emu.h"
#include "jes68k_bootinfo.h"
#include "m68k.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void wr_le16(uint8_t *ram, uint32_t addr, uint16_t v) {
    ram[addr]     = (uint8_t)(v & 0xFFu);
    ram[addr + 1] = (uint8_t)(v >> 8);
}

static void wr_le32(uint8_t *ram, uint32_t addr, uint32_t v) {
    ram[addr]     = (uint8_t)(v & 0xFFu);
    ram[addr + 1] = (uint8_t)((v >> 8) & 0xFFu);
    ram[addr + 2] = (uint8_t)((v >> 16) & 0xFFu);
    ram[addr + 3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t bswap32(uint32_t v) {
    return ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) |
           ((v & 0xFF0000u) >> 8) | ((v >> 24) & 0xFFu);
}

/* 1. Boot real rtl/jes68k_bootrom.v + Stage-2 Interactive MC68030 Monitor & test commands! */
static void test_stage1_and_stage2_monitor(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));

    /* Run enough cycles for Stage-1 Boot ROM SDRAM test + overlay clear + Stage-2 banner */
    jes68k_emu_step_cycles(&emu, 50000u);
    assert(!emu.rom_overlay); /* Boot ROM cleared overlay via 0xFF00_9000 <- 1! */
    assert(jes68k_bus_read32(&emu, 0x00010000u) == 0xA55A1234u);
    assert(jes68k_bus_read32(&emu, 0x07FF0000u) == 0xCAFEBABEu);

    char tx[4096];
    size_t n = jes68k_emu_tty_drain_tx(&emu, (uint8_t *)tx, sizeof(tx) - 1u);
    tx[n] = '\0';
    assert(strstr(tx, "JES-68K MC68030 Boot ROM v1.0") != NULL);
    assert(strstr(tx, "128MB SDRAM:") != NULL);
    assert(strstr(tx, "OK") != NULL);
    assert(strstr(tx, "MC68030RC Native Interactive Monitor") != NULL);
    assert(strstr(tx, "jes68k>") != NULL);

    /* Verify VT100 HDMI pixel rendering: Row 0 Col 0 has bright green 'J' (0x55FF77 -> 0xFF77FF55 LE)! */
    jes68k_vt100_render_rgba(&emu.vt, false);
    /* 'J' row 0 = 0x1E (bits 4..1 = pixels 3,4,5,6 lit) */
    uint32_t px_bg = emu.vt.fb_rgba[0 * JES68K_EMU_FB_W + 0];
    uint32_t px_fg = emu.vt.fb_rgba[0 * JES68K_EMU_FB_W + 3];
    assert(px_bg == 0xFF17100Cu); /* #0C1017 Deep Slate BG */
    assert(px_fg == 0xFF77FF55u); /* #55FF77 Bright Green FG (1;32m) */

    /* Type 'i' (hardware probe) & 'm' (128MB SDRAM stride test) & 'r' (RTC) & 'q' (halt)! */
    jes68k_emu_tty_push_str(&emu, "imrq");
    jes68k_emu_step_cycles(&emu, 200000u);
    n = jes68k_emu_tty_drain_tx(&emu, (uint8_t *)tx, sizeof(tx) - 1u);
    tx[n] = '\0';
    assert(strstr(tx, "BI_VIRT_CTRL (0xFF009000): 0x4A160101") != NULL);
    assert(strstr(tx, "VirtIO-blk ld0   Magic/ID: 0x76697274 / 0x02000000") != NULL);
    assert(strstr(tx, "VirtIO-net vioif0 MAC[0..3]: 0x024A4553") != NULL);
    assert(strstr(tx, "SDRAM 0x00100000..0x07F00000 pattern verify:") != NULL);
    assert(strstr(tx, "PASS") != NULL);
    assert(strstr(tx, "Goldfish RTC (ns): 0x") != NULL);
    assert(strstr(tx, "System halted cleanly") != NULL);
    assert(emu.sys_halted);

    jes68k_emu_destroy(&emu);
    printf("  [PASS] Stage-1 Boot ROM + Stage-2 MC68030 Monitor + HDMI VT100 pixels + live commands verified\n");
}

/* 2. Boot standalone Day-1 bring-up ROM (from boot/m68k_bootrom/jes68k_bootinfo.c)! */
static void test_day1_bringup_rom(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    emu.stage2_monitor_enabled = false;
    jes68k_emu_reset(&emu);

    uint8_t rom[256];
    size_t rlen = jes68k_build_68030_bringup_rom(rom, sizeof(rom));
    assert(rlen > 64u);
    assert(jes68k_emu_load_raw_ram(&emu, 0u, rom, rlen));

    /* Disable Boot ROM overlay so CPU fetches vectors directly from Day-1 ROM @ 0x0 */
    emu.rom_overlay = false;
    m68k_pulse_reset();
    jes68k_emu_step_cycles(&emu, 20000u);

    char tx[128];
    size_t n = jes68k_emu_tty_drain_tx(&emu, (uint8_t *)tx, sizeof(tx) - 1u);
    tx[n] = '\0';
    assert(strcmp(tx, "JES-68K M68030 OK\r\n") == 0);

    jes68k_emu_destroy(&emu);
    printf("  [PASS] Standalone MC68030 Day-1 bring-up ROM ('JES-68K M68030 OK') executed on Musashi\n");
}

/* 3. Goldfish TTY DMA + Goldfish PIC #1 Level-1 Autovector Interrupt on real MC68030! */
static void test_gftty_dma_and_pic_irq(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    emu.stage2_monitor_enabled = false;
    jes68k_emu_reset(&emu);
    emu.rom_overlay = false;

    /* Install Level-1 Autovector ISR (Vector 25 = 0x0064, PIC #1 bit 31 = gftty0) at 0x0000_0200:
     * Reads 4 bytes from gftty RX FIFO via CMD_READ_BUFFER to 0x0000_0400, writes 0xDEADBEEF to 0x0000_0300, RTE!
     */
    jes68k_bus_write32(&emu, 0x00000000u, 0x07FFFFF0u); /* SSP */
    jes68k_bus_write32(&emu, 0x00000004u, 0x00000100u); /* PC  */
    jes68k_bus_write32(&emu, 0x00000064u, 0x00000200u); /* Level 1 Autovector (PIC #1 = gftty0) */

    /* Main @ 0x0100: enable PIC #1 bit 31 (0xFF000010 <- 0x80000000), enable TTY IRQ, lower SR to 0x2000 */
    uint32_t pc = 0x0100u;
    /* move.l #0x80000000, 0xFF000010 (GFPIC_ENABLE bit 31) */
    jes68k_bus_write16(&emu, pc, 0x23FCu); pc += 2;
    jes68k_bus_write32(&emu, pc, 0x80000000u); pc += 4;
    jes68k_bus_write32(&emu, pc, 0xFF000010u); pc += 4;
    /* move.l #1, 0xFF008008 (TTY INT_ENABLE) */
    jes68k_bus_write16(&emu, pc, 0x23FCu); pc += 2;
    jes68k_bus_write32(&emu, pc, 0x00000001u); pc += 4;
    jes68k_bus_write32(&emu, pc, 0xFF008008u); pc += 4;
    /* move #0x2000, sr (enable interrupts!) */
    jes68k_bus_write16(&emu, pc, 0x46FCu); pc += 2;
    jes68k_bus_write16(&emu, pc, 0x2000u); pc += 2;
    /* bra.s -2 (spin) */
    jes68k_bus_write16(&emu, pc, 0x60FEu);

    /* ISR @ 0x0200: DMA read 4 RX bytes to 0x0400, DMA write them right back out, set flag @ 0x0300, RTE */
    pc = 0x0200u;
    jes68k_bus_write16(&emu, pc, 0x23FCu); pc += 2; jes68k_bus_write32(&emu, pc, 0x00000400u); pc += 4; jes68k_bus_write32(&emu, pc, 0xFF008010u); pc += 4;
    jes68k_bus_write16(&emu, pc, 0x23FCu); pc += 2; jes68k_bus_write32(&emu, pc, 0x00000004u); pc += 4; jes68k_bus_write32(&emu, pc, 0xFF008014u); pc += 4;
    jes68k_bus_write16(&emu, pc, 0x23FCu); pc += 2; jes68k_bus_write32(&emu, pc, 0x00000003u); pc += 4; jes68k_bus_write32(&emu, pc, 0xFF008008u); pc += 4;
    /* DMA WRITE_BUFFER (2) back to TTY TX! */
    jes68k_bus_write16(&emu, pc, 0x23FCu); pc += 2; jes68k_bus_write32(&emu, pc, 0x00000002u); pc += 4; jes68k_bus_write32(&emu, pc, 0xFF008008u); pc += 4;
    /* Set flag 0xDEADBEEF @ 0x0300 */
    jes68k_bus_write16(&emu, pc, 0x23FCu); pc += 2; jes68k_bus_write32(&emu, pc, 0xDEADBEEFu); pc += 4; jes68k_bus_write32(&emu, pc, 0x00000300u); pc += 4;
    jes68k_bus_write16(&emu, pc, 0x4E73u); /* RTE */

    m68k_pulse_reset();
    jes68k_emu_step_cycles(&emu, 500u);
    assert(emu.irqs_taken == 0u);

    /* Push "BSD\r" into Goldfish TTY RX -> fires Level-2 autovector IRQ -> ISR echoes via DMA! */
    jes68k_emu_tty_push_str(&emu, "BSD\r");
    jes68k_emu_step_cycles(&emu, 2000u);

    assert(emu.irqs_taken == 1u);
    assert(jes68k_bus_read32(&emu, 0x00000300u) == 0xDEADBEEFu);
    assert(memcmp(emu.ram + 0x0400u, "BSD\r", 4u) == 0);
    char tx[16];
    size_t n = jes68k_emu_tty_drain_tx(&emu, (uint8_t *)tx, sizeof(tx) - 1u);
    tx[n] = '\0';
    assert(strcmp(tx, "BSD\r") == 0);

    jes68k_emu_destroy(&emu);
    printf("  [PASS] Goldfish PIC #1 Level-1 autovector IRQ + gftty DMA READ/WRITE_BUFFER verified\n");
}

/* 4. VirtIO-MMIO v2 Block (ld0) + Dual-NIC Patch Cable (vioif0 <-> vioif1) DMA test! */
/* Linux writes its kernel messages with bare line feeds; every other system sends CR LF itself. */
static void test_linux_console_line_feed(void) {
    jes68k_emu_t emu;
    const char *msg = "ab\ncd";
    for (int linux_console = 0; linux_console < 2; linux_console++) {
        assert(jes68k_emu_init(&emu));
        jes68k_vt100_reset(&emu.vt);
        emu.tty_bare_lf = linux_console != 0;
        for (const char *p = msg; *p; p++) jes68k_bus_write32(&emu, JES68K_ADDR_GFTTY_BASE, (uint32_t)(uint8_t)*p);
        uint32_t col = linux_console ? 0u : 2u;
        assert((emu.vt.vram[1u * JES68K_EMU_VT_COLS + col] & 0xFFu) == 'c');
        jes68k_emu_reset(&emu);
        assert(!emu.tty_bare_lf);
        jes68k_emu_destroy(&emu);
    }
    printf("[PASS] Linux console line feeds\n");
}

static void test_virtio_blk_and_dual_net(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));

    /* --- A. VirtIO-blk (ld0 @ 0xFF01_0000): Write sector 5, then read back & verify --- */
    assert(bswap32(jes68k_bus_read32(&emu, 0xFF010000u)) == 0x74726976u);
    assert(bswap32(jes68k_bus_read32(&emu, 0xFF010008u)) == 2u);
    jes68k_bus_write32(&emu, 0xFF010070u, bswap32(0x07u)); /* ACKNOWLEDGE|DRIVER|DRIVER_OK */
    jes68k_bus_write32(&emu, 0xFF010030u, bswap32(0u));    /* QueueSel = 0 */
    jes68k_bus_write32(&emu, 0xFF010038u, bswap32(8u));    /* QueueNum = 8 */
    jes68k_bus_write32(&emu, 0xFF010080u, bswap32(0x00100000u)); /* Desc */
    jes68k_bus_write32(&emu, 0xFF010090u, bswap32(0x00101000u)); /* Avail */
    jes68k_bus_write32(&emu, 0xFF0100A0u, bswap32(0x00102000u)); /* Used */
    jes68k_bus_write32(&emu, 0xFF010044u, bswap32(1u));          /* QueueReady */

    /* Build WRITE request (type=1, LBA=5) with 512B pattern */
    uint32_t req_hdr = 0x00103000u, wbuf = 0x00104000u, rbuf = 0x00105000u, st_addr = 0x00106000u;
    wr_le32(emu.ram, req_hdr + 0u, 1u); /* VBLK_T_OUT */
    wr_le32(emu.ram, req_hdr + 8u, 5u); /* LBA = 5 */
    for (uint32_t i = 0u; i < 512u; i++) emu.ram[wbuf + i] = (uint8_t)(i ^ 0xA5u);

    /* Desc 0 (hdr), Desc 1 (data), Desc 2 (status) */
    wr_le32(emu.ram, 0x00100000u + 0u, req_hdr); wr_le32(emu.ram, 0x00100000u + 8u, 16u);
    wr_le16(emu.ram, 0x00100000u + 12u, 1u);     wr_le16(emu.ram, 0x00100000u + 14u, 1u);
    wr_le32(emu.ram, 0x00100010u + 0u, wbuf);    wr_le32(emu.ram, 0x00100010u + 8u, 512u);
    wr_le16(emu.ram, 0x00100010u + 12u, 1u);     wr_le16(emu.ram, 0x00100010u + 14u, 2u);
    wr_le32(emu.ram, 0x00100020u + 0u, st_addr); wr_le32(emu.ram, 0x00100020u + 8u, 1u);
    wr_le16(emu.ram, 0x00100020u + 12u, 2u);     wr_le16(emu.ram, 0x00100020u + 14u, 0u);
    emu.ram[st_addr] = 0xFFu;
    wr_le16(emu.ram, 0x00101004u, 0u); /* avail.ring[0] = desc 0 */
    wr_le16(emu.ram, 0x00101002u, 1u); /* avail.idx = 1 */
    jes68k_bus_write32(&emu, 0xFF010050u, bswap32(0u)); /* QueueNotify */
    assert(emu.ram[st_addr] == 0u);
    assert(emu.blk.sectors_written == 1u);

    /* Now READ sector 5 back into rbuf */
    wr_le32(emu.ram, req_hdr + 0u, 0u); /* VBLK_T_IN */
    wr_le32(emu.ram, 0x00100010u + 0u, rbuf);
    wr_le16(emu.ram, 0x00100010u + 12u, 3u); /* NEXT|WRITE */
    emu.ram[st_addr] = 0xFFu;
    wr_le16(emu.ram, 0x00101006u, 0u);
    wr_le16(emu.ram, 0x00101002u, 2u);
    jes68k_bus_write32(&emu, 0xFF010050u, bswap32(0u));
    assert(emu.ram[st_addr] == 0u);
    assert(emu.blk.sectors_read == 1u);
    assert(memcmp(emu.ram + wbuf, emu.ram + rbuf, 512u) == 0);

    /* --- B. Dual-NIC VirtIO-net: vioif0 TX -> virtual patch cable -> vioif1 RX! --- */
    emu.nic_patch_cable = true;
    /* Configure vioif1 RXQ (Q0) @ 0x0020_0000 */
    jes68k_bus_write32(&emu, 0xFF010470u, bswap32(0x07u));
    jes68k_bus_write32(&emu, 0xFF010430u, bswap32(0u));
    jes68k_bus_write32(&emu, 0xFF010438u, bswap32(8u));
    jes68k_bus_write32(&emu, 0xFF010480u, bswap32(0x00200000u));
    jes68k_bus_write32(&emu, 0xFF010490u, bswap32(0x00201000u));
    jes68k_bus_write32(&emu, 0xFF0104A0u, bswap32(0x00202000u));
    jes68k_bus_write32(&emu, 0xFF010444u, bswap32(1u));
    /* Post 1 RX buffer @ 0x0020_4000 (256B) */
    wr_le32(emu.ram, 0x00200000u + 0u, 0x00204000u);
    wr_le32(emu.ram, 0x00200000u + 8u, 256u);
    wr_le16(emu.ram, 0x00200000u + 12u, 2u);
    wr_le16(emu.ram, 0x00201004u, 0u);
    wr_le16(emu.ram, 0x00201002u, 1u);

    /* Configure vioif0 TXQ (Q1) @ 0x0021_0000 and transmit 64B frame with 12B vnet hdr */
    jes68k_bus_write32(&emu, 0xFF010270u, bswap32(0x07u));
    jes68k_bus_write32(&emu, 0xFF010230u, bswap32(1u));
    jes68k_bus_write32(&emu, 0xFF010238u, bswap32(8u));
    jes68k_bus_write32(&emu, 0xFF010280u, bswap32(0x00210000u));
    jes68k_bus_write32(&emu, 0xFF010290u, bswap32(0x00211000u));
    jes68k_bus_write32(&emu, 0xFF0102A0u, bswap32(0x00212000u));
    jes68k_bus_write32(&emu, 0xFF010244u, bswap32(1u));
    memset(emu.ram + 0x00214000u, 0, 12u);
    memcpy(emu.ram + 0x00214000u + 12u, "HELLO-FROM-VIOIF0-TO-VIOIF1!", 28u);
    wr_le32(emu.ram, 0x00210000u + 0u, 0x00214000u);
    wr_le32(emu.ram, 0x00210000u + 8u, 40u);
    wr_le16(emu.ram, 0x00210000u + 12u, 0u);
    wr_le16(emu.ram, 0x00211004u, 0u);
    wr_le16(emu.ram, 0x00211002u, 1u);
    jes68k_bus_write32(&emu, 0xFF010250u, bswap32(1u)); /* Kick TXQ */

    assert(emu.net[0].tx_packets == 1u);
    assert(emu.net[1].rx_packets == 1u);
    assert(memcmp(emu.ram + 0x00204000u + 12u, "HELLO-FROM-VIOIF0-TO-VIOIF1!", 28u) == 0);

    jes68k_emu_destroy(&emu);
    printf("  [PASS] VirtIO-MMIO v2 ld0 (512B R/W) & Dual-NIC vioif0 <-> vioif1 DMA verified\n");
}

/* 5. ELF32 Big-Endian EM_68K kernel + bootinfo TLV + Multi-Mode peripherals test! */
static void test_elf_loader_and_modes(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));

    /* Construct a tiny valid ELF32 Big-Endian EM_68K kernel @ 0x00020000:
     * Reads bootinfo first tag (A0) into 0x00000500, prints "ELF\n" to gftty, halts cleanly!
     */
    uint8_t elf[256];
    memset(elf, 0, sizeof(elf));
    elf[0] = 0x7Fu; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 1u; elf[5] = 2u; elf[6] = 1u; /* ELF32 BE */
    elf[17] = 2u; /* ET_EXEC */
    elf[19] = 4u; /* EM_68K */
    /* Entry = 0x00020000 */
    elf[24] = 0x00; elf[25] = 0x02; elf[26] = 0x00; elf[27] = 0x00;
    /* phoff = 52, phentsize = 32, phnum = 1 */
    elf[31] = 52u; elf[43] = 32u; elf[45] = 1u;
    /* PT_LOAD: offset=128, paddr=0x00020000, filesz=64, memsz=64 */
    elf[55] = 1u;
    elf[59] = 128u;
    elf[64] = 0x00; elf[65] = 0x02; elf[66] = 0x00; elf[67] = 0x00;
    elf[71] = 64u; elf[75] = 64u;
    /* Kernel machine code @ offset 128:
     *   move.l (a0), 0x00000500.l  ; 23D0 0000 0500 (copy bootinfo tag0)
     *   move.l #'E', 0xFF008000.l  ; 23FC 0000 0045 FF00 8000
     *   move.l #3,   0xFF009000.l  ; 23FC 0000 0003 FF00 9000 (CTRL_HALT)
     *   stop #0x2700               ; 4E72 2700
     */
    const uint8_t code[] = {
        0x23, 0xD0, 0x00, 0x00, 0x05, 0x00,
        0x23, 0xFC, 0x00, 0x00, 0x00, 'E', 0xFF, 0x00, 0x80, 0x00,
        0x23, 0xFC, 0x00, 0x00, 0x00, 0x03, 0xFF, 0x00, 0x90, 0x00,
        0x4E, 0x72, 0x27, 0x00,
    };
    memcpy(elf + 128u, code, sizeof(code));

    assert(jes68k_emu_load_elf32_m68k(&emu, elf, sizeof(elf), "root=ld0a console=tty0"));
    jes68k_emu_step_cycles(&emu, 5000u);
    assert(emu.sys_halted);
    /* First bootinfo record is BI_MACHTYPE (tag=0x0001, size=0x0008 -> 0x00010008) */
    assert(jes68k_bus_read32(&emu, 0x00000500u) == 0x00010008u);
    char tx[16];
    size_t n = jes68k_emu_tty_drain_tx(&emu, (uint8_t *)tx, sizeof(tx) - 1u);
    tx[n] = '\0';
    assert(strcmp(tx, "E") == 0);

    /* Verify Multi-Mode Peripherals (Mac II VIA1 overlay + Crossover knock + TI-68k LCD DMA) */
    jes68k_emu_set_mode(&emu, JES68K_EMU_MODE_MAC_II);
    assert(jes68k_bus_read32(&emu, 0x40800000u) == 0x9779D2C4u);
    assert(emu.modes.mac_rom_overlay);
    (void)jes68k_bus_read32(&emu, 0x50000000u);
    assert(!emu.modes.mac_rom_overlay);
    jes68k_bus_write32(&emu, 0x500F41FCu, 0x4A455368u);
    assert(emu.modes.crossover_unlocked);
    jes68k_bus_write32(&emu, 0x500F4200u, 0x28u);
    jes68k_bus_write32(&emu, 0x500F4204u, 0xF0u);
    assert(emu.modes.ym2612_writes == 1u);

    jes68k_emu_set_mode(&emu, JES68K_EMU_MODE_TI68K);
    jes68k_bus_write32(&emu, 0x00600010u, 0x0A00u);
    assert(jes68k_bus_read32(&emu, 0x00600010u) == 0x0A00u);

    jes68k_emu_destroy(&emu);
    printf("  [PASS] ELF32 EM_68K kernel + NetBSD/virt68k bootinfo + Mac II / Crossover / TI-68k modes verified\n");
}

/* 5b. Win311-030 on the board's own graphics screen and keyboard/mouse queue (rtl/jes68k_video_input.v) */
#define FB_REG(o) (0xFF00A000u + (o))

static bool load_win311_stub(jes68k_emu_t *emu, uint64_t unix_ns) {
    uint8_t elf[160];
    memset(elf, 0, sizeof(elf));
    memcpy(elf, "\x7F" "ELF\x01\x02\x01", 7u);
    elf[17] = 2u; elf[19] = 4u;                /* ET_EXEC, EM_68K */
    elf[26] = 0x40u;                           /* entry 0x4000 */
    elf[31] = 52u; elf[43] = 32u; elf[45] = 1u;
    elf[55] = 1u; elf[59] = 128u; elf[66] = 0x40u; elf[71] = 4u; elf[75] = 4u;
    memcpy(elf + 128, "\x4E\x72\x27\x00", 4u); /* stop #0x2700 */
    return jes68k_emu_load_win311(emu, elf, sizeof(elf), unix_ns);
}

static void test_screen_and_input_are_part_of_the_board(void) {
    static jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(jes68k_bus_read32(&emu, FB_REG(0x00u)) == 0x4A464231u); /* "JFB1" */
    assert(jes68k_bus_read32(&emu, FB_REG(0x20u)) == 0x4A494E31u); /* "JIN1" */
    assert(jes68k_bus_read32(&emu, FB_REG(0x04u)) == 0u);          /* text console after a reset */
    assert(jes68k_bus_read32(&emu, FB_REG(0x0Cu)) == ((640u << 16) | 480u));
    assert(jes68k_bus_read32(&emu, FB_REG(0x24u)) == 0u && jes68k_bus_read32(&emu, FB_REG(0x28u)) == 0xFFFFFFFFu);
    for (uint32_t s = 3u; s < 6u; s++) assert(jes68k_bus_read32(&emu, 0xFF010008u + s * 0x200u) == 0u); /* no invented cards */

    const uint64_t t = 1798450000ull * 1000000000ull;
    assert(load_win311_stub(&emu, t));
    uint64_t lo = jes68k_bus_read32(&emu, 0xFF006000u); /* Windows reads its date from the first clock */
    uint64_t now = ((uint64_t)jes68k_bus_read32(&emu, 0xFF006004u) << 32) | lo;
    assert(now >= t && now < t + 1000000000ull);
    jes68k_emu_destroy(&emu);
    printf("  [PASS] Graphics screen and input queue at 0xFF00A000 as in the FPGA, clock set to today\n");
}

static void test_double_speed_keeps_the_clock_right(void) {
    static jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(load_win311_stub(&emu, 0u));
    memcpy(emu.ram + 0x4000u, "\x60\xFE", 2u);         /* bra.s to itself: always busy */
    assert(emu.cpu_mult == 1u);                       /* 25 MHz, like the board */
    for (int f = 0; f < 60; f++) jes68k_emu_step_frame(&emu);
    const uint64_t c1 = emu.total_cycles, t1 = emu.rtc_ns;
    assert(t1 > 990000000ull && t1 < 1010000000ull);  /* one second */
    emu.cpu_mult = 2u;
    for (int f = 0; f < 60; f++) jes68k_emu_step_frame(&emu);
    const uint64_t c2 = emu.total_cycles - c1, t2 = emu.rtc_ns - t1;
    assert(c2 > c1 * 199u / 100u && c2 < c1 * 201u / 100u); /* twice the work ... */
    assert(t2 > 990000000ull && t2 < 1010000000ull);        /* ... in the same second */
    jes68k_emu_reset(&emu);
    assert(emu.cpu_mult == 1u);
    jes68k_emu_destroy(&emu);
    printf("  [PASS] Double speed: twice the 68030 cycles per second, clock unchanged\n");
}

static void test_graphics_screen_shows_memory(void) {
    static jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(load_win311_stub(&emu, 0u));
    jes68k_emu_step_frame(&emu);
    assert(emu.vt.fb_rgba[200u * 640u + 200u] == 0xFF17100Cu); /* text console until graphics are on */

    const uint32_t a = 0x07E00000u, b = 0x00600000u;           /* one picture above 64 MB, one below */
    jes68k_bus_write32(&emu, a + (7u * 640u + 5u) * 4u, 0x00112233u);
    jes68k_bus_write32(&emu, a + (479u * 640u + 639u) * 4u, 0x00FF8001u);
    jes68k_bus_write32(&emu, b, 0xFF0A0B0Cu);                   /* the top byte is not shown */
    jes68k_bus_write32(&emu, FB_REG(0x08u), a + 0x7Fu);
    assert(jes68k_bus_read32(&emu, FB_REG(0x08u)) == a);        /* multiples of 128 */
    jes68k_bus_write32(&emu, FB_REG(0x04u), 0xFFFFFFFFu);
    assert(jes68k_bus_read32(&emu, FB_REG(0x04u)) == 1u);
    const uint32_t f0 = jes68k_bus_read32(&emu, FB_REG(0x10u)) >> 16;
    jes68k_emu_step_frame(&emu);
    assert(emu.vt.fb_rgba[7u * 640u + 5u] == 0xFF332211u);     /* red 11, green 22, blue 33 */
    assert(emu.vt.fb_rgba[7u * 640u + 6u] == 0xFF000000u);
    assert(emu.vt.fb_rgba[479u * 640u + 639u] == 0xFF0180FFu);
    assert(((jes68k_bus_read32(&emu, FB_REG(0x10u)) >> 16) - f0 & 0xFFFFu) == 1u);
    jes68k_bus_write32(&emu, FB_REG(0x08u), b);
    jes68k_emu_step_frame(&emu);
    assert(emu.vt.fb_rgba[0] == 0xFF0C0B0Au);

    jes68k_bus_write32(&emu, FB_REG(0x08u), 0x07FFFF80u);       /* a picture that runs past the end of memory */
    jes68k_emu_step_frame(&emu);
    jes68k_bus_write8(&emu, FB_REG(0x07u), 0u);                 /* only whole words count */
    assert(jes68k_bus_read32(&emu, FB_REG(0x04u)) == 1u);
    jes68k_emu_reset(&emu);
    assert(jes68k_bus_read32(&emu, FB_REG(0x04u)) == 0u);
    jes68k_emu_destroy(&emu);
    printf("  [PASS] Graphics screen: 640x480 picture straight from memory, also above 64 MB\n");
}

static uint32_t next_event(jes68k_emu_t *emu) {
    uint32_t e = jes68k_bus_read32(emu, FB_REG(0x28u));
    jes68k_bus_write32(emu, FB_REG(0x28u), 0u);
    return e;
}

/* What a driver makes of the events: a pointer that starts in the middle and stops at the edges */
typedef struct { int x, y; uint32_t buttons, down_x, up_x; } pointer_t;
static void follow(jes68k_emu_t *emu, pointer_t *p) {
    for (uint32_t e; (e = next_event(emu)) != 0xFFFFFFFFu; ) {
        int v = (int16_t)(e & 0xFFFFu);
        if ((e >> 16) == 0x2000u) { p->x += v; if (p->x < 0) p->x = 0; if (p->x > 639) p->x = 639; }
        if ((e >> 16) == 0x2001u) { p->y += v; if (p->y < 0) p->y = 0; if (p->y > 479) p->y = 479; }
        if ((e >> 16) == 0x1110u) { p->buttons = (uint32_t)v; if (v) p->down_x = (uint32_t)p->x; else p->up_x = (uint32_t)p->x; }
    }
}

static void test_keyboard_and_mouse_queue(void) {
    static jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(load_win311_stub(&emu, 0u));
    jes68k_input_key(&emu, 30u, true);
    jes68k_input_key(&emu, 30u, false);
    assert(jes68k_bus_read32(&emu, FB_REG(0x24u)) == 4u);
    assert(jes68k_bus_read32(&emu, FB_REG(0x28u)) == 0x101E0001u); /* reading removes nothing */
    assert(next_event(&emu) == 0x101E0001u && next_event(&emu) == 0u);
    assert(next_event(&emu) == 0x101E0000u && next_event(&emu) == 0u);
    assert(next_event(&emu) == 0xFFFFFFFFu && jes68k_bus_read32(&emu, FB_REG(0x24u)) == 0u);

    /* The browser knows where the pointer is; a mouse only tells how far it moved */
    jes68k_input_pointer(&emu, 10, 10, 0u);              /* before the driver starts */
    jes68k_bus_write32(&emu, FB_REG(0x24u), 0u);         /* the driver empties the queue: pointer in the middle */
    jes68k_emu_step_frame(&emu);
    pointer_t p = { 320, 240, 0u, 0u, 0u };
    follow(&emu, &p);
    assert(p.x == 10 && p.y == 10);
    jes68k_input_pointer(&emu, 639, 479, 0u);
    jes68k_input_pointer(&emu, 5000, -5000, 1u);
    follow(&emu, &p);
    assert(p.x == 639 && p.y == 0 && p.buttons == 1u);

    /* Windows is busy while the pointer moves: a click keeps its place, the last position arrives */
    for (int x = 638; x > 400; x--) jes68k_input_pointer(&emu, x, 100, 1u);
    jes68k_input_pointer(&emu, 400, 100, 0u);
    for (int x = 399; x > 200; x--) jes68k_input_pointer(&emu, x, 100, 0u);
    assert((jes68k_bus_read32(&emu, FB_REG(0x24u)) & 0x7FFFFFFFu) < 511u);
    follow(&emu, &p);
    for (int f = 0; f < 4; f++) { jes68k_emu_step_frame(&emu); follow(&emu, &p); }
    assert(p.up_x == 400u && p.buttons == 0u && p.x == 201 && p.y == 100);
    assert((jes68k_bus_read32(&emu, FB_REG(0x24u)) >> 31) == 0u);

    /* The queue itself: movement fills three quarters, keys go on until it is full */
    for (int i = 0; i < 200; i++) { jes68k_input_event(&emu, 0x20000001u); jes68k_input_event(&emu, 0x20010001u); jes68k_input_event(&emu, 0u); }
    assert(jes68k_bus_read32(&emu, FB_REG(0x24u)) == 384u);
    for (uint32_t i = 0u; i < 200u; i++) jes68k_input_event(&emu, 0x10010000u + i);
    assert(jes68k_bus_read32(&emu, FB_REG(0x24u)) == (0x80000000u | 511u));
    jes68k_bus_write32(&emu, FB_REG(0x24u), 0u);
    assert(jes68k_bus_read32(&emu, FB_REG(0x24u)) == 0u);
    jes68k_input_key(&emu, 30u, true);
    jes68k_emu_reset(&emu);
    assert(jes68k_bus_read32(&emu, FB_REG(0x24u)) == 0u);
    jes68k_emu_destroy(&emu);
    printf("  [PASS] Keyboard and mouse queue: order, busy program, full queue, reset\n");
}

/* 6. Sega Genesis / Mega Drive MC68000 + VDP + 3/6-Button Joypad + PSG/YM2612 Audio + SMD loader! */
static void test_sega_genesis_core(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(jes68k_emu_boot_genesis_demo(&emu));
    assert(emu.mode == JES68K_EMU_MODE_GENESIS);
    assert(strstr(emu.gen.cart_title, "JES-68K GENESIS DEMO") != NULL);

    /* Run 4 frames: VDP initializes H40 320x224, draws checkerboard + HUD + sprite, VBlank fires */
    for (int f = 0; f < 4; f++) jes68k_emu_step_frame(&emu);
    assert(emu.gen.vdp.frame_cnt == 4u);
    assert(emu.gen.vdp.reg[12] == 0x81u); /* H40 320x224 */
    assert((emu.gen.vdp.reg[1] & 0x60u) == 0x60u); /* Display ON + VInt ON */
    assert(emu.irqs_taken >= 3u);
    /* The real FM chip shares its reset with the Z80 and ignores everything until that is released */
    assert(emu.gen.z80_reset_n && emu.gen.z80_busreq);
    /* Verify initial sprite coords in WRAM ($FF0010=152, $FF0012=104) */
    uint16_t sx0 = jes68k_genesis_read16(&emu.gen, 0xFF0010u);
    uint16_t sy0 = jes68k_genesis_read16(&emu.gen, 0xFF0012u);
    assert(sx0 == 152u && sy0 == 104u);

    /* Verify non-uniform crisp RGBA pixels rendered to 640x480 framebuffer (rainbow + checkerboard) */
    uint32_t uniq_sample = 0u;
    uint32_t first_px = emu.vt.fb_rgba[16u * 640u];
    for (uint32_t y = 16u; y < 464u; y += 8u) {
        for (uint32_t x = 0u; x < 640u; x += 8u) {
            if (emu.vt.fb_rgba[y * 640u + x] != first_px) uniq_sample++;
        }
    }
    assert(uniq_sample > 200u);

    /* Hold D-Pad RIGHT + Button A for 5 frames -> sprite moves +10 px right & PSG+YM2612 play! */
    float al[4096], ar[4096];
    (void)jes68k_emu_drain_audio_f32(&emu, al, ar, 4096u); /* Flush initial silent frames */
    jes68k_genesis_set_pad(&emu.gen, 0, JES68K_PAD_RIGHT | JES68K_PAD_A);
    for (int f = 0; f < 5; f++) jes68k_emu_step_frame(&emu);
    uint16_t sx1 = jes68k_genesis_read16(&emu.gen, 0xFF0010u);
    assert(sx1 > sx0);
    assert(emu.gen.psg.writes >= 3u);
    assert(emu.gen.ym.writes >= 20u);

    /* Drain stereo 44.1 kHz audio ring buffer & confirm non-zero live PSG+FM waveform! */
    uint32_t af = jes68k_emu_drain_audio_f32(&emu, al, ar, 4096u);
    assert(af > 0u);
    float peak = 0.0f;
    for (uint32_t i = 0u; i < af; i++) {
        float v = al[i] < 0.0f ? -al[i] : al[i];
        if (v > peak) peak = v;
    }
    assert(peak > 0.02f);

    /* Verify real C11 Z80 CPU core: VBlank IM1 IRQ, 68k bank window ($6000), YM2612 Timer A & PSG writes! */
    {
        jes68k_genesis_write16(&emu.gen, 0xA11100u, 0x0100u); /* BUSREQ = 1 */
        jes68k_genesis_write16(&emu.gen, 0xA11200u, 0x0000u); /* RESET  = 0 */
        /* Tiny Z80 driver:
         *   0x0000: DI; IM 1; LD SP, 0x1FF0
         *           LD A, 0x27; LD (0x4000), A; LD A, 0x05; LD (0x4001), A  (Start YM2612 Timer A)
         *           LD A, 0x90; LD (0x7F11), A                              (PSG Ch0 full volume)
         *           LD HL, 0x6000; LD B, 9; XOR A; bank_loop: LD (HL), A; DJNZ bank_loop (Bank=0 -> ROM 0x0000)
         *           LD A, (0x8100); LD (0x1800), A                          (Read ROM[0x100]='S' into Z80 RAM 0x1800!)
         *           EI; loop: HALT; JR loop
         *   0x0038: LD HL, 0x1801; INC (HL); EI; RETI                       (Count VBlank Z80 IRQs!)
         */
        static const uint8_t z80_prog[] = {
            0xF3, 0xED, 0x56, 0x31, 0xF0, 0x1F,
            0x3E, 0x27, 0x32, 0x00, 0x40, 0x3E, 0x05, 0x32, 0x01, 0x40,
            0x3E, 0x90, 0x32, 0x11, 0x7F,
            0x21, 0x00, 0x60, 0x06, 0x09, 0xAF, 0x77, 0x10, 0xFD,
            0x3A, 0x00, 0x81, 0x32, 0x00, 0x18,
            0xFB, 0x76, 0x18, 0xFD
        };
        static const uint8_t z80_isr[] = {
            0x21, 0x01, 0x18, 0x34, 0xFB, 0xED, 0x4D
        };
        for (size_t i = 0; i < sizeof(z80_prog); i++) emu.gen.z80_ram[i] = z80_prog[i];
        for (size_t i = 0; i < sizeof(z80_isr); i++)  emu.gen.z80_ram[0x38u + i] = z80_isr[i];
        emu.gen.z80_ram[0x1800u] = 0u;
        emu.gen.z80_ram[0x1801u] = 0u;
        jes68k_genesis_write16(&emu.gen, 0xA11200u, 0x0100u); /* Release Z80 RESET */
        jes68k_genesis_write16(&emu.gen, 0xA11100u, 0x0000u); /* Release Z80 BUSREQ -> Z80 runs! */
        for (int f = 0; f < 4; f++) jes68k_emu_step_frame(&emu);
        assert(emu.gen.z80.total_cycles > 100000ull);
        assert(emu.gen.z80_ram[0x1800u] == 'S');      /* Z80 banked ROM read @ 0x8100 -> ROM[0x100] = 'S'! */
        assert(emu.gen.z80_ram[0x1801u] >= 3u);       /* VBlank Z80 IM1 IRQ fired every frame! */
        assert((jes68k_ym2612_read_status(&emu.gen.ym) & 0x01u) != 0u); /* YM2612 Timer A overflow flag set! */
        assert((emu.led_mask & 0x04u) != 0u);         /* Live Z80 front-panel LED lit! */
    }

    /* Verify .smd (Super Magic Drive) 16 KB odd/even deinterleaving loader */
    uint8_t *smd = (uint8_t *)calloc(1u, 512u + 16384u);
    assert(smd != NULL);
    smd[8] = 0xAAu; smd[9] = 0xBBu;
    smd[512u + 0x80u] = 'E';           /* Odd byte @ 0x101 */
    smd[512u + 8192u + 0x80u] = 'S';   /* Even byte @ 0x100 */
    assert(jes68k_genesis_load_rom(&emu.gen, smd, 512u + 16384u));
    assert(emu.gen.rom[0x100u] == 'S' && emu.gen.rom[0x101u] == 'E');
    free(smd);

    jes68k_emu_destroy(&emu);
    printf("  [PASS] Sega Genesis MC68000 + Z80 + VDP H40/S&H + Joypad + PSG + YM2612 Timers + SMD verified\n");
}

/* 7. Classic Macintosh IIci / System 7 MC68030 + RBV 640x480 + VIA1/ADB + NCR5380 SCSI + ASC! */
static void test_mac_iici_core(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(jes68k_emu_boot_mac_selftest(&emu));
    assert(emu.mode == JES68K_EMU_MODE_MAC_II);
    assert(emu.mac.rom_loaded && emu.mac.rom_overlay);
    assert(emu.mac.rom_size == 65536u && memcmp(emu.mac.rom + 0x10, "JES-68K!", 8u) == 0); /* the board's loader knows our ROM by it */

    /* Run 16 frames (~0.26s): ROM paints 640x480 Desktop + Finder window, runs SCSI INQUIRY, chimes ASC, enables VBL */
    for (int f = 0; f < 16; f++) jes68k_emu_step_frame(&emu);
    assert(!emu.mac.rom_overlay);
    assert(m68k_get_reg(NULL, M68K_REG_VBR) == 0x00100000u);
    assert(emu.mac.rbv.mon_p == 0x33u); /* 13" RGB 640x480 8-bit */
    assert(emu.irqs_taken >= 3u);

    /* Verify NCR5380 SCSI INQUIRY executed by native 68030 ROM & returned Quantum Fireball JES-68K! */
    assert(emu.mac.scsi.cmds_executed >= 1u);
    assert(memcmp(emu.ram + 0x00100908u, "QUANTUM FIREBALL JES-68K", 24u) == 0);

    /* Verify RBV + Ariel CLUT rendered Classic White Menu Bar + Black Divider + Apple Green Rainbow Stripe */
    assert(emu.vt.fb_rgba[0u * 640u + 0u]   == 0xFFFFFFFFu); /* Menu bar pure white */
    assert(emu.vt.fb_rgba[20u * 640u + 0u]  == 0xFF141212u); /* Menu bar 1px crisp black divider */
    assert(emu.vt.fb_rgba[4u * 640u + 14u]  == 0xFF46BB61u); /* Apple Rainbow Green #61BB46 */

    /* Verify ASC Apple Sound Chip generated non-zero stereo chime audio */
    float al[1024], ar[1024];
    uint32_t af = jes68k_emu_drain_audio_f32(&emu, al, ar, 1024u);
    assert(af > 0u);
    float peak = 0.0f;
    for (uint32_t i = 0u; i < af; i++) {
        float v = al[i] < 0.0f ? -al[i] : al[i];
        if (v > peak) peak = v;
    }
    assert(peak > 0.02f);

    /* Move ADB Mouse (+20, -15) & press authentic Apple ADB keycode 0x26 ('J') -> verify cursor & text! */
    jes68k_mac_adb_mouse(&emu.mac, 20, -15, 0);
    jes68k_mac_adb_key(&emu.mac, 0x26u, true); /* Apple ADB 0x26 = 'J' */
    for (int f = 0; f < 4; f++) jes68k_emu_step_frame(&emu);
    uint16_t mx = jes68k_mac_read16(&emu, 0x00100804u);
    uint16_t my = jes68k_mac_read16(&emu, 0x00100806u);
    assert(mx == 340u && my == 225u);
    assert(emu.ram[0x00100820u] == 'J');
    /* On the board a key comes at any time, also just before the keyboard chip asks by itself (60 times a second, while the
     * bus is idle). What it has asked for must not get lost */
    jes68k_mac_adb_key(&emu.mac, 0x26u, false);
    for (int f = 0; f < 4; f++) jes68k_emu_step_frame(&emu);
    jes68k_mac_adb_key(&emu.mac, 0x28u, true); /* 'K' */
    jes68k_mac_vbl_tick(&emu.mac);
    for (int f = 0; f < 4; f++) jes68k_emu_step_frame(&emu);
    assert(emu.ram[0x00100820u] == 'K');
    jes68k_mac_adb_mouse(&emu.mac, 7, 0, -1);
    jes68k_mac_vbl_tick(&emu.mac);
    for (int f = 0; f < 4; f++) jes68k_emu_step_frame(&emu);
    assert(jes68k_mac_read16(&emu, 0x00100804u) == mx + 7u);

    /* Verify NCR5380 SCSI READ(10) sector 0 from our shared 512 MB sparse disk ("JES68K-SDHC-512M") */
    jes68k_mac_write8(&emu, 0x50010000u, 0x01u); /* Target ID 0 */
    jes68k_mac_write8(&emu, 0x50010010u, 0x05u); /* Assert SEL */
    jes68k_mac_write8(&emu, 0x50010010u, 0x01u); /* Deassert SEL -> COMMAND phase */
    const uint8_t read10[10] = { 0x28, 0, 0, 0, 0, 0, 0, 0, 1, 0 };
    for (int i = 0; i < 10; i++) jes68k_mac_write8(&emu, 0x50006000u, read10[i]);
    uint8_t sec0[512];
    for (int i = 0; i < 512; i++) sec0[i] = jes68k_mac_read8(&emu, 0x50006000u);
    assert(jes68k_mac_read8(&emu, 0x50006000u) == 0x00u); /* Status GOOD */
    assert(jes68k_mac_read8(&emu, 0x50006000u) == 0x00u); /* Message COMPLETE */
    assert(memcmp(sec0, "JES68K-SDHC-512M", 16u) == 0);
    assert(emu.mac.scsi.sectors_read == 1u);

    /* 300 sectors in one command are 150 KB, written and read back; and an INQUIRY for the first 8 bytes only */
#define MAC_SCSI_CDB(...) do { static const uint8_t cdb[] = { __VA_ARGS__ }; \
        jes68k_mac_write8(&emu, 0x50010000u, 0x01u); jes68k_mac_write8(&emu, 0x50010010u, 0x05u); jes68k_mac_write8(&emu, 0x50010010u, 0x00u); \
        for (uint32_t i = 0u; i < sizeof(cdb); i++) jes68k_mac_write8(&emu, 0x50006000u, cdb[i]); } while (0)
#define MAC_SCSI_END() do { assert(((jes68k_mac_read8(&emu, 0x50010040u) >> 2) & 7u) == 3u); assert(jes68k_mac_read8(&emu, 0x50006000u) == 0u); (void)jes68k_mac_read8(&emu, 0x50006000u); } while (0)
    MAC_SCSI_CDB(0x2Au, 0u, 0u, 0u, 0x10u, 0u, 0u, 300u >> 8, 300u & 255u, 0u);
    for (uint32_t i = 0u; i < 300u * 512u; i++) jes68k_mac_write8(&emu, 0x50006000u, (uint8_t)(i * 7u + i / 512u));
    MAC_SCSI_END();
    MAC_SCSI_CDB(0x28u, 0u, 0u, 0u, 0x10u, 0u, 0u, 300u >> 8, 300u & 255u, 0u);
    for (uint32_t i = 0u; i < 300u * 512u; i++) assert(jes68k_mac_read8(&emu, 0x50006000u) == (uint8_t)(i * 7u + i / 512u));
    MAC_SCSI_END();
    /* A bus reset in the middle of a transfer: nothing of it is left for the next command */
    MAC_SCSI_CDB(0x28u, 0u, 0u, 0u, 0x10u, 0u, 0u, 300u >> 8, 300u & 255u, 0u);
    (void)jes68k_mac_read8(&emu, 0x50006000u);
    jes68k_mac_write8(&emu, 0x50010010u, 0x85u); jes68k_mac_write8(&emu, 0x50010000u, 0x01u); /* while the reset lasts, nobody answers a selection */
    assert(!(jes68k_mac_read8(&emu, 0x50010040u) & 0x40u));
    jes68k_mac_write8(&emu, 0x50010010u, 0x00u);
    MAC_SCSI_CDB(0x12u, 0u, 0u, 0u, 8u, 0u);
    for (uint32_t i = 0u; i < 8u; i++) assert(jes68k_mac_read8(&emu, 0x50006000u) == (uint8_t)"\0\0\1\1\37\0\0\0"[i]);
    MAC_SCSI_END();

    /* The sound chip's buffers: System 7 writes until the right one is full (bit 3) and goes on when an interrupt says that
       they are half empty. Without those two, only the first 46 ms of every sound can be heard. */
    jes68k_mac_write8(&emu, 0x50014801u, 0u); jes68k_mac_write8(&emu, 0x50014803u, 0x80u); jes68k_mac_write8(&emu, 0x50014803u, 0u);
    jes68k_mac_write8(&emu, 0x50014801u, 1u); jes68k_mac_write8(&emu, 0x50014806u, 0x60u);
    jes68k_mac_write8(&emu, 0x50026003u, 0x7Fu);
    assert(jes68k_mac_read8(&emu, 0x50014804u) == 0x05u);
    for (int i = 0; i < 1024; i++) {
        assert((jes68k_mac_read8(&emu, 0x50014804u) & 0x0Au) == 0u);
        jes68k_mac_write8(&emu, 0x50014400u, 0xFFu); jes68k_mac_write8(&emu, 0x50014000u, 0x00u);
    }
    assert(jes68k_mac_read8(&emu, 0x50014804u) == 0x0Au);
    for (int i = 0; i < 512; i++) jes68k_mac_asc_step(&emu.mac);
    assert(jes68k_mac_read8(&emu, 0x50014804u) == 0x00u && !(jes68k_mac_read8(&emu, 0x50026003u) & 0x10u));
    jes68k_mac_asc_step(&emu.mac);
    assert(jes68k_mac_read8(&emu, 0x50014804u) == 0x05u && (jes68k_mac_read8(&emu, 0x50026003u) & 0x10u));
    jes68k_mac_write8(&emu, 0x50026003u, 0x10u);
    /* Volume 3 of 7, and the two sides */
    float snd_l[4096], snd_r[4096]; (void)jes68k_mac_drain_audio_f32(&emu.mac, snd_l, snd_r, 4096u);
    jes68k_mac_tick_audio(&emu.mac, 100u); assert(jes68k_mac_drain_audio_f32(&emu.mac, snd_l, snd_r, 4096u) == 100u);
    assert(snd_r[99] == 12573.0f / 32768.0f && snd_l[99] == -12672.0f / 32768.0f);
    jes68k_mac_write8(&emu, 0x50014806u, 0x00u); jes68k_mac_tick_audio(&emu.mac, 10u); (void)jes68k_mac_drain_audio_f32(&emu.mac, snd_l, snd_r, 4096u);
    assert(snd_r[9] == 0.0f && snd_l[9] == 0.0f);
    /* And one more when the last sample has been played: that is how the end of a sound is noticed */
    assert(!(jes68k_mac_read8(&emu, 0x50026003u) & 0x10u));
    for (int i = 0; i < 1000; i++) jes68k_mac_asc_step(&emu.mac);
    assert(jes68k_mac_read8(&emu, 0x50026003u) & 0x10u);
    jes68k_mac_write8(&emu, 0x50026003u, 0x10u); jes68k_mac_asc_step(&emu.mac); assert(!(jes68k_mac_read8(&emu, 0x50026003u) & 0x10u));

    /* Our disk driver. The Finder asks it for the disk's picture (control codes 21 and 22): without one, every disk that has
       no picture of its own looks like a document */
    const uint32_t drv = 0x00120000u, pb = 0x00130000u, back = 0x00131000u;
    for (uint32_t i = 0u; i < sizeof(JES68K_MAC_SCSI_DRV); i++) jes68k_mac_write8(&emu, drv + i, JES68K_MAC_SCSI_DRV[i]);
    uint32_t hdr = 0u;
    while (memcmp(JES68K_MAC_SCSI_DRV + hdr + 18u, "\013.JES68KSCSI", 12u)) hdr++;
    for (uint16_t code = 21u; code <= 22u; code++) {
        for (uint32_t i = 0u; i < 64u; i += 4u) jes68k_mac_write32(&emu, pb + i, 0u);
        jes68k_mac_write16(&emu, pb + 0x06u, 0xA204u); /* _Control, immediate */
        jes68k_mac_write16(&emu, pb + 0x1Au, code);
        jes68k_mac_write16(&emu, back, 0x60FEu);
        jes68k_mac_write32(&emu, 0x00138000u, back);
        m68k_set_reg(M68K_REG_SR, 0x2700u); m68k_set_reg(M68K_REG_SP, 0x00138000u);
        m68k_set_reg(M68K_REG_A0, pb); m68k_set_reg(M68K_REG_A1, 0x00132000u); m68k_set_reg(M68K_REG_A2, 0x12345678u);
        m68k_set_reg(M68K_REG_PC, drv + hdr + jes68k_mac_read16(&emu, drv + hdr + 12u));
        m68k_execute(2000);
        assert(m68k_get_reg(NULL, M68K_REG_PC) == back && m68k_get_reg(NULL, M68K_REG_A1) == 0x00132000u && m68k_get_reg(NULL, M68K_REG_A2) == 0x12345678u);
        assert(jes68k_mac_read16(&emu, pb + 0x10u) == 0u);
        const uint32_t icon = jes68k_mac_read32(&emu, pb + 0x1Cu);
        assert(icon >= drv && icon + 257u <= drv + sizeof(JES68K_MAC_SCSI_DRV));
        uint32_t drawn = 0u;
        for (uint32_t i = 0u; i < 128u; i += 4u) { /* a picture, its mask, and where the disk is */
            const uint32_t line = jes68k_mac_read32(&emu, icon + i);
            drawn |= line; assert((line & ~jes68k_mac_read32(&emu, icon + 128u + i)) == 0u);
        }
        assert(drawn && jes68k_mac_read8(&emu, icon + 256u) && icon + 257u + jes68k_mac_read8(&emu, icon + 256u) <= drv + sizeof(JES68K_MAC_SCSI_DRV));
    }

    jes68k_emu_destroy(&emu);
    printf("  [PASS] Classic Mac IIci MC68030 + RBV 640x480 CLUT + VIA1/ADB + NCR5380 SCSI + ASC verified\n");
}

/* The timers of the VIA as in the 6522's data sheet: a count of N takes N + 2 clocks, in both timers, and timer 1 repeats at
   that rate. Both counters go on below zero, however large the steps are in which time passes. */
static uint8_t mac_clock_chip_read(jes68k_emu_t *emu, uint8_t cmd) {
    const uint32_t orb = 0x50000000u, ddrb = 0x50000400u;
    uint8_t v = 0u;
    jes68k_mac_write8(emu, ddrb, 0x37u);
    jes68k_mac_write8(emu, orb, 0x34u);                                   /* deselected */
    for (int i = 7; i >= 0; i--) {
        const uint8_t d = (uint8_t)(0x30u | ((cmd >> i) & 1u));
        jes68k_mac_write8(emu, orb, d);
        jes68k_mac_write8(emu, orb, d | 2u);
    }
    jes68k_mac_write8(emu, ddrb, 0x36u);
    for (int i = 0; i < 8; i++) {
        jes68k_mac_write8(emu, orb, 0x30u);
        jes68k_mac_write8(emu, orb, 0x32u);
        v = (uint8_t)((v << 1) | (jes68k_mac_read8(emu, orb) & 1u));
    }
    jes68k_mac_write8(emu, orb, 0x34u);
    return v;
}

/* The ROM reads the seconds twice and believes them only if both readings agree: once with 0x9D..0x91, once with
 * 0x8D..0x81. Bit 4 of the command means nothing to the chip. */
static void test_mac_clock_answers_both_readings(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(jes68k_emu_boot_mac_selftest(&emu));
    emu.mac.rtc.seconds = 0xE74E75B2u;
    for (uint32_t i = 0u; i < 4u; i++) {
        const uint8_t want = (uint8_t)(0xE74E75B2u >> (8u * i));
        assert(mac_clock_chip_read(&emu, (uint8_t)(0x81u + 4u * i)) == want);
        assert(mac_clock_chip_read(&emu, (uint8_t)(0x91u + 4u * i)) == want);
    }
    jes68k_emu_destroy(&emu);
    printf("  [PASS] Mac clock chip: both ways to read the seconds agree\n");
}

/* 2027-01-02 03:04:05 UTC, seen from a place seven hours behind: 2027-01-01 20:04:05 there. */
static uint64_t visitors_clock(int32_t *utc_offset_sec) {
    *utc_offset_sec = -7 * 3600;
    return 1798859045ull;
}

static void bcd_clock(const uint8_t got[7], uint8_t year) {     /* seconds, minutes, hours, day of the week, day, month, year */
    const uint8_t want[7] = { 0x05u, 0x04u, 0x03u, 7u, 0x02u, 0x01u, year };
    for (int i = 0; i < 7; i++) assert(got[i] == want[i]);
}

static void test_every_clock_starts_with_the_visitors_date(void) {
    jes68k_emu_t emu;
    uint8_t b[13];
    assert(jes68k_emu_init(&emu));
    jes68k_host_clock = visitors_clock;

    jes68k_emu_reset(&emu);                                         /* Linux, NetBSD: UTC */
    const uint32_t lo = jes68k_bus_read32(&emu, 0xFF007000u), hi = jes68k_bus_read32(&emu, 0xFF007004u);
    assert((((uint64_t)hi << 32) | lo) / 1000000000ull == 1798859045ull);

    jes68k_mvme147_reset(&emu);                                     /* OpenBSD: UTC */
    for (uint32_t i = 0u; i < 7u; i++) b[i] = jes68k_mvme147_read8(&emu, 0xFFFE07F9u + i);
    bcd_clock(b, 0x27u);
    emu.mvme.active = false;

    jes68k_sun3x_reset(&emu);                                       /* SunOS: UTC, years since 1968 */
    for (uint32_t i = 0u; i < 7u; i++) b[i] = jes68k_sun3x_read8(&emu, 0x640007F9u + i);
    bcd_clock(b, 0x59u);
    emu.sun3x.active = false;

    jes68k_amiga_reset(&emu);                                       /* Amiga: local time, one digit per register */
    static const uint8_t amiga[13] = { 5, 0, 4, 0, 0, 2, 5, 1, 0, 1, 0, 7, 2 };
    for (uint32_t i = 0u; i < 13u; i++) assert(jes68k_amiga_read8(&emu, 0x00DC0003u + 4u * i) == amiga[i]);

    jes68k_mac_reset(&emu.mac);                                     /* Mac: local time since 1904 */
    assert(emu.mac.rtc.seconds == 1798859045u - 7u * 3600u + 2082844800u);

    jes68k_host_clock = NULL;                                       /* without a visitor the date is fixed */
    jes68k_mac_reset(&emu.mac);
    assert(emu.mac.rtc.seconds == 3880678800u);
    jes68k_emu_destroy(&emu);
    printf("  [PASS] Every clock starts with the visitor's date: UTC or local time, as each system expects\n");
}

static void test_mac_via_timers(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(jes68k_emu_boot_mac_selftest(&emu));
    for (uint32_t step = 1u; step <= 7u; step += 3u) {
        for (uint32_t reg = 5u; reg <= 9u; reg += 4u) {
            const uint8_t flag = reg == 5u ? 0x40u : 0x20u;
            jes68k_mac_write8(&emu, 0x50001600u, 0x40u);                  /* timer 1 repeats, timer 2 cannot */
            jes68k_mac_write8(&emu, 0x50000000u + ((reg - 1u) << 9), 100u);
            jes68k_mac_write8(&emu, 0x50000000u + (reg << 9), 0u);
            uint32_t t = 0u, seen = 0u, at[4] = { 0u };
            while (t < 500u) {
                emu.mac.chunk_start_cycles = emu.total_cycles;
                jes68k_mac_tick_cycles(&emu.mac, 32u * step);
                emu.total_cycles += 32u * step;
                t += step;
                if (jes68k_mac_read8(&emu, 0x50001A00u) & flag) {
                    if (seen < 4u) at[seen] = t;
                    seen++;
                    jes68k_mac_write8(&emu, 0x50001A00u, flag);
                }
            }
            for (uint32_t i = 0u; i < (reg == 5u ? 4u : 1u); i++) assert(at[i] >= 102u * (i + 1u) && at[i] < 102u * (i + 1u) + step);
            assert(seen == (reg == 5u ? 4u : 1u));
            if (reg == 9u) {                                             /* one clock to load, then down */
                const uint32_t c = jes68k_mac_read8(&emu, 0x50001000u) | (uint32_t)jes68k_mac_read8(&emu, 0x50001200u) << 8;
                assert(c == ((101u - t) & 0xFFFFu));
            }
        }
    }
    jes68k_emu_destroy(&emu);
    printf("  [PASS] Mac VIA timers count N + 2 clocks as the 6522 does\n");
}

/* What the Mac's ROM does with the desktop bus, through the VIA's registers. Returns the number of bytes in the packet. */
static int adb_packet(jes68k_emu_t *emu, uint8_t *buf) {
    int n = 0;
    for (int state = 1; n < 8; state ^= 3) {
        jes68k_mac_write8(emu, 0x50000000u, (uint8_t)(0x8Fu | (state << 4)));
        jes68k_mac_tick_cycles(&emu->mac, 4000u);
        assert(jes68k_mac_read8(emu, 0x50001A00u) & 0x04u);
        if (!(jes68k_mac_read8(emu, 0x50000000u) & 0x08u)) break;         /* nothing more */
        buf[n++] = jes68k_mac_read8(emu, 0x50001400u);
    }
    (void)jes68k_mac_read8(emu, 0x50001400u);
    jes68k_mac_write8(emu, 0x50000000u, 0xBFu);
    return n;
}

static int adb_talk(jes68k_emu_t *emu, uint8_t cmd, uint8_t *buf) {
    jes68k_mac_write8(emu, 0x50001400u, cmd);
    jes68k_mac_write8(emu, 0x50000000u, 0x8Fu);
    jes68k_mac_tick_cycles(&emu->mac, 4000u);
    (void)jes68k_mac_read8(emu, 0x50001400u);
    return adb_packet(emu, buf);
}

/* While nothing happens, the desktop bus asks the device again that the Mac asked last. The Mac takes the answer for that
   device's: when another one has something to say, the packet stays empty, and the Mac asks around by itself. */
static void test_mac_adb_who_is_polled(void) {
    jes68k_emu_t emu;
    uint8_t b[8] = { 0 };
    assert(jes68k_emu_init(&emu));
    assert(jes68k_emu_boot_mac_selftest(&emu));
    jes68k_mac_write8(&emu, 0x50000400u, 0x37u);                          /* direction of the port, as the ROM sets it */
    jes68k_mac_write8(&emu, 0x50000000u, 0xBFu);

    assert(adb_talk(&emu, 0x2Cu, b) == 0);                               /* the keyboard: nothing */
    jes68k_mac_adb_mouse(&emu.mac, 5, 3, -1);
    jes68k_mac_vbl_tick(&emu.mac);
    assert(jes68k_mac_read8(&emu, 0x50001A00u) & 0x04u);
    assert(adb_packet(&emu, b) == 0);                                    /* the mouse must not speak for the keyboard */
    assert(adb_talk(&emu, 0x3Cu, b) == 2 && b[0] == 0x83u && b[1] == 0x85u);

    jes68k_mac_adb_mouse(&emu.mac, 4, 0, -1);                             /* now the mouse is the one that is asked */
    jes68k_mac_vbl_tick(&emu.mac);
    assert(adb_packet(&emu, b) == 2 && b[0] == 0x80u && b[1] == 0x84u);

    jes68k_mac_adb_key(&emu.mac, 0x00u, true);
    jes68k_mac_vbl_tick(&emu.mac);
    assert(adb_packet(&emu, b) == 0);
    assert(adb_talk(&emu, 0x2Cu, b) == 2 && b[0] == 0x00u && b[1] == 0xFFu);
    jes68k_mac_adb_key(&emu.mac, 0x00u, false);
    jes68k_mac_vbl_tick(&emu.mac);
    assert(adb_packet(&emu, b) == 2 && b[0] == 0x80u && b[1] == 0xFFu);

    /* In normal operation Mac OS asks the next device and goes back to idle at once. The answer has to come there: the
       first key after every movement of the mouse got lost otherwise. */
    jes68k_mac_adb_mouse(&emu.mac, 1, 0, -1);
    jes68k_mac_vbl_tick(&emu.mac);
    assert(adb_packet(&emu, b) == 0);
    assert(adb_talk(&emu, 0x3Cu, b) == 2);
    jes68k_mac_adb_key(&emu.mac, 0x04u, true);
    jes68k_mac_vbl_tick(&emu.mac);
    assert(adb_packet(&emu, b) == 0);
    jes68k_mac_write8(&emu, 0x50001400u, 0x2Cu);
    jes68k_mac_write8(&emu, 0x50000000u, 0x8Fu);
    jes68k_mac_tick_cycles(&emu.mac, 4000u);
    (void)jes68k_mac_read8(&emu, 0x50001400u);
    jes68k_mac_write8(&emu, 0x50000000u, 0xBFu);
    assert(!(jes68k_mac_read8(&emu, 0x50001A00u) & 0x04u));
    jes68k_mac_tick_cycles(&emu.mac, 4000u);
    assert(jes68k_mac_read8(&emu, 0x50001A00u) & 0x04u);
    assert(!(jes68k_mac_read8(&emu, 0x50000000u) & 0x08u));
    (void)jes68k_mac_read8(&emu, 0x50001400u);
    assert(adb_packet(&emu, b) == 2 && b[0] == 0x04u && b[1] == 0xFFu);
    jes68k_mac_tick_cycles(&emu.mac, 4000u);
    assert(!(jes68k_mac_read8(&emu, 0x50001A00u) & 0x04u));               /* once, not again and again */

    jes68k_emu_destroy(&emu);
    printf("  [PASS] Mac desktop bus: keyboard and mouse never speak for each other, no key gets lost\n");
}

/* 8. Our own calculator program on the TI-92 Plus model (the model itself: test_ti68k.c) */
static void test_ti68k_core(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(jes68k_emu_boot_ti68k_builtin(&emu));
    assert(emu.mode == JES68K_EMU_MODE_TI68K);
    assert(emu.ti.rom_loaded && emu.ti.rom_overlay);

    /* Boot built-in bare-metal MC68000 TI-92 Plus Calc/Graph/CAS OS across 12 frames */
    for (int f = 0; f < 12; f++) jes68k_emu_step_frame(&emu);
    assert(!emu.ti.rom_overlay);
    assert(emu.ti.ai1_count >= 45u && emu.ti.ai1_count <= 52u); /* 256 Hz for a fifth of a second */

    /* Verify non-blank LCD pixels rendered inside the 240x128 sage-olive LCD area (x=80..560, y=108..364) */
    uint32_t dark_px = 0u, light_px = 0u;
    for (uint32_t y = 108u; y < 364u; y += 2u) {
        for (uint32_t x = 80u; x < 560u; x += 2u) {
            uint32_t p = emu.vt.fb_rgba[y * 640u + x];
            if (p == 0xFF18241Au) dark_px++;
            else if (p == 0xFFB6D1C4u) light_px++;
        }
    }
    assert(dark_px > 500u && light_px > 5000u);

    /* Anti-flicker check: step 30 idle frames (across multiple cursor blinks) & assert top chrome/history stay 100% static! */
    uint32_t ref_top[640u * 180u];
    memcpy(ref_top, emu.vt.fb_rgba + 108u * 640u, sizeof(ref_top));
    for (int f = 0; f < 30; f++) {
        jes68k_emu_step_frame(&emu);
        assert(memcmp(ref_top, emu.vt.fb_rgba + 108u * 640u, sizeof(ref_top)) == 0);
    }

    /* Press F4 */
    jes68k_ti68k_set_key(&emu.ti, 9, 4, true);
    for (int f = 0; f < 4; f++) jes68k_emu_step_frame(&emu);
    jes68k_ti68k_set_key(&emu.ti, 9, 4, false);
    for (int f = 0; f < 16; f++) jes68k_emu_step_frame(&emu);

    /* Confirm all 4 grayscale shades appear AND stay 100% identical across 10 consecutive frames (zero beat flicker!) */
    bool seen[4] = { false, false, false, false };
    for (uint32_t y = 108u; y < 364u; y += 2u) {
        for (uint32_t x = 80u; x < 560u; x += 2u) {
            uint32_t p = emu.vt.fb_rgba[y * 640u + x];
            if (p == 0xFFB6D1C4u) seen[0] = true;
            else if (p == 0xFF88A494u) seen[1] = true;
            else if (p == 0xFF506858u) seen[2] = true;
            else if (p == 0xFF18241Au) seen[3] = true;
        }
    }
    assert(seen[0] && seen[1] && seen[2] && seen[3]);
    uint32_t ref_gray[640u * 256u];
    memcpy(ref_gray, emu.vt.fb_rgba + 108u * 640u, sizeof(ref_gray));
    for (int f = 0; f < 10; f++) {
        jes68k_emu_step_frame(&emu);
        assert(memcmp(ref_gray, emu.vt.fb_rgba + 108u * 640u, sizeof(ref_gray)) == 0);
    }

    jes68k_emu_destroy(&emu);
    printf("  [PASS] Our calculator program: picture, keys, four steady shades of gray\n");
}

/* 8b. The built-in calculator is our own program: what it shows at start must be calculated, and it must not look like a TI product */
static bool mem_has(const uint8_t *hay, size_t n, const char *s) {
    size_t k = strlen(s);
    for (size_t i = 0; i + k <= n; i++) if (memcmp(hay + i, s, k) == 0) return true;
    return false;
}

static void test_ti68k_builtin_results_are_calculated(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(jes68k_emu_boot_ti68k_builtin(&emu));
    for (int f = 0; f < 30; f++) jes68k_emu_step_frame(&emu);
    assert(mem_has(emu.ti.ram, sizeof(emu.ti.ram), "sqrt(2) * 100"));
    assert(mem_has(emu.ti.ram, sizeof(emu.ti.ram), "141.4"));          /* the answer is on the screen's list ... */
    assert(!mem_has(emu.ti.rom, emu.ti.rom_size, "141.4"));            /* ... but is not stored in the program */
    jes68k_emu_destroy(&emu);
    printf("  [PASS] Built-in calculator works out its opening examples itself\n");
}

static void test_ti68k_builtin_picture_starts_at_left_edge(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(jes68k_emu_boot_ti68k_builtin(&emu));
    for (int f = 0; f < 30; f++) jes68k_emu_step_frame(&emu);
    /* Top line of the F1 tab: one light dot, then 46 dark ones. A copy that lands beside its place moves this. */
    const uint8_t *lcd = emu.ti.ram + 0x4C00u;
    assert(lcd[0] == 0x7Fu && lcd[1] == 0xFFu && lcd[4] == 0xFFu);
    jes68k_emu_destroy(&emu);
    printf("  [PASS] Built-in calculator picture sits where it belongs\n");
}

static void test_ti68k_builtin_has_no_ti_nameplate(void) {
    static uint32_t ours[640u * 24u];
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(jes68k_emu_boot_ti68k_builtin(&emu));
    jes68k_ti68k_render_fb(&emu.ti, emu.vt.fb_rgba);
    memcpy(ours, emu.vt.fb_rgba + 84u * 640u, sizeof(ours));
    emu.ti.is_builtin_os = false; /* same machine with a user's own TI ROM: this one keeps the nameplate */
    jes68k_ti68k_render_fb(&emu.ti, emu.vt.fb_rgba);
    assert(memcmp(ours, emu.vt.fb_rgba + 84u * 640u, sizeof(ours)) != 0);
    jes68k_emu_destroy(&emu);
    printf("  [PASS] Built-in calculator does not carry the TI nameplate\n");
}

/* 9. Dual-100M Ethernet Virtual Gateway: ARP, DHCP, ICMP, Cross-NIC L3 Routing, DNS, HTTP/TCP & Host Bridge! */
static uint16_t test_csum(const uint8_t *b, uint32_t len) {
    uint32_t s = 0u;
    for (uint32_t i = 0u; i + 1u < len; i += 2u) s += ((uint32_t)b[i] << 8) | b[i + 1u];
    if (len & 1u) s += (uint32_t)b[len - 1u] << 8;
    while (s >> 16) s = (s & 0xFFFFu) + (s >> 16);
    return (uint16_t)(~s & 0xFFFFu);
}

static void setup_vnet_queues(jes68k_emu_t *emu, uint32_t base, uint32_t rx_base, uint32_t tx_base) {
    jes68k_bus_write32(emu, base + 0x70u, bswap32(0x07u)); /* ACKNOWLEDGE|DRIVER|DRIVER_OK */
    /* Queue 0 = RXQ */
    jes68k_bus_write32(emu, base + 0x30u, bswap32(0u));
    jes68k_bus_write32(emu, base + 0x38u, bswap32(16u));
    jes68k_bus_write32(emu, base + 0x80u, bswap32(rx_base + 0x0000u));
    jes68k_bus_write32(emu, base + 0x90u, bswap32(rx_base + 0x1000u));
    jes68k_bus_write32(emu, base + 0xA0u, bswap32(rx_base + 0x2000u));
    jes68k_bus_write32(emu, base + 0x44u, bswap32(1u));
    for (uint16_t i = 0u; i < 16u; i++) {
        wr_le32(emu->ram, rx_base + i * 16u + 0u, rx_base + 0x4000u + (uint32_t)i * 2048u);
        wr_le32(emu->ram, rx_base + i * 16u + 8u, 2048u);
        wr_le16(emu->ram, rx_base + i * 16u + 12u, 2u); /* VRING_DESC_F_WRITE */
        wr_le16(emu->ram, rx_base + 0x1004u + i * 2u, i);
    }
    wr_le16(emu->ram, rx_base + 0x1002u, 16u);
    /* Queue 1 = TXQ */
    jes68k_bus_write32(emu, base + 0x30u, bswap32(1u));
    jes68k_bus_write32(emu, base + 0x38u, bswap32(16u));
    jes68k_bus_write32(emu, base + 0x80u, bswap32(tx_base + 0x0000u));
    jes68k_bus_write32(emu, base + 0x90u, bswap32(tx_base + 0x1000u));
    jes68k_bus_write32(emu, base + 0xA0u, bswap32(tx_base + 0x2000u));
    jes68k_bus_write32(emu, base + 0x44u, bswap32(1u));
}

static void send_vnet_frame(jes68k_emu_t *emu, uint32_t base, uint32_t tx_base,
                            uint16_t *tx_avail, const uint8_t *frame, uint16_t len) {
    uint16_t slot = (uint16_t)(*tx_avail & 15u);
    uint32_t buf  = tx_base + 0x4000u + (uint32_t)slot * 2048u;
    memset(emu->ram + buf, 0, 12u);
    memcpy(emu->ram + buf + 12u, frame, len);
    wr_le32(emu->ram, tx_base + slot * 16u + 0u, buf);
    wr_le32(emu->ram, tx_base + slot * 16u + 8u, 12u + (uint32_t)len);
    wr_le16(emu->ram, tx_base + slot * 16u + 12u, 0u);
    wr_le16(emu->ram, tx_base + 0x1004u + slot * 2u, slot);
    (*tx_avail)++;
    wr_le16(emu->ram, tx_base + 0x1002u, *tx_avail);
    jes68k_bus_write32(emu, base + 0x50u, bswap32(1u));
}

static const uint8_t *recv_vnet_frame(jes68k_emu_t *emu, uint32_t rx_base, uint16_t idx, uint32_t *out_len) {
    uint16_t used_idx = (uint16_t)(emu->ram[rx_base + 0x2002u] | ((uint16_t)emu->ram[rx_base + 0x2003u] << 8));
    assert(idx < used_idx);
    uint32_t ent = rx_base + 0x2004u + (uint32_t)(idx & 15u) * 8u;
    uint32_t id  = (uint32_t)emu->ram[ent] | ((uint32_t)emu->ram[ent + 1u] << 8);
    uint32_t len = (uint32_t)emu->ram[ent + 4u] | ((uint32_t)emu->ram[ent + 5u] << 8);
    assert(len >= 12u + 42u);
    if (out_len) *out_len = len - 12u;
    return emu->ram + rx_base + 0x4000u + id * 2048u + 12u;
}

static void build_ipv4_pkt(uint8_t *out, const uint8_t dst_mac[6], const uint8_t src_mac[6],
                           uint32_t src_ip, uint32_t dst_ip, uint8_t proto,
                           const uint8_t *l4, uint16_t l4_len) {
    memcpy(out + 0u, dst_mac, 6u);
    memcpy(out + 6u, src_mac, 6u);
    out[12] = 0x08u; out[13] = 0x00u;
    uint8_t *ip = out + 14u;
    memset(ip, 0, 20u);
    ip[0] = 0x45u;
    uint16_t tot = (uint16_t)(20u + l4_len);
    ip[2] = (uint8_t)(tot >> 8); ip[3] = (uint8_t)(tot & 0xFFu);
    ip[8] = 64u; ip[9] = proto;
    ip[12] = (uint8_t)(src_ip >> 24); ip[13] = (uint8_t)(src_ip >> 16);
    ip[14] = (uint8_t)(src_ip >> 8);  ip[15] = (uint8_t)(src_ip & 0xFFu);
    ip[16] = (uint8_t)(dst_ip >> 24); ip[17] = (uint8_t)(dst_ip >> 16);
    ip[18] = (uint8_t)(dst_ip >> 8);  ip[19] = (uint8_t)(dst_ip & 0xFFu);
    uint16_t cs = test_csum(ip, 20u);
    ip[10] = (uint8_t)(cs >> 8); ip[11] = (uint8_t)(cs & 0xFFu);
    memcpy(ip + 20u, l4, l4_len);
}

static void test_virtual_gateway_networking(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(!emu.nic_patch_cable && emu.net_gw.mode == JES68K_NET_MODE_GATEWAY);

    setup_vnet_queues(&emu, 0xFF010200u, 0x00300000u, 0x00320000u); /* vioif0 */
    setup_vnet_queues(&emu, 0xFF010400u, 0x00340000u, 0x00360000u); /* vioif1 */
    uint16_t tx0 = 0u, rx0 = 0u, rx1 = 0u;

    const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    const uint8_t *m0 = emu.net[0].mac;
    const uint8_t *gw0_mac = emu.net_gw.gw_mac[0];
    uint8_t pkt[1500];
    uint32_t rlen = 0u;

    /* 1. ARP Request for 10.16.0.254 -> ARP Reply with gw_mac[0] */
    memset(pkt, 0, 42u);
    memcpy(pkt + 0u, bcast, 6u); memcpy(pkt + 6u, m0, 6u);
    pkt[12] = 0x08u; pkt[13] = 0x06u;
    pkt[15] = 1u; pkt[16] = 0x08u; pkt[18] = 6u; pkt[19] = 4u; pkt[21] = 1u;
    memcpy(pkt + 22u, m0, 6u);
    pkt[28] = 10u; pkt[29] = 16u; pkt[30] = 0u; pkt[31] = 1u;
    pkt[38] = 10u; pkt[39] = 16u; pkt[40] = 0u; pkt[41] = 254u;
    send_vnet_frame(&emu, 0xFF010200u, 0x00320000u, &tx0, pkt, 42u);
    const uint8_t *arp_rep = recv_vnet_frame(&emu, 0x00300000u, rx0++, &rlen);
    assert(arp_rep[12] == 0x08u && arp_rep[13] == 0x06u && arp_rep[21] == 2u);
    assert(memcmp(arp_rep + 22u, gw0_mac, 6u) == 0);

    /* 2. DHCP DISCOVER -> DHCPOFFER (yiaddr = 10.16.0.10) */
    uint8_t dhcp[308];
    memset(dhcp, 0, sizeof(dhcp));
    dhcp[0] = 0u; dhcp[1] = 68u; dhcp[2] = 0u; dhcp[3] = 67u;
    dhcp[4] = (uint8_t)(sizeof(dhcp) >> 8); dhcp[5] = (uint8_t)(sizeof(dhcp) & 0xFFu);
    uint8_t *bp = dhcp + 8u;
    bp[0] = 1u; bp[1] = 1u; bp[2] = 6u; bp[4] = 0x12u; bp[5] = 0x34u; bp[6] = 0x56u; bp[7] = 0x78u;
    memcpy(bp + 28u, m0, 6u);
    bp[236] = 0x63u; bp[237] = 0x82u; bp[238] = 0x53u; bp[239] = 0x63u;
    bp[240] = 53u; bp[241] = 1u; bp[242] = 1u; bp[243] = 255u;
    build_ipv4_pkt(pkt, bcast, m0, 0x00000000u, 0xFFFFFFFFu, 17u, dhcp, (uint16_t)sizeof(dhcp));
    send_vnet_frame(&emu, 0xFF010200u, 0x00320000u, &tx0, pkt, (uint16_t)(34u + sizeof(dhcp)));
    const uint8_t *dh_rep = recv_vnet_frame(&emu, 0x00300000u, rx0++, &rlen);
    const uint8_t *rbp = dh_rep + 14u + 20u + 8u;
    assert(rbp[0] == 2u && rbp[16] == 10u && rbp[17] == 16u && rbp[18] == 0u && rbp[19] == 10u);
    assert(rbp[240] == 53u && rbp[242] == 2u); /* DHCPOFFER */

    /* 3. ICMP Echo Request to 10.16.0.254 -> Echo Reply */
    uint8_t icmp[16] = { 8, 0, 0, 0, 0x16, 0x01, 0x00, 0x01, 'J', 'E', 'S', '6', '8', 'K', '!', 0 };
    uint16_t ics = test_csum(icmp, sizeof(icmp));
    icmp[2] = (uint8_t)(ics >> 8); icmp[3] = (uint8_t)(ics & 0xFFu);
    build_ipv4_pkt(pkt, gw0_mac, m0, 0x0A100001u, 0x0A1000FEu, 1u, icmp, (uint16_t)sizeof(icmp));
    send_vnet_frame(&emu, 0xFF010200u, 0x00320000u, &tx0, pkt, (uint16_t)(34u + sizeof(icmp)));
    const uint8_t *ic_rep = recv_vnet_frame(&emu, 0x00300000u, rx0++, &rlen);
    assert(ic_rep[14 + 20] == 0u && memcmp(ic_rep + 14 + 28, "JES68K!", 7u) == 0);

    /* 4. Cross-NIC L3 Routing: 10.16.0.1 (vioif0) -> 10.16.1.1 (lands on vioif1 with TTL 63!) */
    build_ipv4_pkt(pkt, gw0_mac, m0, 0x0A100001u, 0x0A100101u, 1u, icmp, (uint16_t)sizeof(icmp));
    send_vnet_frame(&emu, 0xFF010200u, 0x00320000u, &tx0, pkt, (uint16_t)(34u + sizeof(icmp)));
    const uint8_t *routed = recv_vnet_frame(&emu, 0x00340000u, rx1++, &rlen);
    assert(memcmp(routed + 0u, emu.net[1].mac, 6u) == 0);
    assert(memcmp(routed + 6u, emu.net_gw.gw_mac[1], 6u) == 0);
    assert(routed[14 + 8] == 63u); /* TTL decremented 64 -> 63 */
    assert(emu.net_gw.routed_packets == 1u);

    /* 5. Built-In Local DNS: jes68k.local -> 10.16.0.254 */
    const uint8_t dns_q[] = {
        0xAB, 0xCD, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        6, 'j','e','s','6','8','k', 5, 'l','o','c','a','l', 0,
        0x00, 0x01, 0x00, 0x01
    };
    uint8_t udp_dns[8 + sizeof(dns_q)];
    udp_dns[0] = 0xD0u; udp_dns[1] = 0x00u; udp_dns[2] = 0x00u; udp_dns[3] = 53u;
    udp_dns[4] = 0u; udp_dns[5] = (uint8_t)sizeof(udp_dns); udp_dns[6] = 0u; udp_dns[7] = 0u;
    memcpy(udp_dns + 8u, dns_q, sizeof(dns_q));
    build_ipv4_pkt(pkt, gw0_mac, m0, 0x0A100001u, 0x0A1000FEu, 17u, udp_dns, (uint16_t)sizeof(udp_dns));
    send_vnet_frame(&emu, 0xFF010200u, 0x00320000u, &tx0, pkt, (uint16_t)(34u + sizeof(udp_dns)));
    const uint8_t *dns_rep = recv_vnet_frame(&emu, 0x00300000u, rx0++, &rlen);
    const uint8_t *dr = dns_rep + 14u + 20u + 8u;
    assert(dr[0] == 0xABu && dr[1] == 0xCDu && dr[7] == 1u); /* ANCOUNT = 1 */
    assert(dr[sizeof(dns_q) + 12u] == 10u && dr[sizeof(dns_q) + 13u] == 16u &&
           dr[sizeof(dns_q) + 14u] == 0u  && dr[sizeof(dns_q) + 15u] == 254u);

    /* 6. Built-In HTTP/1.0 TCP Server on 10.16.0.254:80 (SYN -> SYN|ACK -> GET -> 200 OK!) */
    uint8_t syn[20] = { 0xC0, 0x01, 0x00, 80, 0,0,0x04,0x00, 0,0,0,0, 0x50, 0x02, 0x20, 0x00, 0,0, 0,0 };
    build_ipv4_pkt(pkt, gw0_mac, m0, 0x0A100001u, 0x0A1000FEu, 6u, syn, 20u);
    send_vnet_frame(&emu, 0xFF010200u, 0x00320000u, &tx0, pkt, 54u);
    const uint8_t *sa = recv_vnet_frame(&emu, 0x00300000u, rx0++, &rlen);
    assert(sa[14 + 20 + 13] == 0x12u); /* SYN|ACK */
    uint32_t srv_seq = ((uint32_t)sa[38] << 24) | ((uint32_t)sa[39] << 16) |
                       ((uint32_t)sa[40] << 8)  | (uint32_t)sa[41];
    const char *http_get = "GET / HTTP/1.0\r\n\r\n";
    uint8_t get_seg[64];
    memset(get_seg, 0, 20u);
    get_seg[0] = 0xC0u; get_seg[1] = 0x01u; get_seg[3] = 80u;
    get_seg[6] = 0x04u; get_seg[7] = 0x01u;
    uint32_t ack_val = srv_seq + 1u;
    get_seg[8]  = (uint8_t)(ack_val >> 24); get_seg[9]  = (uint8_t)(ack_val >> 16);
    get_seg[10] = (uint8_t)(ack_val >> 8);  get_seg[11] = (uint8_t)(ack_val & 0xFFu);
    get_seg[12] = 0x50u; get_seg[13] = 0x18u; get_seg[14] = 0x20u;
    memcpy(get_seg + 20u, http_get, strlen(http_get));
    uint16_t glen = (uint16_t)(20u + strlen(http_get));
    build_ipv4_pkt(pkt, gw0_mac, m0, 0x0A100001u, 0x0A1000FEu, 6u, get_seg, glen);
    send_vnet_frame(&emu, 0xFF010200u, 0x00320000u, &tx0, pkt, (uint16_t)(34u + glen));
    const uint8_t *http_rep = recv_vnet_frame(&emu, 0x00300000u, rx0++, &rlen);
    assert(strstr((const char *)(http_rep + 54u), "HTTP/1.0 200 OK") != NULL);
    assert(strstr((const char *)(http_rep + 54u), "JES-68K Dual-100M Ethernet Virtual Gateway") != NULL);

    /* 7. Host Bridge TX Frame Queue (external traffic 1.1.1.1 -> host_tx ring!) */
    emu.net_gw.host_bridge_connected = true;
    build_ipv4_pkt(pkt, gw0_mac, m0, 0x0A100001u, 0x01010101u, 1u, icmp, (uint16_t)sizeof(icmp));
    send_vnet_frame(&emu, 0xFF010200u, 0x00320000u, &tx0, pkt, (uint16_t)(34u + sizeof(icmp)));
    uint8_t drained[256];
    uint32_t dlen = jes68k_net_host_drain_tx(&emu.net_gw, drained, sizeof(drained));
    assert(dlen == 1u + 34u + sizeof(icmp) && drained[0] == 0u);
    assert(drained[1 + 14 + 16] == 1u && drained[1 + 14 + 19] == 1u);

    jes68k_emu_destroy(&emu);
    printf("  [PASS] Dual-100M Ethernet Virtual Gateway (ARP, DHCP, ICMP, L3 Router, DNS, HTTP/TCP & Host Bridge) verified\n");
}

/* 10. Sun-3/80 ("Hydra", sun3x): IOMMU, MK48T02 IDPROM 0x42, Z8530 SCC, ESP100 SCSI DMA & LANCE le0! */
static void test_sun3x_chipset(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    uint8_t img[8192];
    memset(img, 0, sizeof(img));
    memcpy(img, "SUN3X-SCSI-TEST!", 16u);
    assert(jes68k_emu_attach_disk(&emu, img, sizeof(img)));

    jes68k_sun3x_reset(&emu);
    emu.sun3x.active = true;
    emu.mode = JES68K_EMU_MODE_SUN3X;
    memcpy(emu.net[0].mac, &emu.sun3x.nvram[0x7DA], 6u);

    /* 1. Mostek MK48T02 IDPROM (0x640007D8..7E7): version 1, Sun-3/80 (0x42), Sun OUI MAC, XOR==0 */
    uint8_t xsum = 0u;
    for (uint32_t i = 0u; i < 16u; i++) xsum ^= jes68k_sun3x_read8(&emu, 0x640007D8u + i);
    assert(xsum == 0u);
    assert(jes68k_sun3x_read8(&emu, 0x640007D8u) == 0x01u);
    assert(jes68k_sun3x_read8(&emu, 0x640007D9u) == 0x42u); /* CPU_SUN3X_80 */
    assert(jes68k_sun3x_read8(&emu, 0x640007DAu) == 0x08u);
    assert(jes68k_sun3x_read8(&emu, 0x640007DCu) == 0x20u);
    assert(jes68k_sun3x_read8(&emu, 0x640007FEu) != 0x00u); /* BCD Month 1..12 */

    /* 2. IOMMU DVMA mapping: DVMA 0x00000000 -> PA 0x00200000 (8 KB), DVMA 0x00010000 -> PA 0x00210000 */
    jes68k_sun3x_write32(&emu, 0x60000000u + 0u * 4u, 0x00200001u);
    jes68k_sun3x_write32(&emu, 0x60000000u + 8u * 4u, 0x00210001u);

    /* 3. ESP100 SCSI READ(6) LBA 0 -> DMA into PA 0x00200000, then WRITE(6) LBA 2 & verify readback! */
    jes68k_sun3x_write8(&emu, 0x61001400u, SUN3X_IREG_ALL);
    jes68k_sun3x_write32(&emu, 0x66001000u, 0x00000010u); /* DMA INT_EN */
    jes68k_sun3x_write8(&emu, 0x66000010u, 0x00u);       /* BUSID = target 0 */
    const uint8_t r6[6] = { 0x08, 0, 0, 0, 1, 0 };
    for (int i = 0; i < 6; i++) jes68k_sun3x_write8(&emu, 0x66000008u, r6[i]);
    jes68k_sun3x_write8(&emu, 0x6600000Cu, 0x41u);       /* SELECT WITHOUT ATN */
    assert(jes68k_sun3x_active_ipl(&emu.sun3x) == M68K_IRQ_2);
    assert((jes68k_sun3x_read8(&emu, 0x66000014u) & 0x18u) == 0x18u); /* BS | FC */
    jes68k_sun3x_write32(&emu, 0x66001004u, 0x00000000u);/* DVMA addr 0 */
    jes68k_sun3x_write8(&emu, 0x66000000u, 0x00u);       /* TCL=0 */
    jes68k_sun3x_write8(&emu, 0x66000004u, 0x02u);       /* TCM=2 (512 B) */
    jes68k_sun3x_write8(&emu, 0x6600000Cu, 0x90u);       /* DMA TRANSFER INFO */
    assert(memcmp(emu.ram + 0x00200000u, "SUN3X-SCSI-TEST!", 16u) == 0);
    (void)jes68k_sun3x_read8(&emu, 0x66000014u);         /* Clear INTR */
    jes68k_sun3x_write8(&emu, 0x6600000Cu, 0x11u);       /* ICCS */
    (void)jes68k_sun3x_read8(&emu, 0x66000014u);
    assert(jes68k_sun3x_read8(&emu, 0x66000008u) == 0x00u); /* Status GOOD */
    assert(jes68k_sun3x_read8(&emu, 0x66000008u) == 0x00u); /* Msg COMPLETE */
    jes68k_sun3x_write8(&emu, 0x6600000Cu, 0x12u);       /* MSG ACCEPTED */
    (void)jes68k_sun3x_read8(&emu, 0x66000014u);

    /* WRITE(6) LBA 2 from PA 0x00200200 -> verify sector written */
    memcpy(emu.ram + 0x00200200u, "HYDRA-WRITE-OK!!", 16u);
    const uint8_t w6[6] = { 0x0A, 0, 0, 2, 1, 0 };
    for (int i = 0; i < 6; i++) jes68k_sun3x_write8(&emu, 0x66000008u, w6[i]);
    jes68k_sun3x_write8(&emu, 0x6600000Cu, 0x41u);
    (void)jes68k_sun3x_read8(&emu, 0x66000014u);
    jes68k_sun3x_write32(&emu, 0x66001004u, 0x00000200u);
    jes68k_sun3x_write8(&emu, 0x66000000u, 0x00u);
    jes68k_sun3x_write8(&emu, 0x66000004u, 0x02u);
    jes68k_sun3x_write8(&emu, 0x6600000Cu, 0x90u);
    (void)jes68k_sun3x_read8(&emu, 0x66000014u);
    assert(emu.blk.sectors_written == 1u);
    assert(memcmp(emu.blk.disk_chunks[0] + 1024u, "HYDRA-WRITE-OK!!", 16u) == 0);

    /* 4. Zilog Z8530 SCC2 (ttya @ 0x62002004/6): default 9600 baud (TC=0x000E) + RX/TX Level 6 IRQ */
    jes68k_sun3x_write8(&emu, 0x62002004u, 12u);
    assert(jes68k_sun3x_read8(&emu, 0x62002004u) == 0x0Eu);
    jes68k_sun3x_write8(&emu, 0x62002004u, 9u); jes68k_sun3x_write8(&emu, 0x62002004u, 0x09u); /* MIE|VIS */
    jes68k_sun3x_write8(&emu, 0x62002004u, 1u); jes68k_sun3x_write8(&emu, 0x62002004u, 0x13u); /* RX|TX|EXT */
    jes68k_sun3x_tty_push_rx(&emu, 'S');
    assert(jes68k_sun3x_active_ipl(&emu.sun3x) == M68K_IRQ_6);
    jes68k_sun3x_write8(&emu, 0x62002004u, 3u);
    assert(jes68k_sun3x_read8(&emu, 0x62002004u) == 0x20u); /* Ch A Rx IP */
    jes68k_sun3x_write8(&emu, 0x62002000u, 2u);
    assert((jes68k_sun3x_read8(&emu, 0x62002000u) & 0x0Eu) == 0x0Cu); /* Ch A Rx vector */
    assert(jes68k_sun3x_read8(&emu, 0x62002006u) == 'S');
    jes68k_sun3x_write8(&emu, 0x62002006u, 'U');
    uint8_t tx_ch = 0u;
    assert(jes68k_emu_tty_drain_tx(&emu, &tx_ch, 1u) == 1u && tx_ch == 'U');
    jes68k_sun3x_write8(&emu, 0x62002004u, 0x28u); /* Reset Tx IP */

    /* 5. AMD Am7990 LANCE le0 (0x65002000) ARP Request -> jes68k_net.c ARP Reply via IOMMU DVMA! */
    uint8_t *dv = emu.ram + 0x00210000u; /* DVMA 0x00010000 */
    memset(dv, 0, 4096u);
    /* Init block @ DVMA 0x00010000: mode=0, PADR=08:00:20:16:38:80 (LE pairs in BE words), RX ring @ +0x100, TX @ +0x200 */
    dv[2] = 0x00u; dv[3] = 0x08u; dv[4] = 0x16u; dv[5] = 0x20u; dv[6] = 0x80u; dv[7] = 0x38u;
    dv[16] = 0x01u; dv[17] = 0x00u; dv[18] = 0x00u; dv[19] = 0x01u; /* RX ring DVMA 0x010100, len=1 */
    dv[20] = 0x02u; dv[21] = 0x00u; dv[22] = 0x00u; dv[23] = 0x01u; /* TX ring DVMA 0x010200, len=1 */
    /* RX desc 0 @ +0x100 -> buf @ DVMA 0x010800 (len 1536 -> -1536 = 0xFA00) */
    dv[0x100] = 0x08u; dv[0x101] = 0x00u; dv[0x102] = 0x80u; dv[0x103] = 0x01u;
    dv[0x104] = 0xFAu; dv[0x105] = 0x00u;
    /* TX desc 0 @ +0x200 -> buf @ DVMA 0x010400 (ARP Request 42 B -> -42 = 0xFFD6) */
    dv[0x200] = 0x04u; dv[0x201] = 0x00u; dv[0x202] = 0x83u; dv[0x203] = 0x01u; /* OWN|STP|ENP */
    dv[0x204] = 0xFFu; dv[0x205] = 0xD6u;
    uint8_t *arp = dv + 0x400u;
    memset(arp, 0xFF, 6u);
    memcpy(arp + 6u, emu.net[0].mac, 6u);
    arp[12] = 0x08u; arp[13] = 0x06u; arp[15] = 1u; arp[16] = 0x08u; arp[18] = 6u; arp[19] = 4u; arp[21] = 1u;
    memcpy(arp + 22u, emu.net[0].mac, 6u);
    arp[28] = 10u; arp[29] = 16u; arp[30] = 0u; arp[31] = 10u;
    arp[38] = 10u; arp[39] = 16u; arp[40] = 0u; arp[41] = 254u;

    jes68k_sun3x_write16(&emu, 0x65002002u, 1u); jes68k_sun3x_write16(&emu, 0x65002000u, 0x0000u); /* CSR1=0x0000 */
    jes68k_sun3x_write16(&emu, 0x65002002u, 2u); jes68k_sun3x_write16(&emu, 0x65002000u, 0x0001u); /* CSR2=0x0001 */
    jes68k_sun3x_write16(&emu, 0x65002002u, 0u);
    jes68k_sun3x_write16(&emu, 0x65002000u, 0x0043u); /* INIT|STRT|INEA */
    assert((jes68k_sun3x_read16(&emu, 0x65002000u) & 0x0130u) == 0x0130u); /* IDON|RXON|TXON */
    jes68k_sun3x_write16(&emu, 0x65002000u, 0x0148u); /* Clear IDON, set TDMD|INEA */
    assert(emu.sun3x.lance.tx_packets == 1u && emu.sun3x.lance.rx_packets == 1u);
    assert((dv[0x102] & 0x80u) == 0u); /* RX OWN cleared by LANCE */
    const uint8_t *rx_arp = dv + 0x800u;
    assert(rx_arp[12] == 0x08u && rx_arp[13] == 0x06u && rx_arp[21] == 2u); /* ARP Reply! */
    assert(memcmp(rx_arp + 22u, emu.net_gw.gw_mac[0], 6u) == 0);
    assert(jes68k_sun3x_active_ipl(&emu.sun3x) == M68K_IRQ_3);

    /* 6. bwtwo0 P4ID & 1152x900 framebuffer renderer */
    assert(jes68k_sun3x_read8(&emu, 0x50300000u) == 0x01u);
    jes68k_sun3x_write8(&emu, 0x50400000u, 0xFFu);
    jes68k_sun3x_render_bwtwo(&emu.sun3x, emu.vt.fb_rgba);
    assert(emu.vt.fb_rgba[0] == 0xFF181818u && emu.vt.fb_rgba[100] == 0xFFF2F2ECu);

    jes68k_emu_destroy(&emu);
    printf("  [PASS] Sun-3/80 (sun3x) IOMMU + MK48T02 IDPROM 0x42 + Z8530 SCC + ESP100 SCSI DMA + LANCE le0 + bwtwo0 verified\n");
}

static void test_amiga3000_chipset(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));

    /* Minimal valid 512 KB synthetic Kickstart ROM (SP=0x00008000, PC=0x00F80008 -> NOP; STOP #$2000; BRA) */
    uint8_t *rom = (uint8_t *)calloc(1u, JES68K_AMIGA_ROM_SIZE);
    assert(rom != NULL);
    rom[0] = 0x11u; rom[1] = 0x14u; rom[2] = 0x4Eu; rom[3] = 0xF9u; /* Standard Kickstart signature */
    rom[4] = 0x00u; rom[5] = 0xF8u; rom[6] = 0x00u; rom[7] = 0x08u; /* Initial PC -> 0x00F80008 */
    rom[8] = 0x4Eu; rom[9] = 0x71u; /* NOP */
    rom[10] = 0x4Eu; rom[11] = 0x72u; rom[12] = 0x20u; rom[13] = 0x00u; /* STOP #$2000 */
    rom[14] = 0x60u; rom[15] = 0xF8u; /* BRA.S -8 */

    assert(jes68k_emu_boot_amiga_rom(&emu, rom, JES68K_AMIGA_ROM_SIZE, NULL, 0u, "Amiga 3000 Self-Test"));
    assert(emu.mode == JES68K_EMU_MODE_AMIGA);

    /* 1. Verify ECS Agnus (2MB NTSC 0x3100), Super Denise (0xFFFC), Ramsey Rev 04 (0x0D), 16MB Fast RAM */
    assert((jes68k_amiga_read16(&emu, 0x00DFF004u) & 0x7F00u) == 0x3100u);
    assert(jes68k_amiga_read16(&emu, 0x00DFF07Cu) == 0xFFFCu);
    assert(jes68k_amiga_read8(&emu, 0x00DE0043u) == 0x0Du);
    jes68k_amiga_write32(&emu, 0x07000100u, 0xA3000EC5u);
    assert(jes68k_amiga_read32(&emu, 0x07000100u) == 0xA3000EC5u);

    /* 2. Verify OVL ROM overlay @ 0x00000000 -> Chip RAM switch via CIA-A PRA bit 0 */
    assert(jes68k_amiga_read16(&emu, 0x00000000u) == 0x1114u);
    jes68k_amiga_write8(&emu, 0x00BFE201u, 0x03u); /* CIA-A DDRA */
    jes68k_amiga_write8(&emu, 0x00BFE001u, 0x00u); /* Clear OVL -> 2 MB Chip RAM exposed */
    jes68k_amiga_write32(&emu, 0x00000000u, 0x12345678u);
    assert(jes68k_amiga_read32(&emu, 0x00000000u) == 0x12345678u);

    /* 3. Verify RP5C01 BattClock RTC (year/month/day/hour/min/sec BCD nibbles) */
    assert(jes68k_amiga_read8(&emu, 0x00DC0034u) == 0x08u); /* Mode reg 0xD = timer enabled */

    /* 4. Verify ECS Blitter Area copy (A -> D, minterm 0xF0) + BLIT IRQ flag */
    jes68k_amiga_write32(&emu, 0x00010000u, 0xCAFEBABEu);
    jes68k_amiga_write16(&emu, 0x00DFF040u, 0x09F0u); /* USEA | USED | D=A */
    jes68k_amiga_write16(&emu, 0x00DFF042u, 0x0000u);
    jes68k_amiga_write16(&emu, 0x00DFF044u, 0xFFFFu);
    jes68k_amiga_write16(&emu, 0x00DFF046u, 0xFFFFu);
    jes68k_amiga_write16(&emu, 0x00DFF064u, 0x0000u);
    jes68k_amiga_write16(&emu, 0x00DFF066u, 0x0000u);
    jes68k_amiga_write16(&emu, 0x00DFF050u, 0x0001u); jes68k_amiga_write16(&emu, 0x00DFF052u, 0x0000u);
    jes68k_amiga_write16(&emu, 0x00DFF054u, 0x0001u); jes68k_amiga_write16(&emu, 0x00DFF056u, 0x1000u);
    jes68k_amiga_write16(&emu, 0x00DFF058u, (1u << 6) | 2u); /* 2 words x 1 line */
    assert(jes68k_amiga_read32(&emu, 0x00011000u) == 0xCAFEBABEu);
    assert(emu.amiga.blt_ops == 1u);
    assert((jes68k_amiga_read16(&emu, 0x00DFF01Eu) & (1u << 6)) != 0u);

    /* 5. Verify MOS 8520 CIA-A One-Shot Timer A TAHI auto-start + PORTS IRQ */
    jes68k_amiga_write16(&emu, 0x00DFF09Au, 0xC008u); /* INTEN | PORTS */
    jes68k_amiga_write8(&emu, 0x00BFED01u, 0x81u);    /* CIA-A ICR enable TA */
    jes68k_amiga_write8(&emu, 0x00BFEE01u, 0x08u);    /* CRA = one-shot, stopped */
    jes68k_amiga_write8(&emu, 0x00BFE401u, 0x20u);    /* TALO = 0x20 */
    jes68k_amiga_write8(&emu, 0x00BFE501u, 0x00u);    /* TAHI = 0x00 -> auto-starts! */
    assert((emu.amiga.ciaa.cra & 0x01u) != 0u);

    /* 6. Verify Copper + Bitplane rendering + Paula 4-ch Stereo DMA Audio + DF0 .ADF MFM DMA */
    /* Build simple Copper list @ 0x00004000 setting COLOR00=0x039, COLOR01=0xFFF, BPLCON0=0x9200 (1bp Hires) */
    const uint16_t cop[] = {
        0x0180u, 0x0039u, 0x0182u, 0x0FFFu,
        0x00E0u, 0x0002u, 0x00E2u, 0x0000u,
        0x0092u, 0x003Cu, 0x0094u, 0x00D4u,
        0x008Eu, 0x2C81u, 0x0090u, 0xF4C1u,
        0x0108u, 0x0000u, 0x010Au, 0x0000u,
        0x0100u, 0x9200u, 0xFFFFu, 0xFFFEu
    };
    for (size_t i = 0; i < sizeof(cop) / sizeof(cop[0]); i++) {
        jes68k_amiga_write16(&emu, 0x00004000u + (uint32_t)i * 2u, cop[i]);
    }
    memset(emu.ram + 0x00020000u, 0xAA, 80u * 200u);
    jes68k_amiga_write16(&emu, 0x00DFF080u, 0x0000u);
    jes68k_amiga_write16(&emu, 0x00DFF082u, 0x4000u);
    /* Arm Paula Ch 0 audio DMA with simple square wave @ 0x00018000 */
    jes68k_amiga_write16(&emu, 0x00018000u, 0x40C0u);
    jes68k_amiga_write16(&emu, 0x00DFF0A0u, 0x0001u); jes68k_amiga_write16(&emu, 0x00DFF0A2u, 0x8000u);
    jes68k_amiga_write16(&emu, 0x00DFF0A4u, 1u);      /* AUD0LEN = 1 word */
    jes68k_amiga_write16(&emu, 0x00DFF0A6u, 200u);    /* AUD0PER = 200 */
    jes68k_amiga_write16(&emu, 0x00DFF0A8u, 64u);     /* AUD0VOL = max */
    jes68k_amiga_write16(&emu, 0x00DFF096u, 0x8391u); /* SET | DMAEN | BPLEN | COPEN | DSKEN | AUD0EN */

    uint8_t *adf = (uint8_t *)calloc(1u, 901120u);
    assert(adf != NULL);
    adf[0] = 'D'; adf[1] = 'O'; adf[2] = 'S'; adf[3] = 0u;
    assert(jes68k_amiga_insert_adf(&emu.amiga, adf, 901120u));
    jes68k_amiga_write16(&emu, 0x00DFF09Eu, 0x8400u); /* ADKCON WORDSYNC */
    jes68k_amiga_write16(&emu, 0x00DFF07Eu, 0x4489u); /* DSKSYNC */
    jes68k_amiga_write16(&emu, 0x00DFF020u, 0x0003u); jes68k_amiga_write16(&emu, 0x00DFF022u, 0x0000u);
    jes68k_amiga_write16(&emu, 0x00DFF024u, 0x8020u);
    jes68k_amiga_write16(&emu, 0x00DFF024u, 0x8020u); /* Double write triggers DMA! */
    assert((jes68k_amiga_read16(&emu, 0x00DFF01Eu) & (1u << 1)) != 0u); /* DSKBLK IRQ! */
    assert(jes68k_amiga_read16(&emu, 0x00030000u) == 0x4489u); /* Second sync word right after first! */

    jes68k_emu_step_frame(&emu);
    assert(emu.amiga.cop_instrs >= 10u);
    float al[512], ar[512];
    uint32_t na = jes68k_emu_drain_audio_f32(&emu, al, ar, 512u);
    assert(na > 0u);
    bool nonzero_audio = false;
    for (uint32_t i = 0; i < na; i++) {
        if (al[i] != 0.0f) { nonzero_audio = true; break; }
    }
    assert(nonzero_audio);
    /* Verify framebuffer rendered both COLOR00 (#003399) and COLOR01 (#FFFFFF) */
    bool saw_fg = false, saw_bg = false;
    for (uint32_t i = 0; i < JES68K_EMU_FB_W * JES68K_EMU_FB_H; i++) {
        if (emu.vt.fb_rgba[i] == 0xFFFFFFFFu) saw_fg = true;
        if (emu.vt.fb_rgba[i] == 0xFF993300u) saw_bg = true;
    }
    assert(saw_fg && saw_bg);

    free(adf);
    free(rom);
    jes68k_emu_destroy(&emu);
    printf("  [PASS] Amiga 3000 ECS (Agnus/Denise/Paula + Copper + Blitter + Dual 8520 + 16MB Ramsey + MFM DF0) verified\n");
}

static void test_mvme147_chipset(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));
    assert(jes68k_emu_attach_sparse_disk(&emu, 4096u));
    uint8_t sec0[512];
    memset(sec0, 0, sizeof(sec0));
    memcpy(sec0, "MVME147-OPENBSD55-SCSI-OK!", 26u);
    assert(jes68k_emu_disk_write_bytes(&emu, 0u, sec0, sizeof(sec0)));

    /* Construct minimal ELF32 BE EM_68K kernel @ 0x00010000 exercising 147Bug TRAP #15 GETBRDID & OUTCHR! */
    uint8_t elf[256];
    memset(elf, 0, sizeof(elf));
    elf[0] = 0x7Fu; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 1u; elf[5] = 2u; elf[6] = 1u;
    elf[17] = 2u; elf[19] = 4u;
    elf[24] = 0x00; elf[25] = 0x01; elf[26] = 0x00; elf[27] = 0x00;
    elf[31] = 52u; elf[43] = 32u; elf[45] = 1u;
    elf[55] = 1u; elf[59] = 128u;
    elf[64] = 0x00; elf[65] = 0x01; elf[66] = 0x00; elf[67] = 0x00;
    elf[71] = 64u; elf[75] = 64u;
    /* Kernel code @ 0x00010000:
     *   subq.l #4, sp                ; 598F (reserve return slot for &brdid)
     *   trap #15; dc.w 0x0070        ; MVMEPROM_GETBRDID -> writes &brdid to (sp)
     *   move.l (sp)+, a0             ; 205F
     *   move.w 12(a0), 0x00002000.l  ; 33E8 000C 0000 2000 (copy board model 0x0147)
     *   move.b #'M', -(sp)           ; 1F3C 00'M'
     *   trap #15; dc.w 0x0020        ; MVMEPROM_OUTCHR
     *   addq.l #2, sp                ; 548F
     *   trap #15; dc.w 0x0063        ; MVMEPROM_EXIT -> halts CPU cleanly
     */
    const uint8_t code[] = {
        0x59, 0x8F,
        0x4E, 0x4F, 0x00, 0x70,
        0x20, 0x5F,
        0x33, 0xE8, 0x00, 0x0C, 0x00, 0x00, 0x20, 0x00,
        0x1F, 0x3C, 0x00, 'M',
        0x4E, 0x4F, 0x00, 0x20,
        0x54, 0x8F,
        0x4E, 0x4F, 0x00, 0x63,
    };
    memcpy(elf + 128u, code, sizeof(code));
    assert(jes68k_mvme147_boot_elf(&emu, elf, sizeof(elf), 0u));
    assert(emu.mode == JES68K_EMU_MODE_MVME147 && emu.mvme.active);

    /* 1. Verify 147Bug TRAP #15 GETBRDID (0x0147) + OUTCHR ('M') + EXIT */
    jes68k_emu_step_cycles(&emu, 10000u);
    assert(emu.sys_halted);
    assert(jes68k_mvme147_read16(&emu, 0x00002000u) == 0x0147u);
    char tx[16];
    size_t tn = jes68k_emu_tty_drain_tx(&emu, (uint8_t *)tx, sizeof(tx) - 1u);
    tx[tn] = '\0';
    assert(strcmp(tx, "M") == 0);

    /* 2. Verify MK48T02 NVRAM (32 MB emem @ 0x774, MAC 08:00:3e:4a:14:70 @ 0x778) & PCC Rev 1 */
    assert(jes68k_mvme147_read32(&emu, 0xFFFE0774u) == JES68K_MVME147_RAM_SIZE);
    assert(jes68k_mvme147_read8(&emu, 0xFFFE0778u) == 0x4Au);
    assert(jes68k_mvme147_read8(&emu, 0xFFFE0779u) == 0x14u);
    assert(jes68k_mvme147_read8(&emu, 0xFFFE077Au) == 0x70u);
    assert(jes68k_mvme147_read8(&emu, 0xFFFE102Fu) == 0x01u);

    /* 3. Verify PCC Timer 1 tick + Vectored IRQ 0x48 (vecbase 0x40 + PCCV_TIMER1 8) */
    jes68k_mvme147_write8(&emu, 0xFFFE102Du, 0x40u); /* vecbase = 0x40 */
    jes68k_mvme147_write8(&emu, 0xFFFE1027u, 0x10u); /* genctl IEN */
    jes68k_mvme147_write16(&emu, 0xFFFE1010u, 0xFFFEu); /* t1 pload = 0xFFFE (2 ticks to ovf) */
    jes68k_mvme147_write8(&emu, 0xFFFE1018u, 0x0Du); /* t1 irq: IEN | IPL 5 */
    jes68k_mvme147_write8(&emu, 0xFFFE1019u, 0x03u); /* t1 ctl: CEN | COC */
    emu.total_cycles += 1000u;
    jes68k_mvme147_tick_cycles(&emu, 1000u);
    assert(jes68k_mvme147_active_ipl(&emu) == 5);
    assert(jes68k_mvme147_int_ack(&emu, 5) == 0x48);
    jes68k_mvme147_write8(&emu, 0xFFFE1018u, 0x80u); /* W1C clear t1 INT */

    /* 4. Verify Z8530 SCC0 Ch A console TX */
    jes68k_mvme147_write8(&emu, 0xFFFE3003u, 'Z');
    tn = jes68k_emu_tty_drain_tx(&emu, (uint8_t *)tx, sizeof(tx) - 1u);
    tx[tn] = '\0';
    assert(strcmp(tx, "Z") == 0);

    /* 5. Verify WD33C93B SCSI READ(10) sector 0 via PCC direct DMA into RAM @ 0x00100000 */
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 0u);  jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0x08u | 7u); /* MYID | EAF */
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 24u); jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0x00u);      /* RESET */
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 23u); (void)jes68k_mvme147_read8(&emu, 0xFFFE4001u);         /* Read CSR */
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 21u); jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0u);         /* SELID = target 0 */
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 24u); jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0x07u);      /* SEL -> CMD phase */
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 23u); (void)jes68k_mvme147_read8(&emu, 0xFFFE4001u);
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 18u);
    jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0x00u);
    jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0x00u);
    jes68k_mvme147_write8(&emu, 0xFFFE4001u, 10u); /* TC = 10 CDB bytes */
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 24u); jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0x20u); /* XFER_INFO PIO */
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 25u);
    const uint8_t read10[10] = { 0x28u, 0, 0, 0, 0, 0, 0, 0, 1, 0 };
    for (int i = 0; i < 10; i++) jes68k_mvme147_write8(&emu, 0xFFFE4001u, read10[i]); /* Write CDB -> DIN phase */
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 23u); (void)jes68k_mvme147_read8(&emu, 0xFFFE4001u);
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 1u);  jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0x80u); /* CTL = DMA */
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 18u);
    jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0x00u);
    jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0x02u);
    jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0x00u); /* TC = 512 */
    jes68k_mvme147_write32(&emu, 0xFFFE1004u, 0x00100000u); /* PCC dmadaddr */
    jes68k_mvme147_write32(&emu, 0xFFFE1008u, 512u);        /* PCC dmabcnt */
    jes68k_mvme147_write8(&emu, 0xFFFE4000u, 24u); jes68k_mvme147_write8(&emu, 0xFFFE4001u, 0x20u); /* XFER_INFO (DMA) */
    jes68k_mvme147_write8(&emu, 0xFFFE1021u, 0x01u); /* PCC dmacsr ENABLE (read from SCSI into RAM) */
    emu.total_cycles += 1000u;
    jes68k_mvme147_tick_cycles(&emu, 1000u);
    assert(memcmp(emu.ram + 0x00100000u, "MVME147-OPENBSD55-SCSI-OK!", 26u) == 0);

    /* 6. Verify AMD Am7990 LANCE le0 ARP request -> Virtual Gateway ARP reply! */
    uint8_t *ib = emu.ram + 0x00120000u;
    memset(ib, 0, 0x1000u);
    ib[2] = 0x08u; ib[3] = 0x00u; ib[4] = 0x3Eu; ib[5] = 0x4Au; ib[6] = 0x14u; ib[7] = 0x70u;
    /* RX ring @ 0x00120100 (1 desc), TX ring @ 0x00120200 (1 desc) */
    ib[16] = 0x01u; ib[17] = 0x00u; ib[18] = 0x00u; ib[19] = 0x12u;
    ib[20] = 0x02u; ib[21] = 0x00u; ib[22] = 0x00u; ib[23] = 0x12u;
    /* RX desc 0: buf @ 0x00120800, OWN=1, BCNT=-1536 (0xFA00) */
    ib[0x100] = 0x08u; ib[0x101] = 0x00u; ib[0x102] = 0x80u; ib[0x103] = 0x12u;
    ib[0x104] = 0xFAu; ib[0x105] = 0x00u;
    /* TX desc 0: buf @ 0x00120400, OWN|STP|ENP = 0x83, BCNT=-42 (0xFFD6) */
    ib[0x200] = 0x04u; ib[0x201] = 0x00u; ib[0x202] = 0x83u; ib[0x203] = 0x12u;
    ib[0x204] = 0xFFu; ib[0x205] = 0xD6u;
    uint8_t *arp = ib + 0x400u;
    memset(arp, 0xFF, 6u);
    arp[6] = 0x08u; arp[7] = 0x00u; arp[8] = 0x3Eu; arp[9] = 0x4Au; arp[10] = 0x14u; arp[11] = 0x70u;
    arp[12] = 0x08u; arp[13] = 0x06u; arp[15] = 1u; arp[16] = 0x08u; arp[18] = 6u; arp[19] = 4u; arp[21] = 1u;
    memcpy(arp + 22u, arp + 6u, 6u);
    arp[28] = 10u; arp[29] = 16u; arp[30] = 0u; arp[31] = 10u;
    arp[38] = 10u; arp[39] = 16u; arp[40] = 0u; arp[41] = 254u;

    jes68k_mvme147_write16(&emu, 0xFFFE1802u, 1u); jes68k_mvme147_write16(&emu, 0xFFFE1800u, 0x0000u);
    jes68k_mvme147_write16(&emu, 0xFFFE1802u, 2u); jes68k_mvme147_write16(&emu, 0xFFFE1800u, 0x0012u);
    jes68k_mvme147_write16(&emu, 0xFFFE1802u, 0u);
    jes68k_mvme147_write16(&emu, 0xFFFE1800u, 0x0043u); /* INIT|STRT|INEA */
    assert((jes68k_mvme147_read16(&emu, 0xFFFE1800u) & 0x0130u) == 0x0130u);
    jes68k_mvme147_write16(&emu, 0xFFFE1800u, 0x0148u); /* TDMD|INEA */
    assert(emu.mvme.lance.tx_packets == 1u && emu.mvme.lance.rx_packets == 1u);
    assert((ib[0x102] & 0x80u) == 0u);
    assert(ib[0x800u + 12u] == 0x08u && ib[0x800u + 13u] == 0x06u && ib[0x800u + 21u] == 2u);

    jes68k_emu_destroy(&emu);
    printf("  [PASS] Motorola MVME147 (147Bug + MK48T02 + PCC Timers/IRQs/DMA + Z8530 + WD33C93B SCSI + LANCE le0) verified\n");
}

/* 13. Seamless First-Class Bluetooth 5.2 (RM2 Classic+BLE) Hardware Bridge across Genesis, Amiga, Mac & UNIX TTY! */
static void test_bluetooth_seamless_bridge(void) {
    jes68k_emu_t emu;
    assert(jes68k_emu_init(&emu));

    const uint8_t mac_ds4[6] = { 0xA0, 0x5A, 0x5A, 0x16, 0x00, 0x01 };
    const uint8_t mac_mse[6] = { 0xE5, 0x11, 0x22, 0x33, 0x44, 0x02 };
    const uint8_t mac_kbd[6] = { 0xD4, 0x11, 0x22, 0x33, 0x44, 0x01 };
    assert(jes68k_bt_pair_device(&emu.bt, mac_ds4, JES68K_BT_TRANS_CLASSIC, JES68K_BT_DEV_GAMEPAD, JES68K_PAD_PROFILE_DS4, "DualShock 4", -42) == 0);
    assert(jes68k_bt_pair_device(&emu.bt, mac_mse, JES68K_BT_TRANS_BLE, JES68K_BT_DEV_MOUSE, JES68K_PAD_PROFILE_GENERIC, "MX BLE Mouse", -48) == 1);
    assert(jes68k_bt_pair_device(&emu.bt, mac_kbd, JES68K_BT_TRANS_CLASSIC, JES68K_BT_DEV_KEYBOARD, JES68K_PAD_PROFILE_GENERIC, "BT Keyboard", -45) == 2);

    /* 1. BT Classic Gamepad -> Sega Genesis 6-button ($A10003) & Amiga 3000 JOY1DAT + CIA-A /FIR1 (0 OS drivers!) */
    const uint8_t ds4_right_a[8] = { 0x80, 0x80, 0x80, 0x80, 0x22, 0x20, 0x00, 0x00 }; /* Hat=2(Right), Cross(0x20=B), Options(Start) */
    uint16_t pad_m = jes68k_bt_ingest_gamepad_report(&emu.bt, 0u, JES68K_PAD_PROFILE_DS4, ds4_right_a, sizeof(ds4_right_a));
    assert((pad_m & (JES68K_PAD_RIGHT | JES68K_PAD_B | JES68K_PAD_START)) == (JES68K_PAD_RIGHT | JES68K_PAD_B | JES68K_PAD_START));
    assert(emu.gen.pad_state[0] == pad_m);
    assert(emu.amiga.joy1_mask == pad_m);
    /* Verify Amiga hardware JOY1DAT (0xDFF00C) sees Right (bit1=1, bit0=1) and CIA-A PRA (0xBFE001) bit7 (/FIR1) == 0! */
    assert(jes68k_amiga_read16(&emu, 0x00DFF00Cu) == 0x0003u);
    assert((jes68k_amiga_read8(&emu, 0x00BFE001u) & 0x80u) == 0u);

    /* 2. BLE Mouse & BT Keyboard -> Classic Mac IIci ADB + Amiga JOY0DAT/CIA (zero OS drivers!) */
    assert(jes68k_emu_boot_mac_selftest(&emu));
    const uint8_t mse_rep[4] = { JES68K_MOUSE_BTN_LEFT, 12, (uint8_t)(int8_t)-8, 0 };
    jes68k_bt_ingest_mouse_report(&emu.bt, mse_rep, sizeof(mse_rep));
    assert(emu.mac.adb.mouse_dx == 12 && emu.mac.adb.mouse_dy == -8 && emu.mac.adb.mouse_btn);
    const uint8_t kbd_j[8] = { 0x00, 0x00, 0x0Du, 0, 0, 0, 0, 0 }; /* HID 'j' -> Apple ADB 0x26 */
    assert(jes68k_bt_ingest_kbd_report(&emu.bt, kbd_j) == 1u);
    assert(emu.mac.adb.key_cnt >= 1u && emu.mac.adb.key_q[0] == 0x26u);

    /* 3. BLE NUS Wireless Console -> Goldfish TTY + 5th Front-Panel Blue D_BT LED (bit 4) */
    jes68k_emu_reset(&emu);
    jes68k_bt_ingest_console_rx(&emu.bt, (const uint8_t *)"h", 1u);
    assert(emu.tty_rx_cnt == 1u && emu.tty_rx_fifo[0] == 'h');
    jes68k_emu_step_frame(&emu);
    assert((emu.led_mask & 0x10u) != 0u);

    jes68k_emu_destroy(&emu);
    printf("  [PASS] Built-In Bluetooth 5.2 (RM2 Classic+BLE) Seamless Bridge (Genesis/Amiga/Mac/TTY + D_BT LED) verified\n");
}

int main(void) {
    test_stage1_and_stage2_monitor();
    test_day1_bringup_rom();
    test_gftty_dma_and_pic_irq();
    test_linux_console_line_feed();
    test_virtio_blk_and_dual_net();
    test_elf_loader_and_modes();
    test_screen_and_input_are_part_of_the_board();
    test_double_speed_keeps_the_clock_right();
    test_graphics_screen_shows_memory();
    test_keyboard_and_mouse_queue();
    test_sega_genesis_core();
    test_mac_iici_core();
    test_mac_adb_who_is_polled();
    test_mac_via_timers();
    test_mac_clock_answers_both_readings();
    test_every_clock_starts_with_the_visitors_date();
    test_ti68k_core();
    test_ti68k_builtin_picture_starts_at_left_edge();
    test_ti68k_builtin_has_no_ti_nameplate();
    test_ti68k_builtin_results_are_calculated();
    test_virtual_gateway_networking();
    test_sun3x_chipset();
    test_amiga3000_chipset();
    test_mvme147_chipset();
    test_bluetooth_seamless_bridge();
    printf("ALL JES-68K MC68030 + ECP5 + SEGA GENESIS + MAC IICI + TI-68K + SUN-3/80 + AMIGA 3000 + MVME147 + BT5.2 + DUAL-LAN C11 EMULATOR TESTS PASSED!\n");
    return 0;
}
