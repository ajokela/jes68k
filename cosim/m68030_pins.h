// The MC68030's side of the bus for the simulations: one bus cycle at a time on
// the pins, with dynamic bus sizing. A port that answers with /DSACK1 only is 16
// bits wide and sits on D31..D16; the CPU then runs more cycles for the rest.
//
// DUT needs the pins cpu_a, cpu_d_out, cpu_d_oe, cpu_d_in, cpu_rw, cpu_as_n,
// cpu_ds_n, cpu_rmc_n, cpu_siz, cpu_fc, cpu_dsack0_n, cpu_dsack1_n, cpu_berr_n,
// cpu_avec_n; TICK advances the FPGA by one 50 MHz clock.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>

template <class DUT, class TICK> struct M68030Pins {
    DUT &d; TICK tick;
    uint64_t cycles = 0, berrs = 0, limit = 4000000;      // a transfer by the picture chip may stop the CPU for long
    M68030Pins(DUT &dut, TICK t) : d(dut), tick(t) { idle(); }
    void idle() { d.cpu_as_n = 1; d.cpu_ds_n = 1; d.cpu_rw = 1; d.cpu_rmc_n = 1; d.cpu_d_oe = 0; }
    void die(const char *m, uint32_t a) { std::fprintf(stderr, "[FAIL] 68030 bus: %s, address %08X\n", m, a); std::exit(1); }

    // Bytes that the port takes from address a on, by the answer on /DSACK
    int wait_answer(uint32_t a, bool wr) {
        for (uint64_t t = 0; t < limit; t++) {
            tick();
            if (!d.cpu_berr_n) { berrs++; return -1; }
            bool d0 = !d.cpu_dsack0_n, d1 = !d.cpu_dsack1_n;
            if (d0 || d1) {
                if (d.cpu_data_oe_n || (bool)d.cpu_data_dir == wr) die("data buffers stand the wrong way", a);
                return d0 && d1 ? 4 : d1 ? 2 : 1;
            }
        }
        die("no answer", a); return 0;
    }
    // What the 68030 puts on D31..D0 (MC68030 manual, "Internal to External Data Bus Multiplexer")
    static uint32_t mux_out(uint32_t v, int left, uint32_t a) {
        uint8_t b[4]; for (int i = 0; i < 4; i++) b[i] = i < left ? v >> (8 * (left - 1 - i)) : 0;
        if (left == 1) return b[0] * 0x01010101u;
        uint8_t l0 = b[0], l1, l2, l3;
        switch (a & 3) {
            case 0: l1 = b[1]; l2 = left > 2 ? b[2] : b[0]; l3 = left > 3 ? b[3] : left == 3 ? b[0] : b[1]; break;
            case 1: l1 = b[0]; l2 = b[1]; l3 = left > 2 ? b[2] : b[0]; break;
            case 2: l1 = b[1]; l2 = b[0]; l3 = b[1]; break;
            default: l1 = b[0]; l2 = b[1]; l3 = b[0]; break;
        }
        return (uint32_t)l0 << 24 | (uint32_t)l1 << 16 | (uint32_t)l2 << 8 | l3;
    }
    void release(uint32_t a) {
        d.cpu_as_n = 1; d.cpu_ds_n = 1; d.cpu_d_oe = 0; d.cpu_rw = 1; d.eval();
        if (!d.cpu_dsack0_n || !d.cpu_dsack1_n || !d.cpu_data_oe_n) die("the answer stays after /AS", a);
        tick(); tick();
    }
    // Any size at any address, as the 68030 splits it. Returns the value, right-justified.
    uint32_t transfer(uint32_t a, int size, bool wr, uint32_t v = 0, int fc = 5, bool rmw = false) {
        uint32_t out = 0; int left = size;
        while (left) {
            d.cpu_a = a; d.cpu_siz = left & 3; d.cpu_fc = fc; d.cpu_rw = !wr; d.cpu_d_oe = wr;
            d.cpu_d_out = wr ? mux_out(v, left, a) : 0;
            d.cpu_as_n = 0; if (rmw) d.cpu_rmc_n = 0;
            if (wr) tick();
            d.cpu_ds_n = 0;
            int port = wait_answer(a, wr); cycles++;
            if (port < 0) { release(a); return 0xFFFFFFFFu; }
            int off = a & (port - 1), n = port - off < left ? port - off : left;
            uint32_t bus = d.cpu_d_in;
            for (int i = 0; i < n; i++) out = out << 8 | (bus >> (24 - 8 * (off + i)) & 0xFF);
            if (rmw && !wr) { d.cpu_ds_n = 1; d.eval(); if (!d.cpu_dsack1_n) die("the answer stays after /DS", a); tick(); tick(); tick(); }
            else release(a);
            if (rmw && wr) d.cpu_rmc_n = 1;
            a += n; left -= n;
        }
        return out;
    }
    // TAS: one byte read and written back without letting go of the bus
    uint8_t tas(uint32_t a) { uint8_t o = transfer(a, 1, false, 0, 5, true); transfer(a, 1, true, o | 0x80, 5, true); return o; }
    bool iack(int level) {
        d.cpu_a = 0xFFFF0001u | level << 1; d.cpu_siz = 1; d.cpu_fc = 7; d.cpu_rw = 1; d.cpu_as_n = 0; d.cpu_ds_n = 0;
        bool ok = false; for (int i = 0; i < 8; i++) { tick(); ok |= !d.cpu_avec_n; }
        release(d.cpu_a); return ok;
    }
};
