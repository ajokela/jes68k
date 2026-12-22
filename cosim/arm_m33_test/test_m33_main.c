/*
 * JES-16 (jes68k) — Real ARMv8-M Cortex-M33 Firmware Verification Suite
 *
 * Executes the ACTUAL RP2350B C11 firmware source files compiled as ARM Cortex-M33
 * Thumb-2 machine code (-mcpu=cortex-m33 -march=armv8-m.main+fp+dsp) on QEMU:
 *   1. CPUID & Hardware FPU verification (confirms genuine ARM Cortex-M33 execution)
 *   2. Full RP2350B System Controller suite (jes16_boot, jes16_fat32, jes16_w25q,
 *      jes16_cli, jes16_hid_kbd, jes16_menu) via test_sysctrl_main()
 *   3. Full MC68030 Bootinfo TLV & Day-1 ROM suite via test_bootinfo_main()
 *   4. Compact RP2350B-SRAM-safe JES-DG64 Genesis Cart Dock + JECD Protocol suite
 *      (ROM read + MD checksum, /TIME odd-byte SRAM read/write/re-lock, power safety,
 *      and CRC-16/CCITT JECD frame encode/decode/corruption rejection).
 */
#include "dg64_hw.h"
#include "jecd_protocol.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern int test_sysctrl_main(void);
extern int test_bootinfo_main(void);
extern uint32_t m33_get_heap_peak_bytes(void);

/* ============================================================================
 * Compact RP2350B-SRAM-Safe Virtual Genesis Cartridge + JECD Protocol Test
 * ============================================================================ */
typedef struct {
    bool     powered;
    bool     oe_enabled;
    bool     cart_inserted;
    bool     has_sram;
    bool     sram_enabled;
    bool     unsafe_drive;
    uint32_t rom_size;
    uint8_t  mid_latch;
    uint8_t  hi_latch;
    uint8_t  sram[2048];
    uint16_t hdr_csum;
} m33_vcart_t;

static m33_vcart_t g_vc;

static uint8_t vcart_rom_byte(uint32_t off) {
    if (off >= 0x100u && off < 0x200u) {
        static const char hdr16[17] = "SEGA GENESIS    ";
        static const char title[17] = "JES16 ARM M33   ";
        if (off < 0x110u) return (uint8_t)hdr16[off - 0x100u];
        if (off >= 0x120u && off < 0x130u) return (uint8_t)title[off - 0x120u];
        if (off == 0x18Eu) return (uint8_t)(g_vc.hdr_csum >> 8);
        if (off == 0x18Fu) return (uint8_t)(g_vc.hdr_csum & 0xFFu);
        if (off >= 0x1A0u && off <= 0x1A3u) return 0u;
        if (off >= 0x1A4u && off <= 0x1A7u) {
            uint32_t end = g_vc.rom_size - 1u;
            return (uint8_t)((end >> ((0x1A7u - off) * 8u)) & 0xFFu);
        }
        if (g_vc.has_sram) {
            if (off == 0x1B0u) return 'R';
            if (off == 0x1B1u) return 'A';
            if (off == 0x1B2u) return 0xF8u;
            if (off == 0x1B3u) return 0x20u;
            if (off == 0x1B4u) return 0x00u;
            if (off == 0x1B5u) return 0x20u;
            if (off == 0x1B6u) return 0x00u;
            if (off == 0x1B7u) return 0x01u;
            if (off == 0x1B8u) return 0x00u;
            if (off == 0x1B9u) return 0x20u;
            if (off == 0x1BAu) return 0x0Fu;
            if (off == 0x1BBu) return 0xFFu;
        }
        return ' ';
    }
    return (uint8_t)((off * 37u + (off >> 9) * 13u + 0x5Au) & 0xFFu);
}

static bool vc_power_set(bool en) { g_vc.powered = en; return true; }
static bool vc_is_powered(void) { return g_vc.powered; }
static bool vc_is_fault(void) { return false; }
static bool vc_is_inserted(void) { return g_vc.cart_inserted; }
static void vc_bus_oe(bool en) { if (en && !g_vc.powered) g_vc.unsafe_drive = true; g_vc.oe_enabled = en; }
static void vc_set_reset_n(bool high) { (void)high; }
static void vc_latch_mid(uint8_t v) { g_vc.mid_latch = v; }
static void vc_latch_hi(uint8_t v)  { g_vc.hi_latch = v; }
static void vc_set_leds(bool act, bool err) { (void)act; (void)err; }

static uint32_t vc_cur_byte_addr(uint8_t va8_1) {
    return ((uint32_t)(g_vc.hi_latch & 0x7Fu) << 17) |
           ((uint32_t)g_vc.mid_latch << 9) |
           ((uint32_t)va8_1 << 1);
}

static uint16_t vc_rom_read_word(uint8_t va8_1) {
    if (!g_vc.powered || !g_vc.oe_enabled) g_vc.unsafe_drive = true;
    uint32_t a = vc_cur_byte_addr(va8_1);
    if (a + 1u < g_vc.rom_size) {
        return (uint16_t)(((uint16_t)vcart_rom_byte(a) << 8) | vcart_rom_byte(a + 1u));
    }
    return 0xFFFFu;
}

static void vc_time_write_byte(uint8_t reg_va7_1, uint8_t val) {
    if (!g_vc.powered || !g_vc.oe_enabled) g_vc.unsafe_drive = true;
    if (reg_va7_1 == 0x78u) { /* $A130F1 SRAM control */
        g_vc.sram_enabled = (val & 1u) != 0u;
    }
}

static uint8_t vc_sram_read_byte(uint8_t va8_1, bool odd_byte) {
    (void)odd_byte;
    if (!g_vc.powered || !g_vc.oe_enabled || !g_vc.sram_enabled) g_vc.unsafe_drive = true;
    uint32_t a = vc_cur_byte_addr(va8_1);
    uint32_t idx = (a - 0x200000u) >> 1;
    return (idx < sizeof(g_vc.sram)) ? g_vc.sram[idx] : 0xFFu;
}

static void vc_sram_write_byte(uint8_t va8_1, uint8_t val, bool odd_byte) {
    (void)odd_byte;
    if (!g_vc.powered || !g_vc.oe_enabled || !g_vc.sram_enabled) g_vc.unsafe_drive = true;
    uint32_t a = vc_cur_byte_addr(va8_1);
    uint32_t idx = (a - 0x200000u) >> 1;
    if (idx < sizeof(g_vc.sram)) g_vc.sram[idx] = val;
}

static const dg64_hal_t M33_DG64_HAL = {
    .power_set        = vc_power_set,
    .is_powered       = vc_is_powered,
    .is_fault         = vc_is_fault,
    .is_cart_inserted = vc_is_inserted,
    .bus_oe_set       = vc_bus_oe,
    .set_reset_n      = vc_set_reset_n,
    .latch_mid        = vc_latch_mid,
    .latch_hi         = vc_latch_hi,
    .rom_read_word    = vc_rom_read_word,
    .time_write_byte  = vc_time_write_byte,
    .sram_read_byte   = vc_sram_read_byte,
    .sram_write_byte  = vc_sram_write_byte,
    .set_leds         = vc_set_leds,
};

static void test_dg64_and_jecd_on_m33(void) {
    memset(&g_vc, 0, sizeof(g_vc));
    g_vc.rom_size = 64u * 1024u;
    g_vc.cart_inserted = true;
    g_vc.has_sram = true;
    for (uint32_t i = 0; i < sizeof(g_vc.sram); i++) g_vc.sram[i] = (uint8_t)(i ^ 0x5Au);

    /* Compute expected Genesis ROM checksum over 0x200..rom_size */
    uint16_t sum = 0u;
    for (uint32_t i = 0x200u; i < g_vc.rom_size; i += 2u) {
        sum = (uint16_t)(sum + (((uint16_t)vcart_rom_byte(i) << 8) | vcart_rom_byte(i + 1u)));
    }
    g_vc.hdr_csum = sum;

    dg64_reader_t r;
    dg64_cart_info_t info;
    dg64_init(&r, &M33_DG64_HAL);
    assert(dg64_power_up(&r) == 0);
    assert(dg64_probe_header(&r, &info) == 0);
    assert(info.rom_size == 65536u && info.has_sram && info.sram_is_odd_bytes && info.sram_size == 2048u);

    /* Full 64 KB Genesis ROM dump + Mega Drive checksum verify */
    static uint8_t dump[65536];
    assert(dg64_read_rom(&r, &info, dump, sizeof(dump)) == 0);
    for (uint32_t i = 0; i < sizeof(dump); i++) assert(dump[i] == vcart_rom_byte(i));
    assert(dg64_compute_md_checksum(dump, sizeof(dump)) == info.header_checksum);

    /* 2 KB /TIME odd-byte SRAM read + inverted write + automatic re-lock verify */
    static uint8_t sram_rd[2048], sram_wr[2048];
    assert(dg64_read_sram(&r, &info, sram_rd, sizeof(sram_rd)) == 0);
    assert(memcmp(sram_rd, g_vc.sram, sizeof(sram_rd)) == 0);
    assert(!g_vc.sram_enabled);
    for (uint32_t i = 0; i < sizeof(sram_wr); i++) sram_wr[i] = (uint8_t)(~sram_rd[i]);
    assert(dg64_write_sram(&r, &info, sram_wr, sizeof(sram_wr)) == 0);
    assert(!g_vc.sram_enabled);
    assert(memcmp(g_vc.sram, sram_wr, sizeof(sram_wr)) == 0);

    /* Verify JECD binary protocol framing & CRC-16/CCITT-FALSE on ARM Cortex-M33 */
    static uint8_t wire[128];
    const uint8_t ping_pl[4] = { 'J', 'E', 'S', '1' };
    int flen = jecd_encode_frame(JECD_CMD_PING, 0u, ping_pl, 4u, wire, sizeof(wire));
    assert(flen == 14);
    uint8_t cmd_out = 0u, st_out = 0xFFu;
    const uint8_t *pl_out = NULL;
    uint16_t len_out = 0u;
    assert(jecd_decode_frame(wire, (uint32_t)flen, &cmd_out, &st_out, &pl_out, &len_out) == flen);
    assert(cmd_out == JECD_CMD_PING && st_out == 0u && len_out == 4u && memcmp(pl_out, ping_pl, 4u) == 0);
    wire[5] ^= 0x01u; /* Flip 1 bit -> CRC-16 must reject! */
    assert(jecd_decode_frame(wire, (uint32_t)flen, &cmd_out, &st_out, &pl_out, &len_out) < 0);

    dg64_power_down(&r);
    assert(!g_vc.unsafe_drive && !g_vc.powered && !g_vc.oe_enabled);
    printf("  [PASS] ARM Cortex-M33 JES-DG64 Cart Reader (64KB ROM + checksum + /TIME SRAM) & JECD CRC-16 verified\n");
}

int main(void) {
    volatile uint32_t cpuid = *(volatile uint32_t *)0xE000ED00u;
    uint32_t partno = (cpuid >> 4) & 0xFFFu;
    printf("=== JES-16 Real ARMv8-M Cortex-M33 Firmware Verification (QEMU mps2-an505) ===\n");
    printf("  [INFO] SCB->CPUID = 0x%08lX (PartNo=0x%03lX -> ARM Cortex-M33)\n",
           (unsigned long)cpuid, (unsigned long)partno);
    assert(partno == 0xD21u && "Expected genuine ARM Cortex-M33 (PartNo 0xD21)!");

    /* Exercise hardware single-precision VFPv5 FPU (matches RP2350B -mfloat-abi=softfp) */
    volatile float a = 25.0f, b = 1.984f;
    volatile float c = a * b;
    assert(c > 49.59f && c < 49.61f);

    assert(test_sysctrl_main() == 0);
    assert(test_bootinfo_main() == 0);
    test_dg64_and_jecd_on_m33();

    uint32_t heap_peak = m33_get_heap_peak_bytes();
    printf("==================================================================================\n");
    printf("  ARM CORTEX-M33 FIRMWARE SUITE PASSED (0 ARM faults, peak heap=%lu KB)\n",
           (unsigned long)(heap_peak / 1024u));
    printf("==================================================================================\n");
    return 0;
}
