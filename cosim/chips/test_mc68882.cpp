// The virtual MC68882 beside the virtual MC68030: the dialogs of both chips as their manuals describe them.
#include "test_board.h"
#include <cmath>

struct Pair : Board {
    explicit Pair(Mc68030::Timing c = Mc68030::FAST, Mc68882::Timing f = Mc68882::FAST) : Board(c) { fpu.reset(new Mc68882(f)); }
    // the dialog as text: W0A=4000 is a write of $4000 to register $0A, m2000 / M2000 a read / write of memory
    std::string dialog(uint32_t mem_lo = 0x2000, uint32_t mem_hi = 0x4000) const {
        std::string s; char b[40];
        for (auto &c : log) {
            if (c.fc == 7 && (c.a >> 16 & 15) == 2) std::snprintf(b, sizeof b, c.port == 4 ? "%c%02X=%08X " : "%c%02X=%04X ", c.wr ? 'W' : 'R', c.a & 31, c.port == 4 ? c.d : c.d >> 16);
            else if (c.fc != 7 && !(c.fc & 2) && c.a >= mem_lo && c.a < mem_hi) std::snprintf(b, sizeof b, "%c%04X ", c.wr ? 'M' : 'm', c.a);
            else continue;
            s += b;
        }
        return s;
    }
    void fine(int line) { if (both_drive || !cpu->complaints.empty() || !fpu->complaints.empty()) { test_ok = false; std::printf("    line %d: %d times two drivers, %zu + %zu complaints: %s\n", line, both_drive, cpu->complaints.size(), fpu->complaints.size(), !cpu->complaints.empty() ? cpu->complaints[0].c_str() : !fpu->complaints.empty() ? fpu->complaints[0].c_str() : ""); } }
    double dbl(uint32_t a) const { uint64_t v = (uint64_t)rl(a) << 32 | rl(a + 4); double d; std::memcpy(&d, &v, 8); return d; }
    void   dbl(uint32_t a, double d) { uint64_t v; std::memcpy(&v, &d, 8); l(a, v >> 32); l(a + 4, (uint32_t)v); }
};
#define FINE b.fine(__LINE__)
#define SFC7 0x7E07, 0x4E7B, 0x7000, 0x4E7B, 0x7001             /* moveq #7,d7 ; movec d7,sfc ; movec d7,dfc */
#define IS(got, want) do { const std::string g_ = (got); if (g_ != (want)) { test_ok = false; std::printf("    line %d: %s\n         not: %s\n", __LINE__, g_.c_str(), want); } } while (0)

// ----------------------------------------------------------------------------------------------- registers and bus cycles
static void idle_chip_says_so_through_a_16_bit_port() {
    Pair b; b.put(0x1000, { SFC7, 0x0E79, 0x0000, 0x0002, 0x2000, 0x31C0, 0x2000, STOP }); b.go();                  // moves.w $22000,d0 ; move.w d0,$2000
    CHECK(b.mem[0x2000] == 0x08 && b.mem[0x2001] == 0x02, "%08X", b.rl(0x2000)); IS(b.dialog(0, 0), "R00=0802 "); FINE;
}
static void registers_that_can_only_be_written_read_as_ones() {
    Pair b; b.put(0x1000, { SFC7, 0x0E79, 0x0000, 0x0002, 0x200A, 0x31C0, 0x2000, 0x0EB9, 0x1000, 0x0002, 0x2018, 0x21C1, 0x2004, STOP }); b.go();
    CHECK(b.rl(0x2000) >> 16 == 0xFFFF && b.rl(0x2004) == 0xFFFFFFFF, "%08X %08X", b.rl(0x2000), b.rl(0x2004)); FINE;
}
static void synchronous_reads_take_longer_than_the_rest() {
    Pair b; b.put(0x1000, { 0xF238, 0x4000, 0x2000, STOP }); b.l(0x2000, 5); b.go();                              // fmove.l $2000.w,fp0
    const Seen *rd = nullptr, *wr = nullptr; for (auto &c : b.log) if (c.fc == 7) { if (c.wr && !wr) wr = &c; if (!c.wr && !rd) rd = &c; }
    CHECK(rd && wr, "no dialog"); if (!rd || !wr) return;
    CHECK(wr->as_high - wr->as_low == 16, "write %d steps", (int)(wr->as_high - wr->as_low)); CHECK(rd->as_high - rd->as_low >= 32, "read %d steps", (int)(rd->as_high - rd->as_low));
}
static void chip_leaves_the_bus_alone_when_it_is_not_meant() {
    Pair b; b.put(0x1000, { 0x2038, 0x2000, 0x21C0, 0x2004, 0xF500, STOP }); b.go();                                // memory, then another coprocessor's number
    CHECK(b.fpu->count.answers == 0 && b.hits(11) == 1, "%llu answers, %d F-line traps", (unsigned long long)b.fpu->count.answers, b.hits(11)); FINE;
}

// ------------------------------------------------------------------------------------------------------ general instructions
static void register_to_register_needs_two_cycles() {
    Pair b; b.put(0x1000, { 0xF200, 0x00A2, STOP }); b.go(); IS(b.dialog(), "W0A=00A2 R00=0900 "); FINE;           // fadd.x fp0,fp1
}
static void integer_operand_comes_from_memory_with_a_last_look_at_the_response() {
    Pair b; b.l(0x2000, 5); b.put(0x1000, { 0xF238, 0x4000, 0x2000, STOP }); b.go();                               // fmove.l $2000.w,fp0
    IS(b.dialog(), "W0A=4000 R00=9504 m2000 W10=00000005 R00=0900 "); FINE;
}
static void real_operand_needs_no_last_look() {
    Pair b; b.dbl(0x2000, 1.5); b.put(0x1000, { 0xF238, 0x5400, 0x2000, STOP }); b.go();                            // fmove.d $2000.w,fp0
    IS(b.dialog(), "W0A=5400 R00=1608 m2000 W10=3FF80000 m2004 W10=00000000 "); FINE;
}
static void result_is_converted_before_it_is_handed_over() {
    Pair b; b.put(0x1000, { 0xF23C, 0x4000, 0x0000, 0x0023, 0xF238, 0x6000, 0x2000, STOP }); b.go();                 // fmove.l #35,fp0 ; fmove.l fp0,$2000.w
    CHECK(b.rl(0x2000) == 35, "%08X", b.rl(0x2000));
    const std::string d = b.dialog(); const size_t i = d.find("W0A=6000 R00=8900 "); CHECK(i != std::string::npos, "%s", d.c_str());
    CHECK(d.find("R00=B104 R10=00000023 M2000 R00=0802 ") != std::string::npos, "%s", d.c_str()); FINE;
}
static void every_size_goes_both_ways() {
    Pair b; b.l(0x2000, 0xFEDCBA98);
    b.put(0x1000, { 0xF238, 0x5800, 0x2000, 0xF238, 0x6000, 0x2010,                                                // fmove.b $2000,fp0 -> long
                    0xF238, 0x5000, 0x2000, 0xF238, 0x6000, 0x2014,                                                // fmove.w $2000,fp0 -> long
                    0xF238, 0x7000, 0x2018, 0xF238, 0x7800, 0x201C,                                                // fmove.w fp0,$2018 ; fmove.b fp0,$201C
                    0xF23C, 0x4000, 0x0000, 0x0003, 0xF238, 0x6400, 0x2020, 0xF238, 0x7400, 0x2024, 0xF238, 0x6800, 0x202C, 0xF238, 0x6C05, 0x2038,   // 3 as single, double, extended, packed
                    0xF238, 0x4C80, 0x2038, 0xF238, 0x6080, 0x2044, STOP }); b.go();                                // packed back into fp1
    CHECK(b.rl(0x2010) == 0xFFFFFFFE && b.rl(0x2014) == 0xFFFFFEDC, "%08X %08X", b.rl(0x2010), b.rl(0x2014));
    CHECK(b.rl(0x2018) >> 16 == 0xFEDC && b.mem[0x201C] == 0x80, "%08X %02X", b.rl(0x2018), b.mem[0x201C]);          // -292 does not fit into a byte
    CHECK(b.rl(0x2020) == 0x40400000 && b.dbl(0x2024) == 3.0 && b.rl(0x202C) == 0x40000000 && b.rl(0x2030) == 0xC0000000, "%08X %g %08X", b.rl(0x2020), b.dbl(0x2024), b.rl(0x202C));
    CHECK(b.rl(0x2044) == 3, "packed: %08X %08X %08X -> %d", b.rl(0x2038), b.rl(0x203C), b.rl(0x2040), (int)b.rl(0x2044)); FINE;
}
static void operands_in_data_registers_and_in_the_instruction() {
    Pair b; b.put(0x1000, { 0x70F9, 0xF200, 0x5800, 0xF201, 0x6000, 0x21C1, 0x2000,                                  // moveq #-7,d0 ; fmove.b d0,fp0 ; fmove.l fp0,d1
                            0xF23C, 0x5422, 0x3FF8, 0x0000, 0x0000, 0x0000, 0xF238, 0x7400, 0x2008,                 // fadd.d #1.5,fp0 ; fmove.d fp0,$2008
                            0x243C, 0x1122, 0x3344, 0xF202, 0x7800, 0x21C2, 0x2010, STOP }); b.go();                                // fmove.b fp0,d2 keeps the upper bytes
    CHECK((int)b.rl(0x2000) == -7 && b.dbl(0x2008) == -5.5, "%d %g", (int)b.rl(0x2000), b.dbl(0x2008)); CHECK(b.rl(0x2010) == 0x112233FA, "%08X", b.rl(0x2010)); FINE;
}
static void address_registers_move_by_the_length_of_the_operand() {
    Pair b; b.put(0x1000, { 0x41F8, 0x2100, 0xF23C, 0x4000, 0x0000, 0x0009, 0xF220, 0x6800, 0x21C8, 0x2000,          // lea $2100,a0 ; fmove.x fp0,-(a0) ; a0 -> $2000
                            0xF218, 0x4880, 0x21C8, 0x2004, 0xF238, 0x6080, 0x2008,                                // fmove.x (a0)+,fp1 ; a0 -> $2004 ; fp1 -> $2008
                            0x4FF8, 0x3000, 0xF227, 0x7800, 0x21CF, 0x200C, STOP }); b.go();                         // fmove.b fp0,-(a7) keeps a7 even
    CHECK(b.rl(0x2000) == 0x20F4 && b.rl(0x2004) == 0x2100 && b.rl(0x2008) == 9 && b.rl(0x200C) == 0x2FFE, "%08X %08X %d %08X", b.rl(0x2000), b.rl(0x2004), (int)b.rl(0x2008), b.rl(0x200C)); FINE;
}
static void addressing_modes_find_their_extension_words() {
    Pair b; b.l(0x2008, 11); b.l(0x2030, 13); b.put(0x1000, { 0x41F8, 0x2000, 0x7204, 0xF228, 0x4000, 0x0008,          // fmove.l 8(a0),fp0
                            0xF230, 0x4022, 0x1C20, 0xF23A, 0x4022, 0x000C, 0xF238, 0x6000, 0x2010, STOP, 0x4E71, 0x4E71, 0, 0 });   // fadd.l $20(a0,d1.l*4),fp0 ; fadd.l (d16,pc),fp0
    b.l(0x1022, 100); b.go(); CHECK(b.rl(0x2010) == 11 + 13 + 100, "%d", (int)b.rl(0x2010)); FINE;
}
static void control_registers_alone_and_together() {
    Pair b; b.put(0x1000, { 0x41F8, 0x2100, 0xF23C, 0x9000, 0x0000, 0x0010, 0xF23C, 0x8800, 0x0400, 0x0000,          // fmove.l #$10,fpcr ; fmove.l #$4000000,fpsr
                            0xF220, 0xB800, 0xF238, 0xB000, 0x2000, 0xF210, 0x9000, STOP }); b.go();                 // fmovem.l fpcr/fpsr,-(a0) ; fmove.l fpcr,$2000
    CHECK(b.rl(0x20F8) == 0x10 && b.rl(0x20FC) == 0x04000000 && b.rl(0x2000) == 0x10, "%08X %08X %08X", b.rl(0x20F8), b.rl(0x20FC), b.rl(0x2000));
    CHECK(b.dialog().find("W0A=B800 R00=B208 R10=00000010 M20F8 R10=04000000 M20FC R00=0802 ") != std::string::npos, "%s", b.dialog().c_str()); FINE;
}
static void register_lists_go_down_and_up_again() {
    Pair b; b.put(0x1000, { 0x41F8, 0x2100, 0xF23C, 0x4000, 0, 1, 0xF23C, 0x4080, 0, 2, 0xF23C, 0x4380, 0, 7, 0xF220, 0xE083,         // fp0=1 fp1=2 fp7=7 ; fmovem.x fp0/fp1/fp7,-(a0)
                            0x21C8, 0x2000, 0xF218, 0xD070, 0x21C8, 0x2004,                                         // fmovem.x (a0)+,fp1/fp2/fp3
                            0xF238, 0x6080, 0x2010, 0xF238, 0x6100, 0x2014, 0xF238, 0x6180, 0x2018, STOP }); b.go();
    CHECK(b.rl(0x2000) == 0x2100 - 36 && b.rl(0x2004) == 0x2100, "%08X %08X", b.rl(0x2000), b.rl(0x2004));
    CHECK(b.rl(0x2010) == 1 && b.rl(0x2014) == 2 && b.rl(0x2018) == 7, "%d %d %d", (int)b.rl(0x2010), (int)b.rl(0x2014), (int)b.rl(0x2018)); FINE;
}
static void register_list_from_a_data_register() {
    Pair b; b.put(0x1000, { 0x41F8, 0x2100, 0x7203, 0xF220, 0xE810, 0x21C8, 0x2000, STOP }); b.go();                 // moveq #3,d1 ; fmovem.x d1,-(a0)
    CHECK(b.rl(0x2000) == 0x2100 - 24, "%08X", b.rl(0x2000)); CHECK(b.dialog().find("W0A=E810 R00=8C01 W10=00000003 R00=A10C R14=03000000 ") == 0, "%s", b.dialog().c_str()); FINE;
}

static void big_numbers_are_rounded_like_small_ones() {
    Pair b; b.dbl(0x2000, 12345678901.75); b.dbl(0x2008, -2.5); b.put(0x1000, { 0xF238, 0x5401, 0x2000, 0xF238, 0x5483, 0x2000, 0xF238, 0x5503, 0x2008, 0xF238, 0x7400, 0x2010, 0xF238, 0x7480, 0x2018, 0xF238, 0x7500, 0x2020, STOP }); b.go();
    CHECK(b.dbl(0x2010) == 12345678902.0 && b.dbl(0x2018) == 12345678901.0 && b.dbl(0x2020) == -2.0, "%.17g %.17g %g", b.dbl(0x2010), b.dbl(0x2018), b.dbl(0x2020)); FINE;      // fint ; fintrz ; fintrz
}

// Digits above 9 count as what they are, and the exponent $FFF stands for infinity and NAN (user's manual, table 3-4 with its notes)
static void odd_packed_numbers_have_a_defined_value() {
    Pair b; const uint32_t in[5][3] = { { 0x0000000A, 0, 0 }, { 0x0001000F, 0xA0000000, 0 }, { 0x00F00001, 0, 0 }, { 0xFFFF0000, 0, 0 }, { 0x7FFF0000, 0x40000000, 1 } };
    for (int i = 0; i < 5; i++) for (int w = 0; w < 3; w++) b.l(0x2000 + i * 12 + w * 4, in[i][w]);
    b.put(0x1000, { 0x41F8, 0x2000, 0x43F8, 0x2100, 0x7004, 0xF218, 0x4C00, 0xF219, 0x7400, 0x51C8, 0xFFF6, STOP }); b.go();   // five times: fmove.p (a0)+,fp0 ; fmove.d fp0,(a1)+
    CHECK(b.dbl(0x2100) == 10.0 && b.dbl(0x2108) == 160.0 && b.dbl(0x2110) == 1e150, "%.17g %.17g %.17g", b.dbl(0x2100), b.dbl(0x2108), b.dbl(0x2110));
    CHECK(b.rl(0x2118) == 0xFFF00000 && b.rl(0x211C) == 0 && std::isnan(b.dbl(0x2120)), "infinity %08X %08X, NAN %08X %08X", b.rl(0x2118), b.rl(0x211C), b.rl(0x2120), b.rl(0x2124)); FINE;
}

// The k-factor: up to 0 the digits after the decimal point, from 1 to 17 the digits in all. 12345.678765 is the manual's own example
static void packed_numbers_get_the_digits_asked_for() {
    struct { double v; int k; uint32_t w[3]; } const all[] = {
        { 12345.678765, -7, { 0x00040001, 0x23456787, 0x65000000 } }, { 12345.678765, -3, { 0x00040001, 0x23456790, 0 } }, { 12345.678765, 0, { 0x00040001, 0x23460000, 0 } },
        { 12345.678765, 1, { 0x00040001, 0, 0 } }, { 12345.678765, 3, { 0x00040001, 0x23000000, 0 } }, { 12345.678765, 5, { 0x00040001, 0x23460000, 0 } },
        { 99.96, -1, { 0x00020001, 0, 0 } }, { -1e-121, -1, { 0xC1210001, 0, 0 } }, { 1e200, -5, { 0x01990009, 0x99999999, 0x99999997 } }, { 0.0, -4, { 0, 0, 0 } }, { -HUGE_VAL, 3, { 0xFFFF0000, 0, 0 } } };
    for (auto &x : all) {
        Pair b; b.dbl(0x2000, x.v); b.put(0x1000, { 0xF238, 0x5400, 0x2000, 0xF238, (uint16_t)(0x6C00 | (x.k & 0x7F)), 0x2010, STOP }); b.go();      // fmove.d $2000,fp0 ; fmove.p fp0,$2010{#k}
        CHECK(b.rl(0x2010) == x.w[0] && b.rl(0x2014) == x.w[1] && b.rl(0x2018) == x.w[2], "%g with k = %d: %08X %08X %08X", x.v, x.k, b.rl(0x2010), b.rl(0x2014), b.rl(0x2018)); FINE;
    }
}

// 4 written without its leading one: exponent of 32, fraction shifted down by three. FMOVEM keeps such a pattern, everything else sees a 4
static void numbers_without_their_leading_one_are_put_right_before_use() {
    Pair b; b.l(0x2000, 0x40040000); b.l(0x2004, 0x10000000); b.l(0x2008, 0);
    b.put(0x1000, { 0xF238, 0xD0C0, 0x2000, 0xF200, 0x0104, 0xF238, 0x7500, 0x2010, 0xF200, 0x0422, 0xF238, 0x7400, 0x2018,           // fmovem.x $2000,fp0-fp1 (fp1 = what follows) ; fsqrt fp0,fp2 -> $2010 ; fadd fp1,fp0 -> $2018
                    0xF238, 0x4984, 0x2000, 0xF238, 0x7580, 0x2020, STOP }); b.l(0x200C, 0x40040000); b.l(0x2010, 0x10000000); b.l(0x2014, 0); b.go();   // fsqrt.x $2000,fp3 -> $2020
    CHECK(b.dbl(0x2010) == 2.0 && b.dbl(0x2018) == 8.0 && b.dbl(0x2020) == 2.0, "%.17g %.17g %.17g", b.dbl(0x2010), b.dbl(0x2018), b.dbl(0x2020)); FINE;
}

// -------------------------------------------------------------------------------------------------- conditional instructions
static void branches_ask_the_chip_and_follow_its_answer() {
    Pair b; b.put(0x1000, { 0xF23C, 0x4000, 0, 0, 0xF281, 0x0006, 0x7001, 0x4E71, 0x52B8, 0x2000, 0xF28E, 0x0004, 0x52B8, 0x2004,     // fp0=0 ; fbeq over moveq ; addq $2000 ; fbne not taken ; addq $2004
                            0xF2C1, 0x0000, 0x0006, 0x4E71, 0x52B8, 0x2008, STOP }); b.l(0x2000, 0); b.l(0x2004, 0); b.l(0x2008, 0); b.go();
    CHECK(b.rl(0x2000) == 1 && b.rl(0x2004) == 1 && b.rl(0x2008) == 1, "%d %d %d", (int)b.rl(0x2000), (int)b.rl(0x2004), (int)b.rl(0x2008));
    CHECK(b.dialog(0, 0).find("W0E=0001 ") != std::string::npos && b.dialog(0, 0).find("R00=0801 ") != std::string::npos && b.dialog(0, 0).find("W0E=000E R00=0800 ") != std::string::npos, "%s", b.dialog(0, 0).c_str()); FINE;
}
static void set_decrement_and_trap_on_a_condition() {
    Pair b; b.l(0x2000, 0); b.l(0x2004, 0); b.put(0x1000, { 0xF23C, 0x4000, 0, 0, 0xF278, 0x0001, 0x2001, 0xF278, 0x000E, 0x2002, 0x41F8, 0x2003, 0xF258, 0x0001,   // fseq $2001 ; fsne $2002 ; fseq (a0)+
                            0x7203, 0x52B8, 0x2004, 0xF249, 0x000E, 0xFFF8, 0x21C8, 0x2008, 0xF27A, 0x000E, 0x1234, 0xF27A, 0x000F, 0x1234, STOP }); b.go();      // fdbne d1 loops 4 times ; ftrapne.w no ; ftrapt.w yes
    CHECK(b.rl(0x2000) == 0x00FF00FF && b.rl(0x2004) == 4 && b.rl(0x2008) == 0x2004, "%08X %d %08X", b.rl(0x2000), (int)b.rl(0x2004), b.rl(0x2008));
    CHECK(b.hits(7) == 1, "%d traps", b.hits(7)); const uint32_t sp = 0x8000 - 12; CHECK(b.rl(sp + 2) == 0x1038 && b.rl(sp + 8) == 0x1032, "pc %08X, instruction %08X", b.rl(sp + 2), b.rl(sp + 8)); CHECK(b.mem[sp + 6] >> 4 == 2, "frame %02X", b.mem[sp + 6]); FINE;
}

// ------------------------------------------------------------------------------------------------------------ side by side
static void processor_goes_on_while_the_chip_calculates() {
    Pair b; b.l(0x2000, 0); b.put(0x1000, { 0xF23C, 0x4000, 0, 1, 0xF200, 0x000E, 0x52B8, 0x2000, 0x52B8, 0x2000, 0xF238, 0x7400, 0x2008, STOP }); b.go();       // fp0=1 ; fsin.x fp0 ; addq twice ; fmove.d fp0,$2008
    const std::string d = b.dialog(); const size_t sin = d.find("W0A=000E"), add = d.rfind("M2000"), out = d.find("W0A=7400");
    CHECK(sin < add && add < out && out != std::string::npos, "%s", d.c_str()); CHECK(b.fpu->count.waits > 5, "%d waits", (int)b.fpu->count.waits); CHECK(b.dbl(0x2008) == std::sin(1.0), "%.17g", b.dbl(0x2008)); FINE;
}
static void interrupt_in_the_middle_of_a_long_wait() {
    Pair b; b.l(0x2000, 0); b.put(0x1000, { 0x46FC, 0x2000, 0xF23C, 0x4000, 0, 1, 0xF200, 0x000E, 0xF238, 0x7400, 0x2008, STOP });                                // fsin.x fp0 ; fmove.d fp0,$2008 has to wait
    b.l(0x68, 0x1800); b.put(0x1800, { 0x21EF, 0x0006, 0x2010, 0x52B8, 0x2000, 0xF327, 0xF23C, 0x4000, 0, 77, 0xF35F, 0x4E73 });                                // keeps the frame's words 3 and 4 ; fsave ; fp0 = 77 ; frestore ; rte
    bool sent = false; b.each_step = [&] { if (!sent && b.fpu->count.commands == 3 && b.fpu->count.waits > 8) { sent = true; b.ipl = 2; } }; b.vector = -1; b.go(8000);
    CHECK(b.rl(0x2000) == 1, "%d interrupts", (int)b.rl(0x2000)); CHECK(b.rl(0x2010) >> 28 == 9, "frame word %08X", b.rl(0x2010)); CHECK(Board::stopped(), "never comes to an end");
    CHECK(b.dbl(0x2008) == 77.0, "%.17g", b.dbl(0x2008)); FINE;                                                                                                  // the handler's 77 shows that the instruction really went on
}

// ------------------------------------------------------------------------------------------------------------ exceptions
static void division_by_zero_is_reported_by_the_next_instruction() {
    Pair b; b.put(0x1000, { 0xF23C, 0x9000, 0x0000, 0x0400, 0xF23C, 0x4000, 0, 1, 0xF23C, 0x4020, 0, 0, 0x4E71, 0xF200, 0x0080, STOP }); b.go();                  // fpcr: DZ ; fp0=1 ; fdiv.l #0 ; nop ; fmove fp0,fp1
    CHECK(b.hits(50) == 1, "vector 50: %d", b.hits(50)); CHECK(b.rl(0x7FF8 + 2) == 0x101A, "pc %08X", b.rl(0x7FFA)); CHECK(b.dialog(0, 0).find("R00=1C32 W02=0002 ") != std::string::npos, "%s", b.dialog(0, 0).c_str()); FINE;
}
static void instruction_address_register_names_the_culprit() {
    Pair b; b.l(0xC8, 0x1800); b.put(0x1800, { 0xF327, 0xF238, 0xA400, 0x2000, STOP });                                                                         // fsave -(a7) ; fmove.l fpiar,$2000
    b.put(0x1000, { 0xF23C, 0x9000, 0x0000, 0x0400, 0xF23C, 0x4000, 0, 1, 0xF23C, 0x4020, 0, 0, 0xF200, 0x0080, STOP }); b.go(); CHECK(b.rl(0x2000) == 0x1010, "fpiar %08X", b.rl(0x2000)); FINE;
}
static void handler_clears_the_exception_through_the_state_frame() {
    Pair b; b.l(0xC8, 0x1800); b.put(0x1800, { 0x52B8, 0x2000, 0xF327, 0x08EF, 0x0003, 0x0038, 0xF35F, 0x4E73 }); b.l(0x2000, 0);                                // fsave ; bset #3 in the flags (bit 27) ; frestore ; rte
    b.put(0x1000, { 0xF23C, 0x9000, 0x0000, 0x0400, 0xF23C, 0x4000, 0, 1, 0xF23C, 0x4020, 0, 0, 0xF23C, 0x4080, 0, 5, 0xF238, 0x6080, 0x2004, STOP }); b.go();
    CHECK(b.rl(0x2000) == 1 && b.rl(0x2004) == 5, "%d times, fp1 = %d", (int)b.rl(0x2000), (int)b.rl(0x2004)); FINE;
}
static void unordered_branch_traps_when_asked_to() {
    Pair b; b.put(0x1000, { 0xF23C, 0x9000, 0x0000, 0x8000, 0xF23C, 0x4400, 0x7FC0, 0x0000, 0xF292, 0x0004, STOP }); b.go();                                     // fpcr: BSUN ; fp0 = NAN ; fbgt
    CHECK(b.hits(48) == 1, "vector 48: %d", b.hits(48)); CHECK(b.rl(0x7FFA) == 0x1010, "pc %08X", b.rl(0x7FFA)); FINE;
}
static void unknown_command_is_an_f_line_trap() {
    Pair b; b.put(0x1000, { 0xF200, 0x007F, STOP }); b.go(); CHECK(b.hits(11) == 1 && b.rl(0x7FFA) == 0x1000, "%d, pc %08X", b.hits(11), b.rl(0x7FFA)); CHECK(b.dialog(0, 0).find("1C0B") != std::string::npos, "%s", b.dialog(0, 0).c_str()); FINE;
}
static void address_mode_the_chip_does_not_allow_is_aborted() {
    Pair b; b.put(0x1000, { 0xF208, 0x4000, STOP }); b.go(); CHECK(b.hits(11) == 1, "%d", b.hits(11)); IS(b.dialog(0, 0), "W0A=4000 R00=9504 W02=0001 "); FINE;        // fmove.l a0,fp0
}
static void operand_nobody_asked_for_is_a_protocol_violation() {
    Pair b; b.put(0x1000, { SFC7, 0x0EB9, 0x0800, 0x0002, 0x2010, 0xF200, 0x0080, STOP }); b.go(); CHECK(b.hits(13) == 1 && b.fpu->count.violations == 1, "%d", b.hits(13)); CHECK(b.mem[0x8000 - 20 + 6] >> 4 == 9, "frame %02X", b.mem[0x8000 - 14]);
}
static void bus_error_on_an_operand_starts_the_instruction_again() {
    Pair b; b.areas = { { 0x2100, 0x2104, 4, 0, false, true } }; b.l(0x2100, 42); b.l(8, 0x1800); b.put(0x1800, { 0x52B8, 0x2000, 0x4E73 }); b.l(0x2000, 0);
    b.each_step = [&] { if (b.rl(0x2000) == 1) b.areas.clear(); };
    b.put(0x1000, { 0x41F8, 0x20FC, 0x43F8, 0x2100, 0xF219, 0x4000, 0x21C9, 0x2004, 0xF238, 0x6000, 0x2008, STOP }); b.go();                                    // fmove.l (a1)+,fp0
    CHECK(b.rl(0x2000) == 1 && b.rl(0x2004) == 0x2104 && b.rl(0x2008) == 42, "%d faults, a1 %08X, %d", (int)b.rl(0x2000), b.rl(0x2004), (int)b.rl(0x2008)); CHECK(b.fpu->count.violations == 0, "violation"); FINE;
}

// ------------------------------------------------------------------------------------------------------- saving the state
static void unused_chip_saves_an_empty_frame() {
    Pair b; b.put(0x1000, { 0x41F8, 0x2100, 0xF320, 0x21C8, 0x2000, STOP }); b.go(); CHECK(b.rl(0x2000) == 0x20FC && b.rl(0x20FC) >> 24 == 0, "%08X %08X", b.rl(0x2000), b.rl(0x20FC)); FINE;
}
static void used_chip_saves_sixty_bytes_from_the_top_down() {
    Pair b; b.put(0x1000, { 0x41F8, 0x2100, 0xF23C, 0x4000, 0, 1, 0xF320, 0x21C8, 0x2000, STOP }); b.go();
    CHECK(b.rl(0x2000) == 0x20C4 && b.rl(0x20C4) >> 16 == 0x1F38 && (b.rl(0x20FC) >> 27 & 15) == 15, "%08X %08X %08X", b.rl(0x2000), b.rl(0x20C4), b.rl(0x20FC));
    CHECK(b.fpu->count.saves == 1 && b.dialog().find("R04=1F38 M20C4 R10=") != std::string::npos && b.dialog().find("M20FC R10=") < b.dialog().find("M20C8"), "%s", b.dialog().c_str()); FINE;
}
static void empty_frame_resets_the_chip() {
    Pair b; b.l(0x2100, 0); b.put(0x1000, { 0xF23C, 0x9000, 0, 0x10, 0xF23C, 0x4000, 0, 1, 0xF378, 0x2100, 0xF238, 0xB000, 0x2000, 0xF238, 0x6400, 0x2004, 0xF378, 0x2100, 0x41F8, 0x2200, 0xF320, 0x21C8, 0x2008, STOP }); b.go();
    CHECK(b.rl(0x2000) == 0 && (b.rl(0x2004) & 0x7FFFFFFF) > 0x7F800000 && b.rl(0x2008) == 0x21FC, "%08X %08X %08X", b.rl(0x2000), b.rl(0x2004), b.rl(0x2008)); FINE;
}
static void frame_of_another_chip_is_a_format_error() {
    Pair b; b.l(0x2100, 0x1F180000); b.put(0x1000, { 0xF378, 0x2100, STOP }); b.go(); CHECK(b.hits(14) == 1, "%d", b.hits(14)); IS(b.dialog(), "m2100 W06=1F18 R06=0218 W02=0001 "); FINE;
}
static void user_programs_may_not_save_or_restore() {
    Pair b; b.put(0x1000, { 0x46FC, 0x0000, 0xF320, STOP }); b.go(); CHECK(b.hits(8) == 1 && b.dialog(0, 0).empty(), "%d %s", b.hits(8), b.dialog(0, 0).c_str());
}
static void reset_instruction_leaves_the_chip_alone_and_the_pin_does_not() {
    Pair b; b.put(0x1000, { 0xF23C, 0x4000, 0, 6, 0x4E70, 0xF238, 0x6000, 0x2000, STOP }); b.go(); CHECK(b.rl(0x2000) == 6, "%d", (int)b.rl(0x2000));
    b.rst_n = false; for (int i = 0; i < 40; i++) b.cpu->run(); b.put(0x1000, { 0x41F8, 0x2100, 0xF320, 0x21C8, 0x2000, STOP }); b.go(); CHECK(b.rl(0x2000) == 0x20FC, "%08X", b.rl(0x2000));
}

// --------------------------------------------------------------------------------------------------- the same at every speed
static void corner(uint32_t out[6], Mc68030::Timing c, Mc68882::Timing f) {
    Pair b(c, f); for (int i = 0; i < 16; i++) b.dbl(0x2000 + 8 * i, 0.25 * i - 1.75);
    b.put(0x1000, { 0x41F8, 0x2000, 0x43F8, 0x2200, 0xF23C, 0x4080, 0, 0, 0x720F, 0xF218, 0x5400, 0xF200, 0x001D, 0xF200, 0x00A2, 0xF219, 0x7480, 0x51C9, 0xFFEE, 0xF227, 0xE0FF, 0xF21F, 0xD0FF, 0xF327, 0xF35F, 0xF239, 0x6880, 0, 0x2300, STOP });
    b.go(); out[0] = b.rl(0x2278); out[1] = b.rl(0x227C); out[2] = b.rl(0x2304); out[3] = b.rl(0x2308); out[4] = (uint32_t)(b.cpu->complaints.size() + b.fpu->complaints.size() + b.both_drive); out[5] = Board::stopped() + 2 * b.cpu->halted;
    if (out[4] || out[5] != 1) std::printf("      %zu %zu %d %s%s\n", b.cpu->complaints.size(), b.fpu->complaints.size(), b.both_drive, b.cpu->complaints.empty() ? "" : b.cpu->complaints[0].c_str(), b.fpu->complaints.empty() ? "" : b.fpu->complaints[0].c_str());
}
static void every_pair_of_corners_gives_the_same_result() {
    double want = 0; for (int i = 0; i < 16; i++) want += std::cos(0.25 * i - 1.75);
    uint32_t a[6], x[6]; corner(a, Mc68030::FAST, Mc68882::FAST); uint64_t v = (uint64_t)a[0] << 32 | a[1]; double got; std::memcpy(&got, &v, 8);
    CHECK(std::fabs(got - want) < 1e-12 && a[5] == 1 && !a[4], "%.17g instead of %.17g, state %u, %u complaints", got, want, a[5], a[4]);
    for (auto c : { Mc68030::FAST, Mc68030::SLOW, Mc68030::SKEWED }) for (auto f : { Mc68882::FAST, Mc68882::SLOW }) { corner(x, c, f); CHECK(!std::memcmp(a, x, sizeof a), "corner differs"); }
}

int main(int argc, char **argv) {
    static const TestCase all[] = {
        T(idle_chip_says_so_through_a_16_bit_port), T(registers_that_can_only_be_written_read_as_ones), T(synchronous_reads_take_longer_than_the_rest), T(chip_leaves_the_bus_alone_when_it_is_not_meant),
        T(register_to_register_needs_two_cycles), T(integer_operand_comes_from_memory_with_a_last_look_at_the_response), T(real_operand_needs_no_last_look), T(result_is_converted_before_it_is_handed_over),
        T(every_size_goes_both_ways), T(operands_in_data_registers_and_in_the_instruction), T(address_registers_move_by_the_length_of_the_operand), T(addressing_modes_find_their_extension_words),
        T(control_registers_alone_and_together), T(register_lists_go_down_and_up_again), T(register_list_from_a_data_register), T(big_numbers_are_rounded_like_small_ones), T(odd_packed_numbers_have_a_defined_value), T(numbers_without_their_leading_one_are_put_right_before_use), T(packed_numbers_get_the_digits_asked_for), T(branches_ask_the_chip_and_follow_its_answer), T(set_decrement_and_trap_on_a_condition),
        T(processor_goes_on_while_the_chip_calculates), T(interrupt_in_the_middle_of_a_long_wait), T(division_by_zero_is_reported_by_the_next_instruction), T(instruction_address_register_names_the_culprit),
        T(handler_clears_the_exception_through_the_state_frame), T(unordered_branch_traps_when_asked_to), T(unknown_command_is_an_f_line_trap), T(address_mode_the_chip_does_not_allow_is_aborted),
        T(operand_nobody_asked_for_is_a_protocol_violation), T(bus_error_on_an_operand_starts_the_instruction_again), T(unused_chip_saves_an_empty_frame), T(used_chip_saves_sixty_bytes_from_the_top_down),
        T(empty_frame_resets_the_chip), T(frame_of_another_chip_is_a_format_error), T(user_programs_may_not_save_or_restore), T(reset_instruction_leaves_the_chip_alone_and_the_pin_does_not),
        T(every_pair_of_corners_gives_the_same_result),
    };
    return run_all(all, argc, argv);
}
