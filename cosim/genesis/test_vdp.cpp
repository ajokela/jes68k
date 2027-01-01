// The picture chip (rtl/genesis/jes68k_gen_vdp.v) against our emulator.
//
// The emulator plays a game. Every access that its CPU makes to the picture
// chip goes to the FPGA version as well, transfers from memory included, and
// after each line both pictures must be the same, pixel by pixel. Everything
// that the chip answers to the CPU is compared too.
//
//   test_vdp random [frames]        random memory, registers and scrolling
//   test_vdp demo [frames]          our own demo cartridge
//   test_vdp <file.gen> [frames]    a cartridge file
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "Vjes68k_gen_vdp.h"
#include "verilated.h"
extern "C" {
#include "jes68k_emu.h"
uint16_t tap_genesis_read16(jes68k_genesis_t *g, uint32_t a);
uint8_t  tap_genesis_read8(jes68k_genesis_t *g, uint32_t a);
uint32_t tap_genesis_read32(jes68k_genesis_t *g, uint32_t a);
void tap_genesis_write16(jes68k_genesis_t *g, uint32_t a, uint16_t v);
void tap_genesis_write8(jes68k_genesis_t *g, uint32_t a, uint8_t v);
void tap_genesis_write32(jes68k_genesis_t *g, uint32_t a, uint32_t v);
void tap_genesis_render_scanline(jes68k_genesis_t *g, uint16_t line, uint32_t *fb);
}

static Vjes68k_gen_vdp *dut;
static jes68k_emu_t emu;
static long clocks, lines_ok, accesses, reads_ok, max_render, dma_words;
static int  bad;
static int  mem_wait;

static void tick() {
    dut->clk = 0; dut->eval();
    dut->dma_ack = 0;
    if (dut->dma_req) {
        if (mem_wait == 0) {
            uint32_t a = dut->dma_addr << 1;
            uint16_t w = 0;
            if (a < 0x400000 || a >= 0xE00000) w = jes68k_genesis_read16(&emu.gen, a);
            dut->dma_rdata = w; dut->dma_ack = 1; dma_words++;
            mem_wait = rand() & 3;
        } else mem_wait--;
    }
    dut->eval();
    dut->clk = 1; dut->eval();
    clocks++;
}

static void fail(const char *what) { if (bad++ < 20) printf("  %s\n", what); }

static uint16_t access16(uint32_t a, bool we, int be, uint16_t v) {
    accesses++;
    dut->cpu_cs = 1; dut->cpu_we = we; dut->cpu_addr = (a >> 1) & 15; dut->cpu_be = be; dut->cpu_wdata = v;
    for (int i = 0; i < 2000000; i++) {
        tick();
        if (dut->cpu_ready) { uint16_t r = dut->cpu_rdata; dut->cpu_cs = 0; tick(); return r; }
    }
    printf("[FAIL] the picture chip never answers (address %06X)\n", a); exit(1);
}
static bool is_vdp(uint32_t a) { return (a & 0xE700E0) == 0xC00000 && (a & 0x1F) < 0x10; }

static void check_read(uint32_t a, uint16_t ref, uint16_t got) {
    uint32_t reg = a & 0x1F; char b[160];
    uint16_t mask = reg < 4 ? 0xFFFF : 0;
    if (reg >= 4 && reg < 8) mask = 0x0060;                    // sprite overflow and collision; the rest is timing
    if ((ref ^ got) & mask) { snprintf(b, 160, "read %06X: %04X, should be %04X", a, got, ref); fail(b); } else reads_ok++;
}

extern "C" {
uint16_t tap_genesis_read16(jes68k_genesis_t *g, uint32_t a) {
    a &= 0xFFFFFF; uint16_t r = jes68k_genesis_read16(g, a);
    if (is_vdp(a)) check_read(a, r, access16(a, false, 3, 0));
    return r;
}
uint8_t tap_genesis_read8(jes68k_genesis_t *g, uint32_t a) {
    a &= 0xFFFFFF; uint8_t r = jes68k_genesis_read8(g, a);
    if (is_vdp(a)) { uint16_t w = access16(a, false, (a & 1) ? 1 : 2, 0); if ((a & 0x1F) < 4) check_read(a, r, (a & 1) ? (w & 0xFF) : (w >> 8)); }
    return r;
}
uint32_t tap_genesis_read32(jes68k_genesis_t *g, uint32_t a) { uint32_t h = tap_genesis_read16(g, a); return (h << 16) | tap_genesis_read16(g, a + 2); }
void tap_genesis_write16(jes68k_genesis_t *g, uint32_t a, uint16_t v) {
    a &= 0xFFFFFF;
    if (is_vdp(a)) access16(a, true, 3, v);
    jes68k_genesis_write16(g, a, v);
}
void tap_genesis_write8(jes68k_genesis_t *g, uint32_t a, uint8_t v) {
    a &= 0xFFFFFF;
    if (is_vdp(a)) access16(a, true, (a & 1) ? 1 : 2, (uint16_t)(v << 8 | v));
    jes68k_genesis_write8(g, a, v);
}
void tap_genesis_write32(jes68k_genesis_t *g, uint32_t a, uint32_t v) { tap_genesis_write16(g, a, v >> 16); tap_genesis_write16(g, a + 2, v); }

void tap_genesis_render_scanline(jes68k_genesis_t *g, uint16_t line, uint32_t *fb) {
    dut->line_no = line; dut->line_start = 1; tick(); dut->line_start = 0;
    long t = 1;
    while (dut->render_busy) { tick(); if (++t > 20000) { printf("[FAIL] a line is never finished\n"); exit(1); } }
    if (t > max_render) max_render = t;
    jes68k_genesis_render_scanline(g, line, fb);
    static const uint8_t k[8] = {0, 36, 73, 109, 146, 182, 219, 255};
    bool h40 = g->vdp.reg[12] & 1; int w = h40 ? 320 : 256, x0 = h40 ? 0 : 64;
    dut->px_buf = line & 1;
    int wrong = 0, first = -1; uint32_t got = 0, want = 0;
    for (int x = 0; x < w; x++) {
        dut->px_x = x; tick();
        uint32_t o = dut->px_out; int sh = o >> 9;
        int c[3] = { k[o & 7], k[(o >> 3) & 7], k[(o >> 6) & 7] };
        for (int &q : c) q = sh == 0 ? q >> 1 : sh == 2 ? (q >> 1) + 128 : q;
        uint32_t rgba = 0xFF000000u | c[2] << 16 | c[1] << 8 | c[0];
        uint32_t ref = fb[(16 + line * 2) * 640 + x0 + x * 2];
        if (rgba != ref) { if (!wrong++) { first = x; got = rgba; want = ref; } }
    }
    if (((dut->buf_h40 >> (line & 1)) & 1) != h40) fail("line width");
    if (wrong) {
        char b[200]; const uint8_t *r = g->vdp.reg;
        snprintf(b, 200, "line %d: %d pixels wrong, first x=%d %06X, should be %06X  (regs 0B=%02X 0C=%02X 10=%02X 11=%02X 12=%02X)", line, wrong, first, got & 0xFFFFFF, want & 0xFFFFFF, r[11], r[12], r[16], r[17], r[18]);
        fail(b);
    } else lines_ok++;
}
}

static void reg(int r, int v) { tap_genesis_write16(&emu.gen, 0xC00004, 0x8000 | r << 8 | (v & 0xFF)); }
static void cmd(int code, uint32_t a) {
    tap_genesis_write16(&emu.gen, 0xC00004, (code & 3) << 14 | (a & 0x3FFF));
    tap_genesis_write16(&emu.gen, 0xC00004, (code & 0x3C) << 2 | (a >> 14 & 3));
}
static void dma(int code, uint32_t dst, uint32_t src, int words) {
    reg(19, words); reg(20, words >> 8); reg(21, src >> 1); reg(22, src >> 9); reg(23, src >> 17 & 0x7F);
    cmd(code | 0x20, dst);
}
static int rnd(int n) { return (rand() >> 4) % n; }

static void random_frames(int frames) {
    jes68k_genesis_t *g = &emu.gen;
    for (int f = 0; f < frames; f++) {
        for (int i = 0; i < 65536; i++) g->wram[i] = rnd(256);
        // sparse tiles, so that all layers show through one another
        for (int i = 0; i < 65536; i++) if (rnd(3)) g->wram[i] &= rnd(2) ? 0xF0 : 0x0F;
        reg(1, 0x54); reg(15, 2);
        dma(1, 0, 0xFF0000, 0x8000);
        for (int i = 0; i < 256; i++) g->wram[i] = rnd(256);
        dma(3, 0, 0xFF0000, 64); dma(5, 0, 0xFF0080, 40);
        reg(0, 4); reg(1, rnd(16) ? 0x54 : 0x14); reg(2, rnd(64)); reg(3, rnd(64)); reg(4, rnd(8)); reg(5, rnd(128)); reg(7, rnd(64));
        reg(11, rnd(8)); reg(12, rnd(2) * 0x81 | rnd(2) * 8); reg(13, rnd(64)); reg(16, rnd(4) | rnd(4) << 4);
        reg(17, rnd(2) ? 0 : (rnd(2) << 7 | rnd(32))); reg(18, rnd(2) ? 0 : (rnd(2) << 7 | rnd(32)));
        // a plausible sprite list: on screen, linked in random order
        uint32_t sat = (g->vdp.reg[5] & ((g->vdp.reg[12] & 1) ? 0x7E : 0x7F)) << 9;
        bool crowd = f % 3 == 1;                               // many narrow sprites side by side: the limit per line
        for (int s = 0; s < 80; s++) {
            uint16_t e[4] = { (uint16_t)(crowd ? rnd(60) + 128 : rnd(280) + 100), (uint16_t)((crowd ? rnd(4) : rnd(16)) << 8 | (crowd ? (s + 1) % 80 : rnd(20) ? rnd(80) : 0)), (uint16_t)rnd(65536), (uint16_t)(rnd(25) ? rnd(400) + 90 : 0) };
            cmd(1, sat + s * 8); for (uint16_t w : e) tap_genesis_write16(g, 0xC00000, w);
        }
        // fill and copy inside the chip, odd addresses and steps
        if (rnd(2)) { reg(15, 1 + rnd(3)); int n = 1 + rnd(300); reg(19, n); reg(20, n >> 8); reg(23, 0x80); cmd(0x21, rnd(65536)); tap_genesis_write16(g, 0xC00000, rnd(65536)); }
        if (rnd(2)) { reg(15, 1 + rnd(3)); int n = 1 + rnd(300), s = rnd(65536); reg(19, n); reg(20, n >> 8); reg(21, s); reg(22, s >> 8); reg(23, 0xC0); cmd(0x30, rnd(65536)); }
        reg(15, 2);
        for (int i = 0; i < 20; i++) { static const int codes[3] = {0, 8, 4}; cmd(codes[rnd(3)], rnd(65536)); tap_genesis_read16(g, 0xC00000); tap_genesis_read16(g, 0xC00000); }
        for (int i = 0; i < 10; i++) { cmd(1, rnd(65536)); tap_genesis_write16(g, 0xC00000, rnd(65536)); tap_genesis_write8(g, 0xC00000, rnd(256)); }
        tap_genesis_read16(g, 0xC00004);
        for (int l = 0; l < 224; l++) { tap_genesis_render_scanline(g, l, emu.vt.fb_rgba); if (l % 16 == 15) tap_genesis_read16(g, 0xC00004); }
    }
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "random"; int frames = argc > 2 ? atoi(argv[2]) : 20;
    srand(68030);
    jes68k_emu_init(&emu);
    dut = new Vjes68k_gen_vdp;
    dut->rst_n = 0; for (int i = 0; i < 4; i++) tick(); dut->rst_n = 1; tick();
    if (!strcmp(what, "random")) { jes68k_emu_boot_genesis_demo(&emu); random_frames(frames); }
    else {
        bool ok;
        if (!strcmp(what, "demo")) ok = jes68k_emu_boot_genesis_demo(&emu);
        else { FILE *f = fopen(what, "rb"); if (!f) { printf("[FAIL] %s is missing\n", what); return 1; } std::vector<uint8_t> r(8 << 20); size_t n = fread(r.data(), 1, r.size(), f); fclose(f); ok = jes68k_emu_boot_genesis_rom(&emu, r.data(), n); }
        if (!ok) { printf("[FAIL] the emulator does not start %s\n", what); return 1; }
        for (int i = 0; i < frames && bad < 20; i++) {
            int t = i % 240;
            jes68k_genesis_set_pad(&emu.gen, 0, (t >= 60 && t < 70) ? JES68K_PAD_START : (t >= 120 && t < 160) ? JES68K_PAD_RIGHT : (t >= 180 && t < 186) ? JES68K_PAD_A : 0);
            jes68k_emu_step_frame(&emu);
        }
    }
    printf("  %s: %ld lines the same, %ld accesses, %ld answers the same, %ld words by DMA; slowest line %ld of 3200 clocks\n", what, lines_ok, accesses, reads_ok, dma_words, max_render);
    if (bad || !lines_ok || max_render > 3000) { printf("[FAIL] picture chip against the emulator: %d differences\n", bad); return 1; }
    printf("[PASS] picture chip draws the same as the emulator (%s)\n", what);
    return 0;
}
