// The Mac's VIA, clock and desktop bus in the FPGA against our emulator, tick by tick. Both get the same accesses, the same
// ticks and the same keys and mouse movements, and have to give the same answers at the same time.
//
//   test_chips <steps> [seed]
#include "Vmac_chips_tb.h"
#include "Vmac_chips_tb___024root.h"
#include "reference.h"
extern "C" { int m68k_cycles_remaining(void) { return 0; } uint32_t m68k_pmmu_peek_pa(uint32_t a) { return a; } }

static Vmac_chips_tb d;
static Reference r;
static uint8_t pram[256];
static long    step_no;
static int     rnd(int n) { return std::rand() % n; }
[[noreturn]] static void fail(const char *what, uint32_t at, uint32_t is, uint32_t want) {
    std::fprintf(stderr, "[FAIL] step %ld: %s %X: %02X instead of %02X\n", step_no, what, at, is, want); std::_Exit(1);
}
static void pulse() {
    const bool ack = d.mem_req && !d.mem_ack && !rnd(3);
    if (ack && d.mem_we) pram[d.mem_addr] = d.mem_wdata;
    const uint8_t q = pram[d.mem_addr];
    d.clk = 1; d.eval(); d.mem_ack = ack; if (ack) d.mem_rdata = q;
    d.cs = d.tick_e = d.tick_60 = d.tick_1 = d.set = d.key_valid = d.move_valid = d.button_valid = 0; d.eval();
    d.clk = 0; d.eval();
}
static void settle() { for (int i = 0; i < 4 || d.mem_req; i++) { if (i > 100) fail("the clock chip never finishes", 0, 0, 0); pulse(); } }
static void wr(int reg, uint8_t v) { d.cs = 1; d.we = 1; d.addr = reg; d.wdata = v; pulse(); settle(); r.wr(0x50000000u + reg * 512, v); }
static uint8_t rd(int reg) {
    d.cs = 1; d.we = 0; d.addr = reg; d.eval(); const uint8_t is = d.rdata; pulse(); settle();
    const uint8_t want = r.rd(0x50000000u + reg * 512);
    if (is != want) fail("VIA register", reg, is, want);
    return is;
}
static void tick_e() { d.tick_e = 1; pulse(); pulse(); r.tick_e(); }
static int  frames;
static void tick_60() {
    d.tick_60 = 1; if (++frames == 60) { frames = 0; d.tick_1 = 1; }
    pulse(); pulse(); jes68k_mac_vbl_tick(&r.mac());
}
static void compare() {
    if (d.irq != (jes68k_mac_active_ipl(&r.mac()) == 1)) fail("the VIA's interrupt", 0, d.irq, !d.irq);
    if (d.seconds != r.mac().rtc.seconds) fail("seconds", 0, d.seconds, r.mac().rtc.seconds);
    if (std::memcmp(pram, r.mac().rtc.pram, 256)) for (int i = 0; i < 256; i++) if (pram[i] != r.mac().rtc.pram[i]) fail("settings memory", i, pram[i], r.mac().rtc.pram[i]);
}

// Bit by bit on port B, as the ROM talks to the clock chip. The other bits keep the desktop bus where it is
static uint8_t other = 0x30;
static void serial(uint8_t v) { for (int b = 7; b >= 0; b--) { const uint8_t x = other | (v >> b & 1); wr(0, x); wr(0, x | 2); } }
static uint8_t serial_in() { uint8_t v = 0; wr(2, 0x36); for (int b = 0; b < 8; b++) { wr(0, other); wr(0, other | 2); v = v << 1 | (rd(0) & 1); } wr(2, 0x37); return v; }
static uint8_t clock_read(int cmd, int ext = -1) { wr(0, other | 4); wr(0, other); serial(cmd); if (ext >= 0) serial(ext); const uint8_t v = serial_in(); wr(0, other | 4); return v; }
static void    clock_write(int cmd, uint8_t v, int ext = -1) { wr(0, other | 4); wr(0, other); serial(cmd); if (ext >= 0) serial(ext); serial(v); wr(0, other | 4); }
static uint32_t the_time(int x) { uint32_t v = 0; for (int i = 3; i >= 0; i--) v = v << 8 | clock_read(0x81 | x | i << 2); return v; }

// The desktop bus: state 0 sends the command in the shift register, 1 and 2 fetch or send the bytes, 3 is idle
static void bus_state(int s) { other = s << 4; wr(0, other | 4); }
static bool shifted(int ticks) { for (int i = 0; i < ticks; i++) { tick_e(); if (rd(13) & 4) return true; } return false; }
static std::vector<uint8_t> talk(uint8_t cmd) {
    std::vector<uint8_t> got;
    wr(11, 0x1C); wr(10, cmd); bus_state(0); if (!shifted(70)) fail("no end of the command byte", cmd, 0, 4);
    wr(11, 0x0C); rd(10);
    for (int s = 1;; s ^= 3) { bus_state(s); if (!shifted(70)) fail("no data byte", cmd, 0, 4); const uint8_t v = rd(10); if (!(rd(0) & 8)) break; got.push_back(v); }
    bus_state(3); return got;
}

int main(int argc, char **argv) {
    const long steps = argc > 1 ? std::atol(argv[1]) : 100000; std::srand(argc > 2 ? std::atoi(argv[2]) : 1);
    std::memcpy(pram, r.mac().rtc.pram, 256);
    d.rst_n = 1; d.clk = 0; d.eval(); d.rst_n = 0; d.eval(); pulse(); pulse(); d.rst_n = 1; d.set = 1; d.set_seconds = r.mac().rtc.seconds; pulse(); pulse();
    compare();

    // The date, and it goes on
    const uint32_t start = the_time(0);
    if (start != 3880678800u) fail("the date", 0, start, 3880678800u);
    if (the_time(0x10) != start) fail("the date, asked the other way", 0, the_time(0x10), start);
    for (int i = 0; i < 61 * 3; i++) tick_60();
    if (the_time(0) != start + 3) fail("the date three seconds later", 0, the_time(0), start + 3);
    // Settings memory: every byte by its long address, the first ones by the short one too
    for (int i = 0; i < 256; i++) { const uint8_t v = (uint8_t)(i * 37 + 11); clock_write(0x38 | i >> 5, v, (i & 31) << 2); if (pram[i] != v) fail("settings memory, written", i, pram[i], v); }
    for (int i = 0; i < 256; i++) if (clock_read(0xB8 | i >> 5, (i & 31) << 2) != pram[i]) fail("settings memory, read", i, 0, pram[i]);
    for (int i = 0; i < 16; i++) if (clock_read(0xC1 | i << 2) != pram[i]) fail("settings memory, short address", i, 0, pram[i]);
    clock_write(0x35, 0x80); const uint8_t was = pram[7]; clock_write(0x41 | 7 << 2, was ^ 0xFF); if (pram[7] != was) fail("write protection", 7, pram[7], was);
    const uint8_t far = pram[0xC5]; clock_write(0x38 | 0xC5 >> 5, far ^ 0xFF, (0xC5 & 31) << 2); if (pram[0xC5] != far) fail("write protection, long address", 0xC5, pram[0xC5], far);
    const uint32_t now = the_time(0); clock_write(0x01, 0x55); if (the_time(0) != now) fail("write protection of the time", 0, the_time(0), now);
    clock_write(0x35, 0); for (int i = 0; i < 4; i++) clock_write(0x01 | i << 2, 0xA1B2C3D4u >> 8 * i);
    if (the_time(0) != 0xA1B2C3D4u) fail("the time, set by the Mac", 0, the_time(0), 0xA1B2C3D4u);
    clock_write(0x41 | 7 << 2, was ^ 0xFF); if (pram[7] != (uint8_t)(was ^ 0xFF)) fail("write protection, off again", 7, pram[7], was ^ 0xFF);
    compare();

    // Keyboard and mouse: what they are, a key, a movement larger than one packet, and who asks when nobody was asked
    auto packet = [&](uint8_t cmd, std::vector<uint8_t> want) { const auto g = talk(cmd); if (g != want) fail("desktop bus, length of the answer", cmd, g.size(), want.size()); };
    packet(0x2F, { 0x62, 2 }); packet(0x3F, { 0x63, 1 }); packet(0x4F, {}); packet(0x2C, {});
    auto key = [&](uint8_t k) { d.key_valid = 1; d.key = k; pulse(); pulse(); jes68k_mac_adb_key(&r.mac(), k, !(k & 0x80)); };
    auto move = [&](int x, int y) { d.move_valid = 1; d.move_x = x; d.move_y = y; pulse(); pulse(); jes68k_mac_adb_mouse(&r.mac(), x, y, -1); };
    auto button = [&](bool b) { d.button_valid = 1; d.button = b; pulse(); pulse(); jes68k_mac_adb_mouse(&r.mac(), 0, 0, b); };
    key(0x00); key(0x80); key(0x24); if (rd(0) & 8) fail("no service request", 0, 8, 0);
    packet(0x2C, { 0x00, 0x80 }); packet(0x2C, { 0x24, 0xFF }); packet(0x2C, {});
    move(100, -70); button(true); packet(0x3C, { 0x40, 0xBF }); packet(0x3C, { 0x7A, 0xA5 }); packet(0x3C, {});
    // Exactly at the limits of one packet, and just above
    for (int v : { 63, 64, 65, -63, -64, -65, 127, 128, -128, -129 }) { move(v, 0); while (!(rd(0) & 8)) talk(0x3C); move(0, v); while (!(rd(0) & 8)) talk(0x3C); }
    // Asked, but not fetched: what comes next must not be the old answer
    move(3, 4); wr(11, 0x1C); wr(10, 0x3C); bus_state(0); shifted(70); wr(11, 0x0C); rd(10); bus_state(3); shifted(70); rd(10); key(9); tick_60(); rd(13); rd(10);
    bus_state(1); shifted(70); rd(0); rd(10); bus_state(2); shifted(70); rd(0); rd(10); bus_state(3); packet(0x2C, { 9, 0xFF });
    // More keys than the queue holds: the newest are lost, the oldest come in their order
    for (int i = 0; i < 70; i++) key(i);
    for (int i = 0; i < 64; i += 2) packet(0x2C, { (uint8_t)i, (uint8_t)(i + 1) });
    packet(0x2C, {});
    // Mac OS gives the devices new addresses while it starts, and takes them back
    auto listen = [&](uint8_t cmd, uint8_t hi, uint8_t lo) {
        wr(11, 0x1C); wr(10, cmd); bus_state(0); if (!shifted(70)) fail("no end of the command byte", cmd, 0, 4);
        wr(10, hi); bus_state(1); if (!shifted(70)) fail("no end of the first byte", cmd, 0, 4);
        wr(10, lo); bus_state(2); if (!shifted(70)) fail("no end of the second byte", cmd, 0, 4);
        bus_state(3); rd(10); };
    listen(0x2B, 0x0E, 0xFE); packet(0xEF, { 0x6E, 2 }); packet(0x2F, {}); listen(0x3B, 0x0F, 0xFE); packet(0xFF, { 0x6F, 1 });
    key(5); packet(0xEC, { 5, 0xFF }); listen(0xEB, 0x07, 0x01); packet(0xEF, { 0x6E, 2 });         // any other second byte is no new address
    listen(0xEB, 0x02, 0xFE); listen(0xFB, 0x03, 0xFE); packet(0x2F, { 0x62, 2 }); packet(0x3F, { 0x63, 1 });
    key(6); move(5, 5); talk(0x21); packet(0x2C, {}); talk(0x31); packet(0x3C, {});                // a flush forgets what was waiting
    move(1, 0); for (int i = 0; i < 70; i++) tick_e(); rd(13); rd(10); tick_60(); if (!(rd(13) & 4)) fail("the mouse does not report by itself", 0, 0, 4);
    bus_state(1); shifted(70); rd(10); bus_state(2); shifted(70); rd(10); bus_state(3);
    compare();

    // An interrupt that arrives in the same clock as its flag is cleared must not get lost
    wr(14, 0x7F); wr(14, 0x82); wr(13, 0x7F);
    d.cs = 1; d.we = 1; d.addr = 13; d.wdata = 0x02; d.tick_60 = 1; pulse(); pulse(); if (!d.irq) fail("an interrupt is lost", 13, 0, 1);
    jes68k_mac_vbl_tick(&r.mac()); if (++frames == 60) { frames = 0; d.tick_1 = 1; pulse(); }
    settle(); compare();

    // Everything in any order
    long reads = 0, writes = 0;
    for (step_no = 1; step_no <= steps; step_no++) {
        switch (rnd(12)) {
            case 0: case 1: case 2: { static const uint8_t regs[] = { 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 1, 15 }; const int reg = regs[rnd(15)];
                wr(reg, (reg == 5 || reg == 7 || reg == 9) && rnd(4) ? rnd(2) : rnd(256)); writes++; break; }
            case 3: case 4: case 5: rd(rnd(16)); reads++; break;
            case 6: if (!rnd(6)) other = rnd(4) << 4; wr(0, other | rnd(8)); writes++; break;
            case 7: if (!rnd(40)) tick_60(); break;
            case 8: if (!rnd(30)) { if (rnd(2)) key(rnd(256)); else if (rnd(3)) move(rnd(300) - 150, rnd(300) - 150); else button(rnd(2)); } break;
            case 9: if (!rnd(20)) { const int c = rnd(256); if (rnd(2)) clock_read(c | 0x80, (c & 0x78) == 0x38 ? rnd(256) : -1); else clock_write(c & 0x7F, rnd(4) ? rnd(128) : rnd(256), (c & 0x78) == 0x38 ? rnd(256) : -1); } break;
            default: for (int n = rnd(8) ? rnd(4) : rnd(700); n-- > 0;) tick_e();
        }
        compare();
    }
    std::printf("  [PASS] VIA, clock, settings memory and desktop bus: %ld reads and %ld writes in any order like the emulator, to the tick\n", reads, writes);
    return 0;
}
