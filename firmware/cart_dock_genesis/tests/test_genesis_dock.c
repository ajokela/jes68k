/*
 * Automated Virtual Sega Genesis Cartridge Simulator & Unit Test Suite for JES-DG64
 *
 * Tests pin-accurate 64-pin Genesis cartridge interactions:
 *   1. Standard 2 MB ROM (Sonic 2 style): header parse, checksum verify, byte-exact dump, latch-cache efficiency
 *   2. 4 MB ROM + 8 KB odd-byte battery SRAM (Sonic 3 / Phantasy Star IV style): /TIME $A130F1 unlock, read, write, re-lock
 *   3. 5 MB (40 Mbit) Super Street Fighter II /TIME bank-switcher across 10 x 512 KB banks
 *   4. Missing cart (/CART=HIGH) & AP2171 overcurrent fault safe immediate shutdown
 *   5. Battery-save hardware safety invariant: asserts ZERO bus drive while +5V_CART is OFF
 */

#include "dg64_hw.h"
#include "jecd_protocol.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *rom;
    uint32_t rom_size;
    uint8_t  sram[8192];
    bool     has_sram;
    bool     ssf2_mapper;
    uint8_t  ssf2_bank7;
    bool     sram_enabled;
    bool     cart_inserted;
    bool     powered;
    bool     fault;
    bool     oe_enabled;
    bool     reset_n;
    uint8_t  latched_mid;
    uint8_t  latched_hi;
    uint32_t latch_mid_writes;
    uint32_t latch_hi_writes;
    bool     unsafe_drive_while_off;
} vmd_cart_t;

static vmd_cart_t g_v;

static bool v_power(bool en) {
    if (en && g_v.fault) { g_v.powered = false; return false; }
    g_v.powered = en;
    return true;
}
static bool v_is_powered(void) { return g_v.powered; }
static bool v_is_fault(void)   { return g_v.fault; }
static bool v_cart_in(void)    { return g_v.cart_inserted; }
static void v_oe(bool en) {
    if (en && !g_v.powered) g_v.unsafe_drive_while_off = true;
    g_v.oe_enabled = en;
}
static void v_rst(bool hi) { g_v.reset_n = hi; }
static void v_latch_mid(uint8_t v) {
    if (!g_v.powered || !g_v.oe_enabled) g_v.unsafe_drive_while_off = true;
    g_v.latched_mid = v;
    g_v.latch_mid_writes++;
}
static void v_latch_hi(uint8_t v) {
    if (!g_v.powered || !g_v.oe_enabled) g_v.unsafe_drive_while_off = true;
    g_v.latched_hi = v;
    g_v.latch_hi_writes++;
}
static uint32_t full_addr(uint8_t va8_1) {
    uint32_t va23_17 = (uint32_t)(g_v.latched_hi & 0x7Fu);
    return (va23_17 << 17) | ((uint32_t)g_v.latched_mid << 9) | ((uint32_t)va8_1 << 1);
}
static uint16_t v_rom_read(uint8_t va8_1) {
    assert(g_v.powered && g_v.oe_enabled && g_v.reset_n);
    assert((g_v.latched_hi & 0x80u) != 0u); /* /M3 must be HIGH for Genesis mode */
    uint32_t a = full_addr(va8_1);
    if (g_v.ssf2_mapper && a >= 0x380000u && a < 0x400000u) {
        uint32_t bank_off = (uint32_t)g_v.ssf2_bank7 * 0x80000u + (a - 0x380000u);
        return (uint16_t)(((uint16_t)g_v.rom[bank_off] << 8) | g_v.rom[bank_off + 1u]);
    }
    if (a + 1u >= g_v.rom_size) return 0xFFFFu;
    return (uint16_t)(((uint16_t)g_v.rom[a] << 8) | g_v.rom[a + 1u]);
}
static void v_time_wr(uint8_t reg_va7_1, uint8_t val) {
    assert(g_v.powered && g_v.oe_enabled);
    if (reg_va7_1 == 0x78u) { /* $A130F1 */
        g_v.sram_enabled = ((val & 0x01u) != 0u);
    } else if (reg_va7_1 == 0x7Fu && g_v.ssf2_mapper) { /* $A130FF */
        g_v.ssf2_bank7 = val;
    }
}
static uint8_t v_sram_rd(uint8_t va8_1, bool odd) {
    assert(g_v.powered && g_v.oe_enabled && g_v.has_sram && g_v.sram_enabled && odd);
    uint32_t a = full_addr(va8_1) | 1u;
    assert(a >= 0x200001u && a <= 0x203FFFu);
    return g_v.sram[(a - 0x200001u) / 2u];
}
static void v_sram_wr(uint8_t va8_1, uint8_t val, bool odd) {
    assert(g_v.powered && g_v.oe_enabled && g_v.has_sram && g_v.sram_enabled && odd);
    uint32_t a = full_addr(va8_1) | 1u;
    assert(a >= 0x200001u && a <= 0x203FFFu);
    g_v.sram[(a - 0x200001u) / 2u] = val;
}
static void v_leds(bool a, bool e) { (void)a; (void)e; }

static const dg64_hal_t VMD_HAL = {
    .power_set        = v_power,
    .is_powered       = v_is_powered,
    .is_fault         = v_is_fault,
    .is_cart_inserted = v_cart_in,
    .bus_oe_set       = v_oe,
    .set_reset_n      = v_rst,
    .latch_mid        = v_latch_mid,
    .latch_hi         = v_latch_hi,
    .rom_read_word    = v_rom_read,
    .time_write_byte  = v_time_wr,
    .sram_read_byte   = v_sram_rd,
    .sram_write_byte  = v_sram_wr,
    .set_leds         = v_leds,
};

static uint8_t *build_synthetic_md_rom(uint32_t size, const char *title, bool with_sram) {
    uint8_t *rom = calloc(1, size);
    assert(rom != NULL);
    for (uint32_t i = 0; i < size; i++) {
        rom[i] = (uint8_t)((i * 37u + (i >> 9) * 13u + 0x5Au) & 0xFFu);
    }
    memset(rom + 0x100, ' ', 0x100);
    memcpy(rom + 0x100, "SEGA GENESIS    ", 16);
    memcpy(rom + 0x120, title, strlen(title));
    uint32_t end = size - 1u;
    rom[0x1A0] = 0; rom[0x1A1] = 0; rom[0x1A2] = 0; rom[0x1A3] = 0;
    rom[0x1A4] = (uint8_t)(end >> 24);
    rom[0x1A5] = (uint8_t)(end >> 16);
    rom[0x1A6] = (uint8_t)(end >> 8);
    rom[0x1A7] = (uint8_t)(end & 0xFFu);
    if (with_sram) {
        rom[0x1B0] = 'R'; rom[0x1B1] = 'A'; rom[0x1B2] = 0xF8u; rom[0x1B3] = 0x20u;
        /* 8 KB odd-byte SRAM at $200001..$203FFF */
        rom[0x1B4] = 0x00; rom[0x1B5] = 0x20; rom[0x1B6] = 0x00; rom[0x1B7] = 0x01;
        rom[0x1B8] = 0x00; rom[0x1B9] = 0x20; rom[0x1BA] = 0x3F; rom[0x1BB] = 0xFF;
    }
    uint16_t csum = dg64_compute_md_checksum(rom, size);
    rom[0x18E] = (uint8_t)(csum >> 8);
    rom[0x18F] = (uint8_t)(csum & 0xFFu);
    return rom;
}

int main(void) {
    dg64_reader_t r;
    dg64_cart_info_t info;

    /* Test 1: Standard 2 MB Genesis Cart (Sonic 2 style) + Latch-Cache Efficiency */
    memset(&g_v, 0, sizeof(g_v));
    g_v.rom_size = 2u * 1024u * 1024u;
    g_v.rom = build_synthetic_md_rom(g_v.rom_size, "SONIC THE HEDGEHOG 2", false);
    g_v.cart_inserted = true;
    dg64_init(&r, &VMD_HAL);
    assert(dg64_power_up(&r) == 0);
    assert(dg64_probe_header(&r, &info) == 0);
    assert(info.rom_size == g_v.rom_size && !info.has_sram && !info.is_ssf2_mapper);
    uint8_t *dump = malloc(g_v.rom_size);
    assert(dg64_read_rom(&r, &info, dump, g_v.rom_size) == 0);
    assert(memcmp(dump, g_v.rom, g_v.rom_size) == 0);
    assert(dg64_compute_md_checksum(dump, info.rom_size) == info.header_checksum);
    /* Verify latch caching: 2MB / 512B = 4096 mid latches, 2MB / 128KB = 16 hi latches (tiny overhead!) */
    assert(g_v.latch_mid_writes <= 4100u && g_v.latch_hi_writes <= 20u);
    dg64_power_down(&r);
    assert(!g_v.unsafe_drive_while_off && !g_v.powered && !g_v.oe_enabled);
    free(dump); free(g_v.rom);
    printf("  [PASS] 2 MB Genesis ROM byte-exact dump + header checksum + latch cache verified\n");

    /* Test 2: 4 MB + 8 KB Odd-Byte Battery SRAM (Sonic 3 / Phantasy Star IV /TIME unlock) */
    memset(&g_v, 0, sizeof(g_v));
    g_v.rom_size = 4u * 1024u * 1024u;
    g_v.rom = build_synthetic_md_rom(g_v.rom_size, "PHANTASY STAR IV", true);
    g_v.has_sram = true;
    g_v.cart_inserted = true;
    for (uint32_t i = 0; i < 8192u; i++) g_v.sram[i] = (uint8_t)(i ^ 0xA5u);
    dg64_init(&r, &VMD_HAL);
    assert(dg64_power_up(&r) == 0);
    assert(dg64_probe_header(&r, &info) == 0);
    assert(info.has_sram && info.sram_is_odd_bytes && info.sram_size == 8192u);
    uint8_t sram_rd[8192], sram_wr[8192];
    assert(dg64_read_sram(&r, &info, sram_rd, sizeof(sram_rd)) == 0);
    assert(memcmp(sram_rd, g_v.sram, 8192u) == 0);
    assert(!g_v.sram_enabled); /* Must re-lock after read! */
    for (uint32_t i = 0; i < 8192u; i++) sram_wr[i] = (uint8_t)(~sram_rd[i]);
    assert(dg64_write_sram(&r, &info, sram_wr, sizeof(sram_wr)) == 0);
    assert(!g_v.sram_enabled); /* Must re-lock after write! */
    assert(memcmp(g_v.sram, sram_wr, 8192u) == 0);
    dg64_power_down(&r);
    assert(!g_v.unsafe_drive_while_off);
    free(g_v.rom);
    printf("  [PASS] 4 MB + 8 KB /TIME odd-byte battery SRAM read/write/re-lock verified\n");

    /* Test 3: 5 MB (40 Mbit) Super Street Fighter II /TIME Bank-Switcher */
    memset(&g_v, 0, sizeof(g_v));
    g_v.rom_size = 5u * 1024u * 1024u;
    g_v.rom = build_synthetic_md_rom(g_v.rom_size, "SUPER STREET FIGHTER 2", false);
    g_v.ssf2_mapper = true;
    g_v.ssf2_bank7 = 7u;
    g_v.cart_inserted = true;
    dg64_init(&r, &VMD_HAL);
    assert(dg64_power_up(&r) == 0);
    assert(dg64_probe_header(&r, &info) == 0);
    assert(info.is_ssf2_mapper && info.rom_size == 5u * 1024u * 1024u);
    dump = malloc(g_v.rom_size);
    assert(dg64_read_rom(&r, &info, dump, g_v.rom_size) == 0);
    assert(memcmp(dump, g_v.rom, g_v.rom_size) == 0);
    assert(g_v.ssf2_bank7 == 7u);
    dg64_power_down(&r);
    assert(!g_v.unsafe_drive_while_off);
    free(dump); free(g_v.rom);
    printf("  [PASS] 5 MB (40 Mbit) SSF2 /TIME 512 KB bank-switched ROM byte-exact dump verified\n");

    /* Test 4: Missing Cartridge & AP2171 Overcurrent Fault Protection */
    memset(&g_v, 0, sizeof(g_v));
    g_v.cart_inserted = false;
    dg64_init(&r, &VMD_HAL);
    assert(dg64_power_up(&r) == -1 && !g_v.powered && !g_v.oe_enabled);
    g_v.cart_inserted = true;
    g_v.fault = true;
    assert(dg64_power_up(&r) == -2 && !g_v.powered && !g_v.oe_enabled && !g_v.unsafe_drive_while_off);
    printf("  [PASS] Missing /CART detection & AP2171 overcurrent fault safe isolation verified\n");

    /* Test 5: JECD Binary USB-C Protocol Framing + CRC-16/CCITT-FALSE Corruption Detection */
    uint8_t frame[64];
    const uint8_t msg[8] = {'J','E','S','-','D','G','6','4'};
    int flen = jecd_encode_frame(JECD_CMD_PING, 0, msg, 8u, frame, sizeof(frame));
    assert(flen == 18);
    uint8_t rx_cmd = 0, rx_st = 0;
    const uint8_t *rx_pay = NULL;
    uint16_t rx_plen = 0;
    assert(jecd_decode_frame(frame, (uint32_t)flen, &rx_cmd, &rx_st, &rx_pay, &rx_plen) == 18);
    assert(rx_cmd == JECD_CMD_PING && rx_st == 0 && rx_plen == 8u && memcmp(rx_pay, msg, 8u) == 0);
    frame[10] ^= 0x04u; /* Flip 1 bit -> CRC-16 MUST reject! */
    assert(jecd_decode_frame(frame, (uint32_t)flen, &rx_cmd, &rx_st, &rx_pay, &rx_plen) == -5);
    printf("  [PASS] JECD USB-C binary framing & CRC-16/CCITT-FALSE verification passed\n");

    printf("ALL JES-DG64 SEGA GENESIS CARTRIDGE DOCK UNIT TESTS PASSED!\n");
    return 0;
}
