// The same random programs on the emulator's plain core (compiled with PLAIN_CORE) and on the two virtual chips. The first
// writes what each program leaves behind, the second must leave the same: every operand has then gone over real bus cycles,
// through the caches, over ports of all widths, at every corner of the data sheets.
#include "random_programs.h"
#include <cstdio>
#include <cstdlib>
#include <string>

#ifdef PLAIN_CORE
extern "C" {
#include "m68k.h"
static std::vector<uint8_t> *mem;
unsigned m68k_read_memory_8(unsigned a)  { return a < mem->size() ? (*mem)[a] : 0; }
unsigned m68k_read_memory_16(unsigned a) { return m68k_read_memory_8(a) << 8 | m68k_read_memory_8(a + 1); }
unsigned m68k_read_memory_32(unsigned a) { return m68k_read_memory_16(a) << 16 | m68k_read_memory_16(a + 2); }
void m68k_write_memory_8(unsigned a, unsigned v)  { if (a < mem->size()) (*mem)[a] = (uint8_t)v; }
void m68k_write_memory_16(unsigned a, unsigned v) { m68k_write_memory_8(a, v >> 8); m68k_write_memory_8(a + 1, v); }
void m68k_write_memory_32(unsigned a, unsigned v) { m68k_write_memory_16(a, v >> 16); m68k_write_memory_16(a + 2, v); }
int  jes68k_cpu_int_ack(int)     { return -1; }
void jes68k_cpu_reset_instr(void) {}
}
static bool run(std::vector<uint8_t> &m, int number) {
    mem = &m; m68k_set_cpu_type(M68K_CPU_TYPE_68030); m68k_pulse_reset(); m68k_execute(400000);
    const unsigned pc = m68k_get_reg(nullptr, M68K_REG_PC);
    if (m[pc - 4] == 0x4E && m[pc - 3] == 0x72) return true;
    std::printf("program %d does not end, pc %08X\n", number, pc); return false;
}
#else
#include "test_board.h"
static uint64_t cycles, hits, answers;
static bool run(std::vector<uint8_t> &m, int number) {
    static const Mc68030::Timing cpu[3] = { Mc68030::FAST, Mc68030::SLOW, Mc68030::SKEWED };
    Board b(cpu[number % 3]);
    b.fpu.reset(new Mc68882(number / 3 % 2 ? Mc68882::SLOW : Mc68882::FAST));
    b.mem.swap(m);
    if (number % 4 == 1) b.areas = { { 0x2400, 0x2800, 2, 0, false, false }, { 0x2800, 0x2C00, 1, 1, false, false }, { 0x2C00, 0x3000, 4, 2, true, false } };      // narrow, slow and uncached memory
    b.rst_n = false; for (int i = 0; i < 40; i++) b.cpu->run();
    b.rst_n = true;
    while (b.cpu->in_reset || Board::stopped()) b.cpu->run();                              // the last program's STOP
    for (int i = 0; i < 20000 && !Board::stopped() && !b.cpu->halted; i++) { b.cpu->run(); if (b.log.size() > 4096) { cycles += b.log.size(); b.log.clear(); } }
    cycles += b.log.size(); hits += b.cpu->count.dhit; answers += b.fpu->count.answers;
    m.swap(b.mem);
    const bool ok = Board::stopped() && !b.cpu->halted && b.cpu->complaints.empty() && b.fpu->complaints.empty() && !b.fpu->count.violations && !b.both_drive;
    if (!ok) std::printf("  program %d: stopped %d, halted %d, at %08X, complaints %s%s\n", number, Board::stopped(), b.cpu->halted, b.cpu->out.a, b.cpu->complaints.empty() ? "-" : b.cpu->complaints[0].c_str(), b.fpu->complaints.empty() ? "" : b.fpu->complaints[0].c_str());
    return ok;
}
#endif

int main(int argc, char **argv) {
    if (argc < 4) { std::printf("usage: %s results first last [show]\n", argv[0]); return 2; }
    const int first = std::atoi(argv[2]), last = std::atoi(argv[3]);
    const bool show = argc > 4;
    int bad = 0; (void)show;
#ifdef PLAIN_CORE
    m68k_init();
    std::FILE *f = std::fopen(argv[1], "wb");
#else
    std::FILE *f = std::fopen(argv[1], "rb");
#endif
    if (!f) { std::printf("cannot open %s\n", argv[1]); return 2; }
    for (int n = first; n < last; n++) {
        RandomProgram p(n, n % 2);
        std::vector<uint8_t> m = p.mem;
#ifndef PLAIN_CORE
        m.resize(1u << 20, 0xA5);
#endif
        const bool ran = run(m, n);
        RandomProgram::tidy(m);
        std::vector<uint8_t> all(m.begin(), m.begin() + 0x5000);
#ifdef PLAIN_CORE
        std::fwrite(all.data(), 1, all.size(), f); (void)ran;
#else
        std::vector<uint8_t> want(all.size());
        if (std::fread(want.data(), 1, want.size(), f) != want.size()) { std::printf("results end early\n"); return 2; }
        if (ran && all == want) continue;
        bad++;
        if (bad > 12) continue;
        int shown = 0;
        for (uint32_t a = 0; a < all.size() && shown < 6; a += 4) if (std::memcmp(&all[a], &want[a], 4)) { shown++; std::printf("  program %d: %04X is %02X%02X%02X%02X instead of %02X%02X%02X%02X\n", n, a, all[a], all[a+1], all[a+2], all[a+3], want[a], want[a+1], want[a+2], want[a+3]); }
#endif
    }
    std::fclose(f);
#ifndef PLAIN_CORE
    std::printf("[%s] programs %d to %d leave the same behind on the chips as on the emulator's core: %d differ (%llu bus cycles, %llu data cache hits, %llu answers of the FPU)\n", bad ? "FAIL" : "PASS", first, last - 1, bad, (unsigned long long)cycles, (unsigned long long)hits, (unsigned long long)answers);
#endif
    return bad != 0;
}
