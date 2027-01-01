// The Mac IIci in the FPGA (rtl/mac/jes68k_mac_core.v) with the virtual MC68030 on its pins, against our emulator. Memory and
// screen are played here; the whole board is in cosim/jes68k_full_cosim.cpp.
//
//   test_core bus <accesses> [seed]         every address: who answers, with what; the ROM at address 0; what may be cached
//   test_core irq                           timers, the clock's memory, the picture's interrupt
//   test_core picture <bits per pixel>      random memory in random colors, pixel by pixel like the emulator
//   test_core disk                          sectors through the 68030's bus, from a slow card
//   test_core sound                         System 7's way of playing a sound, sample by sample
//   test_core keys                          the controller's key and mouse events, asked for over the desktop bus
//   test_core boot <rom> <frames> [x.ppm]   a ROM from its first instruction; DISK=<image> EVERY=<frames> SHOTS=<folder>
//                                           SOUND=<file> (16 bits, left and right, 48828 a second) EVENTS=<file> (frame type code value)
#include <fstream>
#include <map>
#include <string>
#include "Vjes68k_mac_core.h"
#include "Vjes68k_mac_core___024root.h"
#include "../chips/core_pins.h"
#include "../chips/mc68882.h"
#include "reference.h"
extern "C" {
#include "m68k.h"
}

static Vjes68k_mac_core d;
static Reference r;
static const uint32_t BANK = JES68K_MAC_BANKA_SIZE, ROM_AT = 0x06000000u, SETTINGS_AT = 0x06080000u;
static std::vector<uint32_t> sdram((SETTINGS_AT + 0x1000) / 4);
static uint64_t clocks, frames;
static int      mem_wait, burst = -1, burst_wait, line = 0, column = 0;
static bool     half, was_acked, scan, crowd;                            // scan: the picture is being drawn; crowd: others want the memory all the time
static std::vector<uint32_t> shot(640 * 480);
#define CORE(x) (d.rootp->jes68k_mac_core__DOT__##x)

[[noreturn]] static void fail(const char *what, uint32_t a = 0, uint32_t is = 0, uint32_t want = 0) {
    std::fprintf(stderr, "[FAIL] Mac: %s, %08X: %08X instead of %08X\n", what, a, is, want); std::_Exit(1);
}
static int rnd(int n) { return std::rand() % n; }

// The card module, rtl/jes68k_sd_spi.v, as the SCSI chip sees it
static std::vector<uint8_t> disk, sector(512);
static long card_clocks = 100, card_left, card_ops; static uint8_t sector_q;

static void before() {
    clocks++;
    sector_q = sector[d.buf_raddr]; if (d.buf_we) sector[d.buf_waddr] = d.buf_wdata;
    if (d.disk_req) { if (card_left) fail("two sectors at once"); card_left = card_clocks; card_ops++; }
}
static FILE *sound_file;
static void after() {
    if (sound_file && clocks % 1024 == 0) { const int16_t s[2] = { (int16_t)d.pcm_left, (int16_t)d.pcm_right }; std::fwrite(s, 2, 2, sound_file); }
    d.evt_valid = 0;
    d.cpu_ack = 0; d.vid_rvalid = d.vid_ack = 0;
    d.buf_rdata = sector_q; d.disk_done = d.disk_err = 0;
    if (card_left && --card_left == 0) {
        d.disk_done = 1; const size_t at = d.disk_lba * 512ull;
        if (at + 512 > disk.size()) d.disk_err = 1; else if (d.disk_write) std::memcpy(&disk[at], sector.data(), 512);
    } else if (card_left == 3 && !d.disk_write && (d.disk_lba + 1ull) * 512 <= disk.size()) std::memcpy(sector.data(), &disk[d.disk_lba * 512ull], 512);
    // The screen's bursts go between the CPU's accesses, as the arbiter does it
    if (burst >= 0) {
        d.sdram_rdata = sdram[d.vid_word_addr + burst]; d.vid_rvalid = 1;
        if (++burst == 32) { burst = -1; d.vid_ack = 1; burst_wait = 0; }
    } else if (d.cpu_req && !was_acked) {
        if (++mem_wait >= 6 + rnd(3)) {
            if (d.cpu_word_addr >= sdram.size()) fail("memory access behind the end", d.cpu_word_addr * 4);
            uint32_t &m = sdram[d.cpu_word_addr];
            if (d.cpu_we) { for (int b = 0; b < 4; b++) if (d.cpu_be >> b & 1) m = (m & ~(0xFFu << 8 * b)) | (d.cpu_wdata & 0xFFu << 8 * b); } else d.sdram_rdata = m;
            d.cpu_ack = 1; was_acked = true; mem_wait = 0;
        }
    } else {
        if (was_acked && !d.cpu_req) was_acked = false;
        if (d.vid_req && (!crowd || d.vid_urgent) && ++burst_wait > 7) { if (d.vid_word_addr & 31) fail("a burst from a wrong address", d.vid_word_addr * 4); burst = 0; }
    }
    if (was_acked && !d.cpu_req) was_acked = false;
    // 25 MHz pixels, 800 x 525. The encoder takes a pixel at the end of its time
    half = !half;
    if (!half && scan) {
        if (column < 640 && line < 480) shot[line * 640 + column] = d.vid_r << 16 | d.vid_g << 8 | d.vid_b;
        if (++column == 800) { column = 0; if (++line == 525) { line = 0; } if (line == 480) frames++; }
        d.pix_x = column; d.pix_y = line;
    }
}

struct Machine : CorePins<Vjes68k_mac_core> {
    Mc68882 fpu{ corner().addr ? Mc68882::SLOW : Mc68882::FAST };
    Machine() : CorePins(::d, ::before, ::after) {
        coprocessor = [this](bool clk) {
            const auto &o = cpu.out; auto &i = cpu.in;
            const bool as = !o.as_n && !o.off, mine = as && o.fc == 7 && (o.a >> 13 & 0x7F) == 0x11;
            fpu.step({ o.d_oe ? o.d : fpu.out.d_oe ? fpu.out.d : 0xFFFFFFFFu, (uint8_t)(o.a & 31), !mine, !as, o.ds_n || o.off, o.rw || o.off, i.reset_n, clk });
            const auto &f = fpu.out;
            if (f.d_oe) { if (!::d.cpu_data_oe_n && ::d.cpu_data_dir) die("the FPGA and the 68882 drive the data at the same time"); i.d = f.d; }
            if (mine && (!::d.cpu_dsack0_n || !::d.cpu_dsack1_n || !::d.cpu_berr_n)) die("the FPGA answers for the 68882");
            i.dsack0_n = i.dsack0_n && f.dsack0_n; i.dsack1_n = i.dsack1_n && f.dsack1_n;
        };
    }
};
static uint8_t mem8(uint32_t a) { return sdram[a / 4] >> (24 - 8 * (a & 3)); }
static void    load(const uint8_t *p, size_t n, uint32_t at) { for (size_t i = 0; i < n; i++) { uint32_t &w = sdram[(at + i) / 4]; const int s = 24 - 8 * ((at + i) & 3); w = (w & ~(0xFFu << s)) | (uint32_t)p[i] << s; } }

static Machine &machine(bool test_only) {
    static Machine m;
    d.pix_x = 0; d.pix_y = 100;
    d.rst_n = d.rst_bus_n = 1; d.hold = 1; d.eval(); d.rst_n = d.rst_bus_n = 0; m.tick(); m.tick(); d.rst_n = d.rst_bus_n = 1;
    if (test_only) m.only_the_test();
    d.clock_set = 1; d.clock_seconds = r.mac().rtc.seconds; m.tick(); d.clock_set = 0;
    for (int i = 0; i < 600; i++) m.tick();                              // the boot menu stays for longer
    d.hold = 0; m.tick();
    m.cpu.patience = 5000;
    return m;
}

// ---- Every address ----
static int bus(long count) {
    std::vector<uint8_t> rom(524288); for (auto &b : rom) b = rnd(256);
    jes68k_mac_load_rom(&r.mac(), rom.data(), rom.size(), "random");
    for (uint32_t i = 0; i < BANK * 2; i++) r.emu.ram[i] = rnd(256);
    load(r.emu.ram, BANK * 2, 0); load(rom.data(), rom.size(), ROM_AT);
    Machine &m = machine(true); Mc68030 &c = m.cpu;
    auto want = [&](uint32_t a, int n) { uint32_t v = 0; for (int i = 0; i < n; i++) v = v << 8 | r.rd(a + i); return v; };
    auto check = [&](const char *who, uint32_t a, int n) { const uint32_t w = want(a, n), is = c.bench(a, n, 5); if (c.bench_failed) fail("no answer", a, n); if (is != w) fail(who, a, is, w); };
    auto write = [&](uint32_t a, int n, uint32_t v) { c.bench(a, n, 5, true, v); if (c.bench_failed) fail("no answer to a write", a, n); for (int i = 0; i < n; i++) r.wr(a + i, v >> 8 * (n - 1 - i)); };
    auto cached = [&](uint32_t a, bool yes) { if (c.cycle({ a, 5, 0, false, 0, false, true }).ciin == yes) fail(yes ? "not cached" : "cached, and must not be", a); };

    // After a reset the ROM is at 0 as well, for reading only, until the first access to the VIA
    for (int i = 0; i < 200; i++) { const uint32_t a = rnd(0x17FFF0) & ~3u; if (rnd(3)) check("the ROM at address 0", a, 4); else write(a, 4, rnd(1 << 30)); }
    cached(0x1000, false); cached(0x40801000u, true);
    c.bench(0x50026010u, 1, 5); check("the ROM at address 0, still there", 0x100, 4);
    check("the VIA", 0x50000400u, 1); cached(0x1000, true);

    std::map<std::string, long> seen;
    for (long at = 0; at < count; at++) {
        int n = 1 << rnd(3); const bool w = rnd(2); uint32_t a = 0; const char *who = "";
        const uint32_t chips = 0x50000000u + rnd(64) * 0x40000u;          // they repeat every 256 KB
        switch (rnd(12)) {
            case 0: case 1: who = "memory, first bank"; a = rnd(8) ? rnd(BANK - 4) : rnd(2) ? BANK - 4 : 0; break;
            case 2: case 3: who = "memory, second bank"; a = 0x04000000u + (rnd(8) ? rnd(BANK - 4) : rnd(2) ? BANK - 4 : 0); break;
            case 4: who = "ROM"; a = 0x40000000u + (rnd(512) << 19) + rnd(0x7FFFC); break;
            case 5: { who = "VIA"; static const int regs[] = { 1, 2, 3, 11, 12, 15 }; n = 1; a = chips + regs[rnd(6)] * 512 + rnd(512); break; }
            case 6: { who = "video chip"; static const int regs[] = { 0, 2, 3, 0x10, 0x12, 0x13, 5, 0x1F }; n = 1; a = chips + 0x26000 + rnd(256) * 32 + regs[rnd(8)]; break; }
            case 7: who = "serial chip"; a = (chips + 0x4000 + rnd(0x1FFC)) & -n; break;
            case 8: who = "floppy chip"; a = (chips + 0x16000 + rnd(0x1FFC)) & -n; break;
            case 9: who = "color table"; a = (chips + 0x24000 + rnd(0x1FFC)) & -n; break;
            default: {
                static const uint32_t near[] = { BANK, 0x01000000, 0x03FFFF00, 0x04000000 + BANK, 0x07FFFF00, 0x08000000, 0x3FFFFF00, 0x51000000, 0x60000000, 0xF1000000, 0xF9FFFF00, 0xFEFFFFF0, 0xFFFFFF00,
                                                 0x50002000, 0x50003F00, 0x50008000, 0x5000FF00, 0x50018000, 0x50023F00, 0x50028000, 0x5003FF00 };
                who = "nobody"; a = near[rnd(21)] + rnd(0xF0); cached(a, false);
            }
        }
        if (w) write(a, n, (uint32_t)std::rand() * 65537u); else check(who, a, n);
        if (a < BANK || (a >= 0x04000000u && a < 0x04000000u + BANK)) { const uint32_t o = a < BANK ? a : a - 0x04000000u + BANK; for (int i = 0; i < n; i++) if (mem8(o + i) != r.emu.ram[o + i]) fail("written to memory", a + i, mem8(o + i), r.emu.ram[o + i]); }
        seen[who]++;
    }
    cached(0, true); cached(BANK - 4, true); cached(0x04000000u, true); cached(0x04000000u + BANK - 4, true); cached(0x40000000u, true); cached(0x4FFFFFFCu, true);
    cached(BANK, false); cached(0x03FFFFFCu, false); cached(0x04000000u + BANK, false); cached(0x07FFFFFCu, false); cached(0x50000000u, false); cached(0x50F26002u, false); cached(0x80000000u, false);
    for (uint32_t i = 0; i < 524288; i++) if (mem8(ROM_AT + i) != rom[i]) fail("somebody has written to the ROM", i);
    if (size_t n = m.complaints()) fail("rules of the 68030's bus broken", 0, n);
    std::printf("  [PASS] Mac, every address:"); for (auto &s : seen) std::printf(" %s %ld,", s.first.c_str(), s.second); std::printf(" and what is not memory is never cached\n");
    return 0;
}

// ---- Time ----
static int irq() {
    Machine &m = machine(true); Mc68030 &c = m.cpu;
    auto rd = [&](uint32_t a) { return c.bench(a, 1, 5); };
    auto wr = [&](uint32_t a, uint8_t v) { c.bench(a, 1, 5, true, v); };
    auto via = [](int reg) { return 0x50F00000u + reg * 512; };
    auto level = [] { return d.ipl_n ^ 7; };
    auto wait = [&](const char *what, int want, uint64_t limit) { const uint64_t t = clocks; while (level() != want) { if (clocks - t > limit) fail(what, 0, level(), want); m.tick(); } return clocks - t; };
    auto about = [&](const char *what, uint64_t is, uint64_t want, uint64_t off) { if (is + off < want || is > want + off) fail(what, 0, is, want); };
    if (level()) fail("an interrupt from nowhere", 0, level());
    // Timer 2 of the VIA: 783 + 2 ticks of 783.36 kHz. One tick is uncertain
    wr(via(14), 0xA0); wr(via(8), 783 & 255); wr(via(9), 783 >> 8); about("timer 2, in clocks of 20 ns", wait("timer 2", 1, 60000), 785 * 63.83, 100);
    if ((rd(via(13)) & 0xA0) != 0xA0) fail("timer 2's flag", 13, rd(via(13)), 0xA0);
    wr(via(13), 0x20); m.tick(); m.tick(); if (level()) fail("timer 2's interrupt stays"); wr(via(14), 0x20);
    // 60.15 Hz, and once a second (shortened for this test)
    wr(via(13), 0x7F); wr(via(14), 0x82); wait("60.15 Hz", 1, 900000); wr(via(13), 2); m.tick(); m.tick(); about("60.15 Hz, in clocks of 20 ns", wait("60.15 Hz again", 1, 900000), 831290, 300); wr(via(14), 2);
    wr(via(13), 0x7F); wr(via(14), 0x81); wait("the second", 1, 300000); wr(via(13), 1); m.tick(); m.tick(); about("the second, in clocks of 20 ns", wait("the next second", 1, 300000), 200000, 300); wr(via(14), 1);
    // The CPU takes an interrupt by its level: the chips give no vectors
    wr(via(13), 0x7F); wr(via(14), 0xA0); wr(via(8), 10); wr(via(9), 0); wait("timer 2", 1, 2000); if (c.bench_iack(1) != -1) fail("no autovector"); wr(via(13), 0x7F); wr(via(14), 0x7F);
    // A byte of the settings lies in memory where the boot menu puts it, and the time goes on while the menu is on the screen
    auto out = [&](uint8_t v) { for (int b = 7; b >= 0; b--) { wr(via(0), 0x30 | (v >> b & 1)); wr(via(0), 0x32 | (v >> b & 1)); } };
    auto in = [&] { uint8_t v = 0; wr(via(2), 0x36); for (int b = 0; b < 8; b++) { wr(via(0), 0x30); wr(via(0), 0x32); v = v << 1 | (rd(via(0)) & 1); } wr(via(2), 0x37); return v; };
    wr(via(0), 0x34); wr(via(0), 0x30); out(0x38 | 0x8A >> 5); out((0x8A & 31) << 2); out(0x5C); wr(via(0), 0x34);
    if (mem8(SETTINGS_AT + 0x8A) != 0x5C) fail("a setting, written", 0x8A, mem8(SETTINGS_AT + 0x8A), 0x5C);
    sdram[(SETTINGS_AT + 0x10) / 4] = 0xA8123456u; wr(via(0), 0x30); out(0xB8); out(0x12 << 2); { const uint8_t v = in(); wr(via(0), 0x34); if (v != 0x34) fail("a setting, read", 0x12, v, 0x34); }
    const uint32_t then = CORE(u_rtc__DOT__seconds); d.hold = 1; for (int i = 0; i < 450000; i++) m.tick(); d.hold = 0; m.tick();
    if (CORE(u_rtc__DOT__seconds) - then < 2 || CORE(u_rtc__DOT__seconds) - then > 3) fail("the time stands still in the menu", 0, CORE(u_rtc__DOT__seconds), then + 2);

    // The picture's interrupt, the way the handlers of ROM and driver take it. If they come late, when the gap between two
    // pictures is over, they find nothing to do and go; the next picture must be announced again
    const uint32_t rbv = 0x50F26000u; scan = true;
    auto gap = [&] { return !(rd(rbv + 2) & 0x40); };
    wr(rbv + 0x13, 0x82); wr(rbv + 0x12, 0xC0);
    for (int late : { 0, 2000, 60000, 100000, 300000 }) {
        wait("the picture's interrupt", 2, 900000); const uint64_t t = clocks; while (clocks - t < (uint64_t)late) m.tick();
        if (rd(rbv + 3) != 0x82) fail("the handler sees no interrupt", late, rd(rbv + 3), 0x82);
        wr(rbv + 3, 0x82);
        const int want = line < 480 ? 0x7F : 0x3F; if (rd(rbv + 2) != want) fail("the gap, seen by the handler, clocks late", late, rd(rbv + 2), want);
        if (want == 0x3F) { wr(rbv + 0x12, 0x40); wr(rbv + 3, 0x82); if (!gap()) fail("the gap ends too early"); wr(rbv + 0x12, 0xC0); }
        m.tick(); m.tick(); if (level()) fail("a second interrupt for the same picture, clocks late", late, level());
    }
    // With all interrupts masked, System 7's driver waits for the end of the gap and then for the next one. The interrupt that
    // nobody takes must not stop it
    wait("the picture's interrupt", 2, 900000);
    for (int n = 0; n < 2; n++) {
        uint64_t t = clocks; while (gap()) if (clocks - t > 900000) fail("the gap goes on for ever while an interrupt waits");
        t = clocks; while (!gap()) if (clocks - t > 900000) fail("the gap never comes while an interrupt waits");
    }
    wr(rbv + 3, 0x82);
    const uint64_t a = clocks + wait("the next picture", 2, 900000); wr(rbv + 3, 2); m.tick(); m.tick(); about("from picture to picture, in clocks of 20 ns", clocks - a + wait("the one after it", 2, 900000), 840000, 200);
    wr(rbv + 3, 2); wr(rbv + 0x12, 0x40); { const uint64_t t = clocks; while (clocks - t < 850000) { m.tick(); if (level()) fail("an interrupt that is switched off", 0, level()); } }
    std::printf("  [PASS] Mac, time: both VIA clocks, timer, settings in memory, and the picture's interrupt, however late the CPU comes\n");
    return 0;
}

// ---- The picture ----
static void frame(Machine &m) { const uint64_t f = frames; scan = true; while (frames == f) m.tick(); }
static int picture(int bits) {
    const int depth = bits == 1 ? 0 : bits == 2 ? 1 : bits == 4 ? 2 : 3;
    std::srand(bits);
    for (uint32_t i = 0; i < 640 * 480; i++) r.emu.ram[i] = rnd(256);
    load(r.emu.ram, 640 * 480, 0);
    Machine &m = machine(true); Mc68030 &c = m.cpu;
    auto wr = [&](uint32_t a, uint8_t v) { c.bench(a, 1, 5, true, v); r.wr(a, v); };
    static uint32_t want[640 * 480];
    auto same = [&](const char *what) {
        jes68k_mac_render_fb(&r.emu, want);
        for (int i = 0; i < 640 * 480; i++) { const uint32_t w = (want[i] & 0xFF) << 16 | (want[i] & 0xFF00) | (want[i] >> 16 & 0xFF); if (shot[i] != w) fail(what, (uint32_t)((i / 640) << 16 | i % 640), shot[i], w); }
    };
    wr(0x50026010u, depth); frame(m); frame(m); same("the colors after a start");
    wr(0x50024000u, 7); for (int i = 0; i < 768; i++) wr(0x50024004u, rnd(256));                     // starts in the middle and goes round
    wr(0x50024000u, 9); wr(0x50024004u, 1); wr(0x50024004u, 2);                                       // two of three bytes change nothing yet
    frame(m);
    // The CPU writes as fast as it can while the picture is drawn: nothing may get lost
    crowd = true;                                                                                     // and others go first as long as it is not urgent
    const uint64_t f = frames; while (frames == f) { const uint32_t a = 640 * 480 + (rnd(100000) & ~3u); c.bench(a, 4, 5, true, rnd(1 << 30)); }
    same("the picture");
    if (bits == 8) { wr(0x50026010u, 0x43); frame(m); frame(m); same("a picture that is switched off"); wr(0x50026010u, 3); frame(m); frame(m); same("and on again");
        d.hold = 1; for (int i = 0; i < 600; i++) m.tick(); d.hold = 0; jes68k_mac_reset(&r.mac()); frame(m); frame(m); same("the colors after the next start"); }
    std::printf("  [PASS] Mac, picture with %d bits per pixel: %d pixels in random colors like the emulator\n", bits, 640 * 480);
    return 0;
}

// ---- The disk, with the accesses of the Mac's ROM: long words from the stream, as fast as the 68030 can ----
static int disks() {
    disk.resize(2000 * 512); for (auto &b : disk) b = rnd(256);
    d.disk_secs = 2000;
    Machine &m = machine(true); Mc68030 &c = m.cpu; c.patience = 200000;
    auto rd = [&](uint32_t a, int n) { const uint32_t v = c.bench(a, n, 5); if (c.bench_failed) fail("no answer", a, n); return v; };
    auto wr = [&](uint32_t a, int n, uint32_t v) { c.bench(a, n, 5, true, v); if (c.bench_failed) fail("no answer to a write", a, n); };
    auto reg = [](int n) { return 0x50F10000u + n * 16; };
    auto ready = [&] { for (int i = 0; !(rd(reg(4), 1) & 0x20); i++) if (i > 20000) fail("the disk never asks"); return rd(reg(4), 1) >> 2 & 7; };
    auto command = [&](std::vector<uint8_t> cdb) { wr(reg(0), 1, 0x81); wr(reg(1), 1, 5); wr(reg(1), 1, 1); for (uint8_t v : cdb) { if (ready() != 2) fail("not the command phase"); wr(reg(0), 1, v); wr(reg(1), 1, 0x11); wr(reg(1), 1, 1); } };
    auto end = [&] { if (ready() != 3) fail("not the status phase"); if (rd(reg(0), 1)) fail("bad status"); wr(reg(1), 1, 0x10); wr(reg(1), 1, 0); if (ready() != 7) fail("not the message phase"); wr(reg(1), 1, 0x10); wr(reg(1), 1, 0); if (rd(reg(4), 1) & 0x40) fail("still on the bus"); };
    for (long speed : { 10, 40000 }) {
        card_clocks = speed;
        for (uint32_t port : { 0x50F06000u, 0x50F12000u }) {
            const int lba = rnd(1990); uint32_t back[1024];
            command({ 0x28, 0, 0, 0, (uint8_t)(lba >> 8), (uint8_t)lba, 0, 0, 8, 0 });
            // Without a look at DRQ: the access itself waits for the card, also in the middle
            for (int i = 0; i < 4096; i += 4) { uint32_t w = 0; for (int k = 0; k < 4; k++) w = w << 8 | disk[lba * 512 + i + k]; const uint32_t is = (i & 63) ? rd(port, 4) : rd(port, 2) << 16 | rd(port, 2); if (is != w) fail("the stream", i, is, w); }
            end();
            command({ 0x2A, 0, 0, 0, (uint8_t)(lba >> 8), (uint8_t)lba, 0, 0, 8, 0 });
            for (int i = 0; i < 1024; i++) { back[i] = (uint32_t)std::rand() * 65537u; wr(port, 4, back[i]); }
            end();
            for (int i = 0; i < 1024; i++) for (int k = 0; k < 4; k++) if (disk[lba * 512 + i * 4 + k] != (uint8_t)(back[i] >> (24 - 8 * k))) fail("written to the disk", i * 4 + k, disk[lba * 512 + i * 4 + k], (uint8_t)(back[i] >> (24 - 8 * k)));
        }
    }
    if (size_t n = m.complaints()) fail("rules of the 68030's bus broken", 0, n);
    std::printf("  [PASS] Mac, disk: %ld sectors through the 68030's bus, and an access waits for a slow card\n", card_ops);
    return 0;
}

// ---- A ROM from its first instruction ----
static int sound() {
    Machine &m = machine(true); Mc68030 &c = m.cpu;
    auto rd = [&](uint32_t a, int n) { const uint32_t v = c.bench(a, n, 5); if (c.bench_failed) fail("no answer", a, n); return v; };
    const uint32_t asc = 0x50F14000u, rbv = 0x50F26000u;
    std::vector<std::pair<int, int>> heard; std::vector<uint64_t> when; int l = 0, h = 0;
    auto listen = [&] { if ((int16_t)d.pcm_left != l || (int16_t)d.pcm_right != h) { l = (int16_t)d.pcm_left; h = (int16_t)d.pcm_right; heard.push_back({ l, h }); when.push_back(clocks); } };
    auto wr = [&](uint32_t a, int n, uint32_t v) { c.bench(a, n, 5, true, v); if (c.bench_failed) fail("no answer to a write", a, n); listen(); };
    // The two memories, in accesses of every size
    std::vector<uint8_t> want(0x800); for (auto &b : want) b = rnd(256);
    wr(asc + 0x801, 1, 0); for (int i = 0; i < 0x800; i += 4) wr(asc + i, 4, want[i] << 24 | want[i + 1] << 16 | want[i + 2] << 8 | want[i + 3]);
    for (int i = 0; i < 3000; i++) { const int n = 1 << rnd(3), at = rnd(0x800 / n) * n; uint32_t w = 0; for (int k = 0; k < n; k++) w = w << 8 | want[at + k]; const uint32_t is = rd(asc + at, n); if (is != w) fail("the sound chip's memory", at, is, w); }
    // Played the way System 7 does it: fill until the right buffer is full, then wait for the interrupt
    const size_t count = 4000; std::vector<std::pair<int, int>> data(count);
    for (size_t i = 0; i < count; i++) do data[i] = { rnd(256), rnd(256) }; while (data[i] == std::pair<int, int>{ 128, 128 } || (i && data[i] == data[i - 1]));
    wr(rbv + 0x13, 1, 0x7F); wr(rbv + 3, 1, 0x7F); wr(rbv + 0x13, 1, 0x90); wr(asc + 0x803, 1, 0x80); wr(asc + 0x806, 1, 0x60); wr(asc + 0x801, 1, 1);
    size_t next = 0; int asked = 0;
    while (heard.size() < count) {
        while (next < count && !(rd(asc + 0x804, 1) & 8)) { wr(asc + 0x400, 1, data[next].second); wr(asc, 1, data[next].first); next++; }
        const uint64_t t = clocks; while ((d.ipl_n ^ 7) != 2 && heard.size() < count) { m.tick(); listen(); if (clocks - t > 3000000) fail("the sound chip does not ask for more", next, heard.size(), count); }
        if (heard.size() < count) { asked++; if (rd(rbv + 3, 1) != 0x90) fail("the sound interrupt", rbv + 3, rd(rbv + 3, 1), 0x90); wr(rbv + 3, 1, 0x90); }
    }
    for (size_t i = 0; i < count; i++) {
        const int wl = ((data[i].first - 128) * 4 * 3 * 33) >> 2, wr = ((data[i].second - 128) * 4 * 3 * 33) >> 2;
        // The right buffer gets its byte first, so a sample between the two accesses of an empty buffer could not be equal; it never runs empty here
        if (heard[i].first != wl || heard[i].second != wr) fail("sample", i, heard[i].first != wl ? heard[i].first : heard[i].second, heard[i].first != wl ? wl : wr);
    }
    const double rate = 50e6 * (count - 1) / (double)(when[count - 1] - when[0]); if (rate < 22254 || rate > 22255.1) fail("samples a second", 0, (int)rate, 22254);
    for (int i = 0; i < 6000; i++) { m.tick(); listen(); } if (l || h) fail("sound after the end", 0, l, 0);
    std::printf("  [PASS] Mac, sound: %zu samples through the 68030's bus, %.1f a second, refilled after %d interrupts\n", count, rate, asked);
    return 0;
}
// A key and the mouse come from the controller and leave through the VIA's shift register, as answers on the desktop bus
static int keys() {
    Machine &m = machine(true); Mc68030 &c = m.cpu;
    auto rd = [&](int reg) { return (uint8_t)c.bench(0x50F00000u + reg * 512, 1, 5); };
    auto wr = [&](int reg, uint8_t v) { c.bench(0x50F00000u + reg * 512, 1, 5, true, v); };
    auto state = [&](int s) { wr(0, (rd(0) & 0xCF) | s << 4); };
    auto shifted = [&] { for (int i = 0; i < 20000; i++) if (rd(13) & 4) return; fail("the desktop bus does not answer"); };
    auto talk = [&](uint8_t cmd) {
        std::vector<uint8_t> got; wr(11, 0x1C); wr(10, cmd); state(0); shifted(); wr(11, 0x0C); rd(10);
        for (int s = 1;; s ^= 3) { state(s); shifted(); const uint8_t v = rd(10); if (!(rd(0) & 8)) break; got.push_back(v); if (got.size() > 8) fail("the answer never ends"); }
        state(3); return got; };
    auto event = [&](uint32_t type, uint32_t code, int value) { d.evt_valid = 1; d.evt_data = type << 28 | code << 16 | (value & 0xFFFF); m.tick(); d.evt_valid = 0; d.evt_data = std::rand(); for (int i = 0; i < 20; i++) m.tick(); };
    auto packet = [&](const char *what, uint8_t cmd, std::vector<uint8_t> want) { const auto g = talk(cmd); if (g != want) fail(what, cmd, g.size() > 1 ? g[0] << 8 | g[1] : (int)g.size(), want.size() > 1 ? want[0] << 8 | want[1] : (int)want.size()); };
    wr(2, 0x37); wr(0, 0x37); wr(15, 0); packet("nothing was pressed", 0x2C, {});
    event(1, 30, 1); event(1, 30, 0); packet("the key A", 0x2C, { 0x00, 0x80 });
    event(1, 125, 1); event(1, 16, 1); packet("Windows and Q, that is Command and Q", 0x2C, { 0x37, 0x0C });
    event(2, 0, 9); event(2, 1, -5); event(1, 272, 1); packet("the mouse", 0x3C, { 0x7B, 0x89 });
    std::printf("  [PASS] Mac, keyboard and mouse: from the controller's events to the desktop bus\n");
    return 0;
}
static void ppm(const std::string &name) {
    std::ofstream o(name, std::ios::binary); o << "P6\n640 480\n255\n"; for (uint32_t p : shot) { const char b[3] = { (char)(p >> 16), (char)(p >> 8), (char)p }; o.write(b, 3); }
}
static int boot(const char *name, long count, const char *image) {
    std::vector<uint8_t> rom;
    if (std::string(name) == "own") { jes68k_mac_load_selftest_rom(&r.mac()); rom.assign(r.mac().rom, r.mac().rom + r.mac().rom_size); }
    else { std::ifstream i(name, std::ios::binary); if (!i) fail("no such file"); rom.assign(std::istreambuf_iterator<char>(i), {}); }
    for (size_t at = 0; at < 524288; at += rom.size()) load(rom.data(), rom.size(), ROM_AT + at);
    for (int i = 0; i < 256; i++) { uint8_t b = r.mac().rtc.pram[i]; load(&b, 1, SETTINGS_AT + i); }
    if (const char *n = std::getenv("DISK")) { std::ifstream i(n, std::ios::binary); if (!i) fail("no such disk"); disk.assign(std::istreambuf_iterator<char>(i), {}); disk = r.whole_disk(disk); d.disk_secs = disk.size() / 512; }
    if (const char *n = std::getenv("CARD")) card_clocks = std::atol(n);
    if (const char *n = std::getenv("SOUND")) sound_file = std::fopen(n, "wb");
    struct Event { long frame; uint32_t type, code; int value; }; std::vector<Event> events; size_t event = 0; uint64_t event_at = 0;
    if (const char *n = std::getenv("EVENTS")) { std::ifstream i(n); Event e; while (i >> e.frame >> e.type >> e.code >> e.value) events.push_back(e); }
    Machine &m = machine(false); m.cpu.patience = 100000000;
    if (!m.starts()) fail("the 68030 does not start");
    const int every = std::getenv("EVERY") ? std::atoi(std::getenv("EVERY")) : 30;
    scan = true; uint64_t shown = 0;
    while ((long)frames < count) {
        m.cpu.run();
        if (event < events.size() && (long)frames >= events[event].frame && clocks - event_at > 100) { const Event &e = events[event++]; d.evt_valid = 1; d.evt_data = e.type << 28 | e.code << 16 | (e.value & 0xFFFF); event_at = clocks; }
        if (m.cpu.halted) { ppm(std::string(image ? image : "halted.ppm")); fail("the 68030 has halted", 0, frames); }
        if (frames != shown && frames % every == 0) { shown = frames; if (const char *s = std::getenv("SHOTS")) ppm(std::string(s) + "/" + std::to_string(frames) + ".ppm"); std::map<uint32_t, int> colors; for (uint32_t p : shot) colors[p]++; std::printf("frame %llu: %ld sectors, PC %08X, %zu colors, depth %d%s\n", (unsigned long long)frames, card_ops, m68k_get_reg(nullptr, M68K_REG_PC), colors.size(), CORE(u_video__DOT__mon_p) & 7, CORE(overlay) ? ", overlay" : ""); std::fflush(stdout); if (image) ppm(image); }
    }
    if (image) ppm(image);
    return m.complaints() != 0;
}

int main(int argc, char **argv) {
    const std::string what = argc > 1 ? argv[1] : "";
    if (std::getenv("SEED")) std::srand(std::atoi(std::getenv("SEED")));
    if (what == "bus") return bus(argc > 2 ? std::atol(argv[2]) : 20000);
    if (what == "irq") return irq();
    if (what == "disk") return disks();
    if (what == "sound") return sound();
    if (what == "keys") return keys();
    if (what == "picture" && argc > 2) return picture(std::atoi(argv[2]));
    if (what == "boot" && argc > 3) return boot(argv[2], std::atol(argv[3]), argc > 4 ? argv[4] : nullptr);
    std::fprintf(stderr, "test_core bus|irq|disk|sound|keys|picture|boot ...\n"); return 2;
}
