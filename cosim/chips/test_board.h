// The test board both chips sit on: 1 MB of memory and a logic analyser. For the chips' own tests only.
#pragma once
#include "mc68030.h"
#include "mc68882.h"
#include <cstdio>
#include <cstring>
#include <memory>

static int failed = 0, passed = 0;
static const char *test_name = "";
static bool test_ok;
#define CHECK(c, ...) do { if (!(c)) { test_ok = false; std::printf("    line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

struct Seen {                                                   // one bus cycle as a logic analyser would show it, times in 5 ns steps
    uint32_t a, d; int fc, siz; bool wr, rmc, ciout; int port;
    uint64_t addr_at, as_low, as_high, ds_low, ds_high, data_at, data_off;
    bool ended_by_berr;
};
struct Area { uint32_t lo, hi; int port, wait; bool ciin, berr; };

struct Board {
    std::vector<uint8_t> mem = std::vector<uint8_t>(1u << 20);
    std::vector<Area>    areas;
    std::vector<Seen>    log;
    std::unique_ptr<Mc68030> cpu;
    uint64_t t = 0;
    bool     rst_n = false;
    int      hold_answer = 1;                                   // steps that /DSACK and data stay after /AS
    int      vector = -1, vector_port = 1;                      // answer to an interrupt acknowledge: -1 = /AVEC, -2 = /BERR
    int      ipl = 0;
    bool     clear_ipl_on_iack = true;
    uint32_t retry_at = 0; int retries = 0;                     // answer this address with /BERR and /HALT that many times
    bool     br_n = true, halt_n = true;
    std::unique_ptr<Mc68882> fpu;                               // in its socket or not
    bool     fpu_drove = false; int both_drive = 0;             // two drivers on the data bus at the same time
    std::function<void()> each_step;
    // state of the answer
    int      low_for = 0, high_for = 0; bool answered = false, was_as = false, was_ds = false, was_oe = false;
    uint32_t last_a = 0; uint64_t a_at = 0; int retry_wait = 0;
    uint64_t rmc_low_at = 0, rmc_high_at = 0; bool was_rmc = false; int rmc_breaks = 0;
    uint64_t reset_low_steps = 0;

    explicit Board(Mc68030::Timing tm = Mc68030::FAST) {
        for (auto &b : mem) b = 0xA5;
        l(0, 0x8000); l(4, 0x1000);
        for (int v = 2; v < 256; v++) l(v * 4, 0x4000 + v * 16);      // every handler: ADDQ.L #1,(0x5000+4v).W, then STOP #$2700
        for (int v = 2; v < 256; v++) { put(0x4000 + v * 16, { 0x52B8, (uint16_t)(0x5000 + 4 * v), 0x4E72, 0x2700 }); l(0x5000 + 4 * v, 0); }
        cpu.reset(new Mc68030([this] { return step(); }, tm));
    }
    void w(uint32_t a, uint16_t v) { mem[a] = v >> 8; mem[a + 1] = (uint8_t)v; }
    void l(uint32_t a, uint32_t v) { w(a, v >> 16); w(a + 2, (uint16_t)v); }
    uint32_t rl(uint32_t a) const { return (uint32_t)mem[a] << 24 | mem[a+1] << 16 | mem[a+2] << 8 | mem[a+3]; }
    void put(uint32_t a, std::initializer_list<uint16_t> ws) { for (uint16_t x : ws) { w(a, x); a += 2; } }
    int  hits(int v) const { return (int)rl(0x5000 + 4 * v); }

    const Area *area(uint32_t a) const { for (auto &r : areas) if (a >= r.lo && a < r.hi) return &r; return nullptr; }

    bool step() {
        t++;
        const bool clk = t % 8 < 4;
        auto &o = cpu->out; auto &i = cpu->in;
        if (o.a != last_a) { last_a = o.a; a_at = t; }
        if (o.reset_low) reset_low_steps++;
        const bool as = !o.as_n && !o.off, ds = !o.ds_n && !o.off;
        if (!o.rmc_n && !was_rmc) rmc_low_at = t;
        if (o.rmc_n && was_rmc) rmc_high_at = t;
        was_rmc = !o.rmc_n;
        if (as && !was_as) {
            log.push_back({ o.a, 0, o.fc, o.siz, !o.rw, !o.rmc_n, !o.ciout_n, 0, a_at, t, 0, 0, 0, 0, 0, false });
            low_for = 0; answered = false;
        }
        Seen *c = log.empty() ? nullptr : &log.back();
        if (ds && !was_ds && c) c->ds_low = t;
        if (!ds && was_ds && c) c->ds_high = t;
        if (o.d_oe && !was_oe && c) c->data_at = t;
        if (!o.d_oe && was_oe && c) c->data_off = t;
        if (!as && was_as && c) { c->as_high = t; high_for = 0; }
        if (as) low_for++; else high_for++;
        if (as) answer(*c); else if (high_for >= hold_answer) { i.dsack0_n = i.dsack1_n = i.berr_n = i.avec_n = i.ciin_n = true; i.d = 0xDEADBEEF; }
        if (retry_wait > 0) { if (!as) retry_wait--; i.halt_n = false; } else i.halt_n = halt_n;
        was_as = as; was_ds = ds; was_oe = o.d_oe;
        i.reset_n = rst_n && !o.reset_low; i.br_n = br_n; i.ipl_n = 7 - ipl;
        if (fpu) coprocessor(clk);
        if (each_step) each_step();
        return clk;
    }
    // The board's logic between both chips: chip select from function code and address, answers of both sides joined
    bool fpu_selected() const { auto &o = cpu->out; return !o.off && !o.as_n && o.fc == 7 && (o.a >> 13 & 0x7F) == 0x11; }
    void coprocessor(bool clk) {
        auto &o = cpu->out; auto &i = cpu->in;
        const uint32_t d = o.d_oe ? o.d : fpu->out.d_oe ? fpu->out.d : 0xFFFFFFFF;
        fpu->step({ d, (uint8_t)(o.a & 31), !fpu_selected(), o.as_n || o.off, o.ds_n || o.off, o.rw || o.off, rst_n, clk });
        if (o.d_oe && fpu->out.d_oe) both_drive++;
        if (fpu->out.d_oe) { i.d = fpu->out.d; if (!log.empty() && log.back().fc == 7) log.back().d = i.d; }
        else if (fpu_selected() && !o.rw && !log.empty()) log.back().d = o.d;
        if (!fpu->out.dsack0_n) i.dsack0_n = false; else if (fpu_drove) i.dsack0_n = true;
        if (!fpu->out.dsack1_n) i.dsack1_n = false; else if (fpu_drove) i.dsack1_n = true;
        fpu_drove = !fpu->out.dsack0_n || !fpu->out.dsack1_n;
        if (fpu_drove && !log.empty() && log.back().port == 0) log.back().port = !i.dsack0_n && !i.dsack1_n ? 4 : 2;
    }
    void answer(Seen &c) {
        auto &o = cpu->out; auto &i = cpu->in;
        if (answered) return;
        if (o.fc == 7) {                                        // CPU space
            if (low_for < 4 || (fpu && fpu_selected())) return;
            answered = true;
            if ((o.a >> 16 & 15) == 15) {                       // interrupt acknowledge
                if (clear_ipl_on_iack) ipl = 0;
                if (vector == -1) i.avec_n = false;
                else if (vector == -2) i.berr_n = false;
                else {
                    const int lane = vector_port == 4 ? 3 : vector_port == 2 ? 1 : 0;
                    i.d = 0xEEEEEEEE & ~(0xFFu << (24 - 8 * lane)); i.d |= (uint32_t)vector << (24 - 8 * lane);
                    i.dsack0_n = vector_port == 2; i.dsack1_n = vector_port == 1;
                }
            } else { i.berr_n = false; c.ended_by_berr = true; }
            return;
        }
        const Area *r = area(o.a);
        const int port = r ? r->port : 4, wait = r ? r->wait : 0;
        if (r && r->ciin) i.ciin_n = false;                     // straight from the address
        if (low_for <= wait || (!o.rw && o.ds_n)) return;       // a write waits for /DS
        answered = true; c.port = port;
        if (retries > 0 && (o.a & ~3u) == retry_at) { retries--; retry_wait = 16; i.berr_n = false; i.halt_n = false; return; }
        if (r && r->berr) { i.berr_n = false; c.ended_by_berr = true; return; }
        const uint32_t base = o.a & ~(uint32_t)(port - 1) & 0xFFFFF;
        if (o.rw) {
            uint32_t v = 0x5A5A5A5A;                            // lanes a narrow port does not have
            for (int b = 0; b < port; b++) { v &= ~(0xFFu << (24 - 8 * b)); v |= (uint32_t)mem[base + b] << (24 - 8 * b); }
            i.d = c.d = v;
        } else {
            c.d = o.d;
            const int left = o.siz ? o.siz : 4, off = o.a & (port - 1);
            for (int b = off; b < port && b < off + left; b++) mem[base + b] = o.d >> (24 - 8 * b);
        }
        i.dsack0_n = port == 2; i.dsack1_n = port == 1;
    }
    void start() { for (int n = 0; n < 40; n++) cpu->run(); rst_n = true; while (cpu->in_reset && t < 100000) cpu->run(); }
    // Runs until the core stops at STOP or halts
    void go(int most = 4000) {
        start();
        for (int n = 0; n < most && !stopped() && !cpu->halted; n++) cpu->run();
    }
    static bool stopped();
    int reads(uint32_t lo, uint32_t hi, bool wr = false) const { int n = 0; for (auto &c : log) n += c.a >= lo && c.a < hi && c.wr == wr && c.fc != 7; return n; }
    const Seen *find(uint32_t a, bool wr = false, int nth = 0) const { for (auto &c : log) if (c.a == a && c.wr == wr && c.fc != 7 && nth-- == 0) return &c; return nullptr; }
};
extern "C" int mc68030_core_stopped(void);
bool Board::stopped() { return mc68030_core_stopped() != 0; }

#define STOP 0x4E72, 0x2700                                      /* stop #$2700 */
#define CACR(x) 0x203C, 0x0000, (x), 0x4E7B, 0x0002             /* move.l #x,d0 ; movec d0,cacr */

struct TestCase { const char *n; void (*f)(); };
#define T(f) { #f, f }  /* name and function */
template <size_t N> static int run_all(const TestCase (&all)[N], int argc, char **argv) {
    for (auto &x : all) {
        if (argc > 1 && !std::strstr(x.n, argv[1])) continue;
        test_name = x.n; test_ok = true; x.f(); (test_ok ? passed : failed)++;
        std::printf("  [%s] %s\n", test_ok ? "PASS" : "FAIL", x.n); std::fflush(stdout);
    }
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
