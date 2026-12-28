/*
 * JES-DG64 command handler (dg64_dock.c) against a virtual cartridge: what goes in over USB, what comes out,
 * and above all when the slot has 5 V.
 */
#include "dg64_dock.h"
#include "jecd_protocol.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    uint8_t  rom[0x40000];
    uint8_t  sram[0x2000];
    bool     inserted, powered, fault, oe, led_err;
    uint8_t  mid, hi, sram_on;
    uint32_t sram_writes;
    uint32_t pull_after_reads;  /* 0 = never */
} v;

static bool v_power(bool on)     { v.powered = on && !v.fault; if (!v.powered) v.sram_on = 0u; return v.powered == on; }
static bool v_powered(void)      { return v.powered; }
static bool v_fault(void)        { return v.fault; }
static bool v_inserted(void)     { return v.inserted; }
static void v_oe(bool on)        { v.oe = on; }
static void v_reset(bool high)   { (void)high; }
static void v_mid(uint8_t b)     { v.mid = b; }
static void v_hi(uint8_t b)      { v.hi = b; }
static void v_leds(bool a, bool e) { (void)a; v.led_err = e; }
static uint32_t v_addr(uint8_t lo) { return ((uint32_t)(v.hi & 0x7Fu) << 17) | ((uint32_t)v.mid << 9) | ((uint32_t)lo << 1); }
static uint16_t v_read(uint8_t lo) {
    assert(v.powered && v.oe);
    if (v.pull_after_reads != 0u && --v.pull_after_reads == 0u) v.inserted = false;
    uint32_t a = v_addr(lo);
    if (!v.inserted || a + 1u >= sizeof(v.rom)) return 0xFFFFu;
    return (uint16_t)(((uint16_t)v.rom[a] << 8) | v.rom[a + 1u]);
}
static void v_time(uint8_t reg, uint8_t val) { if (reg == 0x78u) v.sram_on = val & 1u; }
static uint8_t v_sread(uint8_t lo, bool odd) {
    uint32_t a = v_addr(lo) + (odd ? 1u : 0u);
    assert(v.powered && v.sram_on && a >= 0x200001u && a <= 0x203FFFu);
    return v.sram[(a - 0x200001u) / 2u];
}
static void v_swrite(uint8_t lo, uint8_t val, bool odd) {
    uint32_t a = v_addr(lo) + (odd ? 1u : 0u);
    assert(v.powered && v.sram_on && a >= 0x200001u && a <= 0x203FFFu);
    v.sram[(a - 0x200001u) / 2u] = val;
    v.sram_writes++;
}

static const dg64_hal_t HAL = {
    .power_set = v_power, .is_powered = v_powered, .is_fault = v_fault, .is_cart_inserted = v_inserted,
    .bus_oe_set = v_oe, .set_reset_n = v_reset, .latch_mid = v_mid, .latch_hi = v_hi, .rom_read_word = v_read,
    .time_write_byte = v_time, .sram_read_byte = v_sread, .sram_write_byte = v_swrite, .set_leds = v_leds,
};

static uint8_t  g_reply[JECD_FRAME_MAX];
static uint32_t g_reply_len, g_replies;
static uint32_t g_now = 1000u;
static dg64_dock_t g_dock;

static void on_send(void *ctx, const uint8_t *frame, uint32_t len) {
    (void)ctx;
    memcpy(g_reply, frame, len);
    g_reply_len = len;
    g_replies++;
}

/* Sends one command; returns the status of the reply, -1 without one */
static int ask(uint8_t cmd, const void *payload, uint16_t plen, const uint8_t **out, uint16_t *out_len) {
    static uint8_t f[JECD_FRAME_MAX];
    int n = jecd_encode_frame(cmd, 0u, payload, plen, f, sizeof(f));
    assert(n > 0);
    g_replies = 0u;
    dg64_dock_receive(&g_dock, f, (uint32_t)n, g_now);
    if (g_replies == 0u) return -1;
    assert(g_replies == 1u);
    uint8_t rc = 0u, st = 0u;
    const uint8_t *p = NULL;
    uint16_t pl = 0u;
    assert(jecd_decode_frame(g_reply, g_reply_len, &rc, &st, &p, &pl) == (int)g_reply_len && rc == cmd);
    if (out) *out = p;
    if (out_len) *out_len = pl;
    return st;
}

static int ask_read(uint8_t cmd, uint32_t addr, uint16_t len, const uint8_t **out, uint16_t *out_len) {
    const uint8_t req[6] = { (uint8_t)addr, (uint8_t)(addr >> 8), (uint8_t)(addr >> 16), (uint8_t)(addr >> 24),
                             (uint8_t)len, (uint8_t)(len >> 8) };
    return ask(cmd, req, 6u, out, out_len);
}

static void poll(bool button, bool host) { dg64_dock_poll(&g_dock, g_now, button, host); }

static void insert(const char *console, bool sram) {
    memset(&v, 0, sizeof(v));
    for (uint32_t i = 0; i < sizeof(v.rom); i++) v.rom[i] = (uint8_t)(i * 7u + (i >> 8));
    for (uint32_t i = 0; i < sizeof(v.sram); i++) v.sram[i] = (uint8_t)(i ^ 0x3Cu);
    memset(v.rom + 0x100, ' ', 0x100);
    memcpy(v.rom + 0x100, console, strlen(console));
    memcpy(v.rom + 0x120, "TEST CARTRIDGE", 14);
    const uint8_t range[8] = { 0, 0, 0, 0, 0x00, 0x03, 0xFF, 0xFF };
    memcpy(v.rom + 0x1A0, range, 8);
    const uint8_t ram[12] = { 'R', 'A', 0xF8, 0x20, 0x00, 0x20, 0x00, 0x01, 0x00, 0x20, 0x3F, 0xFF };
    if (sram) memcpy(v.rom + 0x1B0, ram, 12);
    v.inserted = true;
    dg64_dock_init(&g_dock, &HAL, on_send, NULL);
    poll(false, true);
}

int main(void) {
    const uint8_t *p = NULL;
    uint16_t n = 0u;

    /* Ping needs no 5 V and says whether a cartridge is in the slot */
    insert("SEGA GENESIS", true);
    assert(ask(JECD_CMD_PING, NULL, 0u, &p, &n) == 0 && n == 6u && p[0] == JECD_DOCK_GENESIS_64);
    assert(memcmp(p + 1, "DG64", 4) == 0 && p[5] == JECD_PING_CART && !v.powered);
    v.inserted = false;
    assert(ask(JECD_CMD_PING, NULL, 0u, &p, &n) == 0 && p[5] == 0u);
    printf("  [PASS] PING reports the cartridge without switching the slot on\n");

    /* Probe, read, power off */
    insert("SEGA GENESIS", true);
    assert(ask_read(JECD_CMD_READ_ROM, 0u, 16u, &p, &n) == JECD_ST_NOT_OPEN);
    assert(ask(JECD_CMD_PROBE_CART, NULL, 0u, &p, &n) == 0 && n == 52u && v.powered);
    assert(memcmp(p, "TEST CARTRIDGE", 14) == 0 && p[48] == 0 && p[49] == 4 && p[50] == 0 && p[51] == 0);
    assert(ask_read(JECD_CMD_READ_ROM, 0x1F000u, 1024u, &p, &n) == 0 && n == 1024u && memcmp(p, v.rom + 0x1F000, 1024) == 0);
    assert(ask_read(JECD_CMD_READ_ROM, 0u, 3u, &p, &n) == JECD_ST_BAD_REQUEST);
    assert(ask_read(JECD_CMD_READ_SRAM, 0x1C00u, 1024u, &p, &n) == 0 && n == 1024u && memcmp(p, v.sram + 0x1C00, 1024) == 0);
    assert(ask_read(JECD_CMD_READ_SRAM, 0x1C01u, 1024u, &p, &n) == JECD_ST_BAD_REQUEST);
    assert(ask_read(JECD_CMD_READ_SRAM, 0xFFFFFF00u, 1024u, &p, &n) == JECD_ST_BAD_REQUEST); /* offset + length wraps round */
    assert(v.sram_on == 0u && v.sram_writes == 0u);
    assert(ask(JECD_CMD_POWER_OFF, NULL, 0u, &p, &n) == 0 && !v.powered && !v.oe);
    assert(ask_read(JECD_CMD_READ_ROM, 0u, 16u, &p, &n) == JECD_ST_NOT_OPEN);
    printf("  [PASS] PROBE / READ_ROM / READ_SRAM / POWER_OFF; bad ranges refused\n");

    /* Headers that start with a space are Sega's own variant */
    insert(" SEGA MEGA DRIVE", false);
    assert(ask(JECD_CMD_PROBE_CART, NULL, 0u, &p, &n) == 0 && v.powered);
    printf("  [PASS] Header with a leading space accepted\n");

    /* A failed probe leaves no 5 V behind */
    insert("NINTENDO", false);
    assert(ask(JECD_CMD_PROBE_CART, NULL, 0u, &p, &n) == JECD_ST_BAD_HEADER && !v.powered && !v.oe && v.led_err);
    insert("SEGA GENESIS", false);
    v.inserted = false;
    assert(ask(JECD_CMD_PROBE_CART, NULL, 0u, &p, &n) == JECD_ST_NO_CART && !v.powered);
    insert("SEGA GENESIS", false);
    v.fault = true;
    assert(ask(JECD_CMD_PROBE_CART, NULL, 0u, &p, &n) == JECD_ST_FAULT && !v.powered);
    printf("  [PASS] No 5 V after a failed probe (wrong header, no cartridge, overload)\n");

    /* Pulled while idle */
    insert("SEGA GENESIS", false);
    assert(ask(JECD_CMD_PROBE_CART, NULL, 0u, &p, &n) == 0);
    v.inserted = false;
    poll(false, true);
    assert(!v.powered && !v.oe);
    v.inserted = true;
    poll(false, true);
    assert(!v.powered && ask_read(JECD_CMD_READ_ROM, 0u, 16u, &p, &n) == JECD_ST_NOT_OPEN); /* maybe another cartridge now */

    /* Pulled in the middle of a block: an error, never a block of 0xFF with a good CRC */
    insert("SEGA GENESIS", false);
    assert(ask(JECD_CMD_PROBE_CART, NULL, 0u, &p, &n) == 0);
    v.pull_after_reads = 100u;
    assert(ask_read(JECD_CMD_READ_ROM, 0x8000u, 1024u, &p, &n) == JECD_ST_NO_CART && n == 0u && !v.powered);
    printf("  [PASS] Pulled cartridge: 5 V off at once, no made-up data\n");

    /* Overload while reading */
    insert("SEGA GENESIS", false);
    assert(ask(JECD_CMD_PROBE_CART, NULL, 0u, &p, &n) == 0);
    v.fault = true;
    poll(false, true);
    assert(!v.powered);

    /* ACTION button, a host that is gone, a host that forgot to switch off */
    insert("SEGA GENESIS", false);
    assert(ask(JECD_CMD_PROBE_CART, NULL, 0u, &p, &n) == 0);
    poll(true, true);
    assert(!v.powered);
    assert(ask(JECD_CMD_PROBE_CART, NULL, 0u, &p, &n) == 0);
    poll(false, false);
    assert(!v.powered);
    assert(ask(JECD_CMD_PROBE_CART, NULL, 0u, &p, &n) == 0);
    g_now += DG64_IDLE_OFF_MS - 1u;
    poll(false, true);
    assert(v.powered);
    assert(ask(JECD_CMD_PING, NULL, 0u, &p, &n) == 0); /* a ping does not keep the slot on */
    g_now += 1u;
    poll(false, true);
    assert(!v.powered);
    printf("  [PASS] 5 V off by the ACTION button, when the host is gone and after %u s without a command\n", DG64_IDLE_OFF_MS / 1000u);

    /* Noise, a damaged frame and half a frame do not block the next command */
    insert("SEGA GENESIS", false);
    uint8_t f[32];
    int len = jecd_encode_frame(JECD_CMD_PING, 0u, NULL, 0u, f, sizeof(f));
    g_replies = 0u;
    dg64_dock_receive(&g_dock, (const uint8_t *)"xxJEJECJJECD", 11u, g_now); /* ends in "JEC" */
    g_now += DG64_PARTIAL_FRAME_MS;
    poll(false, true);
    assert(ask(JECD_CMD_PING, NULL, 0u, &p, &n) == 0);
    f[9] ^= 1u;
    g_replies = 0u;
    dg64_dock_receive(&g_dock, f, (uint32_t)len, g_now);
    assert(g_replies == 0u && ask(JECD_CMD_PING, NULL, 0u, &p, &n) == 0);
    f[9] ^= 1u;
    f[7] = 0x03u; /* claims 768 bytes that never come */
    dg64_dock_receive(&g_dock, f, (uint32_t)len, g_now);
    g_now += DG64_PARTIAL_FRAME_MS;
    poll(false, true);
    assert(ask(JECD_CMD_PING, NULL, 0u, &p, &n) == 0);
    printf("  [PASS] Noise, bad CRC and half a frame do not block the next command\n");

    printf("ALL JES-DG64 COMMAND TESTS PASSED!\n");
    return 0;
}
