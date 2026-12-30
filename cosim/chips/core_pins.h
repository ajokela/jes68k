// The virtual MC68030 directly on the pins of one of the FPGA's cores (Genesis, TI), without the board around them.
//
// CORE is the class that Verilator made, with the clocks clk_sys (50 MHz) and clk_bus (100 MHz) and the pins cpu_*.
// `before` runs ahead of every rising edge of clk_sys, when the core's outputs have settled, `after` right behind it, to
// change what comes into the core.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <functional>
#include "mc68030.h"

template <class CORE> struct CorePins {
    CORE &d;
    std::function<void()> before, after;
    std::function<void(bool clk)> coprocessor;     // a virtual MC68882 beside it, if the core lets it be seen
    bool     by_hand = false;                      // the test drives the 68030's pins itself, and that one stands aside
    bool     only_test = false;                    // the 68030 runs no program and never sees /RESET: the test uses its bus
    int      phase = 7;                            // steps of 5 ns within a clock of 25 MHz
    bool     clk_late = false;
    int      reset_low = 0;
    Mc68030  cpu;

    CorePins(CORE &core, std::function<void()> b, std::function<void()> a)
        : d(core), before(std::move(b)), after(std::move(a)), cpu([this] { return step(); }, corner()) { cpu.patience = 100000000; }

    static Mc68030::Timing corner() {
        const char *c = std::getenv("COSIM_CORNER");
        return c && c[0] == 'f' ? Mc68030::FAST : c && c[0] == 's' && c[1] == 'k' ? Mc68030::SKEWED : Mc68030::SLOW;
    }
    [[noreturn]] void die(const char *what) {
        std::fprintf(stderr, "[FAIL] 68030 bus: %s, address %08X\n", what, d.cpu_a); std::exit(1);
    }
    void tick() { cpu.pause(4); }                  // one clock of clk_sys; the 68030 waits between two instructions

    bool step() {
        phase = (phase + 1) & 7;
        const auto &o = cpu.out;
        const bool into_fpga = !d.cpu_data_oe_n && !d.cpu_data_dir, to_cpu = !d.cpu_data_oe_n && d.cpu_data_dir;
        if (!by_hand) {
            d.cpu_a = o.a; d.cpu_fc = o.fc; d.cpu_siz = o.siz; d.cpu_rw = o.rw || o.off;
            d.cpu_as_n = o.as_n || o.off; d.cpu_ds_n = o.ds_n || o.off; d.cpu_rmc_n = o.rmc_n;
            d.cpu_d_out = into_fpga && o.d_oe ? o.d : 0xA55A3CC3u;               // through the level shifters, or nobody drives
            if (to_cpu && o.d_oe) die("the FPGA and the 68030 drive the data at the same time");
        }
        const bool rises = (phase & 3) == 0;
        if (rises && before) before();
        d.clk_bus = !(phase & 1); d.clk_sys = !(phase & 2);
        d.eval();
        if (rises && after) { after(); d.eval(); }
        auto &i = cpu.in;
        i.d = !d.cpu_data_oe_n && d.cpu_data_dir ? d.cpu_d_in : 0xA55A3CC3u;
        i.dsack0_n = d.cpu_dsack0_n; i.dsack1_n = d.cpu_dsack1_n; i.berr_n = d.cpu_berr_n; i.ciin_n = d.cpu_ciin_n; i.avec_n = d.cpu_avec_n;
        i.ipl_n = d.ipl_n; i.br_n = i.bgack_n = true;
        if (d.hold) reset_low = 5000; else if (reset_low) reset_low--;          // the top level keeps /RESET low for longer than `hold`
        i.reset_n = i.halt_n = reset_low == 0 || only_test;
        const bool clk = clk_late; clk_late = phase < 4;                          // one step through the clock buffer
        if (coprocessor) coprocessor(clk);
        return clk;
    }
    void only_the_test() { only_test = true; cpu.pause(64); cpu.in_reset = false; }
    bool starts() { while (reset_low) tick(); for (int n = 0; n < 10000 && cpu.in_reset; n++) cpu.run(); return !cpu.in_reset && !cpu.halted; }

    // By hand: the 68030 lets go of the bus first, then the test has the pins
    void take_over() { cpu.pause(24); by_hand = true; }
    // Hang up, and the core has to take its answer back at once
    void release() {
        d.cpu_as_n = 1; d.cpu_ds_n = 1; d.cpu_rw = 1; d.eval();
        if (!d.cpu_dsack0_n || !d.cpu_dsack1_n || !d.cpu_data_oe_n) die("the answer stays after /AS");
        tick(); tick(); by_hand = false;
    }
    size_t complaints() const { for (const auto &s : cpu.complaints) std::fprintf(stderr, "  [68030] %s\n", s.c_str()); return cpu.complaints.size(); }
};
