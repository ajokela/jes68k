// The PCC (timers, interrupts, DMA registers) and the two Z8530 of the MVME147 against our emulator's model: the same random
// accesses, key presses and ticks for both, and every value read, the interrupt level and its vector must agree.
//
//   test_chips <accesses> [seed]
#include <cstdio>
#include <cstdlib>
#include <string>
#include "Vmvme_chips_tb.h"
#include "verilated.h"
extern "C" {
#include "jes68k_emu.h"
#include "jes68k_mvme147.h"
#include "m68k.h"
}

static Vmvme_chips_tb d;
static jes68k_emu_t *emu;
static uint64_t accesses;
static std::string sent;                                       // what the serial chip has sent to the console

static void clk() {
    d.clk = 0; d.eval();
    if (d.tx_valid) sent += (char)d.tx_data;
    d.clk = 1; d.eval();
    d.tick_160k = d.rx_valid = d.pcc_cs = d.scc0_cs = d.scc1_cs = 0; d.eval();
}
[[noreturn]] static void differ(const char *what, uint32_t a, uint32_t is, uint32_t want) {
    std::fprintf(stderr, "  [FAIL] access %llu, %s %08X: %X instead of %X\n", (unsigned long long)accesses, what, a, is, want);
    std::exit(1);
}
static void ticks(int pairs) {                                 // of 160 kHz; two of them are 375 of the emulator's cycles
    for (int i = 0; i < 2 * pairs; i++) { d.tick_160k = 1; clk(); }
    emu->total_cycles += 375u * pairs;
    jes68k_mvme147_tick_cycles(emu, 0);
}
static void same_interrupt(const char *after, uint32_t a) {
    d.eval();
    const int want = jes68k_mvme147_active_ipl(emu);
    if (d.ipl != want) differ((std::string("interrupt level after ") + after).c_str(), a, d.ipl, want);
    for (int level = 1; level < 8; level++) {
        d.iack_level = level; d.eval();
        const int v = jes68k_mvme147_int_ack(emu, level), is = d.iack_valid ? d.iack_vector : (int)M68K_INT_ACK_SPURIOUS;
        if (is != v) differ("vector of level", level, is, v);
    }
}
static uint32_t pcc(bool we, uint32_t off, int size, uint32_t v) {
    const int s = 8 * (4 - size - (off & 3));
    d.pcc_cs = 1; d.pcc_we = we; d.addr = off >> 2; d.be = ((1 << size) - 1) << (4 - size - (off & 3)); d.wdata = v << s;
    d.eval();
    const uint32_t r = d.pcc_rdata >> s & (size == 4 ? ~0u : (1u << 8 * size) - 1);
    clk();
    return r;
}
static uint8_t scc(int n, bool we, uint32_t off, uint8_t v) {
    (n ? d.scc1_cs : d.scc0_cs) = 1; d.scc_we = we; d.scc_addr = off; d.scc_wdata = v; d.eval();
    const uint8_t r = n ? d.scc1_rdata : d.scc0_rdata;
    clk(); if (we) { clk(); clk(); }                                // the 68030 needs more than that until its next access
    return r;
}
// The emulator's line takes every byte at once. This one is busy for a while, and so is a real one.
static void busy_line() {
    auto want = [](bool ok, const char *what) { if (!ok) { std::fprintf(stderr, "  [FAIL] serial chip with a busy line: %s\n", what); std::exit(1); } };
    auto rr = [](uint8_t r) { scc(0, true, 2, r); return scc(0, false, 2, 0); };
    d.rst_n = 0; d.tx_ready = 1; clk(); clk(); d.rst_n = 1; clk();
    scc(0, true, 2, 9); scc(0, true, 2, 8); scc(0, true, 2, 1); scc(0, true, 2, 2);        // interrupts on, for sending
    want(rr(0) & 4, "room before the first byte");
    d.tx_ready = 1; d.scc0_cs = 1; d.scc_we = 1; d.scc_addr = 3; d.scc_wdata = 'A'; clk(); d.tx_ready = 0; clk(); clk();
    for (int i = 0; i < 50; i++) { want(!(rr(0) & 4), "no room while the byte is on its way"); want(!(rr(3) & 0x10), "no interrupt while the byte is on its way"); }
    scc(0, true, 2, 0x28);                                          // what a driver does that found no room
    want(!(rr(3) & 0x10), "none after that either");
    d.tx_ready = 1; clk(); clk();
    want(rr(0) & 4, "room when it has left"); want(rr(3) & 0x10, "the interrupt when it has left");
    scc(0, true, 2, 0x28); clk(); clk();
    want(!(rr(3) & 0x10), "only one for each byte");
    std::printf("  [PASS] serial chip with a busy line: room and interrupt come back when the byte has left\n");
}

int main(int argc, char **argv) {
    busy_line(); sent.clear();
    const uint64_t count = argc > 1 ? std::strtoull(argv[1], nullptr, 0) : 100000;
    std::srand(argc > 2 ? std::atoi(argv[2]) : 1);
    emu = (jes68k_emu_t *)std::calloc(1, sizeof *emu);
    jes68k_emu_init(emu);
    jes68k_mvme147_reset(emu);
    jes68k_emu_set_mode(emu, JES68K_EMU_MODE_MVME147);
    emu->total_cycles = 0; emu->tty_tx_head = emu->tty_tx_tail = emu->tty_tx_cnt = 0;
    d.rst_n = 0; d.tx_ready = 1; clk(); clk(); d.rst_n = 1; clk();

    size_t rx_waiting = 0, interrupts = 0, wraps = 0;
    for (; accesses < count; accesses++) {
        const int what = std::rand() % 100;
        if (what < 45) {
            static const int sizes[] = { 1, 1, 1, 2, 2, 4 };
            int size = sizes[std::rand() % 6];
            uint32_t off = std::rand() % 0x30 & ~(size - 1);
            if (std::rand() % 2) { size = 1; off = 0x10 + std::rand() % 0x20; }
            if (off <= 0x21 && off + size > 0x21 && std::rand() % 2) continue;
            uint32_t v = (uint32_t)std::rand() ^ (uint32_t)std::rand() << 16;
            if (off == 0x10 || off == 0x14) v |= 0xFF80u >> (size == 1 ? 8 : 0);            // short periods, so that the timers get round
            if (size == 1 && std::rand() % 3 == 0) v |= 0x08;
            if (off == 0x27) v |= std::rand() % 4 ? 0x10 : 0;
            const uint32_t a = 0xFFFE1000u + off;
            if (std::rand() % 2) {
                const uint32_t want = size == 1 ? jes68k_mvme147_read8(emu, a) : size == 2 ? jes68k_mvme147_read16(emu, a) : jes68k_mvme147_read32(emu, a);
                const uint32_t is = pcc(false, off, size, 0);
                if (is != want) differ("read of", a, is, want);
            } else {
                if (size == 1) jes68k_mvme147_write8(emu, a, (uint8_t)v); else if (size == 2) jes68k_mvme147_write16(emu, a, (uint16_t)v); else jes68k_mvme147_write32(emu, a, v);
                pcc(true, off, size, v);
                same_interrupt("write to", a);
            }
        } else if (what < 85) {
            const int n = std::rand() % 4 == 0;
            uint32_t off = std::rand() % 4;
            if (std::rand() % 2) off |= 2;
            const uint32_t a = (n ? 0xFFFE3800u : 0xFFFE3000u) + off;
            if (std::rand() % 2) {
                const uint8_t want = jes68k_mvme147_read8(emu, a), is = scc(n, false, off, 0);
                if (is != want) differ("read of", a, is, want);
                if (!n && emu->mvme.scc[0].ch[0].rx_cnt < rx_waiting) rx_waiting = emu->mvme.scc[0].ch[0].rx_cnt;
            } else {
                uint8_t v = (uint8_t)std::rand();
                if (!(off & 1) && std::rand() % 2) v &= 0x2F;                               // register numbers and the usual commands
                jes68k_mvme147_write8(emu, a, v);
                scc(n, true, off, v);
                rx_waiting = emu->mvme.scc[0].ch[0].rx_cnt;
            }
            same_interrupt("access to", a);
        } else if (what < 92) {
            if (emu->mvme.scc[0].ch[0].rx_cnt < 15) {
                const uint8_t c = (uint8_t)std::rand();
                jes68k_mvme147_tty_push_rx(emu, c);
                d.rx_valid = 1; d.rx_data = c; clk();
                same_interrupt("key", c);
            }
        } else {
            const uint8_t before = emu->mvme.pcc.t1.ovf;
            ticks(1 + std::rand() % 200);
            wraps += emu->mvme.pcc.t1.ovf != before;
            same_interrupt("ticks", 0);
        }
        interrupts += d.ipl != 0;
    }
    std::string want;
    for (uint32_t i = 0, n = emu->tty_tx_cnt; i < n; i++) want += (char)emu->tty_tx_log[(emu->tty_tx_head + i) % sizeof emu->tty_tx_log];
    if (sent.size() < want.size() || sent.compare(0, want.size(), want) != 0) { std::fprintf(stderr, "  [FAIL] the console got something else (%zu, %zu)\n", sent.size(), want.size()); return 1; }
    if (interrupts < count / 100 || wraps < 10 || sent.size() < 100) { std::fprintf(stderr, "  [FAIL] this run tested too little: %zu interrupts, %zu timer overflows, %zu characters\n", interrupts, wraps, sent.size()); return 1; }
    std::printf("  [PASS] MVME147 timers, interrupts and serial chips as in the emulator: %llu accesses, an interrupt pending after %zu of them, %zu timer overflows, %zu characters sent\n",
                (unsigned long long)accesses, interrupts, wraps, sent.size());
    return 0;
}
