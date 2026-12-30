// A virtual MC68030 for the simulated board: a chip with pins, written from Motorola's MC68030 User's Manual and the
// MC68030 electrical specifications (25 MHz). Test equipment only, it is never part of the FPGA.
//
// Instructions are carried out by the emulator's own core (Musashi, built with M68K_EXTERNAL_BUS=1). Everything between
// that core and the pins is modelled here: bus states S0..S5, dynamic bus sizing, both caches, the prefetching pipe,
// address translation with its table searches, interrupts, bus errors, retry, arbitration and the RESET instruction.
//
// There can be only one, because the core keeps its state in global variables.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class Mc68030 {
public:
    struct Out {                                  // driven by the chip; _n = active low
        uint32_t a = 0, d = 0;
        uint8_t  fc = 7, siz = 0;
        bool     d_oe = false, rw = true;
        bool     as_n = true, ds_n = true, rmc_n = true, ecs_n = true, dben_n = true, ciout_n = true, cbreq_n = true;
        bool     bg_n = true, ipend_n = true, status_n = true;
        bool     reset_low = false;               // open drain: the RESET instruction pulls the line low
        bool     off = true;                      // address, function code and strobes are not driven (reset, bus granted)
    };
    struct In {                                   // seen by the chip
        uint32_t d = 0;
        bool     dsack0_n = true, dsack1_n = true, ciin_n = true, berr_n = true, halt_n = true, avec_n = true;
        bool     reset_n = false, br_n = true, bgack_n = true;
        uint8_t  ipl_n = 7;
    };
    // How many steps of the board's time (5 ns each) pass between a clock edge and a change at the other end of the line
    struct Timing { int addr, strobe, data, in; };
    static constexpr Timing FAST   { 0, 0, 0, 0 };        // shortest delays of the data sheet
    static constexpr Timing SLOW   { 5, 4, 5, 2 };        // longest ones, with the level shifters between CPU and FPGA
    static constexpr Timing SKEWED { 4, 1, 4, 1 };        // a late address and an early strobe, as close as the data sheet allows

    Out out;
    In  in;

    // `step` is the board: it lets 5 ns pass with the pins as they stand in `out`, updates `in` and returns the level of CLK
    explicit Mc68030(std::function<bool()> step, Timing t = FAST);

    void run();                                   // the next instruction or exception, or one clock of waiting

    uint64_t patience = 4000000;                  // wait states after which a cycle counts as never ending
    bool     halted   = false;                    // double bus fault: only /RESET helps
    bool     in_reset = true;
    uint64_t clocks   = 0;                        // since power-on
    uint64_t instructions = 0;
    struct Count { uint64_t read, write, table, iack, berr, retry, ihit, imiss, dhit, dmiss; } count{};
    std::vector<std::string> complaints;          // what the board did against the data sheet

    // If the test bench says what the memory chips hold, every hit in a cache is compared with it. A difference is not a
    // fault of the chip: somebody else has written there, and the software has not cleared the cache yet
    std::function<bool(uint32_t pa, uint32_t &word)> memory;      // false: not a memory chip
    struct Stale { bool data; uint32_t pa, cached, real, pc; uint64_t clock; };
    std::vector<Stale> stale;                     // the first 1000

    // For the test bench, between two instructions
    void     pause(uint64_t steps);               // lets time pass while no instruction runs; /RESET is still seen
    uint32_t bench(uint32_t pa, int size, int fc, bool wr = false, uint32_t v = 0);      // a transfer on the pins, past caches and MMU
    uint8_t  bench_tas(uint32_t pa, int fc);      // the two locked cycles of TAS
    int      bench_iack(int level);               // the vector that the board gives, or -1 for /AVEC
    bool     bench_failed = false;                // the last one ended with /BERR
    void     jump(uint32_t pc);                   // go on there, also out of STOP
    bool     held = false;                        // /HALT has been low for so long that run() came back in the middle of an instruction: only /RESET helps
    uint64_t hold_patience = 4096;                // ... after this many clocks

    // The rest is for the core and the tests
    struct Cycle  { uint32_t a; uint8_t fc, siz; bool wr; uint32_t d; bool rmc, ciout; };
    struct Answer { enum Kind { OK, BERR, AVEC } kind; int port; uint32_t d; bool ciin; };
    Answer   cycle(const Cycle &c);               // one bus cycle on the pins
    uint32_t read(uint32_t la, int size, int fc);
    void     write(uint32_t la, int size, int fc, uint32_t v);
    uint32_t fetch16(uint32_t la, int fc);
    void     refill() { pipe_n = 0; }
    void     rmc(bool on);
    void     cacr_written(uint32_t v, uint32_t caar);
    uint32_t table(uint32_t pa, bool wr, uint32_t v, bool *berr);
    void     table_end();
    int      iack(int level);
    void     breakpoint(int n);
    void     reset_instruction();
    void     fault_data(uint32_t la, int fc, bool wr, int size);
    int      pending_level() const { return ipl; }

private:
    bool     on_the_bench(const std::function<void()> &cycles);
    struct Line { uint32_t pa = 0, tag = 0; bool v[4] = {}; uint32_t d[4] = {}; };
    struct Slot { uint32_t la; uint16_t w[2]; uint8_t bad[2]; };         // one prefetched long word; bad: 1 bus error, 2 no translation
    template <class T> struct Wire {              // an output on its way to the pin
        T to[4]; uint64_t at[4]; int n = 0;
        void put(T v, uint64_t when) { if (n == 4) take(at[0]); to[n] = v; at[n++] = when; }
        T   *take(uint64_t now) { static T v; if (!n || at[0] > now) return nullptr; v = to[0]; for (int i = 1; i < n; i++) { to[i-1] = to[i]; at[i-1] = at[i]; } n--; return &v; }
    };
    struct Bus { uint32_t a; uint8_t fc, siz; bool rw, rmc_n, ciout_n; };

    std::function<bool()> step;
    Timing   tm;
    uint64_t now = 0;                             // steps since power-on
    bool     clk = false, at_edge = true;         // at_edge: the clock has just risen
    In       seen[8];                             // the last steps, the latest one at `pos`
    int      pos = 0;
    const In &seen_at(int back) const { return seen[(pos + back) & 7]; }
    Wire<Bus>  w_bus;  Wire<bool> w_as, w_ds, w_ecs, w_dben, w_rmc;
    Wire<uint64_t> w_d;                           // bit 32: driven
    Line     ic[16], dc[16];
    uint32_t cacr = 0;
    Slot     pipe[3];
    int      pipe_n = 0;
    uint8_t  ipl_was = 0, ipl = 0;
    bool     answer_gone = true, latched = false, ciin_check = false, ciin_at_edge = true;
    uint64_t as_high_at = 0;
    uint32_t latched_d = 0;
    int      reset_low_for = 0, br_for = 0;
    bool     in_cycle = false, rmc_on = false, walking = false, own_reset = false, starting = false, raised = false, first_after_fault = false;

    void     tick();
    void     fall();
    void     rise();
    bool     fell();
    void     rose();
    void     align() { if (!at_edge) { if (clk) fall(); rise(); } at_edge = true; }
    void     wait_for_bus();
    void     clock() { fall(); rise(); }
    void     idle(int n) { while (n-- > 0) clock(); }
    const In &sampled() const { return seen_at(1 + tm.in); }                  // what is stable at the chip right before a clock edge
    void     release();
    void     complain(const char *what, uint32_t a);
    void     power_up();
    void     fault_fetch(uint32_t la, int fc);
    [[noreturn]] void halt();
    Slot     prefetch(uint32_t la, int fc);
    Line    *line(Line *c, uint32_t la) { return &c[la >> 4 & 15]; }
    static uint32_t dtag(uint32_t la, int fc) { return (la & ~0xFFu) | (uint32_t)(fc & 7); }
    static uint32_t itag(uint32_t la, int fc) { return (la & ~0xFFu) | (uint32_t)(fc & 4); }
    static void     put(Line *l, uint32_t tag, int lw, uint32_t v, uint32_t pa);
    void            hit(bool data, const Line *l, int lw);
};
