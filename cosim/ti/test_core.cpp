// The TI calculator inside the FPGA (rtl/ti/jes68k_ti_core.v) with the virtual MC68030 (cosim/chips) on its pins.
//
//   test_core random <accesses>              the same accesses on the pins and in the emulator's model, all four calculators
//   test_core own                            what needs its own test: helper program, sleep, speed, sound, menu
//   test_core play <demo|file> <pictures> <list> [picture.ppm] [keys]
//                                            a whole system on the 68030; its pictures must be the emulator's, as listed by
//                                            the program `reference` with the same keys: picture:column:row, with commas
// COSIM_CORNER = slow (default), fast or skewed: where the 68030's delays lie within its data sheet
#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "Vjes68k_ti_core.h"
#include "Vjes68k_ti_core___024root.h"
#include "verilated.h"
#include "../chips/core_pins.h"
#include "picture.h"
extern "C" {
#include "jes68k_ti68k.h"
#include "jes68k_ti_boot.h"
#include "jes68k_ti_monitor.h"
#include "m68k.h"
}
#define IN_CORE(name) d->rootp->jes68k_ti_core__DOT__##name

static Vjes68k_ti_core *d;
static std::vector<uint32_t> ram(1u << 22);                    // the lower 16 MB of the SDRAM
static uint32_t screen[640 * 480], shot[640 * 480];
static uint64_t now, frames;
static int  px, py, half;
static bool new_frame;
static std::vector<int16_t> pcm;
static jes68k_ti68k_t *ref;                                     // gets the same ticks as the FPGA, if there is one

static uint8_t get8(uint32_t a) { return ram[a >> 2] >> (24 - 8 * (a & 3)); }
static void put8(uint32_t a, uint8_t v) { int s = 24 - 8 * (a & 3); ram[a >> 2] = (ram[a >> 2] & ~(0xFFu << s)) | (uint32_t)v << s; }

static void sdram() {                                          // about as slow as the real one
    static int wait;
    d->cpu_ack = 0;
    if (!d->cpu_req) wait = 7 + (rand() % 16 == 0 ? 5 : 0);
    else if (--wait == 0) {
        uint32_t a = d->cpu_word_addr;
        if (a >= ram.size()) { fprintf(stderr, "[FAIL] SDRAM word %X\n", a); exit(1); }
        if (d->cpu_we) { for (int b = 0; b < 4; b++) if (d->cpu_be >> b & 1) ram[a] = (ram[a] & ~(0xFFu << 8 * b)) | (d->cpu_wdata & 0xFFu << 8 * b); }
        else d->sdram_rdata = ram[a];
        d->cpu_ack = 1; wait = 7;
    }
}
static void before_the_edge() {
    if (half && px < 640 && py < 480) screen[py * 640 + px] = (uint32_t)d->vid_r << 16 | (uint32_t)d->vid_g << 8 | d->vid_b;
    if (ref && IN_CORE(tick)) jes68k_ti68k_tick(ref);
}
static void after_the_edge() {
    if ((half ^= 1) == 0) {
        if (++px == 800) { px = 0; if (++py == 525) py = 0; if (py == 480) { memcpy(shot, screen, sizeof shot); frames++; new_frame = true; } }
        d->pix_x = px; d->pix_y = py;
    }
    sdram();
    d->key_valid = 0;
    d->pcm_req = ++now % 1024 == 0;
    if (d->pcm_req) { d->eval(); pcm.push_back(d->pcm_left); pcm.push_back(d->pcm_right); }
}
static CorePins<Vjes68k_ti_core> *pins;
static Mc68030 *cpu;
static void tick() { pins->tick(); }
static void run(uint64_t n) { while (n--) tick(); }

static int bad, checks;
static bool is(const char *what, uint32_t got, uint32_t want) {
    checks++;
    if (got != want && ++bad <= 20) printf("  %s: %X, should be %X\n", what, got, want);
    return got == want;
}
static uint32_t rd(uint32_t a, int n)             { return cpu->bench(a, n, 1); }     // user mode, as all the calculator's software
static void     wr(uint32_t a, int n, uint32_t v) { cpu->bench(a, n, 1, true, v); }
static uint32_t mrd(uint32_t a, int n)             { return cpu->bench(0x80000000u + a, n, 5); }
static void     mwr(uint32_t a, int n, uint32_t v) { cpu->bench(0x80000000u + a, n, 5, true, v); }
static int      ipl() { run(3); return 7 - d->ipl_n; }

static void load(const jes68k_ti68k_t *ti, bool complete = true) {
    for (auto &w : ram) w = (uint32_t)rand() * 2654435761u;    // a memory chip holds anything after power-on
    for (uint32_t i = 0; i < ti->rom_size; i++) put8(JES68K_TI_FLASH_ADDR + i, ti->rom[i]);
    const uint32_t p[JES68K_TI_PARAM_WORDS] = { complete ? JES68K_TI_PARAM_MAGIC : 0u, JES68K_TI_PARAM_VERSION, (uint32_t)ti->model, ti->start_ssp, ti->start_pc,
                                               ti->is_builtin_os ? JES68K_TI_FLAG_OWN : 0u, 0u, 0u, 0u, 0u, 0u };
    for (uint32_t i = 0; i < JES68K_TI_PARAM_ALL; i++) ram[(JES68K_TI_PARAM_ADDR >> 2) + i] = i < JES68K_TI_PARAM_WORDS ? p[i] : 0u;
}
static void reset() { d->hold = 1; run(50); d->hold = 0; }
static void event(int code, int value) { d->key_event = (uint32_t)JES68K_TI_EVT_TYPE << 28 | (uint32_t)code << 16 | (uint32_t)value; d->key_valid = 1; run(4); }

static uint32_t rgb(uint32_t c) { return (c & 0xFF) << 16 | (c & 0xFF00) | (c >> 16 & 0xFF); }
static uint64_t hash(const uint32_t *p, const jes68k_ti68k_t *ti) { return ti_picture(p, ti->is_builtin_os); }
static void save(const char *name, const uint32_t *p) {
    FILE *o = fopen(name, "wb"); fprintf(o, "P6\n640 480\n255\n");
    for (int i = 0; i < 640 * 480; i++) { fputc(p[i] >> 16, o); fputc(p[i] >> 8, o); fputc(p[i], o); } fclose(o);
}

// ---------------------------------------------------------------------------------------------------------------------
// A small flash memory image for each calculator, random behind its first blocks
// ---------------------------------------------------------------------------------------------------------------------
static const struct { uint32_t base, size, id; const char *name; } MODEL[4] = {
    { 0x400000u, 0x200000u, 1u, "TI-92 Plus" }, { 0x200000u, 0x200000u, 3u, "TI-89" }, { 0x800000u, 0x400000u, 9u, "TI-89 Titanium" }, { 0x200000u, 0x400000u, 8u, "Voyage 200" } };
static jes68k_ti68k_t model;
static void calculator(int m) {
    std::vector<uint8_t> r(MODEL[m].size, 0xFF);
    auto p32 = [&](uint32_t a, uint32_t v) { for (int i = 0; i < 4; i++) r[a + i] = v >> (24 - 8 * i); };
    for (uint32_t i = 0x13000; i < 0x70000; i++) r[i] = rand() >> 7;
    p32(0x104, MODEL[m].base + 0x108); r[0x108] = 0; r[0x109] = 24; p32(0x10A, MODEL[m].id); p32(0x108 + 22, 2);
    p32(0x12000, 0x800F0000); p32(0x12084, 0xCCCCCCCC); p32(0x12088, 0x4C00); p32(0x1208C, MODEL[m].base + 0x12188);
    if (!jes68k_ti68k_load_rom(&model, r.data(), r.size(), "test") || model.model != m) { printf("[FAIL] test image %d\n", m); exit(1); }
    model.on_68030 = true;
    load(&model); reset();
    ref = nullptr; while (!IN_CORE(ready)) tick();
    model.rom_overlay = false; ref = &model;
}

static uint32_t rnd(uint32_t n) { return (uint32_t)(rand() >> 4) % n; }
static void random_accesses(int m, long count) {
    calculator(m);
    static std::vector<uint8_t> mon;                                         // keeps its contents from one calculator to the next
    if (mon.empty()) { mon.assign(0x1C00, 0); std::copy(std::begin(JES68K_TI_MONITOR), std::end(JES68K_TI_MONITOR), mon.begin()); }
    const uint32_t base = MODEL[m].base, size = MODEL[m].size;
    static const uint8_t cmds[] = { 0x10, 0x40, 0x20, 0x70, 0x90, 0xFF, 0x50, 0xFF, 0xFF };
    long at = 0; char what[96];
    const int bad_before = bad;
    for (; at < count && bad - bad_before < 8; at++) {
        while (IN_CORE(tick_phase) > 380000 || IN_CORE(tick)) tick();        // both sides must see the access before or after the same tick
        int n = 1 << rnd(3); uint32_t a, v = (uint32_t)rand() * 65537u; bool w = rnd(2), known = true;
        const uint32_t kind = rnd(100);
        if (kind < 22)      a = rnd(0x600000);
        else if (kind < 34) a = 0x4C00 + rnd(4) * 0x1000 + rnd(0x1000);
        else if (kind < 40) a = rnd(0x200);
        else if (kind < 60) a = 0x600000 + rnd(32) + (rnd(8) ? 0 : 0x20 * rnd(0x7FFF));
        else if (kind < 70) a = 0x700000 + (rnd(3) ? 0x10 + rnd(16) : rnd(0x10000));
        else if (kind < 77) a = 0x710000 + (rnd(3) ? 0x40 + rnd(32) : rnd(0x10000));
        else if (kind < 90) { a = base + (rnd(4) ? 0x10000 + rnd(0x50000) : rnd(size)); if (rnd(8) == 0) a = base + rnd(8); }
        else if (kind < 93) a = 0x1C0000 + rnd(0x40000);
        else if (kind < 95) a = rnd(0x1000000);
        else if (kind < 98) {                                                // a key goes down or up; seldom ON
            const int c = rnd(12) ? (int)rnd(10) : 10, r = rnd(8); const bool down = rnd(2);
            if (c == 10) { jes68k_ti68k_set_on_key(ref, down); event(JES68K_TI_EVT_ON, down); }
            else { jes68k_ti68k_set_key(ref, c, r, down); event(c, ref->key_matrix[c]); }
            a = 0x60001A; n = 2; w = false;
        } else known = false, a = rnd(0x1C00);
        if (n > 1) a &= ~1u;
        if (!known) {                                                        // the helper program's memory
            if (a + n > 0x1C00) a -= 4;
            if (w) { mwr(a, n, v); for (int i = 0; i < n; i++) mon[a + i] = v >> (8 * (n - 1 - i)); }
            else { uint32_t x = 0; for (int i = 0; i < n; i++) x = x << 8 | mon[a + i]; snprintf(what, sizeof what, "access %ld, helper's memory %04X", at, a); is(what, mrd(a, n), x); }
            continue;
        }
        const bool flash = a - base < size;
        if (w && flash) {
            if (rnd(3)) { static const uint32_t k = sizeof cmds; v = cmds[rnd(k)] * 0x01010101u; }
            if (ref->flash_setup == 0x20 && rnd(2)) v = 0xD0D0D0D0u;
            if (n == 4 && rnd(4)) n = 2;
        }
        if (w && a >= 0x600000 && a < 0x700000 && !(flash) && (a & 31) + n > 4 && (a & 31) < 6) continue;   // sleeping has its own test
        if (n < 4) v &= (1u << 8 * n) - 1;
        const uint32_t x = w ? 0u : n == 4 ? jes68k_ti68k_read32(ref, a) : n == 2 ? jes68k_ti68k_read16(ref, a) : jes68k_ti68k_read8(ref, a);
        if (w) { if (n == 4) jes68k_ti68k_write32(ref, a, v); else if (n == 2) jes68k_ti68k_write16(ref, a, v); else jes68k_ti68k_write8(ref, a, v); }
        const uint32_t got = w ? (wr(a, n, v), 0u) : rd(a, n);
        snprintf(what, sizeof what, "%s, access %ld: %s of %d at %06X (%X)", MODEL[m].name, at, w ? "write" : "read", n, a, v); is(what, got, x);
        if (rnd(4) == 0) { snprintf(what, sizeof what, "%s, access %ld, %06X: interrupt level", MODEL[m].name, at, a); is(what, ipl(), jes68k_ti68k_active_ipl(ref)); }
        const int l = jes68k_ti68k_active_ipl(ref);
        if (l && rnd(3) == 0) { jes68k_ti68k_mon_write8(ref, 0x2008, l); mwr(0x2008, 1, l); is("level after it was delivered", ipl(), jes68k_ti68k_active_ipl(ref)); }
        if (rnd(64) == 0) run(rnd(20000));
        if (rnd(1500) == 0) run(rnd(600000));
    }
    if (bad != bad_before) return;
    // Everything that is kept: RAM, flash memory, what the firmware reads to save it, and the picture
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < 0x40000; i++) wrong += get8(JES68K_TI_RAM_ADDR + i) != ref->ram[i];
    snprintf(what, sizeof what, "%s: different bytes in RAM", MODEL[m].name); is(what, wrong, 0); wrong = 0;
    for (uint32_t i = 0; i < size; i++) wrong += get8(i) != ref->rom[i];
    snprintf(what, sizeof what, "%s: different bytes in flash memory", MODEL[m].name); is(what, wrong, 0);
    const uint32_t *p = &ram[JES68K_TI_PARAM_ADDR >> 2];
    is("changed blocks 0 to 31", p[8], (uint32_t)ref->flash_changed); is("changed blocks 32 to 63", p[9], (uint32_t)(ref->flash_changed >> 32));
    is("something was changed at all", ref->flash_changed != 0 && p[JES68K_TI_PARAM_COUNT] >= 1, 1);
    uint32_t newest = 0; wrong = 0;
    for (int b = 0; b < 64; b++) {
        const uint32_t n = p[JES68K_TI_PARAM_BLOCK_NO + b];
        wrong += (n != 0) != ((ref->flash_changed >> b & 1) != 0); newest = std::max(newest, n);
    }
    is("blocks whose own number is wrong", wrong, 0); is("the newest number is the count", newest, p[JES68K_TI_PARAM_COUNT]);
    for (int on = 1; on >= 0; on--) {
        jes68k_ti68k_write8(ref, 0x600015, 0x9B); wr(0x600015, 1, 0x9B); jes68k_ti68k_write8(ref, 0x60001C, 0x21); wr(0x60001C, 1, 0x21);
        jes68k_ti68k_write8(ref, 0x70001D, 2 * on); wr(0x70001D, 1, 2 * on);
        const uint32_t f = ref->lcd_frames; while (ref->lcd_frames < f + 4) tick(); new_frame = false; while (!new_frame) tick(); new_frame = false; while (!new_frame) tick();
        static uint32_t fb[640 * 480]; jes68k_ti68k_render_fb(ref, fb); wrong = 0;
        for (int i = 0; i < 640 * 480; i++) { fb[i] = rgb(fb[i]); wrong += fb[i] != shot[i] && ti_counts(i % 640, i / 640, false); }
        snprintf(what, sizeof what, "%s: wrong pixels, picture %s", MODEL[m].name, on ? "on" : "off");
        if (!is(what, wrong, 0)) { save("/tmp/jes68k_ti_got.ppm", shot); save("/tmp/jes68k_ti_want.ppm", fb); }
    }
    ref = nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
static void own() {
    calculator(2); ref = nullptr;
    // the helper program and what it asks for
    is("reset vectors", cpu->bench(0, 4, 6), 0x80002000u); is("first instruction", cpu->bench(4, 4, 6), (uint32_t)JES68K_TI_MONITOR[4] << 24 | JES68K_TI_MONITOR[5] << 16 | JES68K_TI_MONITOR[6] << 8 | JES68K_TI_MONITOR[7]);
    is("first stack pointer", mrd(0x2000, 4), model.start_ssp); is("first program counter", mrd(0x2004, 4), model.start_pc);
    wr(0x1000, 4, 0x12345678); is("the helper sees the calculator's RAM", cpu->bench(0x1000, 4, 5), 0x12345678);
    is("the calculator does not see the helper", rd(0x80001000u, 4), 0x12345678); mwr(0x1000, 4, 0xCAFE0000u); is("nor does it write there", rd(0x1000, 4), 0x12345678);
    wr(0x80001000u, 4, 0x11112222); is("the helper's memory is safe", mrd(0x1000, 4), 0xCAFE0000u);
    wr(0x1234, 1, 0x05); is("TAS reads", cpu->bench_tas(0x1234, 5), 0x05); is("TAS writes", rd(0x1234, 1), 0x85);

    // coprocessors: silent, also the MC68882, which the board selects by itself
    for (int id = 0; id < 8; id++) { cpu->bench(0x0002000Au | id << 13, 2, 7, true, 0x1234); is("bus error for a coprocessor", cpu->bench_failed, 1); }
    pins->take_over(); d->cpu_a = 0x0002200A; d->cpu_fc = 7; d->cpu_rw = 0; d->cpu_as_n = 0; d->eval(); is("the MC68882 is refused before it can answer", d->cpu_berr_n, 0); d->cpu_as_n = 1; d->cpu_rw = 1; d->eval(); run(4); pins->by_hand = false;

    // the processor stands still until something may wake it
    wr(0x600015, 1, 0x1B); wr(0x600017, 1, 0xCC); mwr(0x2008, 1, 1); mwr(0x2008, 1, 5);
    auto sleep = [&](uint8_t mask) { pins->take_over(); d->cpu_a = 0x600005; d->cpu_d_out = mask * 0x01010101u; d->cpu_siz = 1; d->cpu_fc = 1; d->cpu_rw = 0; d->cpu_as_n = 0; tick(); d->cpu_ds_n = 0; };
    auto awake = [&]() { return !d->cpu_dsack1_n; };
    auto let_go = [&]() { pins->release(); };
    sleep(0x1E); run(3052 * 70); is("sleeps although level 1 came", awake(), 0); event(1, 1); run(100); is("a key wakes it", awake(), 1); let_go();
    wr(0x60001B, 1, 0); event(1, 0); is("woken by a key, acknowledged", ipl(), 1); mwr(0x2008, 1, 1); is("nothing left", ipl(), 0);
    sleep(0x01); run(3052 * 66); is("level 1 may wake it", awake(), 1); let_go(); mwr(0x2008, 1, 1);
    wr(0x600018, 2, 0x380);
    sleep(0x00); run(3052 * 100); event(2, 1); run(200); is("switched off, only ON helps", awake(), 0); event(JES68K_TI_EVT_ON, 1); run(100); is("ON wakes it", awake(), 1); let_go();
    is("ON is level 6", ipl(), 6); wr(0x60001A, 1, 0); event(JES68K_TI_EVT_ON, 0); event(2, 0); wr(0x60001B, 1, 0); mwr(0x2008, 1, 1); mwr(0x2008, 1, 5);
    is("answered by /AVEC", cpu->bench_iack(6) == -1, 1);

    // speed: a loop of single words takes four clocks of 12 MHz each
    uint64_t t = now; for (int i = 0; i < 3000; i++) rd(0x5000 + 2 * i, 2); double ns = (now - t) * 20.0 / 3000; if (ns < 328 || ns > 370) { bad++; printf("  one word takes %.0f ns, should be 333\n", ns); }
    // ... and as programs do it, with whole long words for the instructions, the time that the slowest 68030 loses there is made up for
    t = now; for (int i = 0; i < 2000; i++) { rd(0x812000 + 4 * i, 4); rd(0x5000 + 2 * i, 2); } ns = (now - t) * 20.0 / 6000; if (ns < 328 || ns > 340) { bad++; printf("  one word of a program takes %.0f ns, should be 333\n", ns); }
    t = now; for (int i = 0; i < 3000; i++) rd(0x812000 + 4 * i, 4); ns = (now - t) * 20.0 / 6000; if (ns < 328 || ns > 350) { bad++; printf("  one word of the flash memory takes %.0f ns, should be 333\n", ns); }
    t = now; for (int i = 0; i < 1000; i++) mrd(0x1000, 4); ns = (now - t) * 20.0 / 1000; if (ns > 260) { bad++; printf("  the helper waits %.0f ns for a long word\n", ns); }
    // the time base: 16384 ticks a second, so level 1 comes every 3.90625 ms
    wr(0x600015, 1, 0x13); mwr(0x2008, 1, 1); while (d->ipl_n == 7) tick(); mwr(0x2008, 1, 1); run(5); t = now; for (int i = 0; i < 10; i++) { while (d->ipl_n == 7) tick(); mwr(0x2008, 1, 1); run(5); }
    is("ten times level 1 (clocks)", (now - t) / 10 > 195290 && (now - t) / 10 < 195335, 1);

    // sound: the link port's two lines, red on the right, white on the left
    auto listen = [&](int side, int bit) {
        for (int i = 0; i < 40; i++) { wr(0x60000E, 1, i & 1 ? bit : 0); run(25000); }
        pcm.clear(); for (int i = 0; i < 40; i++) { wr(0x60000E, 1, i & 1 ? bit : 0); run(25000); }
        int lo = 32767, hi = -32768; for (size_t i = side; i < pcm.size(); i += 2) { lo = std::min<int>(lo, pcm[i]); hi = std::max<int>(hi, pcm[i]); } return hi - lo;
    };
    is("red line is heard on the right", listen(1, 1) > 6000 && listen(1, 1) < 11000, 1); is("and not on the left", listen(0, 1) < 40, 1);
    is("white line is heard on the left", listen(0, 2) > 6000, 1); is("and not on the right", listen(1, 2) < 40, 1);
    wr(0x60000E, 1, 3); run(50000000 / 4); pcm.clear(); run(100000); int top = 0; for (int16_t v : pcm) top = std::max(top, abs(v)); is("a line that stands still is silent", top < 40, 1);

    // back to the boot menu and again: a fresh calculator, but the list of changed blocks stays for the firmware
    wr(0x810000, 2, 0x1010); wr(0x900000, 2, 0x1234); wr(0x810000, 2, 0xFFFF); is("programmed", rd(0x900000, 2), 0x1234); is("in the SDRAM image", get8(0x100001), 0x34);
    mwr(0x1BF0, 4, 0x55AA55AA); wr(0x4C00, 1, 0xFF); reset(); while (!IN_CORE(ready)) tick();
    is("RAM is empty", rd(0x1000, 4), 0); is("the change is still there", rd(0x900000, 2), 0x1234); is("port $600017 after a start", rd(0x600017, 1) , 0xCC); is("no interrupt is left", ipl(), 0);
    is("still on the list", ram[(JES68K_TI_PARAM_ADDR >> 2) + 8], 1u << 16);
    wr(0x810000, 2, 0x2020); wr(0x912344, 2, 0xD0D0); wr(0x810000, 2, 0xFFFF); is("both on the list", ram[(JES68K_TI_PARAM_ADDR >> 2) + 8], 3u << 16);
    const uint32_t *note = &ram[JES68K_TI_PARAM_ADDR >> 2];
    is("number of the first change", note[JES68K_TI_PARAM_BLOCK_NO + 16], 1); is("of the second", note[JES68K_TI_PARAM_BLOCK_NO + 17], 2); is("and the count", note[JES68K_TI_PARAM_COUNT], 2);
    // The menu comes in the middle of erasing a block: the block is finished and noted, and only then does the calculator stop
    for (uint32_t i = 0; i < 0x4000; i++) ram[(0x120000 >> 2) + i] = 0x11111111u * (i & 15);
    wr(0x810000, 2, 0x2020); pins->take_over(); d->cpu_a = 0x922344; d->cpu_fc = 1; d->cpu_siz = 2; d->cpu_rw = 0; d->cpu_d_out = 0xD0D0D0D0u; d->cpu_as_n = d->cpu_ds_n = 0;
    run(60000); d->hold = 1; run(20); d->cpu_as_n = d->cpu_ds_n = 1; d->cpu_rw = 1; run(4); pins->by_hand = false;
    auto erased = [&] { uint32_t n = 0; for (uint32_t i = 0; i < 0x4000; i++) n += ram[(0x120000 >> 2) + i] == 0xFFFFFFFFu; return n; };
    is("erasing has begun", erased() > 100 && erased() < 0x3000, 1);
    run(500000); is("words erased", erased(), 0x4000); is("on the list too", note[8], 7u << 16); is("its number", note[JES68K_TI_PARAM_BLOCK_NO + 18], 3); is("the count", note[JES68K_TI_PARAM_COUNT], 3);
    is("the calculator is off", IN_CORE(ready), 0);
    d->hold = 0; while (!IN_CORE(ready)) tick(); is("and starts again", rd(0x922344, 2), 0xFFFF);
    // the same with a menu that is gone again before the block is finished
    wr(0x4C00, 1, 0xFF); wr(0x1000, 4, 0x12345678); wr(0x810000, 2, 0x2020); pins->take_over(); d->cpu_a = 0x932344; d->cpu_fc = 1; d->cpu_siz = 2; d->cpu_rw = 0; d->cpu_d_out = 0xD0D0D0D0u; d->cpu_as_n = d->cpu_ds_n = 0;
    run(20000); d->hold = 1; run(20); d->cpu_as_n = d->cpu_ds_n = 1; d->cpu_rw = 1; run(4); pins->by_hand = false; run(1000); d->hold = 0; run(400000); while (!IN_CORE(ready)) tick();
    is("a short hold is a fresh start too", rd(0x1000, 4), 0); is("and four blocks are noted", note[8], 15u << 16);
    // without a complete calculator in memory the processor gets no answer
    load(&model, false); reset(); run(700000);
    pins->take_over(); d->cpu_a = 0; d->cpu_siz = 0; d->cpu_fc = 6; d->cpu_rw = 1; d->cpu_as_n = 0; d->cpu_ds_n = 0; run(2000); is("waits for the loader", d->cpu_dsack0_n && d->cpu_dsack1_n, 1); d->cpu_as_n = d->cpu_ds_n = 1;
}

// ---------------------------------------------------------------------------------------------------------------------
// Whole systems. The emulator runs first (on its own 68000), then the 68030 on the pins with the FPGA around it.
// ---------------------------------------------------------------------------------------------------------------------
struct Key { int at, col, row; };
static int play(const char *file, int count, const char *list, const char *picture, const char *script) {
    std::vector<uint8_t> rom; std::vector<Key> keys; std::unordered_map<uint64_t, int> seen;
    for (const char *s = script; s && *s; ) { Key k; int n = 0; if (sscanf(s, "%d:%d:%d%n", &k.at, &k.col, &k.row, &n) != 3) { printf("[FAIL] keys: %s\n", s); return 1; } keys.push_back(k); s += n; if (*s == ',') s++; }
    if (strcmp(file, "demo")) { FILE *f = fopen(file, "rb"); if (!f) { printf("[FAIL] %s is missing\n", file); return 1; } rom.resize(8 << 20); rom.resize(fread(rom.data(), 1, rom.size(), f)); fclose(f); }
    if (!(rom.empty() ? jes68k_ti68k_load_builtin_os(&model) : jes68k_ti68k_load_rom(&model, rom.data(), rom.size(), file))) { printf("[FAIL] not a calculator's system\n"); return 1; }
    FILE *l = fopen(list, "r"); int i; unsigned long long h; if (!l) { printf("[FAIL] %s is missing\n", list); return 1; }
    while (fscanf(l, "%d %llx", &i, &h) == 2) seen.emplace(h, i);
    fclose(l); if (seen.size() < 2) { printf("[FAIL] %s lists no pictures\n", list); return 1; }

    load(&model); reset();
    if (!pins->starts()) { printf("[FAIL] the 68030 does not start\n"); return 1; }
    const uint64_t start = frames; int same = 0, last = -1, newest = -1, last_key = 0; for (auto &k : keys) last_key = std::max(last_key, k.at);
    std::vector<char> shown(count + 100);
    while (frames - start < (uint64_t)count) {
        cpu->run();
        if (cpu->halted) { printf("[FAIL] the 68030 has stopped after a double bus fault, PC=%06X\n", m68k_get_reg(NULL, M68K_REG_PC)); return 1; }
        if (!new_frame) continue;
        new_frame = false; i = frames - start;
        for (auto &k : keys) { if (i == k.at) event(k.col, 1 << k.row); if (i == k.at + 6) event(k.col, 0); }
        auto it = seen.find(hash(shot, &model)); if (it != seen.end()) { same++; last = it->second; if (last < (int)shown.size()) shown[last] = 1; newest = std::max(newest, last); }
        if (getenv("VERBOSE") && i % 60 == 0) fprintf(stderr, "picture %d: PC=%06X, %d the same as in the emulator, last one %d\n", i, m68k_get_reg(NULL, M68K_REG_PC), same, last);
    }
    if (picture) save(picture, shot);
    const int different = (int)std::count(shown.begin(), shown.end(), 1);
    printf("  %d of %d pictures are exactly one of the emulator's (%d different ones; it shows %zu), the latest is its picture %d, the last key came at %d; %.0f bus cycles a picture\n",
           same, count, different, seen.size(), newest, last_key, (double)(cpu->count.read + cpu->count.write) / count);
    if (pins->complaints()) { printf("[FAIL] the FPGA breaks the 68030's data sheet\n"); return 1; }
    if (same * 2 < count || different < 2 || newest < last_key) { printf("[FAIL] the pictures do not match\n"); return 1; }
    printf("[PASS] %s runs on the virtual 68030 with the FPGA's calculator chips\n", file); return 0;
}

int main(int argc, char **argv) {
    d = new Vjes68k_ti_core; srand(getenv("SEED") ? atoi(getenv("SEED")) : 7);
    pins = new CorePins<Vjes68k_ti_core>(*d, before_the_edge, after_the_edge); cpu = &pins->cpu;
    d->rst_n = 0; d->rst_bus_n = 0; d->hold = 1; run(8); d->rst_n = 1; d->rst_bus_n = 1;
    if (argc > 4 && !strcmp(argv[1], "play")) return play(argv[2], atoi(argv[3]), argv[4], argc > 5 ? argv[5] : nullptr, argc > 6 ? argv[6] : nullptr);
    pins->only_the_test();
    if (argc > 2 && !strcmp(argv[1], "random")) for (int m = 0; m < 4; m++) random_accesses(m, atol(argv[2]));
    else own();
    bad += (int)pins->complaints();
    printf(bad ? "[FAIL] %s: %d of %d checks\n" : "[PASS] %s: %d faults in %d checks\n",
           argc > 2 ? "calculator chips, random accesses against the emulator" : "helper program, sleep, speed, sound and restart of the calculator", bad, checks);
    return bad != 0;
}
