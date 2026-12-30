// A virtual MC68882 for the simulated board: a chip of its own with pins, written from Motorola's MC68881/MC68882 User's
// Manual. Test equipment only, it is never part of the FPGA.
//
// It knows nothing of the processor but what its bus carries: commands, operands and answers go through its interface
// registers, one bus cycle after the other. The arithmetic is the emulator's own (m68kfpu.c, compiled a second time with
// registers of its own), so both give the same results. What the manual says about one instruction waiting for another is
// kept, but only one is worked on at a time (the real chip can overlap two).
//
// There can be only one, because the arithmetic keeps its registers in global variables.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

class Mc68882 {
public:
    struct In  { uint32_t d; uint8_t a; bool cs_n, as_n, ds_n, rw, reset_n, clk; };      // a = A4..A0; A0 and /SIZE are tied high (32-bit bus)
    struct Out { uint32_t d = 0xFFFFFFFF; bool d_oe = false, dsack0_n = true, dsack1_n = true; };
    // Delays in steps of 5 ns: /DSACK and data after the start of an access, the same after the clock edge of a synchronous
    // read, and both going away after the end of the access
    struct Timing { int dsack, data, sync_dsack, sync_data, off; };
    static constexpr Timing FAST { 1, 1, 1, 1, 0 };
    static constexpr Timing SLOW { 5, 9, 9, 12, 6 };                                     // the longest ones of the 25 MHz part

    Out out;
    explicit Mc68882(Timing t = FAST);
    void step(const In &in);                      // 5 ns

    std::vector<std::string> complaints;          // what the board did against the data sheet
    struct Count { uint64_t commands, conditions, answers, waits, saves, restores, violations; } count{};
    uint64_t clocks = 0;

private:
    enum State { IDLE, COMMAND, CONDITION, GO, NUMBER, OPERAND_IN, CONVERT, ASK_OUT, OPERAND_OUT, LIST_IN, LIST_OUT, LAST, SAVE, RESTORE };
    Timing   tm;
    In       was{ 0, 0, true, true, true, true, false, false };
    uint64_t now = 0;
    // one access
    bool     open = false, sync = false, latched = false, value_known = false;
    uint8_t  reg = 0;
    uint32_t value = 0, taken = 0;
    uint64_t dsack_at = 0, data_at = 0, off_at = 0, a_at = 0, ready_clock = 0;
    int      half_clocks = 0;
    // one instruction
    State    state = IDLE;
    uint16_t cmd = 0, predicate = 0, format = 0;
    bool     want_pc = false, come_again = false, fresh = true, pending = false, violated = false, pc_missing = false;
    int      k_factor = 0, at = 0, longs = 0;
    uint32_t buf[64] = {};
    uint8_t  list = 0;
    uint64_t busy_until = 0;

    void     power_up();
    uint32_t answer(uint8_t r);                   // what a read of this register shows (left-aligned)
    void     read_done(uint8_t r);
    void     written(uint8_t r, uint32_t v);
    uint16_t response();
    uint16_t begin();
    uint16_t save_word();
    void     violation();
    uint16_t trap_word(uint16_t kind);
    bool     busy() const { return clocks < busy_until; }
};
