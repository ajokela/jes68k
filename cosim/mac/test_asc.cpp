// The Mac's sound chip in the FPGA (rtl/mac/jes68k_mac_asc.v) against our emulator: the same accesses, the same answers, the
// same samples and the same interrupts, one clock of the chip after the other.
//
//   test_asc <rounds> [seed]
#include "Vjes68k_mac_asc.h"
#include "reference.h"
extern "C" { int m68k_cycles_remaining(void) { return 0; } uint32_t m68k_pmmu_peek_pa(uint32_t a) { return a; } }

static Vjes68k_mac_asc d;
static Reference r;
static long   round_no, samples, asked, at_once, full, empty, voices, loud;
static bool   wants;
static int  rnd(int n) { return std::rand() % n; }
[[noreturn]] static void fail(const char *what, int at, int is, int want) {
    const auto &a = r.mac().asc;
    std::fprintf(stderr, "[FAIL] Mac, sound, round %ld, mode %d, %d and %d bytes waiting: %s %X: %d instead of %d\n", round_no, a.mode, a.fa_cnt, a.fb_cnt, what, at, is, want); std::exit(1);
}
static void pulse() { d.clk = 1; d.eval(); d.cs = d.tick = 0; d.clk = 0; d.eval(); if (d.wants) { if (wants) fail("it asks twice", 0, 2, 1); wants = true; } }
static void rest(int n) { while (n-- > 0) pulse(); }

static uint8_t rd(int reg) {
    d.addr = reg; d.we = 0; d.wdata = rnd(256); pulse(); d.cs = 1; d.eval();
    const uint8_t is = d.rdata, want = r.rd(0x50014000u + reg); pulse(); if (is != want) fail("register", reg, is, want);
    rest(2); return is;
}
static void wr(int reg, uint8_t v, int tick = 0) {                                       // 1: a sample is due with the access, 2: one clock before
    d.addr = reg; d.we = 1; d.wdata = v; d.tick = tick == 2; pulse(); d.cs = 1; d.tick = tick == 1; pulse(); d.we = rnd(2); d.wdata = rnd(256); r.wr(0x50014000u + reg, v);
}
static void compare() {                                                                 // the chip has had its tick
    r.mac().rbv.ifr = 0; jes68k_mac_asc_step(&r.mac()); const auto &a = r.mac().asc;
    rest(30); samples++; if (a.out_l || a.out_r) loud++;
    if ((int16_t)d.out_l != a.out_l) fail("left sample", 0, (int16_t)d.out_l, a.out_l);
    if ((int16_t)d.out_r != a.out_r) fail("right sample", 0, (int16_t)d.out_r, a.out_r);
    const bool want = r.mac().rbv.ifr & 0x10; if (wants != want) fail("interrupt", 0, wants, want);
    if (wants) { asked++; if (!a.fa_cnt || !a.fb_cnt) empty++; } wants = false;
}
static void tick() { if (wants) fail("it asks without a reason", 0, 1, 0); d.tick = 1; pulse(); compare(); }
static void state() { for (int reg : { 0x800, 0x801, 0x802, 0x804, 0x806 }) rd(reg); }
// A sample is due when the CPU writes: first the byte, then the sample
static void both(int reg, uint8_t v) { wr(reg, v, 1 + rnd(2)); at_once++; compare(); }

int main(int argc, char **argv) {
    const long rounds = argc > 1 ? std::atol(argv[1]) : 2000; std::srand(argc > 2 ? std::atoi(argv[2]) : 1);
    d.rst_n = 1; d.eval(); d.rst_n = 0; d.eval(); rest(2); d.rst_n = 1; rest(2);
    for (int reg = 0; reg < 0x1000; reg++) rd(reg);                                      // as it is after the FPGA has started
    for (int reg = 0x1000; reg-- > 0;) wr(reg, rnd(256));
    d.rst_n = 0; d.eval(); rest(2); d.rst_n = 1; rest(2); jes68k_mac_init(&r.mac());        // and after a reset, which leaves the two memories alone
    for (int reg = 0x800; reg < 0x1000; reg++) rd(reg);
    wr(0x801, 1); wr(0, 200); wr(0x400, 100); tick(); tick();
    for (int i = 0; i < 0x800; i++) wr(i, rnd(256));
    for (round_no = 1; round_no <= rounds; round_no++) switch (rnd(16)) {
        case 0: wr(0x801, rnd(3) ? 1 : rnd(256)); state(); break;
        case 1: wr(0x801, 2); for (int v = 0; v < 4; v++) for (int b = 4; b < 8; b++) wr(0x810 + v * 8 + b, !rnd(5) || b == 4 ? rnd(8) * (b != 4) : rnd(256)); break;
        case 2: if (!rnd(3)) { wr(0x803, rnd(256)); state(); } break;
        case 3: wr(0x806, rnd(256)); state(); break;
        case 4: { const int reg = 0x800 + rnd(0x40); if (reg != 0x801 && reg != 0x803) wr(reg, rnd(256)); rd(reg); break; }
        case 5: for (int i = 0; i < 20; i++) rd(rnd(0x1000)); break;
        case 6: for (int v = 0; v < 4; v++) if (rnd(2)) for (int b = 0; b < 8; b++) wr(0x810 + v * 8 + b, rnd(3) ? 0 : rnd(256)); break;
        case 7: case 8: {                                                                // as System 7's driver does it: until the right one is full
            for (int i = 0; i < 1100 && !(rd(0x804) & 8); i++) { wr(0x400 + rnd(0x400), rnd(256)); wr(rnd(0x400), rnd(256)); if (!rnd(40)) tick(); }
            if (r.mac().asc.fb_cnt == 1024) { full++; if (rnd(2)) { wr(0x400, 1); wr(0, 2); rd(0x804); } } break; }
        case 9: case 10: for (int i = rnd(700); i > 0; i--) { tick(); if (!rnd(30)) rd(0x804); } break;
        case 11: for (int i = 1100; i > 0; i--) { tick(); if (r.mac().asc.fa_cnt < 3 || r.mac().asc.fb_cnt < 3) rd(0x804); } break;
        case 12: for (int i = rnd(600); i > 0; i--) both(rnd(0x800), rnd(256)); rd(0x804); break;
        case 13: for (int i = rnd(600); i > 0; i--) wr(rnd(2) * 0x400, rnd(256)); rd(0x804); break;
        case 14: for (int i = 0; i < 100; i++) { wr(rnd(0x800), rnd(256)); if (!rnd(4)) tick(); } break;
        default: { int on = 0; for (int v = 0; v < 4; v++) on += r.mac().asc.wt_inc[v] != 0; if (r.mac().asc.mode == 2 && on == 4) voices++; for (int i = 0; i < 300; i++) tick(); }
    }
    // The sound of both sides is the right way round, and a full buffer holds 1024 bytes
    wr(0x801, 1); wr(0x803, 0x80); wr(0x806, 0xE0); for (int i = 0; i < 1030; i++) { wr(0, 255); wr(0x400, 0); } for (int i = 0; i < 1024; i++) tick();
    if ((int16_t)d.out_l != 29337 || (int16_t)d.out_r != -29568) fail("loudest samples, left", (int16_t)d.out_r, (int16_t)d.out_l, 29337);
    tick(); if (d.out_l || d.out_r) fail("sound after the last sample", 0, (int16_t)d.out_l, 0);
    if (rounds >= 1000 && (full < 10 || asked < 50 || empty < 10 || at_once < 1000 || voices < 5 || loud < samples / 4)) fail("too little was tried", (int)full, (int)asked, (int)voices);
    std::printf("  [PASS] Mac, sound chip: %ld samples like the emulator (%ld not silent), %ld times filled, %ld interrupts, %ld bytes together with a sample\n", samples, loud, full, asked, at_once);
}
