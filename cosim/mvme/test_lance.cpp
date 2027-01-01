// The MVME147's network chip (rtl/mvme/jes68k_lance.v) against our emulator's model: the same rings, buffers and frames in
// memory for both. Registers, memory and what goes out to the network have to agree.
//
//   test_lance <rounds> [seed]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
#include "Vjes68k_lance.h"
#include "verilated.h"
extern "C" {
#include "jes68k_emu.h"
#include "jes68k_mvme147.h"
#include "m68k.h"
}

static Vjes68k_lance d;
static jes68k_emu_t *emu;
static const uint32_t WINDOW = 1u << 19;
static std::vector<uint8_t> ram(WINDOW), tx_ram(2048), rx_ram(2048);
static std::deque<std::vector<uint8_t>> sent, arriving;
static uint64_t rounds, frames_out, frames_in, ignored, waited;
static int mem_wait, tx_time;
static const char *step = "";

[[noreturn]] static void differ(const char *what, uint32_t is, uint32_t want) {
    std::fprintf(stderr, "  [FAIL] round %llu, %s: %s %X instead of %X\n", (unsigned long long)rounds, step, what, is, want); std::exit(1);
}
static int rnd(int n) { return std::rand() % n; }
static int filter_bit(const uint8_t *to) {                     // which of the 64 filter bits stands for a group address
    uint32_t c = ~0u;
    for (int i = 0; i < 48; i++) { const uint32_t x = (c ^ (to[i >> 3] >> (i & 7))) & 1; c = c >> 1 ^ (x ? 0xEDB88320u : 0); }
    return c >> 26;
}

static void clk() {
    d.clk = 0; d.eval();
    const uint8_t next = rx_ram[d.rx_raddr];
    if (d.tx_we) { if (d.tx_busy) differ("writes into a frame that is on its way, byte", d.tx_waddr, 0); tx_ram[d.tx_waddr] = d.tx_wdata; }
    if (d.tx_start) { sent.push_back(std::vector<uint8_t>(tx_ram.begin(), tx_ram.begin() + d.tx_len)); tx_time = 20 + rnd(2000); }
    const bool req = d.mem_req && !d.mem_ack, taken = d.rx_consume;
    d.clk = 1; d.eval();
    d.rx_rdata = next; d.mem_ack = 0;
    d.tx_busy = tx_time > 0; if (tx_time) tx_time--;
    if (taken) d.rx_ready = 0;
    else if (!d.rx_ready && !arriving.empty()) {
        const auto &f = arriving.front();
        std::copy(f.begin(), f.end(), rx_ram.begin()); d.rx_len = f.size(); d.rx_ready = 1; arriving.pop_front();
    }
    if (req && !mem_wait) mem_wait = 4 + rnd(12);
    else if (mem_wait && --mem_wait == 0) {
        const uint32_t a = d.mem_word_addr * 4u;
        if (a >= WINDOW) differ("DMA to address", a, 0);
        if (d.mem_we) { for (int b = 0; b < 4; b++) if (d.mem_be >> (3 - b) & 1) ram[a + b] = d.mem_wdata >> (24 - 8 * b); }
        else d.mem_rdata = (uint32_t)ram[a] << 24 | ram[a + 1] << 16 | ram[a + 2] << 8 | ram[a + 3];
        d.mem_ack = 1;
    }
    d.eval();
}
static void wr(int reg, uint16_t v) {
    jes68k_mvme147_write16(emu, 0xFFFE1800u + 2 * reg, v);
    d.cs = d.we = 1; d.addr = reg; d.wdata = v; clk(); d.cs = d.we = 0; d.eval();
}
static uint16_t rd(int reg) {
    const uint16_t want = jes68k_mvme147_read16(emu, 0xFFFE1800u + 2 * reg);
    d.addr = reg; d.eval();
    if (d.rdata != want) differ(reg ? "RAP" : "register", d.rdata, want);
    return want;
}
static void csr(int n, uint16_t v) { wr(1, n); wr(0, v); }
static void settle() {
    for (int quiet = 0, n = 0; quiet < 60; n++) { clk(); quiet = d.busy || d.tx_busy || !arriving.empty() ? 0 : quiet + 1; if (n > 3000000) differ("still busy", 1, 0); }
}
static void put16(uint32_t a, uint16_t v) { ram[a] = v >> 8; ram[a + 1] = v; emu->ram[a] = v >> 8; emu->ram[a + 1] = v; }
static uint16_t get16(uint32_t a) { return ram[a] << 8 | ram[a + 1]; }
static void same(const char *what) {
    step = what; settle();
    rd(1); wr(1, 0); const uint16_t s = rd(0);
    if (d.irq != ((s & 0xC0) == 0xC0)) differ("interrupt", d.irq, !d.irq);
    if (std::memcmp(ram.data(), emu->ram, WINDOW)) { uint32_t a = 0; while (ram[a] == emu->ram[a]) a++; differ(("memory at " + std::to_string(a) + " is").c_str(), ram[a], emu->ram[a]); }
    wr(0, (s & 0x7F00) | 0x40); rd(0);                         // take note of everything
}

int main(int argc, char **argv) {
    const uint64_t count = argc > 1 ? std::strtoull(argv[1], nullptr, 0) : 100;
    std::srand(argc > 2 ? std::atoi(argv[2]) : 1);
    emu = (jes68k_emu_t *)std::calloc(1, sizeof *emu);
    jes68k_emu_init(emu); jes68k_mvme147_reset(emu); jes68k_emu_set_mode(emu, JES68K_EMU_MODE_MVME147);
    for (uint32_t a = 0; a < WINDOW; a++) emu->ram[a] = ram[a] = rnd(256);
    d.rst_n = 0; clk(); clk(); d.rst_n = 1; clk();

    for (; rounds < count; rounds++) {
        // a new start with rings somewhere else
        const uint32_t init = 0x100 + 2 * rnd(200), rx_ring = 0x1000 + 8 * rnd(100), tx_ring = 0x2000 + 8 * rnd(100), buffers = 0x4000;
        const int rx_log = rnd(6), tx_log = rnd(6), rxn = 1 << rx_log, txn = 1 << tx_log;
        uint8_t mac[6]; for (auto &b : mac) b = rnd(256); mac[0] &= 0xFE;
        const bool promiscuous = rnd(4) == 0;
        uint16_t groups[4]; for (auto &g : groups) g = rnd(65536);
        put16(init, promiscuous ? 0x8000 : 0);
        for (int i = 0; i < 3; i++) put16(init + 2 + 2 * i, mac[2 * i] | mac[2 * i + 1] << 8);
        for (int i = 0; i < 4; i++) put16(init + 8 + 2 * i, groups[i]);
        put16(init + 16, rx_ring); put16(init + 18, rx_log << 13 | rx_ring >> 16); put16(init + 20, tx_ring); put16(init + 22, tx_log << 13 | tx_ring >> 16);
        std::vector<uint32_t> rx_buf(rxn), tx_buf(txn);
        for (int i = 0; i < rxn; i++) {
            rx_buf[i] = buffers + i * 2048 + rnd(300);
            put16(rx_ring + 8 * i, rx_buf[i]); put16(rx_ring + 8 * i + 2, 0x8000 | rx_buf[i] >> 16); put16(rx_ring + 8 * i + 4, (0xF000 | (-1600 & 0xFFF))); put16(rx_ring + 8 * i + 6, 0);
        }
        for (int i = 0; i < txn; i++) for (int k = 0; k < 4; k++) put16(tx_ring + 8 * i + 2 * k, 0);
        csr(0, 4); same("stopped");
        csr(1, init); csr(2, init >> 16); csr(3, 4); wr(1, 1); rd(0); wr(1, 2); rd(0); wr(1, 3); rd(0);
        csr(0, 0x41); same("initialised");
        csr(0, 0x42); same("started");

        int tx_at = 0, rx_at = 0;
        for (int burst = 4 + rnd(12); burst; burst--) {
            std::vector<std::vector<uint8_t>> out;
            for (int n = rnd(4); n; n--) {                                       // frames to send, in one to three pieces
                const int pieces = 1 + rnd(txn < 3 ? txn : 3), len = 14 + rnd(1500);
                bool room = true;
                for (int p = 0; p < pieces; p++) room &= !(get16(tx_ring + 8 * ((tx_at + p) % txn) + 2) & 0x8000);
                if (!room) break;
                std::vector<uint8_t> f(len);
                for (auto &b : f) b = rnd(256);
                f[12] = 0x88; f[13] = 0xB5;                                      // nothing that the emulator's network would answer
                int done = 0;
                for (int p = 0; p < pieces; p++) {
                    const int part = p == pieces - 1 ? len - done : 1 + rnd(len - done - (pieces - p) + 1);
                    const uint32_t a = 0x44000 + (tx_at % txn) * 2048 + rnd(400), r = tx_ring + 8 * tx_at;
                    for (int i = 0; i < part; i++) emu->ram[a + i] = ram[a + i] = f[done + i];
                    done += part;
                    put16(r, a); put16(r + 4, 0xF000 | (-part & 0xFFF)); put16(r + 6, 0x1234);
                    put16(r + 2, 0x8000 | (p == 0 ? 0x200 : 0) | (p == pieces - 1 ? 0x100 : 0) | a >> 16);
                    tx_at = (tx_at + 1) % txn;
                }
                out.push_back(f); 
            }
            csr(0, 0x48); same("sending");
            if (sent.size() != out.size()) differ("frames sent", sent.size(), out.size());
            for (auto &f : out) { if (sent.front() != f) differ("a frame arrives changed, length", sent.front().size(), f.size()); sent.pop_front(); frames_out++; }

            for (int n = rnd(4); n; n--) {                                       // frames that arrive
                std::vector<uint8_t> f(60 + rnd(1455));
                for (auto &b : f) b = rnd(256);
                const int to = rnd(6);
                bool ours = promiscuous;
                if (to < 3) { std::copy(mac, mac + 6, f.begin()); ours = true; }
                else if (to == 3) { std::fill(f.begin(), f.begin() + 6, 0xFF); ours = true; }
                else if (to == 4) { f[0] |= 1; f[1] = 0; const int b = filter_bit(f.data()); ours |= groups[b >> 4] >> (b & 15) & 1; }
                else { f[0] &= 0xFE; f[5] = mac[5] ^ 1; }
                if (ours) jes68k_mvme147_lance_rx(emu, f.data(), f.size()); else ignored++;
                frames_in += ours;
                arriving.push_back(f);
            }
            // with a full ring, the chip waits until there is room again
            const bool full = emu->mvme.lance.rx_q_cnt != 0;
            if (full) { waited++; for (int i = 0; i < 20000; i++) clk(); }
            for (int i = 0; i < rxn; i++) {                                      // the driver empties the ring and gives it back
                if (!full) same("receiving");
                const uint32_t r = rx_ring + 8 * rx_at;
                if (emu->ram[r + 2] & 0x80) break;
                if (full) while (get16(r + 2) & 0x8000) clk();
                put16(r + 6, 0); put16(r + 2, 0x8000 | rx_buf[rx_at] >> 16);
                rx_at = (rx_at + 1) % rxn;
            }
            if (full) {                                                          // no kick: both look at the ring again by themselves
                emu->total_cycles += 1000; jes68k_mvme147_tick_cycles(emu, 0);
                for (int i = 0; i < 20000; i++) clk();
                while (emu->mvme.lance.rx_q_cnt) {
                    const uint32_t r = rx_ring + 8 * rx_at;
                    while (get16(r + 2) & 0x8000) clk();
                    put16(r + 6, 0); put16(r + 2, 0x8000 | rx_buf[rx_at] >> 16); rx_at = (rx_at + 1) % rxn;
                    emu->total_cycles += 1000; jes68k_mvme147_tick_cycles(emu, 0);
                    for (int i = 0; i < 20000; i++) clk();
                }
            }
            same("receiving");
            while (!(emu->ram[rx_ring + 8 * rx_at + 2] & 0x80)) { const uint32_t r = rx_ring + 8 * rx_at; put16(r + 6, 0); put16(r + 2, 0x8000 | rx_buf[rx_at] >> 16); rx_at = (rx_at + 1) % rxn; }
        }
    }
    if (frames_out < count || frames_in < count || !ignored || !waited) { std::fprintf(stderr, "  [FAIL] this run tested too little\n"); return 1; }
    std::printf("  [PASS] MVME147 network chip as in the emulator: %llu starts, %llu frames sent, %llu received, %llu not for us, ring full %llu times\n",
                (unsigned long long)rounds, (unsigned long long)frames_out, (unsigned long long)frames_in, (unsigned long long)ignored, (unsigned long long)waited);
    return 0;
}
