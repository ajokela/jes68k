#include "mc68882.h"
#include "mc68882_math.h"
#include <cstdio>
#include <cstring>

enum : uint8_t { RESPONSE = 0x00, CONTROL = 0x02, SAVE_REG = 0x04, RESTORE_REG = 0x06, COMMAND_REG = 0x0A, CONDITION_REG = 0x0E, OPERAND = 0x10, SELECT = 0x14, ADDRESS = 0x18 };
static constexpr uint16_t WAIT = 0x8900, DONE = 0x0802, RUNNING = 0x0900, WITH_PC = 0x4000;
static constexpr int IDLE_FRAME = 14;                                             // long words after the format word
static constexpr uint16_t IDLE_WORD = 0x1F38;

Mc68882::Mc68882(Timing t) : tm(t) { power_up(); }

void Mc68882::power_up() {
    mc68882_math_reset();
    state = IDLE; fresh = true; pending = violated = pc_missing = want_pc = false; busy_until = 0; at = longs = 0;
}
void Mc68882::violation() { count.violations++; violated = true; state = IDLE; }

// ----------------------------------------------------------------------------------------------------------- the pins
// START and the end of an access as in the notes to the timing table: a write starts without /DS, the first strobe that goes ends it
void Mc68882::step(const In &in) {
    now++;
    const bool rose = in.clk && !was.clk, fell = !in.clk && was.clk;
    if (rose) clocks++;
    if (!in.reset_n) { if (was.reset_n) power_up(); open = false; out = Out(); off_at = 0; was = in; return; }
    if (in.a != was.a) a_at = now;

    const bool start = !in.cs_n && !in.as_n && (!in.rw || !in.ds_n);
    if (!open && start) {
        open = true; latched = value_known = false; half_clocks = 0; dsack_at = data_at = ~0ull;
        reg = in.a & (in.a & 0x10 ? 0x1C : 0x1E);
        sync = in.rw && (reg == RESPONSE || reg == SAVE_REG);
        if (a_at == now && complaints.size() < 100) { char s[90]; std::snprintf(s, sizeof s, "the address of register $%02X comes together with /AS", reg); complaints.push_back(s); }
    }
    if (open) {
        if (sync) {                                                               // answers to its own clock: 1 1/2 clocks after a rising edge that sees the access
            if (!latched && rose && !was.as_n && !was.ds_n && !was.cs_n) { latched = true; count.answers++; value = (uint32_t)(reg == RESPONSE ? response() : save_word()) << 16 | 0xFFFF; }
            else if (latched && (rose || fell) && ++half_clocks == 3) { dsack_at = now + (uint64_t)tm.sync_dsack - 1; data_at = now + (uint64_t)tm.sync_data - 1; }
        } else if (!value_known && clocks >= ready_clock) {                       // everything else at once, unless it is still busy with the last write
            value_known = true; count.answers++;
            dsack_at = now + (uint64_t)tm.dsack - 1; data_at = now + (uint64_t)tm.data - 1;
            if (in.rw) value = answer(reg);
        }
        if (!in.rw && !in.ds_n) {
            if (!latched) { latched = true; taken = in.d; }
            else if (taken != in.d && complaints.size() < 100) { complaints.push_back("data changes while /DS is low"); taken = in.d; }
        }
        if (in.as_n || (latched && !sync && !in.rw && in.ds_n) || (in.rw && in.ds_n)) {
            const bool answered = now >= dsack_at;
            open = false; off_at = now + (uint64_t)tm.off;
            if (answered) { if (was.rw) read_done(reg); else if (latched) written(reg, taken); }
        }
    }
    if (open) {
        const bool wide = reg == OPERAND || reg == SELECT || reg == ADDRESS || reg == 0x1C;
        if (now >= dsack_at) { out.dsack1_n = false; out.dsack0_n = !wide; }
        if (in.rw && now >= data_at) { out.d_oe = true; out.d = value; }
    } else if (now >= off_at) out = Out();
    was = in;
}

// ------------------------------------------------------------------------------------------------------- the registers
uint32_t Mc68882::answer(uint8_t r) {
    switch (r) {
        case RESTORE_REG: return (uint32_t)(format >> 8 == 0 || format == IDLE_WORD ? format : 0x0218) << 16 | 0xFFFF;
        case SELECT:      return (uint32_t)list << 24;
        case OPERAND:
            if ((state == OPERAND_OUT || state == LIST_OUT) && at < longs) return buf[at];
            if (state == SAVE && at < longs) return buf[longs - 1 - at];          // the frame goes out from its end
            return 0xFFFFFFFF;
        default:          return 0xFFFFFFFF;
    }
}

void Mc68882::read_done(uint8_t r) {
    if (r != OPERAND) return;
    if (state != OPERAND_OUT && state != LIST_OUT && state != SAVE) { violation(); return; }
    if (state == SAVE && at == 0) ready_clock = clocks + 4;
    if (++at < longs) return;
    if (state == SAVE) { count.saves++; pending = false; violated = false; state = IDLE; }
    else state = come_again ? LAST : IDLE;
}

void Mc68882::written(uint8_t r, uint32_t v) {
    const uint16_t w = v >> 16;
    switch (r) {
        case CONTROL:                                                             // abort: forget the dialog. An acknowledged exception stays until it is cleared
            if (w & 1) { state = IDLE; want_pc = pc_missing = violated = false; }
            else { state = IDLE; violated = false; }
            ready_clock = clocks + 4;
            break;
        case RESTORE_REG:
            format = w; at = 0; state = IDLE; ready_clock = clocks + 4; count.restores++;
            if (w >> 8 == 0) power_up();
            else if (w == IDLE_WORD) { state = RESTORE; longs = IDLE_FRAME; }
            break;
        case COMMAND_REG:
        case CONDITION_REG:
            if (state != IDLE && state != LAST) { violation(); break; }
            if (pc_missing) { pc_missing = false; violation(); break; }
            fresh = false;
            if (r == COMMAND_REG) { cmd = w; state = COMMAND; count.commands++; } else { predicate = w; state = CONDITION; count.conditions++; }
            break;
        case ADDRESS: mc68882_math_set_control(1, v); pc_missing = false; break;
        case OPERAND:
            if (state == NUMBER) {                                                // of the data register that was asked for
                if (cmd >> 13 == 3) { k_factor = (int8_t)(v << 1) >> 1; state = CONVERT; busy_until = clocks + 1900; }
                else { list = (uint8_t)v; state = GO; }
            } else if (state == OPERAND_IN || state == LIST_IN) {
                buf[at++] = v;
                if (at < longs) break;
                state = come_again ? LAST : IDLE;
                if (cmd >> 13 == 2) { mc68882_math_run(cmd, buf); pending = mc68882_math_trap() != 0; busy_until = clocks + (uint64_t)mc68882_math_clocks(cmd); }
                else if (cmd >> 13 == 4) { int n = 0; for (int c = 4; c; c >>= 1) if ((cmd >> 10 & 7) & c) mc68882_math_set_control(c, buf[n++]); }
                else { int n = 0; for (int b = 0; b < 8; b++) if (list & (0x80 >> b)) { mc68882_math_put(cmd & 0x1000 ? b : 7 - b, &buf[n]); n += 3; } }
            } else if (state == RESTORE) {
                buf[at++] = v;
                if (at < longs) break;
                const uint32_t flags = buf[13];
                cmd = predicate = (uint16_t)(buf[0] >> 16); k_factor = (int32_t)buf[2]; fresh = false;
                violated = flags >> 31 & 1; pending = !(flags >> 27 & 1) && mc68882_math_trap() != 0;
                const int what = flags >> 28 & 7;
                state = what == 1 ? CONDITION : what == 3 ? (buf[1] == 1 ? CONVERT : COMMAND) : IDLE;
            } else violation();
            break;
        default: break;                                                           // not implemented in the chip: ignored
    }
}

// The FSAVE side: what kind of frame there is, or that it takes a moment longer
uint16_t Mc68882::save_word() {
    if (state == SAVE || state == RESTORE) return 0x0238;
    if (fresh) return 0x0000;
    if (busy()) { count.waits++; return 0x0138; }
    std::memset(buf, 0, sizeof buf);
    const int what = state == COMMAND || state == CONVERT ? 3 : state == CONDITION ? 1 : 7;
    buf[0]  = (uint32_t)(state == CONDITION ? predicate : cmd) << 16 | 0xFFFF;
    buf[1]  = state == CONVERT;
    buf[2]  = (uint32_t)k_factor;
    buf[13] = (uint32_t)violated << 31 | (uint32_t)what << 28 | (uint32_t)!pending << 27 | 0x0400FFFF;
    state = SAVE; at = 0; longs = IDLE_FRAME;
    return IDLE_WORD;
}

// ------------------------------------------------------------------------------------------------------- the response
uint16_t Mc68882::response() {
    if (violated) return 0x1D0D;
    switch (state) {
        case COMMAND:
            if (busy()) { count.waits++; return WAIT; }
            return begin();
        case CONDITION: {
            if (busy()) { count.waits++; return WAIT; }
            state = IDLE;
            if (pending) return (uint16_t)(0x1C00 | mc68882_math_trap());
            if (predicate & 0x20) return 0x1C0B;
            const int yes = mc68882_math_test(predicate);
            if (mc68882_math_trap() == 48) { pending = true; return 0x5C30; }
            return (uint16_t)(0x0800 | yes);
        }
        case CONVERT: {
            if (busy()) { count.waits++; return WAIT; }
            static const uint16_t what[8] = { 0xB104, 0x3104, 0x320C, 0xB20C, 0xB102, 0x3208, 0xB101, 0xB20C };
            uint16_t p = what[cmd >> 10 & 7];
            mc68882_math_store(cmd, k_factor, buf); pending = mc68882_math_trap() != 0;
            if (mc68882_math_control(4) & 0xFF00) p |= 0x8000;                    // exceptions are possible: the processor has to look again
            come_again = p & 0x8000; state = OPERAND_OUT; at = 0; longs = ((p & 0xFF) + 3) / 4;
            return p;
        }
        case GO:                                                                  // the register list is known now
            longs = 0; for (int b = 0; b < 8; b++) if (list & (0x80 >> b)) { if (cmd & 0x2000) mc68882_math_get(cmd & 0x1000 ? b : 7 - b, &buf[longs]); longs += 3; }
            at = 0; come_again = true;
            state = !longs ? LAST : cmd & 0x2000 ? LIST_OUT : LIST_IN;
            return cmd & 0x2000 ? 0xA10C : 0x810C;
        case LAST:
            state = IDLE;
            if (cmd >> 13 == 3 && pending) return (uint16_t)(0x1D00 | mc68882_math_trap());
            return cmd >> 13 == 2 ? RUNNING : DONE;
        case NUMBER: case OPERAND_IN: case OPERAND_OUT: case LIST_IN: case LIST_OUT: return WAIT;
        default: return busy() ? RUNNING : DONE;
    }
}

uint16_t Mc68882::begin() {
    const int cls = cmd >> 13, fmt = cmd >> 10 & 7;
    const uint16_t pc = mc68882_math_control(4) & 0xFF00 ? WITH_PC : 0;           // with exceptions enabled the chip wants to know where it is
    if (cls == 1 || ((cls == 0 || cls == 2) && mc68882_math_clocks(cmd) < 0)) { state = IDLE; return 0x1C0B; }
    if (cls <= 3 && pending) { state = IDLE; return (uint16_t)(0x1C00 | mc68882_math_trap()); }
    at = 0;
    switch (cls) {
        case 0:
            state = IDLE; pc_missing = pc != 0;
            busy_until = clocks + (uint64_t)mc68882_math_clocks(cmd);
            mc68882_math_run(cmd, nullptr); pending = mc68882_math_trap() != 0;
            return RUNNING | pc;
        case 2: {
            if (fmt == 7) { state = IDLE; pc_missing = pc != 0; mc68882_math_run(cmd, nullptr); busy_until = clocks + 13; return RUNNING | pc; }
            static const uint16_t what[7] = { 0x9504, 0x1504, 0x160C, 0x960C, 0x9502, 0x1608, 0x9501 };
            const uint16_t p = what[fmt];
            come_again = p & 0x8000; state = OPERAND_IN; longs = ((p & 0xFF) + 3) / 4; pc_missing = pc != 0;
            return p | pc;
        }
        case 3:
            pc_missing = pc != 0;
            if (fmt == 7) { state = NUMBER; return (uint16_t)(0x8C00 | (cmd >> 4 & 7) | pc); }
            k_factor = (int8_t)(cmd << 1) >> 1; state = CONVERT;
            busy_until = clocks + (fmt == 3 ? 1900 : fmt == 2 ? 20 : fmt == 1 || fmt == 5 ? 40 : 60);
            return WAIT | pc;
        case 4: case 5: {
            const int which = fmt ? fmt : 1, n = (which >> 2 & 1) + (which >> 1 & 1) + (which & 1);
            come_again = true; longs = n;
            if (cls == 5) { int k = 0; for (int c = 4; c; c >>= 1) if (which & c) buf[k++] = mc68882_math_control(c); }
            state = cls == 5 ? OPERAND_OUT : OPERAND_IN; cmd = (uint16_t)((cmd & ~0x1C00) | which << 10);
            const uint16_t p = n == 1 ? (which == 1 ? 0x9704 : 0x9504) : n == 2 ? 0x9608 : 0x960C;
            return cls == 5 ? (uint16_t)((n == 1 ? (which == 1 ? 0xB304 : 0xB104) : n == 2 ? 0xB208 : 0xB20C)) : p;
        }
        default:
            if (cmd & 0x0800) { state = NUMBER; return (uint16_t)(0x8C00 | (cmd >> 4 & 7)); }
            list = (uint8_t)cmd; state = GO;
            return response();
    }
}
