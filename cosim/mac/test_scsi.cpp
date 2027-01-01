// The Mac's SCSI chip with its disk in the FPGA (rtl/mac/jes68k_mac_scsi.v) against our emulator: the same accesses, the same
// answers, and the same sectors on the disk afterwards. The card needs its time here, so the test waits for the chip, and
// checks that it says so meanwhile.
//
//   test_scsi <commands> [seed]
#include "Vjes68k_mac_scsi.h"
#include "reference.h"
#include <fstream>
#include <iterator>
extern "C" { int m68k_cycles_remaining(void) { return 0; } uint32_t m68k_pmmu_peek_pa(uint32_t a) { return a; } }

static Vjes68k_mac_scsi d;
static Reference r;
static const uint32_t SECTORS = 70000;                                                     // more than 16 bits
static std::vector<uint8_t> disk, buffer(512);
static int  disk_time, command_no; static bool disk_fails, disk_runs;
static long card_ops;
static int  rnd(int n) { return std::rand() % n; }
[[noreturn]] static void fail(const char *what, uint32_t at = 0, uint32_t is = 0, uint32_t want = 0) { std::fprintf(stderr, "[FAIL] command %d: %s %X: %02X instead of %02X\n", command_no, what, at, is, want); std::_Exit(1); }

static void pulse() {
    const uint8_t q = buffer[d.buf_raddr]; if (d.buf_we) { if (disk_runs) fail("the buffer changes while the card uses it"); buffer[d.buf_waddr] = d.buf_wdata; }
    const bool req = d.disk_req;
    if (req) { if (disk_runs) fail("two sectors at once"); disk_runs = true; disk_time = 5 + rnd(60); card_ops++; }
    const bool bad = disk_fails || (d.disk_lba + 1ull) * 512 > disk.size();
    d.clk = 1; d.eval(); d.cs = d.cs_data = 0; d.buf_rdata = q; d.disk_done = d.disk_err = 0;
    if (disk_runs && !req && --disk_time == 0) {
        disk_runs = false; d.disk_done = 1;
        if (bad) d.disk_err = 1; else if (d.disk_write) std::memcpy(&disk[d.disk_lba * 512ull], buffer.data(), 512);
    } else if (disk_runs && disk_time == 3 && !bad && !d.disk_write) std::memcpy(buffer.data(), &disk[d.disk_lba * 512ull], 512);   // the check sum comes after the data
    d.eval(); d.clk = 0; d.eval();
}
static void rest(int n) { while (n-- > 0) pulse(); }
static uint8_t look(int reg) { d.addr = reg; d.we = 0; d.eval(); return d.rdata; }       // without an access
static void settle() { if (!rnd(3)) rest(rnd(5)); for (int i = 0; d.data_wait; i++) { if (i > 200) fail("the disk never answers"); if (look(4) & 0x20 || look(5) & 0x40) fail("a byte is announced that is not there"); pulse(); } }                                     // and then at once, as fast as an access can come
static uint8_t rd(int reg) { settle(); const uint8_t is = look(reg), want = r.rd(0x50010000u + reg * 16); d.cs = 1; pulse(); if (is != want) fail("register", reg, is, want); return is; }
static void wr(int reg, uint8_t v) { settle(); d.cs = 1; d.we = 1; d.addr = reg; d.wdata = v; pulse(); r.wr(0x50010000u + reg * 16, v); }
static uint8_t dma_rd() { settle(); d.addr = 0; d.we = 0; d.cs_data = 1; d.eval(); const uint8_t is = d.data_q, want = r.rd(0x50006000u); pulse(); if (is != want) fail("data", r.mac().scsi.data_pos, is, want); return is; }
static void dma_wr(uint8_t v) { settle(); d.we = 1; d.wdata = v; d.cs_data = 1; pulse(); d.we = 0; r.wr(0x50006000u, v); }
static int phase() { return look(4) >> 2 & 7; }

static void state() { settle(); for (int i = 0; i < 6; i++) { const uint8_t is = look(i), want = r.rd(0x50010000u + i * 16); if (is != want) fail("register, looked at", i, is, want); } }

// The two ways in which the ROM and the disk driver move bytes: with REQ and ACK, or in a stream
static void    put(uint8_t v, bool dma) { if (dma) { dma_wr(v); return; } wr(0, v); wr(1, 0x11); if (!rnd(20)) state(); wr(1, 0x01); }
static uint8_t get(bool dma) { if (dma) return dma_rd(); const uint8_t v = rd(0); wr(1, 0x10); if (!rnd(20)) state(); wr(1, 0); return v; }
static void select(int id) { wr(3, 0); if (rnd(2)) { wr(0, 0x80); wr(2, 1); rd(1); rd(4); wr(1, 0x05); } wr(0, 0x80 | 1 << id); wr(1, 0x05); wr(2, 0); wr(1, 0x01); }

static std::vector<uint8_t> command(const std::vector<uint8_t> &cdb, bool dma, int stop = -1) {
    std::vector<uint8_t> got;
    select(0); settle(); if (!(look(4) & 0x40)) fail("nobody answers the selection");
    wr(3, 2); wr(2, dma ? 2 : 0);
    for (uint8_t v : cdb) { state(); put(v, dma && rnd(2)); }
    wr(2, 0);
    settle(); state();
    if (phase() <= 1) {
        const bool in = phase() == 1; wr(3, in); wr(2, dma ? 2 : 0); if (in) wr(1, 0);
        for (int n = 0; settle(), phase() == (in ? 1 : 0); n++) {
            if (n == stop) { wr(1, 0x80); if (rnd(2)) rest(rnd(80)); wr(1, 0); state(); return got; }                 // somebody resets the bus in the middle
            if (!rnd(50)) state();
            if (in) got.push_back(get(dma)); else put(rnd(256), dma);
        }
        wr(2, 0);
    }
    wr(3, 3); state(); got.push_back(get(false)); wr(3, 7); state(); got.push_back(get(false)); state();
    if (look(4) & 0x40) fail("the disk stays on the bus");
    return got;
}

// The whole disk as our emulator shows it to the Mac, to compare with tools/jes68k_sd_builder.py: front <volume> <whole disk>
static int front(const char *from, const char *to) {
    std::ifstream i(from, std::ios::binary); const std::vector<uint8_t> v((std::istreambuf_iterator<char>(i)), {}), all = r.whole_disk(v);
    std::ofstream o(to, std::ios::binary); return !v.empty() && o.write((const char *)all.data(), (std::streamsize)all.size()).flush() ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 4 && !std::strcmp(argv[1], "front")) return front(argv[2], argv[3]);
    const long count = argc > 1 ? std::atol(argv[1]) : 200; std::srand(argc > 2 ? std::atoi(argv[2]) : 1);
    disk.resize(SECTORS * 512); for (auto &b : disk) b = rnd(256);
    disk[0] = 'E'; disk[1] = 'R'; reference_disk = disk; r.emu.blk.disk_sectors = SECTORS;
    d.disk_secs = SECTORS; d.rst_n = 1; d.eval(); d.rst_n = 0; d.eval(); rest(2); d.rst_n = 1; rest(2); state();
    select(3); settle(); if (look(4) & 0x40) fail("the disk answers for somebody else"); wr(1, 0); state();
    auto disks = [&](size_t from, size_t n) { settle(); for (size_t i = from * 512; i < (from + n) * 512; i++) if (disk[i] != reference_disk[i]) fail("sector on the disk", i / 512, disk[i], reference_disk[i]); };

    const std::vector<std::vector<uint8_t>> simple = { { 0, 0, 0, 0, 0, 0 }, { 1, 0, 0, 0, 0, 0 }, { 0x1B, 0, 0, 0, 1, 0 }, { 0x1E, 0, 0, 0, 1, 0 }, { 0x2F, 0, 0, 0, 0, 9, 0, 0, 1, 0 }, { 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        { 3, 0, 0, 0, 0, 0 }, { 3, 0, 0, 0, 18, 0 }, { 3, 0, 0, 0, 255, 0 }, { 0x12, 0, 0, 0, 0, 0 }, { 0x12, 0, 0, 0, 5, 0 }, { 0x12, 0, 0, 0, 36, 0 }, { 0x12, 0, 0, 0, 255, 0 }, { 0x1A, 0, 0x3F, 0, 0, 0 }, { 0x1A, 0, 0x30, 0, 20, 0 },
        { 0x1A, 0, 0x30, 0, 0, 0 }, { 0x1A, 0, 0x30, 0, 255, 0 }, { 0x1A, 0, 0xB0, 0, 40, 0 }, { 0x1D, 0, 0, 0, 0, 0 }, { 3, 0, 0, 0, 18, 0 }, { 0x55, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, { 0xA8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, { 3, 0, 0, 0, 14, 0 },
        { 0x28, 0, 0, 0, 0, 5, 0, 0, 0, 0 }, { 8, 0, 0, 0, 0, 0 } };
    const std::vector<uint8_t> big_read = { 0x28, 0, 0, 1, 2, 3, 0, 1, 44, 0 }, big_write = { 0x2A, 0, 0, 1, 2, 3, 0, 1, 44, 0 };            // 300 sectors
    command(big_read, true); command(big_write, true); disks(0x10203, 300);
    for (const auto &c : simple) for (bool dma : { false, true }) { command_no++; command(c, dma); }
    for (long n = 0; n < count; n++) {
        command_no++;
        const bool w = rnd(2), small = rnd(2); const int blocks = 1 + (rnd(12) ? rnd(4) : rnd(20)), lba = rnd(8) ? rnd(SECTORS - blocks) : SECTORS - blocks;
        std::vector<uint8_t> c = small ? std::vector<uint8_t>{ (uint8_t)(w ? 0x0A : 0x08), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8), (uint8_t)lba, (uint8_t)blocks, 0 }
                                       : std::vector<uint8_t>{ (uint8_t)(w ? 0x2A : 0x28), 0, 0, (uint8_t)(lba >> 16), (uint8_t)(lba >> 8), (uint8_t)lba, 0, 0, (uint8_t)blocks, 0 };
        if (!rnd(6)) { command(c, rnd(2), rnd(blocks * 512)); if (w) { rest(100); std::memcpy(&reference_disk[lba * 512ul], &disk[lba * 512ul], blocks * 512); } }     // sectors that were already complete are on the card
        else command(c, rnd(3)); disks(lba, blocks);
        if (!rnd(5)) command(simple[rnd(simple.size())], rnd(2));
        // Nobody knows what software does: any register, any time
        if (!rnd(3)) {
            const uint8_t own[] = { 0x01, 0x81, 0x00, 0x80 };                                                   // selects the disk or nobody, and is a harmless command
            for (int i = rnd(120); i-- > 0; state()) { const int reg = rnd(3) ? rnd(3) : rnd(8); if (rnd(4)) wr(reg, reg == 0 ? own[rnd(4)] : reg == 1 && rnd(8) ? rnd(128) : rnd(256)); else rd(reg); }
            wr(1, 0x80); wr(1, 0); wr(2, 0); wr(0, 0); state();
            select(0); for (int i = 0; i < 6; i++) { wr(0, 1); wr(1, 0x15); state(); wr(1, 0x05); state(); }   // a whole command while SEL stays on
            wr(1, 0x80); wr(1, 0); state();
        }
    }
    disks(0, SECTORS);
    // What our emulator does not have: a card that fails, and sectors behind the end. The Mac has to hear of it
    auto sense = [&](const char *what, std::vector<uint8_t> c, int key, int asc) {
        command_no++; const auto real = r.mac().scsi; (void)real;
        auto w = [&](int reg, uint8_t v) { settle(); d.cs = 1; d.we = 1; d.addr = reg; d.wdata = v; pulse(); d.we = 0; }; auto byte = [&](uint8_t v) { w(0, v); w(1, 0x11); w(1, 1); };
        auto in = [&] { settle(); const uint8_t v = look(0); w(1, 0x10); w(1, 0); return v; };
        auto run = [&](const std::vector<uint8_t> &cdb) { w(2, 0); w(0, 0x81); w(1, 5); w(1, 1); for (uint8_t v : cdb) byte(v); settle(); std::vector<uint8_t> got; while (phase() == 1) { got.push_back(in()); settle(); } while (phase() == 0) { byte(0); settle(); } got.push_back(in()); in(); return got; };
        if (run(c).back() != 2) fail(what, 0, 0, 2);
        const auto s = run({ 3, 0, 0, 0, 18, 0 }); if (s.size() != 19 || s[2] != key || s[12] != asc) fail(what, 1, s.size() == 19 ? s[2] << 8 | s[12] : 0, key << 8 | asc);
        if (run({ 0, 0, 0, 0, 0, 0 }).back() != 0) fail(what, 2, 2, 0);
    };
    sense("reading behind the end", { 0x28, 0, 0, 1, 0x11, 0x6F, 0, 0, 2, 0 }, 5, 0x21); sense("writing behind the end", { 0x2A, 0, 0xFF, 0, 0, 0, 0, 0, 1, 0 }, 5, 0x21);
    // A card that fails in the middle of a stream: the Mac goes on reading to the end, and still has to get the bad status
    {
        command_no++; auto w = [&](int reg, uint8_t v) { settle(); d.cs = 1; d.we = 1; d.addr = reg; d.wdata = v; pulse(); d.we = 0; };
        auto stream = [&](bool we, uint8_t v) { settle(); d.we = we; d.wdata = v; d.cs_data = 1; d.eval(); const uint8_t q = d.data_q; pulse(); d.we = 0; return q; };
        for (int op : { 0x28, 0x2A }) {
            w(2, 0); w(0, 0x81); w(1, 5); w(1, 1); for (uint8_t v : { op, 0, 0, 0, 0, 7, 0, 0, 3, 0 }) stream(true, v);
            for (int i = 0; i < 1536; i++) { if (i == 500) disk_fails = true; const uint8_t q = stream(op == 0x2A, 0x55); if (op == 0x28 && i < 512 && q != disk[7 * 512 + i]) fail("the sector before the bad one", i, q, disk[7 * 512 + i]); }
            settle(); if (phase() != 3 || look(0) != 2) fail("the status after a bad sector", phase(), look(0), 2);
            w(1, 0x10); w(1, 0); settle(); if (phase() != 7) fail("the message after a bad sector", 0, phase(), 7); w(1, 0x10); w(1, 0); disk_fails = false;
        }
        // The bus is reset while the card works, and the disk is called again at once
        for (int op : { 0x28, 0x2A }) for (int when = 0; when < 70; when++) {
            w(2, 0); w(0, 0x81); w(1, 5); w(1, 1); for (uint8_t v : { op, 0, 0, 0, 0, 7, 0, 0, 2, 0 }) stream(true, v); if (op == 0x2A) for (int i = 0; i < 512; i++) stream(true, i);
            auto now = [&](int reg, uint8_t v) { d.cs = 1; d.we = 1; d.addr = reg; d.wdata = v; pulse(); d.we = 0; }; rest(when);
            now(1, 0x80); if (look(4) != 0x80) fail("after the reset", 4, look(4), 0x80); now(1, 0); now(0, 0x81); now(1, 5); now(1, 1);
            settle(); if (look(4) != (0x40 | 0x20 | 2 << 2)) fail("called again after a reset", 4, look(4), 0x68);
            if (when & 1) { for (uint8_t v : { 8, 1, 0, 3, 1, 0 }) stream(true, v); for (int i = 0; i < 512; i++) if (const uint8_t q = stream(false, 0), want = disk[0x10003 * 512 + i]; q != want) fail("a sector after a reset", i, q, want); }
            else { for (uint8_t v : { 0x12, 0, 0, 0, 5, 0 }) stream(true, v); for (int i = 0; i < 5; i++) if (const uint8_t q = stream(false, 0); q != "\0\0\1\1\37"[i]) fail("the disk's name after a reset", i, q); }
            if (stream(false, 0) != 0) fail("status after a reset"); stream(false, 0); if (settle(), look(4) != 0) fail("still on the bus", 4, look(4));
        }
    }
    disk_fails = true; sense("a card that cannot be read", { 8, 0, 0, 9, 2, 0 }, 3, 0x11); sense("a card that cannot be written", { 0x0A, 0, 0, 9, 1, 0 }, 3, 0x0C); disk_fails = false;
    d.disk_secs = 0; d.cs = 1; d.we = 1; d.addr = 0; d.wdata = 0x81; pulse(); d.cs = 1; d.addr = 1; d.wdata = 5; pulse(); rest(5); if (look(4) & 0x40) fail("a disk that is not there answers");
    std::printf("  [PASS] SCSI chip and disk: %d commands, %ld sectors like the emulator, and errors of the card reach the Mac\n", command_no, card_ops);
    return 0;
}
