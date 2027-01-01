/* The microSD card on the SPI bus: a card that answers byte by byte, also a slow, a small, a locked and a dying one */
#include "jes68k_sdspi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

enum { SECTORS = 64 };
static struct {
    uint8_t  img[SECTORS * 512];
    bool     in, sdhc, awake, app, cs, fast, locked, bad_crc, status_bad, no_token;
    int      slow_start, busy;                 /* ACMD41 answers "not yet" so often; bytes of 0 after a write; -1 = for ever */
    uint8_t  cmd[6], q[600]; int ncmd, nq, pq, data, busy_left;
    uint32_t wr_at, clocks_high, ms, idles, writes;
} c;

static void say(uint8_t b) { c.q[c.nq++] = b; }
static uint32_t at(uint32_t arg) { return c.sdhc ? arg * 512u : arg; }
static void command(void) {
    uint32_t arg = (uint32_t)c.cmd[1] << 24 | (uint32_t)c.cmd[2] << 16 | (uint32_t)c.cmd[3] << 8 | c.cmd[4];
    bool app = c.app; c.app = false; c.nq = c.pq = 0;
    say(0xFF);
    switch (c.cmd[0] & 0x3F) {
    case 0:  CHECK(c.cmd[5] == 0x95 && c.clocks_high >= 10); c.awake = false; say(0x01); break;
    case 8:  if (!c.sdhc) { say(0x05); break; } CHECK(c.cmd[5] == 0x87); say(0x01); say(0); say(0); say(1); say((uint8_t)arg); break;
    case 55: c.app = true; say(c.awake ? 0 : 1); break;
    case 41: CHECK(app); if (c.slow_start > 0) { c.slow_start--; say(1); } else { c.awake = true; say(0); } break;
    case 58: say(0); say(c.sdhc ? 0xC0 : 0x80); say(0xFF); say(0x80); say(0); break;
    case 13: say(0); say(c.status_bad ? 0x04 : 0x00); break;
    case 17: if (at(arg) + 512u > sizeof(c.img) || at(arg) % 512u) { say(0x40); break; }
             say(0); if (c.no_token) break; say(0xFF); say(0xFF); say(0xFE);
             for (int i = 0; i < 512; i++) say(c.img[at(arg) + (uint32_t)i]);
             say(0x12); say(0x34); break;
    case 24: if (at(arg) + 512u > sizeof(c.img) || at(arg) % 512u) { say(0x40); break; }
             c.wr_at = at(arg); c.data = -1; say(0); break;
    default: say(0x04);
    }
}
static uint8_t xfer(void *ctx, uint8_t out) {
    (void)ctx;
    if (!c.cs) { c.clocks_high++; return 0xFF; }
    if (!c.in) return 0xFF;
    if (c.busy_left != 0) { if (c.busy_left > 0) c.busy_left--; return 0x00; }
    uint8_t in = c.pq < c.nq ? c.q[c.pq++] : 0xFF;
    if (c.data == -1 && c.pq >= c.nq) { if (out == 0xFE) c.data = 1; return in; }   /* waiting for the start of the data */
    if (c.data >= 1) {
        static uint8_t sec[512];
        if (c.data <= 512) sec[c.data - 1] = out;
        if (++c.data == 515) {
            c.data = 0; c.nq = c.pq = 0;
            say(c.locked ? 0x0D : c.bad_crc ? 0x0B : 0xE5);                         /* the upper three bits are anything */
            if (!c.locked && !c.bad_crc) { memcpy(&c.img[c.wr_at], sec, 512); c.writes++; c.busy_left = 0; }
        }
        return 0xFF;
    }
    if (c.data == 0 && c.nq == 1 && (in & 0x1F) == 0x05) { c.nq = c.pq = 0; c.busy_left = c.busy; return in; }
    if (c.ncmd == 0 && (out & 0xC0) != 0x40) return in;
    c.cmd[c.ncmd++] = out;
    if (c.ncmd == 6) { c.ncmd = 0; command(); }
    return in;
}
static void sel(void *ctx, bool on) { (void)ctx; c.cs = on; c.ncmd = 0; if (!on) { c.nq = c.pq = 0; c.data = 0; } }
static void fast(void *ctx) { (void)ctx; CHECK(c.awake); c.fast = true; }
static uint32_t ms(void *ctx) { (void)ctx; return c.ms++; }
static void idle(void *ctx) { (void)ctx; c.idles++; }

static jes68k_sd_t card(bool sdhc) {
    memset(&c, 0, sizeof(c));
    c.in = true; c.sdhc = sdhc;
    for (uint32_t i = 0; i < sizeof(c.img); i++) c.img[i] = (uint8_t)(i * 31u + (i >> 9));
    return (jes68k_sd_t){ .xfer = xfer, .select = sel, .fast = fast, .now_ms = ms, .idle = idle };
}

int main(void) {
    static uint8_t in[512], out[512];
    for (int i = 0; i < 512; i++) in[i] = (uint8_t)(i * 7 + 0x5A);
    for (int k = 0; k < 2; k++) {
        jes68k_sd_t sd = card(k == 1);
        c.slow_start = 5; c.busy = 300;
        CHECK(jes68k_sd_start(&sd) == 0 && sd.sdhc == (k == 1) && c.fast && !c.cs && c.idles >= 5);
        CHECK(jes68k_sd_read(&sd, 9, out) == 0 && !memcmp(out, &c.img[9 * 512], 512) && !c.cs);
        c.idles = 0;
        CHECK(jes68k_sd_write(&sd, 9, in) == 0 && !memcmp(in, &c.img[9 * 512], 512) && !c.cs && c.writes == 1 && c.idles > 0);
        CHECK(jes68k_sd_read(&sd, 9, out) == 0 && !memcmp(out, in, 512));
        CHECK(jes68k_sd_read(&sd, 10, out) == 0 && !memcmp(out, &c.img[10 * 512], 512));
        CHECK(jes68k_sd_read(&sd, SECTORS, out) != 0 && jes68k_sd_write(&sd, SECTORS, in) != 0 && !c.cs);
        c.locked = true;     CHECK(jes68k_sd_write(&sd, 1, in) != 0 && !c.cs); c.locked = false;
        c.bad_crc = true;    CHECK(jes68k_sd_write(&sd, 1, in) != 0);          c.bad_crc = false;
        c.status_bad = true; CHECK(jes68k_sd_write(&sd, 1, in) != 0);          c.status_bad = false;
        c.no_token = true;   CHECK(jes68k_sd_read(&sd, 1, out) != 0 && !c.cs); c.no_token = false;
        CHECK(jes68k_sd_read(&sd, 2, out) == 0 && !memcmp(out, &c.img[2 * 512], 512));
        c.busy = -1; c.ms = 0; CHECK(jes68k_sd_write(&sd, 1, in) != 0 && c.ms >= 500 && c.ms < 5000 && !c.cs);   /* never ready again */
        jes68k_sd_t none = card(k == 1); c.in = false; CHECK(jes68k_sd_start(&none) != 0 && !c.cs);
        jes68k_sd_t dead = card(k == 1); c.slow_start = 1 << 30; c.ms = 0; CHECK(jes68k_sd_start(&dead) != 0 && c.ms >= 1000 && c.ms < 9000 && !c.cs);
    }
    printf("  [PASS] microSD over SPI: old and SDHC cards, slow start, reading, writing; locked, failing, stuck or missing card reported\n");
    return 0;
}
