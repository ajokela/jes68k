// The virtual MC68030 on a small test board: what the manual says about its pins, caches and exceptions.
// Every test runs real 68030 code. The programs are written as machine words, with the assembler text beside them.
#include "test_board.h"

// --------------------------------------------------------------------------------------------------------------- reset
static void reset_reads_two_vectors_in_supervisor_program_space() {
    Board b; b.put(0x1000, { STOP }); b.go();
    CHECK(b.log.size() >= 3, "%zu cycles", b.log.size()); if (b.log.size() < 3) return;
    CHECK(b.log[0].a == 0 && b.log[0].fc == 6 && !b.log[0].wr && b.log[0].siz == 0, "first cycle: %08X fc %d", b.log[0].a, b.log[0].fc);
    CHECK(b.log[1].a == 4 && b.log[1].fc == 6, "second cycle: %08X", b.log[1].a);
    CHECK(b.log[2].a == 0x1000 && b.log[2].fc == 6, "third cycle: %08X", b.log[2].a);
}
static void nothing_on_the_bus_during_reset() {
    Board b; b.put(0x1000, { STOP }); for (int i = 0; i < 200; i++) b.cpu->run();
    CHECK(b.log.empty() && b.cpu->out.off && b.t > 1000, "%zu cycles, t %llu", b.log.size(), (unsigned long long)b.t);
}
static void reset_pin_stops_a_running_program_and_starts_it_again() {
    Board b; b.put(0x1000, { 0x60FE }); b.go(50);                     // bra.s *
    b.rst_n = false; for (int i = 0; i < 100; i++) b.cpu->run();
    CHECK(b.cpu->in_reset && b.cpu->out.off, "the chip goes on during /RESET");
    const size_t n = b.log.size(); b.go(20);
    CHECK(b.log.size() > n && b.log[n].a == 0, "it does not start at the vectors again");
}
static void bus_error_on_the_first_vector_halts() {
    Board b; b.areas = { { 0, 4, 4, 0, false, true } }; b.go();
    CHECK(b.cpu->halted, "it goes on"); CHECK(b.log.size() == 1, "%zu cycles", b.log.size());
}

// ---------------------------------------------------------------------------------------------------------- bus cycles
static void read_cycle_takes_three_clocks_with_strobes_half_a_clock_after_the_address() {
    Board b; b.put(0x1000, { 0x2038, 0x2000, STOP }); b.go();         // move.l $2000.w,d0
    const Seen *c = b.find(0x2000); CHECK(c, "no read"); if (!c) return;
    CHECK(c->as_low - c->addr_at == 4, "/AS %d ns after the address", (int)(c->as_low - c->addr_at) * 5);
    CHECK(c->ds_low == c->as_low && c->ds_high == c->as_high, "/DS not together with /AS");
    CHECK(c->as_high - c->as_low == 16, "/AS low for %d ns", (int)(c->as_high - c->as_low) * 5);     // S1..S4: two clocks
    CHECK(c->fc == 5 && c->siz == 0, "fc %d siz %d", c->fc, c->siz);
}
static void write_cycle_drives_data_before_ds_and_after_it() {
    Board b; b.put(0x1000, { 0x203C, 0x1122, 0x3344, 0x21C0, 0x2000, STOP }); b.go();      // move.l #$11223344,d0 ; move.l d0,$2000.w
    const Seen *c = b.find(0x2000, true); CHECK(c, "no write"); if (!c) return;
    CHECK(c->ds_low - c->as_low == 8, "/DS %d ns after /AS", (int)(c->ds_low - c->as_low) * 5);
    CHECK(c->data_at < c->ds_low && c->data_at > c->as_low, "data not between /AS and /DS");
    CHECK(c->data_off > c->ds_high, "data gone before /DS is high");
    CHECK(b.rl(0x2000) == 0x11223344, "memory %08X", b.rl(0x2000));
}
static void wait_states_come_in_whole_clocks() {
    int len[3];
    for (int k = 0; k < 3; k++) {
        Board b; b.areas = { { 0x2000, 0x3000, 4, 10 + 4 * k, false, false } }; b.put(0x1000, { 0x2038, 0x2000, STOP }); b.go();
        const Seen *c = b.find(0x2000); len[k] = c ? (int)(c->as_high - c->as_low) : 0;
    }
    CHECK(len[0] == 24 && len[1] == 24 && len[2] == 32, "/AS low for %d, %d, %d steps", len[0], len[1], len[2]);
}
static void next_cycle_does_not_wait_until_the_last_answer_is_gone() {
    Board b; b.hold_answer = 8 * 3; b.areas = { { 0x2000, 0x3000, 4, 40, false, false } };
    b.l(0x2000, 0x11111111); b.l(0x2004, 0x22222222); b.put(0x1000, { 0x4CF8, 0x0003, 0x2000, STOP }); b.go();   // movem.l $2000.w,d0-d1
    const Seen *c = b.find(0x2004); CHECK(c, "no second read"); if (!c) return;
    CHECK(c->as_high - c->as_low == 16, "the stale answer did not end the cycle early (%d steps)", (int)(c->as_high - c->as_low));
    CHECK(!b.cpu->complaints.empty(), "and nobody complains");
}
static void sixteen_and_eight_bit_ports_get_more_cycles() {
    Board b; b.areas = { { 0x2000, 0x2100, 2, 0, false, false }, { 0x2100, 0x2200, 1, 0, false, false } };
    b.l(0x2000, 0x12345678); b.l(0x2100, 0x9ABCDEF0);
    b.put(0x1000, { 0x2038, 0x2000, 0x21C0, 0x2200, 0x2238, 0x2100, 0x21C1, 0x2204, 0x21C0, 0x2110, 0x21C1, 0x2010, STOP }); b.go();
    CHECK(b.rl(0x2200) == 0x12345678 && b.rl(0x2204) == 0x9ABCDEF0, "read %08X %08X", b.rl(0x2200), b.rl(0x2204));
    CHECK(b.rl(0x2110) == 0x12345678 && b.rl(0x2010) == 0x9ABCDEF0, "written %08X %08X", b.rl(0x2110), b.rl(0x2010));
    const Seen *x = b.find(0x2002), *y = b.find(0x2101), *z = b.find(0x2103);
    CHECK(x && x->siz == 2, "second half of a long from a 16-bit port"); CHECK(y && y->siz == 3 && z && z->siz == 1, "8-bit port");
}
static void misaligned_operands_are_split_at_long_words() {
    Board b; for (int i = 0; i < 16; i++) b.mem[0x2000 + i] = 0x10 + i;
    b.put(0x1000, { 0x2038, 0x2001, 0x21C0, 0x2010, 0x3038, 0x2007, 0x31C0, 0x2016, 0x21C0, 0x2023, STOP }); b.go();
    CHECK(b.rl(0x2010) == 0x11121314, "long at 1: %08X", b.rl(0x2010)); CHECK((b.rl(0x2014) & 0xFFFF) == 0x1718, "word at 7: %08X", b.rl(0x2014));
    CHECK(b.mem[0x2022] == 0xA5 && b.mem[0x2023] == 0x11 && b.mem[0x2026] == 0x18 && b.mem[0x2027] == 0xA5, "misaligned write");
    const Seen *c = b.find(0x2001), *d = b.find(0x2004); CHECK(c && c->siz == 0 && d && d->siz == 1, "sizes of a long at 1");
}
static void function_codes_tell_user_from_supervisor_and_program_from_data() {
    Board b; b.put(0x1000, { 0x46FC, 0x0000, 0x2038, 0x2000, 0x223A, 0x0FF6, 0x4E40 }); b.go();      // move #0,sr ; move.l $2000.w,d0 ; move.l (pc),d1 ; trap #0
    const Seen *d = b.find(0x2000), *d2 = b.find(0x2000, false, 1);
    CHECK(d && d->fc == 1, "user data"); CHECK(d2 && d2->fc == 2, "PC-relative data comes from program space");
    int user = 0; for (auto &c : b.log) user += c.fc == 2 && c.a >= 0x1000 && c.a < 0x1020; CHECK(user > 0, "user program");
    CHECK(b.hits(32) == 1, "trap");
}
static void moves_shows_the_function_code_register() {
    Board b; b.put(0x1000, { 0x7003, 0x4E7B, 0x0000, 0x0EB8, 0x1000, 0x2000, STOP }); b.go();          // moveq #3,d0 ; movec d0,sfc ; moves.l $2000.w,d1
    const Seen *c = b.find(0x2000); CHECK(c && c->fc == 3, "fc %d", c ? c->fc : -1);
}
static void retry_runs_the_same_cycle_again() {
    Board b; b.l(0x2000, 0x0BADCAFE); b.retry_at = 0x2000; b.retries = 2; b.put(0x1000, { 0x2038, 0x2000, 0x21C0, 0x2010, STOP }); b.go();
    CHECK(b.reads(0x2000, 0x2004) == 3, "%d reads", b.reads(0x2000, 0x2004)); CHECK(b.rl(0x2010) == 0x0BADCAFE && b.hits(2) == 0, "%08X", b.rl(0x2010));
}
static void bus_request_gets_the_bus_after_the_running_cycle() {
    Board b; b.put(0x1000, { 0x60FE }); b.go(30); b.br_n = false;
    const uint64_t t0 = b.t; uint64_t granted = 0; size_t n = 0;
    b.each_step = [&] {
        if (!granted && !b.cpu->out.bg_n) { granted = b.t; n = b.log.size(); CHECK(b.cpu->out.off && b.cpu->out.as_n, "/BG while the chip still drives the bus"); }
        if (granted && b.t == granted + 400) { CHECK(b.log.size() == n, "bus cycles while the bus is granted"); b.br_n = true; }
        if (!granted && b.t > t0 + 2000) b.br_n = true;
    };
    for (int i = 0; i < 20; i++) b.cpu->run();
    CHECK(granted && granted < t0 + 80, "no /BG within 10 clocks"); CHECK(b.cpu->out.bg_n && b.log.size() > n, "it does not go on afterwards");
}
static void halt_pin_keeps_the_bus_quiet_between_cycles() {
    Board b; b.put(0x1000, { 0x60FE }); b.go(30); b.halt_n = false; uint64_t t0 = b.t; size_t n = 0;
    b.each_step = [&] { if (b.t == t0 + 60) n = b.log.size(); if (b.t == t0 + 800) { CHECK(b.log.size() == n, "%zu cycles while /HALT is low", b.log.size() - n); b.halt_n = true; } };
    for (int i = 0; i < 10; i++) b.cpu->run(); CHECK(b.t > t0 + 800 && b.log.size() > n, "it does not go on");
}

// ------------------------------------------------------------------------------------------------------------ prefetch
static void prefetch_reads_aligned_long_words_ahead() {
    Board b; b.put(0x1000, { 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, STOP }); b.go();
    for (auto &c : b.log) if (c.fc == 6) CHECK((c.a & 3) == 0 && c.siz == 0, "prefetch at %08X size %d", c.a, c.siz);
    CHECK(b.reads(0x1000, 0x1004) == 1 && b.reads(0x1010, 0x1014) >= 1, "each long word once, and one behind STOP");
}
static void bus_error_on_an_unused_prefetch_is_forgotten() {
    Board b; b.areas = { { 0x2004, 0x2008, 4, 0, false, true } }; b.put(0x1000, { 0x4EF8, 0x2000 }); b.put(0x2000, { 0x4EF8, 0x3000 }); b.put(0x3000, { STOP }); b.go();
    CHECK(b.reads(0x2004, 0x2008) == 1, "it was never prefetched"); CHECK(b.hits(2) == 0 && b.reads(0x3000, 0x3004) == 1, "%d bus error exceptions", b.hits(2));
}
static void bus_error_on_a_used_prefetch_is_taken() {
    Board b; b.areas = { { 0x2004, 0x2008, 4, 0, false, true } }; b.put(0x1000, { 0x4EF8, 0x2000 }); b.put(0x2000, { 0x4E71, 0x4E71 }); b.go();
    CHECK(b.hits(2) == 1, "%d bus error exceptions", b.hits(2));
}
static void code_changed_behind_the_pipe_still_runs_the_old_word() {
    Board b; b.put(0x1000, { 0x31FC, 0x7001, 0x1006, 0x7002, 0x21C0, 0x2000, STOP }); b.go();          // move.w #$7001,$1006.w ; moveq #2,d0 (already fetched)
    CHECK(b.rl(0x2000) == 2, "d0 = %u", b.rl(0x2000));
}

// -------------------------------------------------------------------------------------------------------------- caches
static void instruction_cache_keeps_a_loop_off_the_bus() {
    Board b; b.put(0x1000, { CACR(1), 0x7213, 0x4E71, 0x51C9, 0xFFFC, STOP }); b.go();                  // moveq #19,d1 ; nop ; dbf d1,nop
    CHECK(b.reads(0x100C, 0x1010) == 2, "the loop was read %d times", b.reads(0x100C, 0x1010));   // once before the cache was on, once into it
    CHECK(b.cpu->count.ihit > 15, "hits");
    Board c; c.put(0x1000, { CACR(0), 0x7213, 0x4E71, 0x51C9, 0xFFFC, STOP }); c.go();
    CHECK(c.reads(0x100C, 0x1010) == 20, "without cache: %d times", c.reads(0x100C, 0x1010));
}
static void clearing_the_instruction_cache_brings_new_code_in() {
    // A routine at $3080 (moveq #1,d0 ; rts) is called, changed to moveq #2, called again: old code. Cache cleared: new code.
    Board b; b.put(0x3080, { 0x7001, 0x4E75 });
    b.put(0x1000, { CACR(1), 0x4EB8, 0x3080, 0x31FC, 0x7002, 0x3080, 0x4EB8, 0x3080, 0x21C0, 0x2000, CACR(9), 0x4EB8, 0x3080, 0x21C0, 0x2004, STOP }); b.go();
    CHECK(b.rl(0x2000) == 1 && b.rl(0x2004) == 2, "%u %u", b.rl(0x2000), b.rl(0x2004));
}
static void data_cache_reads_memory_once_and_fills_the_whole_long_word() {
    Board b; b.l(0x2000, 0x01020304); b.put(0x1000, { CACR(0x100), 0x1038, 0x2001, 0x1238, 0x2003, 0x2438, 0x2000, 0x21C2, 0x2010, STOP }); b.go();
    CHECK(b.reads(0x2000, 0x2004) == 1, "%d reads", b.reads(0x2000, 0x2004)); CHECK(b.rl(0x2010) == 0x01020304, "%08X", b.rl(0x2010));
    const Seen *c = b.find(0x2001); CHECK(c && c->siz == 1, "the only read is the byte asked for");
}
static void data_cache_fill_from_a_narrow_port_wraps_around() {
    Board b; b.areas = { { 0x2000, 0x2100, 1, 0, false, false }, { 0x2100, 0x2200, 2, 0, false, false } }; b.l(0x2000, 0x01020304); b.l(0x2110, 0x05060708);
    b.put(0x1000, { CACR(0x100), 0x1038, 0x2003, 0x1238, 0x2113, 0x2438, 0x2000, 0x2638, 0x2110, 0x21C2, 0x2200, 0x21C3, 0x2204, STOP }); b.go();
    std::string o; for (auto &c : b.log) if (c.a >= 0x2000 && c.a < 0x2200 && !c.wr) o += (char)('0' + (c.a & 3));
    CHECK(o == "301230", "order %s", o.c_str());                                           // byte port 3,0,1,2 ; word port 3, then the word at 0
    CHECK(b.rl(0x2200) == 0x01020304 && b.rl(0x2204) == 0x05060708, "%08X %08X", b.rl(0x2200), b.rl(0x2204));
}
static void cache_inhibit_in_keeps_data_out_of_the_cache() {
    Board b; b.areas = { { 0x2000, 0x2100, 4, 0, true, false } }; b.put(0x1000, { CACR(0x100), 0x2038, 0x2000, 0x2038, 0x2000, 0x2038, 0x2000, STOP }); b.go();
    CHECK(b.reads(0x2000, 0x2004) == 3, "%d reads", b.reads(0x2000, 0x2004));
}
static void data_written_by_someone_else_stays_unseen() {
    Board b; b.l(0x2000, 1); b.areas = { { 0x2200, 0x2204, 4, 0, true, false } };
    b.each_step = [&] { if (b.find(0x2200)) b.l(0x2000, 2); };                                          // a device writes to memory when $2200 is read
    b.put(0x1000, { CACR(0x100), 0x2038, 0x2000, 0x2238, 0x2200, 0x2038, 0x2000, 0x21C0, 0x2010, CACR(0x900), 0x2038, 0x2000, 0x21C0, 0x2014, STOP }); b.go();
    CHECK(b.rl(0x2010) == 1 && b.rl(0x2014) == 2, "from the cache %u, after clearing it %u", b.rl(0x2010), b.rl(0x2014));
}
static void the_test_bench_hears_of_stale_data_out_of_either_cache() {
    Board b; b.l(0x2000, 1); b.l(0x2004, 7); b.areas = { { 0x2200, 0x2204, 4, 0, true, false } };
    b.cpu->memory = [&](uint32_t pa, uint32_t &w) { w = b.rl(pa); return true; };
    bool written = false;
    b.each_step = [&] { if (!written && b.find(0x2200)) { written = true; b.l(0x2000, 2); b.w(0x1040, 0x7003); } };      // a device writes data and code, once
    b.put(0x1000, { CACR(0x101), 0x2038, 0x2004, 0x2038, 0x2004, 0x2038, 0x2000, 0x4EB8, 0x1040, 0x2238, 0x2200, 0x4EB8, 0x1040, 0x2038, 0x2000, 0x31FC, 0x1234, 0x2002, 0x2038, 0x2000, STOP });
    b.put(0x1040, { 0x7001, 0x4E75 }); b.go();                                                          // moveq #1,d0 ; rts
    const auto &s = b.cpu->stale;
    CHECK(Board::stopped() && s.size() == 2, "%zu stale values", s.size());
    if (getenv("VERBOSE")) for (auto &x : s) printf("    %s %08X: %08X, memory has %08X, PC %08X, clock %llu\n", x.data ? "data" : "code", x.pa, x.cached, x.real, x.pc, (unsigned long long)x.clock);
    CHECK(s.size() > 0 && !s[0].data && s[0].pa == 0x1040 && s[0].cached == 0x70014E75 && s[0].real == 0x70034E75, "code: %08X %08X %08X", s[0].pa, s[0].cached, s[0].real);
    CHECK(s.size() > 1 && s[1].data && s[1].pa == 0x2000 && s[1].cached == 1 && s[1].real == 2, "data: %08X %08X %08X", s[1].pa, s[1].cached, s[1].real);
}
static void writes_go_through_to_memory_and_into_a_matching_entry() {
    Board b; b.l(0x2000, 0x01020304);
    b.put(0x1000, { CACR(0x100), 0x2038, 0x2000, 0x31FC, 0xBEEF, 0x2002, 0x2038, 0x2000, 0x21C0, 0x2010, STOP }); b.go();      // move.w #$BEEF,$2002.w
    CHECK(b.rl(0x2000) == 0x0102BEEF && b.rl(0x2010) == 0x0102BEEF && b.reads(0x2000, 0x2004) == 1, "%08X %08X", b.rl(0x2000), b.rl(0x2010));
}
static void write_misses_allocate_only_aligned_longs_and_only_with_wa() {
    for (int wa = 0; wa < 2; wa++) {
        Board b; b.put(0x1000, { CACR((uint16_t)(wa ? 0x2100 : 0x100)), 0x203C, 0x1111, 0x2222, 0x21C0, 0x2000, 0x2238, 0x2000, 0x31C0, 0x2020, 0x3238, 0x2020, STOP }); b.go();
        CHECK(b.reads(0x2000, 0x2004) == (wa ? 0 : 1), "WA=%d: long read %d times", wa, b.reads(0x2000, 0x2004));
        CHECK(b.reads(0x2020, 0x2024) == 1, "WA=%d: word read %d times", wa, b.reads(0x2020, 0x2024));
    }
}
static void half_of_a_misaligned_long_is_not_taken_for_a_whole_one() {
    Board b; b.put(0x1000, { 0x243C, 0x1122, 0x3344, CACR(0x2100), 0x21C2, 0x2002, 0x2238, 0x2002, 0x21C1, 0x3000, STOP }); b.go();      // move.l d2,$2002 ; move.l $2002,d1
    CHECK(b.rl(0x3000) == 0x11223344, "%08X", b.rl(0x3000));
}
static void write_allocation_ignores_cache_inhibit_in() {
    Board b; b.areas = { { 0x2000, 0x2100, 4, 0, true, false } }; b.put(0x1000, { CACR(0x2100), 0x21C0, 0x2000, 0x2238, 0x2000, STOP }); b.go();
    CHECK(b.reads(0x2000, 0x2004) == 0, "%d reads: the entry must exist although /CIIN was low", b.reads(0x2000, 0x2004));
}
static void frozen_data_cache_takes_no_new_entries_but_updates_old_ones() {
    Board b; b.l(0x2000, 7); b.l(0x2020, 8);
    b.put(0x1000, { CACR(0x100), 0x2238, 0x2000, CACR(0x300), 0x2238, 0x2020, 0x2238, 0x2020, 0x7255, 0x21C1, 0x2000, 0x2438, 0x2000, 0x21C2, 0x2040, STOP }); b.go();
    CHECK(b.reads(0x2020, 0x2024) == 2 && b.reads(0x2000, 0x2004) == 1 && b.rl(0x2040) == 0x55, "%d %d %08X", b.reads(0x2020, 0x2024), b.reads(0x2000, 0x2004), b.rl(0x2040));
}
static void bus_error_beside_the_operand_only_spoils_the_entry() {
    Board b; b.areas = { { 0x2000, 0x2002, 2, 0, false, true }, { 0x2002, 0x2004, 2, 0, false, false } }; b.w(0x2002, 0x1234);
    b.put(0x1000, { CACR(0x100), 0x3038, 0x2002, 0x3038, 0x2002, 0x31C0, 0x2010, STOP }); b.go();
    CHECK(b.hits(2) == 0 && (b.rl(0x2010) >> 16) == 0x1234 && b.reads(0x2002, 0x2004) == 2, "%d exceptions, %08X, %d reads", b.hits(2), b.rl(0x2010), b.reads(0x2002, 0x2004));
}
static void clear_entry_uses_the_cache_address_register() {
    Board b; b.put(0x1000, { CACR(0x100), 0x2238, 0x2000, 0x2238, 0x2004, 0x203C, 0x0000, 0x2004, 0x4E7B, 0x0802, CACR(0x500), 0x2238, 0x2000, 0x2238, 0x2004, STOP }); b.go();
    CHECK(b.reads(0x2000, 0x2004) == 1 && b.reads(0x2004, 0x2008) == 2, "%d %d", b.reads(0x2000, 0x2004), b.reads(0x2004, 0x2008));
}

// ------------------------------------------------------------------------------------------------- read-modify-write, CPU space
static void tas_holds_rmc_over_both_cycles_and_reads_past_the_cache() {
    Board b; b.l(0x2000, 0x01020304); b.put(0x1000, { CACR(0x100), 0x2038, 0x2000, 0x4AF8, 0x2001, 0x2038, 0x2000, 0x21C0, 0x2010, STOP }); b.go();
    const Seen *r = b.find(0x2001), *w = b.find(0x2001, true); CHECK(r && w, "no two cycles"); if (!r || !w) return;
    CHECK(r->rmc && w->rmc && b.rmc_low_at <= r->as_low && b.rmc_high_at >= w->as_high, "/RMC"); CHECK(b.rl(0x2000) == 0x01820304 && b.rl(0x2010) == 0x01820304, "%08X", b.rl(0x2010));
}
static void cas_that_fails_does_not_write() {
    Board b; b.l(0x2000, 5); b.put(0x1000, { 0x7004, 0x7209, 0x0EF8, 0x0040, 0x2000, 0x21C0, 0x2010, 0x0EF8, 0x0040, 0x2000, STOP }); b.go();       // cas.l d0,d1,$2000.w twice
    CHECK(b.reads(0x2000, 0x2004, true) == 1 && b.rl(0x2010) == 5 && b.rl(0x2000) == 9, "%d writes, %u, %u", b.reads(0x2000, 0x2004, true), b.rl(0x2010), b.rl(0x2000));
    const Seen *r = b.find(0x2000); CHECK(r && r->rmc, "/RMC");
}
static void interrupt(int vector, int port, int want) {
    Board b; b.vector = vector; b.vector_port = port; b.put(0x1000, { 0x46FC, 0x2000, 0x60FE }); b.start(); for (int i = 0; i < 10; i++) b.cpu->run();
    b.ipl = 3; for (int i = 0; i < 40 && !Board::stopped(); i++) b.cpu->run();
    const Seen *k = nullptr; for (auto &c : b.log) if (c.fc == 7) k = &c;
    CHECK(k && k->a == 0xFFFFFFF7 && k->siz == 1 && !k->wr, "acknowledge at %08X", k ? k->a : 0); CHECK(b.hits(want) == 1, "vector %d not taken", want);
}
static void interrupt_with_autovector()          { interrupt(-1, 1, 27); }
static void interrupt_vector_from_an_8_bit_port()  { interrupt(0x41, 1, 0x41); }
static void interrupt_vector_from_a_16_bit_port()  { interrupt(0x42, 2, 0x42); }
static void interrupt_vector_from_a_32_bit_port()  { interrupt(0x43, 4, 0x43); }
static void interrupt_nobody_answers_is_spurious() { interrupt(-2, 1, 24); }
static void interrupt_at_the_mask_level_waits() {
    Board b; b.put(0x1000, { 0x46FC, 0x2300, 0x60FE }); b.start(); b.ipl = 3; for (int i = 0; i < 40; i++) b.cpu->run();
    CHECK(b.hits(27) == 0 && b.cpu->out.ipend_n, "taken although masked");
}
static void breakpoint_asks_the_board_first() {
    Board b; b.put(0x1000, { 0x484B }); b.go();                                                         // bkpt #3
    const Seen *k = nullptr; for (auto &c : b.log) if (c.fc == 7) k = &c; CHECK(k && k->a == 0x0C && k->siz == 2, "cycle at %08X", k ? k->a : 0); CHECK(b.hits(4) == 1, "illegal instruction");
}
static void missing_coprocessor_is_an_f_line_trap() {
    Board b; b.put(0x1000, { 0xF200, 0x0000 }); b.go();                                                 // fmove.x fp0,fp0
    const Seen *k = nullptr; for (auto &c : b.log) if (c.fc == 7) k = &c;
    CHECK(k && (k->a & 0xFFFF0000) == 0x00020000 && (k->a >> 13 & 7) == 1 && k->wr && (k->a & 31) == 0x0A, "coprocessor cycle at %08X", k ? k->a : 0); CHECK(b.hits(11) == 1, "F-line");
}
static void reset_instruction_pulls_the_line_for_512_clocks() {
    Board b; b.put(0x1000, { 0x4E70, STOP }); b.go(); CHECK(b.reset_low_steps == 512 * 8, "%llu clocks", (unsigned long long)b.reset_low_steps / 8); CHECK(!b.cpu->in_reset && Board::stopped(), "it reset itself");
}

// ---------------------------------------------------------------------------------------------------------- exceptions
static void bus_error_on_data_is_an_exception_with_the_address_in_the_frame() {
    Board b; b.areas = { { 0x2000, 0x2100, 4, 0, false, true } }; b.put(0x1000, { 0x2038, 0x2044, STOP }); b.go();
    CHECK(b.hits(2) == 1, "%d exceptions", b.hits(2)); bool there = false; for (uint32_t a = 0x7F00; a < 0x8000; a += 2) there |= b.rl(a) == 0x2044; CHECK(there, "no fault address on the stack");
}
static void bus_error_while_stacking_a_bus_error_halts() {
    Board b; b.areas = { { 0x2000, 0x2100, 4, 0, false, true }, { 0x7F00, 0x8000, 4, 0, false, true } }; b.put(0x1000, { 0x2038, 0x2044, STOP }); b.go();
    CHECK(b.cpu->halted && !b.cpu->out.status_n, "it goes on"); const size_t n = b.log.size(); for (int i = 0; i < 50; i++) b.cpu->run(); CHECK(b.log.size() == n, "bus cycles after the halt");
}

// ------------------------------------------------------------------------------------------------------ address translation
// One table of short descriptors, 4 KB pages, 1 MB mapped one to one from table $10000 (TIA 10 bits -> $11000 with TIB 10 bits)
static void tables(Board &b) {
    for (int i = 0; i < 1024; i++) b.l(0x10000 + 4 * i, 0);
    b.l(0x10000, 0x11000 | 2);
    for (int i = 0; i < 1024; i++) b.l(0x11000 + 4 * i, i < 256 ? (uint32_t)i << 12 | 1 : 0);
    b.l(0x3000, 0x80000002); b.l(0x3004, 0x00010000); b.l(0x3008, 0x80C0AA00);                       // CRP, TC: enable, 4 KB, TIA=TIB=10
}
#define MMU_ON 0x4DF8, 0x3000, 0xF016, 0x4C00, 0xF038, 0x4000, 0x3008                                /* lea $3000.w,a6 ; pmove (a6),crp ; pmove $3008.w,tc */
static void table_search_is_one_locked_sequence_in_supervisor_data_space() {
    Board b; tables(b); b.put(0x1000, { MMU_ON, 0x2038, 0x2000, STOP }); b.go();
    int n = 0; for (auto &c : b.log) if (c.a >= 0x10000 && c.a < 0x12000) { n++; CHECK(c.rmc && c.fc == 5 && c.siz == 0, "%08X rmc %d fc %d", c.a, c.rmc, c.fc); }
    CHECK(n >= 4 && Board::stopped() && b.hits(2) == 0, "%d table cycles", n); CHECK(b.rl(0x11008) & 8, "used bit of page 2");
}
static void second_access_to_a_page_needs_no_search() {
    Board b; tables(b); b.put(0x1000, { MMU_ON, 0x2038, 0x2000, 0x2038, 0x2100, 0x2038, 0x2200, STOP }); b.go();
    CHECK(b.reads(0x11008, 0x1100C) == 1, "%d searches", b.reads(0x11008, 0x1100C));
}
static void first_write_to_a_page_sets_its_modified_bit() {
    Board b; tables(b); b.put(0x1000, { MMU_ON, 0x2038, 0x2000, 0x21C0, 0x2000, 0x21C0, 0x2004, STOP }); b.go();
    CHECK((b.rl(0x11008) & 0x18) == 0x18 && b.reads(0x11008, 0x1100C) == 2, "descriptor %08X, %d searches", b.rl(0x11008), b.reads(0x11008, 0x1100C));
}
static void translation_cache_holds_22_pages() {
    // Touch pages $20..$20+n-1 twice: with 20 data pages everything fits, with 30 it does not
    for (int n : { 18, 30 }) {
        Board b; tables(b);
        b.put(0x1000, { MMU_ON, 0x7001, 0x41F9, 0x0002, 0x0000, 0x323C, (uint16_t)(n - 1), 0x2410, 0x41E8, 0x1000, 0x51C9, 0xFFF8, 0x51C8, 0xFFEA, STOP }); b.go();
        const int s = b.reads(0x11080, 0x11080 + 4 * n); CHECK(n == 18 ? s == n : s > n + 10, "%d pages: %d searches", n, s);
    }
}
static void missing_page_is_a_bus_error_without_a_bus_cycle() {
    Board b; tables(b); b.l(0x11008, 0); b.put(0x1000, { MMU_ON, 0x2038, 0x2044, STOP }); b.go();
    CHECK(b.hits(2) == 1 && b.reads(0x2000, 0x3000) == 0, "%d exceptions, %d reads", b.hits(2), b.reads(0x2000, 0x3000));
}
static void prefetch_into_a_missing_page_is_harmless() {
    Board b; tables(b); b.l(0x1100C, 0); b.l(0x3000 + 0x30, 0);                                      // page 3 goes away once the MMU registers are loaded from it
    b.put(0x1000, { MMU_ON, 0x4EF8, 0x2FFC }); b.put(0x2FFC, { 0x60FE, 0x4E71 }); b.go(60);
    CHECK(b.hits(2) == 0 && b.cpu->instructions > 40, "%d exceptions", b.hits(2));
}
static void cache_inhibited_page_shows_on_ciout_and_is_not_cached() {
    Board b; tables(b); b.l(0x11008, 0x2000 | 0x41); b.put(0x1000, { CACR(0x100), MMU_ON, 0x2038, 0x2000, 0x2038, 0x2000, STOP }); b.go();
    const Seen *c = b.find(0x2000); CHECK(c && c->ciout && b.reads(0x2000, 0x2004) == 2, "%d reads", b.reads(0x2000, 0x2004)); const Seen *o = b.find(0x1010); CHECK(o && !o->ciout, "/CIOUT on another page");
}
static void transparent_translation_can_inhibit_the_cache_without_the_mmu() {
    Board b; b.l(0x3000, 0x00008543); b.put(0x1000, { CACR(0x100), 0xF038, 0x0800, 0x3000, 0x2038, 0x2000, 0x2038, 0x2000, STOP }); b.go();    // tt0: $00xxxxxx, CI, R and W, FC 4..7
    CHECK(b.reads(0x2000, 0x2004) == 2, "%d reads", b.reads(0x2000, 0x2004));
}
static void second_transparent_register_counts_when_the_first_one_matches_too() {
    Board b; b.l(0x3000, 0x00008143); b.l(0x3004, 0x00008643);                                                  // tt0 without CI, tt1 for reads only and with CI
    b.put(0x1000, { CACR(0x100), 0xF038, 0x0800, 0x3000, 0xF038, 0x0C00, 0x3004, 0x2038, 0x2000, 0x2038, 0x2000, STOP }); b.go();
    CHECK(b.reads(0x2000, 0x2004) == 2, "%d reads", b.reads(0x2000, 0x2004));
}

// --------------------------------------------------------------------------------------------------- the same at every speed
static void sums(uint32_t out[4], Mc68030::Timing tm) {
    Board b(tm); b.areas = { { 0x2000, 0x2100, 2, 3, true, false } }; for (int i = 0; i < 64; i++) b.l(0x2000 + 4 * i, 0x01010101u * i);
    b.put(0x1000, { CACR(0x2101), 0x41F8, 0x2000, 0x43F8, 0x2400, 0x323C, 0x003F, 0x7400, 0xD498, 0x22C2, 0x51C9, 0xFFFA, STOP }); b.go();       // running sum into $2400..
    out[0] = b.rl(0x2400); out[1] = b.rl(0x24FC); out[2] = (uint32_t)b.cpu->complaints.size(); out[3] = Board::stopped();
}
static void every_corner_of_the_data_sheet_gives_the_same_result() {
    uint32_t a[4], c[4], d[4]; sums(a, Mc68030::FAST); sums(c, Mc68030::SLOW); sums(d, Mc68030::SKEWED);
    CHECK(a[1] == 0x01010101u * 2016u && a[3], "sum %08X", a[1]); CHECK(!memcmp(a, c, sizeof a) && !memcmp(a, d, sizeof a), "corners differ: %08X %08X, complaints %u %u %u", c[1], d[1], a[2], c[2], d[2]);
}

// ------------------------------------------------------------------------------------------------- what the test bench needs
static void time_can_pass_between_two_instructions() {
    Board b; b.put(0x1000, { 0x7200, 0x7400, 0x323C, 0x0063, 0x5282, 0xD481, 0x21C2, 0x2000, 0x51C9, 0xFFF6, STOP });      // moveq #0,d1 ; moveq #0,d2 ; move.w #99,d1 ; loop: addq.l #1,d2 ; add.l d1,d2 ; move.l d2,$2000.w ; dbra d1,loop
    b.start(); uint32_t odd = 1;
    for (int n = 0; n < 2000 && !Board::stopped(); n++) { b.cpu->run(); const uint64_t t = b.t; b.cpu->pause(odd % 23); CHECK(b.t - t == odd % 23, "%d steps", (int)(b.t - t)); odd = odd * 7 + 3; }
    CHECK(Board::stopped() && b.rl(0x2000) == 100 + 4950, "sum %u", b.rl(0x2000));
    for (auto &c : b.log) if (c.a) CHECK(c.addr_at % 8 == 1 && c.as_low % 8 == 5, "a cycle starts beside the clock: address %d, /AS %d", (int)(c.addr_at % 8), (int)(c.as_low % 8));
    CHECK(b.cpu->complaints.empty(), "%s", b.cpu->complaints.empty() ? "" : b.cpu->complaints[0].c_str());
}
static void reset_is_seen_while_no_instruction_runs() {
    Board b; b.put(0x1000, { 0x60FE }); b.go(20);
    b.rst_n = false; b.cpu->pause(200); CHECK(b.cpu->in_reset && b.cpu->out.off, "/RESET passed unseen");
    b.rst_n = true; b.cpu->pause(200); const size_t n = b.log.size(); b.go(20);
    CHECK(b.log.size() > n && b.log[n].a == 0, "it does not start at the vectors");
}
static void the_test_bench_can_use_the_bus_between_two_instructions() {
    Board b; b.areas = { { 0x2000, 0x2100, 1, 2, false, false }, { 0x2100, 0x2200, 2, 2, false, false }, { 0x2300, 0x2400, 4, 0, false, true } };
    b.put(0x1000, { 0x203C, 0x1234, 0x5678, STOP }); b.go();
    for (uint32_t base : { 0x2000u, 0x2100u, 0x2200u }) for (int off = 0; off < 4; off++) for (int size : { 1, 2, 4 }) {
        const uint32_t v = 0xC1D2E3F4u >> (32 - 8 * size); b.l(base, 0); b.l(base + 4, 0);
        b.cpu->bench(base + (uint32_t)off, size, 5, true, v); CHECK(!b.cpu->bench_failed, "write failed");
        CHECK(b.cpu->bench(base + (uint32_t)off, size, 5) == v, "%d bytes at %X", size, base + (uint32_t)off);
        uint32_t m = 0; for (int i = 0; i < size; i++) m = m << 8 | b.mem[base + (uint32_t)(off + i)];
        CHECK(m == v, "%d bytes at %X: memory has %X", size, base + (uint32_t)off, m);
    }
    b.cpu->bench(0x2300, 4, 5); CHECK(b.cpu->bench_failed && b.hits(2) == 0, "/BERR not reported, or taken as an exception");
    b.cpu->bench(0x2200, 4, 5); CHECK(!b.cpu->bench_failed && Board::stopped() && b.cpu->complaints.empty(), "it did not recover");
}
static void the_test_bench_can_lock_the_bus_and_acknowledge_an_interrupt() {
    Board b; b.put(0x1000, { STOP }); b.go(); b.mem[0x2003] = 0x05; const size_t n = b.log.size();
    CHECK(b.cpu->bench_tas(0x2003, 5) == 0x05 && !b.cpu->bench_failed && b.mem[0x2003] == 0x85, "memory has %02X", b.mem[0x2003]);
    b.cpu->pause(8); CHECK(b.log.size() == n + 2 && b.rmc_high_at > b.rmc_low_at && b.rmc_low_at && b.cpu->out.rmc_n, "/RMC is not low for just these two cycles");
    b.vector = -1;   CHECK(b.cpu->bench_iack(6) == -1 && !b.cpu->bench_failed, "autovector");
    b.vector = 0x44; CHECK(b.cpu->bench_iack(6) == 0x44 && !b.cpu->bench_failed, "vector 44");
    b.vector = -2;   b.cpu->bench_iack(6); CHECK(b.cpu->bench_failed && Board::stopped(), "/BERR not reported, or taken as an exception");
}
static void the_test_bench_can_start_a_program_somewhere_else() {
    Board b; b.put(0x1000, { STOP }); b.put(0x1800, { 0x7055, 0x21C0, 0x2000, STOP }); b.go();                      // moveq #$55,d0 ; move.l d0,$2000.w
    b.cpu->jump(0x1800); CHECK(!Board::stopped(), "still stopped");
    for (int n = 0; n < 50 && !Board::stopped(); n++) b.cpu->run();
    CHECK(b.rl(0x2000) == 0x55 && Board::stopped(), "it did not run");
}
static void a_long_halt_gives_the_simulation_back() {
    Board b; b.put(0x1000, { 0x60FE }); b.go(20); b.halt_n = false;
    for (int n = 0; n < 10 && !b.cpu->held; n++) b.cpu->run();
    CHECK(b.cpu->held && !b.cpu->halted, "not reported"); const size_t n = b.log.size(); const uint64_t t = b.t;
    for (int i = 0; i < 100; i++) b.cpu->run();
    CHECK(b.log.size() == n && b.t >= t + 800, "bus not quiet, or time stands still");
    b.rst_n = false; for (int i = 0; i < 20; i++) b.cpu->run(); b.halt_n = true; b.go(20);
    CHECK(!b.cpu->held && b.log.size() > n && b.log[n].a == 0 && b.cpu->complaints.empty(), "/RESET does not free it");
}
static void going_on_after_a_long_halt_is_not_possible_and_says_so() {
    Board b; b.put(0x1000, { 0x60FE }); b.go(20); b.halt_n = false; for (int n = 0; n < 10; n++) b.cpu->run();
    b.halt_n = true; for (int n = 0; n < 10; n++) b.cpu->run();
    CHECK(!b.cpu->complaints.empty(), "nobody complains");
}

int main(int argc, char **argv) {
    static const TestCase all[] = {
        T(reset_reads_two_vectors_in_supervisor_program_space), T(nothing_on_the_bus_during_reset), T(reset_pin_stops_a_running_program_and_starts_it_again), T(bus_error_on_the_first_vector_halts),
        T(read_cycle_takes_three_clocks_with_strobes_half_a_clock_after_the_address), T(write_cycle_drives_data_before_ds_and_after_it), T(wait_states_come_in_whole_clocks), T(next_cycle_does_not_wait_until_the_last_answer_is_gone),
        T(sixteen_and_eight_bit_ports_get_more_cycles), T(misaligned_operands_are_split_at_long_words), T(function_codes_tell_user_from_supervisor_and_program_from_data), T(moves_shows_the_function_code_register),
        T(retry_runs_the_same_cycle_again), T(bus_request_gets_the_bus_after_the_running_cycle), T(halt_pin_keeps_the_bus_quiet_between_cycles),
        T(prefetch_reads_aligned_long_words_ahead), T(bus_error_on_an_unused_prefetch_is_forgotten), T(bus_error_on_a_used_prefetch_is_taken), T(code_changed_behind_the_pipe_still_runs_the_old_word),
        T(instruction_cache_keeps_a_loop_off_the_bus), T(clearing_the_instruction_cache_brings_new_code_in), T(data_cache_reads_memory_once_and_fills_the_whole_long_word), T(data_cache_fill_from_a_narrow_port_wraps_around),
        T(cache_inhibit_in_keeps_data_out_of_the_cache), T(data_written_by_someone_else_stays_unseen), T(the_test_bench_hears_of_stale_data_out_of_either_cache), T(writes_go_through_to_memory_and_into_a_matching_entry), T(write_misses_allocate_only_aligned_longs_and_only_with_wa), T(half_of_a_misaligned_long_is_not_taken_for_a_whole_one),
        T(write_allocation_ignores_cache_inhibit_in), T(frozen_data_cache_takes_no_new_entries_but_updates_old_ones), T(bus_error_beside_the_operand_only_spoils_the_entry), T(clear_entry_uses_the_cache_address_register),
        T(tas_holds_rmc_over_both_cycles_and_reads_past_the_cache), T(cas_that_fails_does_not_write), T(interrupt_with_autovector), T(interrupt_vector_from_an_8_bit_port), T(interrupt_vector_from_a_16_bit_port),
        T(interrupt_vector_from_a_32_bit_port), T(interrupt_nobody_answers_is_spurious), T(interrupt_at_the_mask_level_waits), T(breakpoint_asks_the_board_first), T(missing_coprocessor_is_an_f_line_trap),
        T(reset_instruction_pulls_the_line_for_512_clocks), T(bus_error_on_data_is_an_exception_with_the_address_in_the_frame), T(bus_error_while_stacking_a_bus_error_halts),
        T(table_search_is_one_locked_sequence_in_supervisor_data_space), T(second_access_to_a_page_needs_no_search), T(first_write_to_a_page_sets_its_modified_bit), T(translation_cache_holds_22_pages),
        T(missing_page_is_a_bus_error_without_a_bus_cycle), T(prefetch_into_a_missing_page_is_harmless), T(cache_inhibited_page_shows_on_ciout_and_is_not_cached), T(transparent_translation_can_inhibit_the_cache_without_the_mmu), T(second_transparent_register_counts_when_the_first_one_matches_too),
        T(every_corner_of_the_data_sheet_gives_the_same_result),
        T(time_can_pass_between_two_instructions), T(reset_is_seen_while_no_instruction_runs), T(the_test_bench_can_use_the_bus_between_two_instructions),
        T(the_test_bench_can_lock_the_bus_and_acknowledge_an_interrupt), T(the_test_bench_can_start_a_program_somewhere_else), T(a_long_halt_gives_the_simulation_back), T(going_on_after_a_long_halt_is_not_possible_and_says_so),
    };
    return run_all(all, argc, argv);
}
