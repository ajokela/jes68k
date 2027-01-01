// The MVME147 in the FPGA (rtl/mvme/jes68k_mvme_core.v) with the virtual MC68030 and MC68882 on its pins. Memory, disk,
// network and console are played here; the whole board with its real SD card and Ethernet interface is in
// cosim/jes68k_full_cosim.cpp.
//
//   test_core bus <accesses> [seed]                    every address: who answers, with what, and who does not
//   test_core boot <OPENBSD.BIN> <MVMEROM.BIN> <disk>  the real kernel from its first instruction to a shell
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <string>
#include "Vjes68k_mvme_core.h"
#include "Vjes68k_mvme_core___024root.h"
#include "../chips/core_pins.h"
#include "../chips/mc68882.h"
#include "../../boot/mvme147_rom/jes68k_mvme147_rom.h"
extern "C" {
#include "m68k.h"
}

static Vjes68k_mvme_core d;
static std::vector<uint32_t> sdram(0x02002000u / 4);                    // 32 MB, ROM, NVRAM
static std::vector<uint8_t>  disk, buffer(512), tx_frame(2048), rx_frame(2048);
static std::deque<uint8_t>   typed;
static std::string           console;
static uint64_t clocks, sectors_read, sectors_written, frames;
static int  mem_wait[3], disk_wait, tx_time, type_wait;
static bool fpu_there = true;
#define CORE(x) (d.rootp->jes68k_mvme_core__DOT__##x)

[[noreturn]] static void fail(const char *what, uint32_t a = 0, uint32_t is = 0, uint32_t want = 0) {
    std::fprintf(stderr, "[FAIL] MVME147: %s, address %08X: %08X instead of %08X\n", what, a, is, want); std::_Exit(1);
}
static int rnd(int n) { return std::rand() % n; }

static uint8_t next_buffer, next_rx;
static bool    was_acked[3];
static void before() {                                                 // the core's outputs right before the clock
    clocks++;
    next_buffer = buffer[d.buf_raddr]; next_rx = rx_frame[d.rx_raddr];
    if (d.buf_we) buffer[d.buf_waddr] = d.buf_wdata;
    if (d.tx_we) tx_frame[d.tx_waddr] = d.tx_wdata;
    if (d.tty_tx_valid) { console += (char)d.tty_tx_data; if (std::getenv("SHOW")) { std::putchar(d.tty_tx_data); std::fflush(stdout); } }
}
static void after() {
    d.buf_rdata = next_buffer; d.rx_rdata = next_rx;
    d.cpu_ack = d.scsi_ack = d.net_ack = d.disk_done = d.disk_err = 0;
    auto port = [](int n, bool req, bool we, uint32_t word, uint8_t be, uint32_t v) {
        if (!req || was_acked[n]) { was_acked[n] = false; mem_wait[n] = 0; return false; }
        if (++mem_wait[n] < 6 + rnd(3)) return false;
        if (word >= sdram.size()) fail("memory access behind the end", word * 4);
        uint32_t &m = sdram[word];
        if (we) { for (int b = 0; b < 4; b++) if (be >> b & 1) m = (m & ~(0xFFu << 8 * b)) | (v & 0xFFu << 8 * b); } else d.sdram_rdata = m;
        mem_wait[n] = 0; return was_acked[n] = true;
    };
    if (port(0, d.cpu_req, d.cpu_we, d.cpu_word_addr, d.cpu_be, d.cpu_wdata)) d.cpu_ack = 1;
    else if (port(1, d.scsi_req, d.scsi_we, d.scsi_word_addr, d.scsi_be, d.scsi_wdata)) d.scsi_ack = 1;
    else if (port(2, d.net_req, d.net_we, d.net_word_addr, d.net_be, d.net_wdata)) d.net_ack = 1;
    if (d.disk_req) disk_wait = 3000;                                   // a sector in 60 us
    else if (disk_wait && --disk_wait == 0) {
        d.disk_done = 1;
        if ((d.disk_lba + 1ull) * 512 > disk.size()) d.disk_err = 1;
        else if (d.disk_write) { std::memcpy(&disk[d.disk_lba * 512ull], buffer.data(), 512); sectors_written++; }
        else { std::memcpy(buffer.data(), &disk[d.disk_lba * 512ull], 512); sectors_read++; }
    }
    if (d.tx_start) { frames++; tx_time = 1000; }
    d.tx_busy = tx_time > 0; if (tx_time) tx_time--;
    d.tty_rx_valid = 0;
    if (!typed.empty() && --type_wait <= 0) { d.tty_rx_valid = 1; d.tty_rx_data = typed.front(); typed.pop_front(); type_wait = 100000; }
}

// Both chips on the core's pins. The board's logic gives the 68882 its cycles (function code 7, coprocessor 1); the core
// must stay out of them.
struct Machine : CorePins<Vjes68k_mvme_core> {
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
            if (!::d.cpu_rst_n) reset_low = 2;
        };
    }
};

static void load(const std::vector<uint8_t> &f, uint32_t at) {
    for (size_t i = 0; i < f.size(); i++) { uint32_t &w = sdram[(at + i) / 4]; const int s = 24 - 8 * ((at + i) & 3); w = (w & ~(0xFFu << s)) | (uint32_t)f[i] << s; }
}
static std::vector<uint8_t> file(const char *name) {
    std::ifstream i(name, std::ios::binary);
    if (!i) { std::fprintf(stderr, "[FAIL] no file %s\n", name); std::_Exit(1); }
    return { std::istreambuf_iterator<char>(i), {} };
}
static uint32_t in_sdram(uint32_t a, int n) { uint32_t v = 0; for (int i = 0; i < n; i++) v = v << 8 | (sdram[(a + i) / 4] >> (24 - 8 * ((a + i) & 3)) & 255); return v; }

// ---- Every address ----
static int bus(long count) {
    static Machine m;
    for (auto &w : sdram) w = (uint32_t)std::rand() * 65537u;
    load({ JES68K_MVME147_ROM_IMAGE, JES68K_MVME147_ROM_IMAGE + sizeof JES68K_MVME147_ROM_IMAGE }, 0x02000000u);
    d.disk_ready = 1; d.disk_secs = 1000; disk.resize(512000);
    d.rst_n = d.rst_bus_n = 0; d.hold = 1; m.tick(); d.rst_n = d.rst_bus_n = 1; m.only_the_test(); m.tick(); d.hold = 0; m.tick();
    Mc68030 &c = m.cpu;
    c.patience = 5000;                                                  // nothing here takes longer
    auto rd = [&](uint32_t a, int n) { return c.bench(a, n, 5); };
    auto wr = [&](uint32_t a, int n, uint32_t v) { c.bench(a, n, 5, true, v); };
    // After a reset, the first two longs come out of the ROM
    if (c.bench(0, 4, 6) != 0x8000) fail("the first stack pointer", 0);
    const uint32_t start = c.bench(4, 4, 6);
    if (start >> 12 != 0xFF800) fail("the start address", 4, start, 0xFF800000);
    rd(start, 4);
    if (rd(0, 4) != sdram[0]) fail("memory after the start", 0, rd(0, 4), sdram[0]);

    std::map<std::string, long> seen;
    std::vector<uint32_t> vme(12, 0); vme[0] = 0x00010000;
    static uint8_t pcc[48];                                             // registers that only keep what they get
    static const uint8_t keeps[] = { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15, 0x1F, 0x23, 0x25, 0x27, 0x29, 0x2B, 0x2D };
    pcc[0x2D] = 0x40;
    for (long at = 0; at < count; at++) {
        const int n = 1 << rnd(3); const bool w = rnd(2); const uint32_t v = (uint32_t)std::rand() * 65537u, lo = n == 4 ? v : v & ((1u << 8 * n) - 1);
        uint32_t a = 0, want = 0; bool there = true, check = true; const char *who = "";
        switch (rnd(12)) {
            case 0: case 1: who = "memory"; a = rnd(0x02000000 - 4); want = in_sdram(a, n); break;
            case 2: who = "ROM"; a = 0xFF800000 + rnd(0x1000 - 4); want = in_sdram(a - 0xFF800000 + 0x02000000, n); there = !w; break;
            case 3: who = "NVRAM"; a = 0xFFFE0000 + rnd(0x7F8 - 4); want = in_sdram(a - 0xFFFE0000 + 0x02001000, n); break;
            case 4: { who = "PCC"; const int r = keeps[rnd(sizeof keeps)], size = r < 16 ? n : 1; a = 0xFFFE1000 + (r & ~(size - 1));
                      for (int i = 0; i < size; i++) want = want << 8 | pcc[(a & 63) + i];
                      if (w) for (int i = 0; i < size; i++) pcc[(a & 63) + i] = v >> 8 * (size - 1 - i);
                      if (w) wr(a, size, v); else if (rd(a, size) != want) fail("PCC", a, rd(a, size), want);
                      if (c.bench_failed) fail("no answer from the PCC", a);
                      seen[who]++; continue; }
            case 5: { who = "VMEchip"; const int size = 1 + rnd(2); a = 0xFFFE2000 + (rnd(48) & ~(size - 1)); uint32_t &x = vme[(a & 63) / 4];
                      const int s = 32 - 8 * size - 8 * (a & 3); const uint32_t mask = size == 2 ? 0xFFFF : 0xFF;
                      if (w && !((a & 63) < 2 && (v & 2))) { wr(a, size, v); x = (x & ~(mask << s)) | (v & mask) << s; }
                      if (rd(a, size) != (x >> s & mask)) fail("VMEchip", a, rd(a, size), x >> s & mask);
                      seen[who]++; continue; }
            case 6: { static const uint32_t one[] = { 0xFFFE3000, 0xFFFE3800, 0xFFFE4000, 0xFFFE1800 }; a = one[rnd(4)];
                      const bool lance = a == 0xFFFE1800; who = "wrong size"; check = false;
                      const int size = lance ? 4 : 2 << rnd(2);
                      rd(a, size); if (!c.bench_failed) fail("a chip takes an access of the wrong size", a, size);
                      if (lance) { wr(a, 1, 0); if (!c.bench_failed) fail("LANCE takes a byte", a); }
                      seen[who]++; continue; }
            default: {
                static const uint32_t near[] = { 0x02000000, 0x02001000, 0x04000000, 0x7FFFFF00, 0x80000000, 0xFF000000, 0xFF7FFF00, 0xFF801000, 0xFFFDFF00, 0xFFFE0800, 0xFFFE1040, 0xFFFE1804,
                                                 0xFFFE1900, 0xFFFE2040, 0xFFFE2800, 0xFFFE3004, 0xFFFE3804, 0xFFFE4004, 0xFFFE5000, 0xFFFF0000 };
                who = "nobody"; a = rnd(3) ? near[rnd(20)] + rnd(0xF0) : 0x02000000 + (uint32_t)rnd(0x7D000000) * 2u % 0xFD000000u;
                there = false;
            }
        }
        if (w) wr(a, n, v); else { const uint32_t is = rd(a, n); if (there && check && is != want) fail(who, a, is, want); }
        if (c.bench_failed == there) fail(there ? "no answer" : "an answer from nobody", a, w, n);
        if (w && there && in_sdram(a < 0x02000000 ? a : a - 0xFFFE0000 + 0x02001000, n) != lo) fail("written", a, in_sdram(a < 0x02000000 ? a : a - 0xFFFE0000 + 0x02001000, n), lo);
        seen[who]++;
    }
    // Cached is what is memory, and nothing else
    for (uint32_t a : { 0u, 0x01FFFFFCu }) if (!c.cycle({ a, 5, 0, false, 0, false, true }).ciin == false) fail("memory is not cached", a);
    for (uint32_t a : { 0xFF800000u, 0xFFFE0000u, 0xFFFE1000u }) if (!c.cycle({ a, 5, 0, false, 0, false, true }).ciin) fail("a chip is cached", a);

    // Interrupts: the vector comes from the chip, a level that nobody asks for ends with a bus error
    if (d.ipl_n != 7) fail("an interrupt from nowhere", 0, d.ipl_n, 7);
    wr(0xFFFE102D, 1, 0x60); wr(0xFFFE1027, 1, 0x10); wr(0xFFFE1029, 1, 0); 
    wr(0xFFFE1010, 2, 0x10000 - 16); wr(0xFFFE1018, 1, 0x0E); wr(0xFFFE1019, 1, 3);          // timer 1: 16 ticks of 160 kHz, level 6
    const uint64_t from = clocks; while (d.ipl_n == 7) m.tick();
    const uint64_t took = clocks - from;
    if (took < 4600 || took > 5100) fail("a timer of 100 us, in clocks of 20 ns", 0xFFFE1010, took, 5000);
    if (d.ipl_n != (7 ^ 6)) fail("the timer's level", 0, d.ipl_n ^ 7, 6);
    if (int v = c.bench_iack(6); v != 0x68) fail("the timer's vector", 0, v, 0x68);
    c.bench_iack(3); if (!c.bench_failed) fail("a vector for a level that nobody has asked for", 3);
    wr(0xFFFE1018, 1, 0x8E); m.tick(); m.tick(); if (d.ipl_n != 7) fail("the timer's interrupt stays", 0, d.ipl_n, 7);
    wr(0xFFFE1019, 1, 0);
    // The SCSI chip's interrupt comes later than its bit in the status register: long enough for a poll, and if the poll has
    // read the reason by then, not at all
    auto scsi_reset = [&] { wr(0xFFFE4000, 1, 0x18); wr(0xFFFE4001, 1, 0); const uint64_t t = clocks; while (!(rd(0xFFFE4000, 1) & 0x80)) if (clocks - t > 50000) fail("no answer from the SCSI chip", 0xFFFE4000); };
    wr(0xFFFE102A, 1, 0x0A);
    scsi_reset(); const uint64_t shown = clocks;
    while (d.ipl_n == 7 && clocks - shown < 5000) m.tick();
    if (clocks - shown < 1900 || clocks - shown > 2150) fail("the SCSI interrupt behind the status bit, in clocks of 20 ns", 0xFFFE4000, clocks - shown, 2047);
    if (d.ipl_n != (7 ^ 2)) fail("the SCSI interrupt's level", 0, d.ipl_n ^ 7, 2);
    wr(0xFFFE4000, 1, 0x17); rd(0xFFFE4001, 1); wr(0xFFFE102A, 1, 0x8A);
    for (int i = 0; i < 10; i++) m.tick();
    if (d.ipl_n != 7) fail("the SCSI interrupt stays", 0, d.ipl_n, 7);
    scsi_reset(); wr(0xFFFE4000, 1, 0x17); rd(0xFFFE4001, 1);
    for (int i = 0; i < 5000; i++) { m.tick(); if (d.ipl_n != 7) fail("an interrupt for something that has been read already", 0, d.ipl_n, 7); }
    wr(0xFFFE102A, 1, 0);
    // A command to the disk, byte by byte like OpenBSD's driver: the disk thinks for 100 us before it goes on. The driver tries
    // to get through the whole command in one go, and then waits 2.6 s for an answer it has had, if nothing makes it stop before
    auto reg = [&](int n, uint8_t v) { wr(0xFFFE4000, 1, n); wr(0xFFFE4001, 1, v); };
    auto answer = [&](uint8_t want) { const uint64_t t = clocks; while (!(rd(0xFFFE4000, 1) & 0x80)) if (clocks - t > 50000) fail("the disk does not answer", 0xFFFE4000, 0, want);
        const uint64_t took = clocks - t; wr(0xFFFE4000, 1, 0x17); const uint32_t got = rd(0xFFFE4001, 1); if (got != want) fail("the disk's answer", 0xFFFE4001, got, want); return took; };
    auto byte = [&](uint8_t v) { while (!(rd(0xFFFE4000, 1) & 1)) {} reg(0x19, v); };
    reg(0x15, 0); reg(0x18, 0x06); if (answer(0x8E) > 1000) fail("selecting the disk takes long", 0);
    reg(0x18, 0xA0); byte(0x80); answer(0x8A);
    reg(0x12, 0); wr(0xFFFE4001, 1, 0); wr(0xFFFE4001, 1, 6); reg(0x18, 0x20); for (int i = 0; i < 6; i++) byte(0);     // TEST UNIT READY
    if (const uint64_t took = answer(0x1B); took < 4500 || took > 5500) fail("the disk's time for a command, in clocks of 20 ns", 0, took, 5000);
    reg(0x10, 0x46); reg(0x18, 0x08); answer(0x16);
    // Linux's driver only asks the SCSI chip and never confirms anything to the PCC: the request has to go away by itself
    wr(0xFFFE102A, 1, 0x0A); scsi_reset(); { const uint64_t t = clocks; while (d.ipl_n == 7) { if (clocks - t > 5000) fail("no SCSI interrupt"); m.tick(); } }
    wr(0xFFFE4000, 1, 0x17); rd(0xFFFE4001, 1); for (int i = 0; i < 20; i++) m.tick();
    if (d.ipl_n != 7 || (rd(0xFFFE102A, 1) & 0x80)) fail("the SCSI interrupt stays although the chip has been read", 0xFFFE102A, rd(0xFFFE102A, 1), 0x0A);
    wr(0xFFFE102A, 1, 0);

    // The console, both ways
    const size_t was = console.size();
    for (const char *p = "Hello"; *p; p++) { while (!(rd(0xFFFE3002, 1) & 4)) m.tick(); wr(0xFFFE3003, 1, *p); }
    for (int i = 0; i < 30000; i++) m.tick();
    if (console.substr(was) != "Hello") fail("the console's text");
    // Somebody pastes 800 characters while the kernel looks after something else: nothing may get lost
    for (int i = 0; i < 800; i++) { d.tty_rx_valid = 1; d.tty_rx_data = (uint8_t)(i * 7 + (i >> 8)); m.tick(); d.tty_rx_valid = 0; for (int k = 0; k < 40; k++) m.tick(); }
    for (int i = 0; i < 800; i++) {
        if (!(rd(0xFFFE3002, 1) & 1)) fail("pasted text got lost, characters", 0xFFFE3003, i, 800);
        const uint32_t is = rd(0xFFFE3003, 1); if (is != (uint8_t)(i * 7 + (i >> 8))) fail("pasted text", 0xFFFE3003, is, (uint8_t)(i * 7 + (i >> 8)));
    }
    if (rd(0xFFFE3002, 1) & 1) fail("more characters than were pasted");
    // The same with interrupts, the way OpenBSD's driver does it: it takes back the interrupt first and then sends as long as there is room.
    // So the next one has to come when the byte has left, not when it was written.
    {
        const std::string text = "Enter pathname"; size_t next = 0; const size_t from = console.size();
        auto reg = [&](uint8_t r, uint8_t v) { wr(0xFFFE3002, 1, r); wr(0xFFFE3002, 1, v); };
        auto send = [&] { while (next < text.size() && (rd(0xFFFE3002, 1) & 4)) wr(0xFFFE3003, 1, text[next++]); };
        reg(9, 0x08); reg(1, 0x02); wr(0xFFFE1026, 1, 0x0C);
        send();
        while (console.size() - from < text.size()) {
            const uint64_t t = clocks; while (d.ipl_n == 7) { if (clocks - t > 20000) fail("the serial chip's interrupt does not come again", 0xFFFE3002, (uint32_t)(console.size() - from), (uint32_t)text.size()); m.tick(); }
            wr(0xFFFE3002, 1, 3); if (!(rd(0xFFFE3002, 1) & 0x10)) fail("an interrupt, but not for sending");
            wr(0xFFFE3002, 1, 0x28); send();
        }
        if (console.substr(from) != text) fail("the console's text with interrupts");
        while (d.ipl_n == 7) m.tick();                              // one more after the last byte; taken back, it stays away
        wr(0xFFFE3002, 1, 0x28); for (int i = 0; i < 10000; i++) { m.tick(); if (i > 100 && d.ipl_n != 7) fail("an interrupt with nothing sent"); }
        reg(1, 0); wr(0xFFFE1026, 1, 0);
    }
    typed.push_back('J'); for (int i = 0; i < 10; i++) m.tick();
    if (!(rd(0xFFFE3002, 1) & 1) || rd(0xFFFE3003, 1) != 'J') fail("a key");
    // The clock: across the end of a leap February and of a year
    auto set = [&](std::initializer_list<int> t) { wr(0xFFFE07F8, 1, 0x80); uint32_t a = 0xFFFE07F9; for (int x : t) wr(a++, 1, x); wr(0xFFFE07F8, 1, 0); };
    auto time = [&] { wr(0xFFFE07F8, 1, 0x40); uint64_t t = (uint64_t)(rd(0xFFFE07F8, 4) & 0xFFFFFF) << 32 | rd(0xFFFE07FC, 4); wr(0xFFFE07F8, 1, 0); return t; };
    struct { std::initializer_list<int> t; uint64_t next; } turn[] = {
        { { 0x59, 0x59, 0x23, 7, 0x28, 0x02, 0x28 }, 0x00000001290228 }, { { 0x59, 0x59, 0x23, 1, 0x29, 0x02, 0x28 }, 0x00000002010328 }, { { 0x59, 0x59, 0x23, 1, 0x28, 0x02, 0x27 }, 0x00000002010327 },
        { { 0x59, 0x59, 0x23, 4, 0x31, 0x12, 0x99 }, 0x00000005010100 }, { { 0x59, 0x59, 0x23, 4, 0x30, 0x04, 0x30 }, 0x00000005010530 }, { { 0x59, 0x09, 0x09, 4, 0x09, 0x09, 0x26 }, 0x00100904090926 },
        { { 0x59, 0x59, 0x23, 2, 0x31, 0x10, 0x32 }, 0x00000003011132 }, { { 0x59, 0x59, 0x23, 2, 0x28, 0x02, 0x32 }, 0x00000003290232 }, { { 0x09, 0x59, 0x19, 2, 0x28, 0x02, 0x32 }, 0x10591902280232 } };
    for (auto &t : turn) {
        set(t.t); const uint64_t at = clocks; uint64_t now = 0;
        while (clocks - at < 21000) now = time();                       // a second is 20000 clocks in this test
        if (now != t.next) fail("the clock", 0xFFFE07F8, now >> 32, t.next >> 32), fail("the clock", 0xFFFE07FC, now, t.next);
    }
    // The software resets the board
    wr(0xFFFE2000, 2, 2); for (int i = 0; i < 100; i++) m.tick();
    if (d.cpu_rst_n) fail("no reset by the VMEchip");
    int low = 0; while (!d.cpu_rst_n) { m.tick(); low++; }
    if (low < 1100) fail("/RESET is too short", 0, low, 1100);
    if (c.bench(0, 4, 6) != 0x8000) fail("no ROM at address 0 after the reset", 0);
    if (m.complaints()) return 1;
    std::printf("[PASS] MVME147 core: %ld accesses, all where and what they should be (", count);
    const char *comma = ""; for (auto &s : seen) { std::printf("%s%s %ld", comma, s.first.c_str(), s.second); comma = ", "; }
    std::printf("), interrupt vectors, timer, console, clock, reset\n");
    return 0;
}

// ---- The real kernel ----
// Waits for a text on the console, up to so many seconds of board time, and says what is wrong if it does not come
static size_t looked_at;
static void until(Machine &m, const char *text, double seconds) {
    const uint64_t end = clocks + (uint64_t)(seconds * 50e6);
    size_t at;
    while ((at = console.find(text, looked_at)) == std::string::npos) {
        for (int i = 0; i < 2000; i++) m.cpu.run();
        if (static uint64_t next = 0; std::getenv("SHOW") && clocks > next) {
            std::fprintf(stderr, "[%.2f s, PC %08X, %llu read]\n", clocks / 50e6, (unsigned)m68k_get_reg(nullptr, M68K_REG_PPC), (unsigned long long)sectors_read); next = clocks + 12500000;
        }
        if (m.cpu.halted || clocks > end) {
            std::fprintf(stderr, "[FAIL] OpenBSD: no \"%s\" after %.2f s of board time%s, PC %08X\n--- the end of the console ---\n%s\n", text, clocks / 50e6, m.cpu.halted ? " (68030 halted)" : "",
                         (unsigned)m68k_get_reg(nullptr, M68K_REG_PPC), console.substr(console.size() > 1500 ? console.size() - 1500 : 0).c_str());
            m.complaints(); std::_Exit(1);
        }
    }
    looked_at = at + std::strlen(text);
    std::printf("  %7.2f s  %s\n", clocks / 50e6, text); std::fflush(stdout);
}
static void type(const char *s) { for (; *s; s++) typed.push_back((uint8_t)*s); }

static int boot(const char *kernel, const char *rom, const char *image) {
    static Machine m;
    for (auto &w : sdram) w = (uint32_t)std::rand() * 65537u;              // nobody clears the board's memory
    load(file(kernel), 0); load(file(rom), 0x02000000u); disk = file(image);
    d.disk_ready = 1; d.disk_secs = disk.size() / 512;
    m.cpu.memory = [](uint32_t pa, uint32_t &w) { if (pa >= 0x02000000u) return false; w = sdram[pa / 4]; return true; };
    d.rst_n = d.rst_bus_n = 0; d.hold = 1; for (int i = 0; i < 20; i++) m.tick(); d.rst_n = d.rst_bus_n = 1; m.tick(); d.hold = 0;
    if (!m.starts()) fail("the 68030 does not start");
    until(m, "JES-68K: OpenBSD/mvme68k", 1); until(m, "Copyright (c) 1982", 5); until(m, "MC68030 CPU+MMU, MC68882 FPU", 10); until(m, "le0 at", 10); until(m, "sd0 at", 60); until(m, "root on sd0a", 60);
    until(m, "Enter pathname of shell", 60); type("\n"); until(m, "# ", 30);
    type("mount -uw / && dd if=/bsd of=/tmp/b bs=32k count=8 && dd if=/bsd bs=32k count=8 | cmp - /tmp/b && sync && echo SAME$((6*7)); date; halt\n");
    until(m, "SAME42", 60); until(m, "System halted. Press any key", 120); type("\n"); until(m, "Stopped. Ctrl+Alt+Home", 5);
    size_t data = 0; for (const auto &s : m.cpu.stale) data += s.data;
    std::printf("[PASS] OpenBSD on the MVME147 core: shell, 256 KB from the disk and back, halted; %.1f s of board time, %llu instructions, %llu sectors read, %llu written, "
                "%llu bus errors while it looked for hardware,\n       stale values out of the caches: %zu data, %zu instructions\n", clocks / 50e6, (unsigned long long)m.cpu.instructions,
                (unsigned long long)sectors_read, (unsigned long long)sectors_written, (unsigned long long)m.cpu.count.berr, data, m.cpu.stale.size() - data);
    return m.complaints() ? 1 : 0;
}

int main(int argc, char **argv) {
    std::srand(std::getenv("SEED") ? std::atoi(std::getenv("SEED")) : 1);
    if (argc > 2 && !std::strcmp(argv[1], "bus")) return bus(std::atol(argv[2]));
    if (argc > 4 && !std::strcmp(argv[1], "boot")) return boot(argv[2], argv[3], argv[4]);
    std::fprintf(stderr, "what?\n"); return 2;
}
