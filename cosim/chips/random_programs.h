// Random 68030/68882 programs that keep to a small piece of memory. Number n is the same program everywhere.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

struct RandomProgram {
    static constexpr uint32_t START = 0x10000, DATA = 0x2000, DATA_END = 0x3000, OPERANDS = 0x3000, POINTERS = 0x3C00, RESULT = 0x4000, RESULT_END = 0x4100, TRAPS = 0x4F00, HANDLER = 0x4F10, END_OF_ALL = 0x20000;
    std::vector<uint8_t> mem = std::vector<uint8_t>(END_OF_ALL);
    uint64_t s; uint32_t pc = START;
    bool fp, data_cache;

    uint32_t rnd() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return (uint32_t)(s >> 16); }
    uint32_t rnd(uint32_t n) { return rnd() % n; }
    void w(uint32_t a, uint32_t v) { mem[a] = (uint8_t)(v >> 8); mem[a + 1] = (uint8_t)v; }
    void l(uint32_t a, uint32_t v) { w(a, v >> 16); w(a + 2, v); }
    void op(uint32_t v) { w(pc, v & 0xFFFF); pc += 2; }
    void ol(uint32_t v) { op(v >> 16); op(v); }
    uint32_t dn() { return rnd(6); }                                    // d6 = small index, d7 = scratch

    // An operand in memory: returns the mode/register field, the extension words follow in `ext`
    std::vector<uint16_t> ext;
    uint32_t ea(bool alterable = true, bool control = false) {
        ext.clear();
        switch (rnd(alterable ? 9 : 11)) {
            default: return 0x10 | rnd(4);                              // (a0)..(a3)
            case 2:  if (control) return 0x10 | rnd(4); return 0x1C;    // (a4)+
            case 3:  if (control) return 0x10 | rnd(4); return 0x25;    // -(a5)
            case 4:  ext = { (uint16_t)(rnd(128) - 64) }; return 0x28 | rnd(4);
            case 5:  ext = { (uint16_t)(0x6800 | rnd(4) << 9 | rnd(100)) }; return 0x30 | rnd(4);          // d8(an,d6.l*scale)
            case 6:  ext = { (uint16_t)(DATA + 0x300 * rnd(5) + rnd(0x30)) }; return 0x38;
            case 7:  ext = { 0, (uint16_t)(DATA + rnd(0xF00)) }; return 0x39;
            case 8:  if (rnd(2)) { ext = { (uint16_t)(0x6D22), (uint16_t)(4 * rnd(8)), (uint16_t)rnd(32) }; }   // ([bd,a6,d6.l*4],od)
                     else        { ext = { (uint16_t)(0x6926), (uint16_t)(4 * rnd(24)), (uint16_t)rnd(32) }; }  // ([bd,a6],d6.l*1,od)
                     return 0x36;
            case 9:  ext = { 0 }; return 0x3A;                          // d16(pc), set in emit()
            case 10: ext = { 0 }; return 0x3B;
        }
    }
    void emit(uint32_t e) {                                             // the instruction word is out, extension words now
        if (e == 0x3A) ext[0] = (uint16_t)(DATA + rnd(0xF00) - pc);     // lands anywhere in 64 KB, only for reading
        if (e == 0x3B) ext[0] = (uint16_t)(0x6800 | rnd(60));
        for (auto x : ext) op(x);
    }
    void with(uint32_t word, bool alterable = true, bool control = false) { const uint32_t e = ea(alterable, control); op(word | e); emit(e); }

    void pointers() {
        const uint32_t near = rnd(4) ? DATA + 0x100 + rnd(0xB00) : 0;                                            // mostly close together, for the caches
        for (int i = 0; i < 4; i++) { op(0x41F8 | i << 9); op(near ? near + rnd(0x40) : DATA + 0x100 + rnd(0xD00)); }
        op(0x49F8); op(DATA + 0x400 + rnd(0x100)); op(0x4BF8); op(DATA + 0xA00 + rnd(0x100)); op(0x4DF8); op(POINTERS);
        op(0x7C00 | rnd(16));
    }
    void integer() {
        const uint32_t sz = rnd(3), a = dn(), b = dn();
        static const uint16_t mv[3] = { 0x1000, 0x3000, 0x2000 };
        switch (rnd(44)) {
            case 0: case 1: case 2:  with(mv[sz] | a << 9, false); break;                                          // move ea,dn
            case 3: case 4: case 5: { const uint32_t e = ea(); op(mv[sz] | (e & 7) << 9 | (e & 0x38) << 3 | b); emit(e); break; }   // move dn,ea
            case 6: { const uint32_t e = ea(false); const auto x = ext; const uint32_t f = ea(); op(mv[sz] | (f & 7) << 9 | (f & 0x38) << 3 | e); const auto y = ext; ext = x; emit(e); ext = y; emit(f); break; }
            case 7:  with(0xD000 | a << 9 | sz << 6, false); break;
            case 8:  with(0x9100 | a << 9 | sz << 6); break;
            case 9:  with(0xC100 | a << 9 | sz << 6); break;
            case 10: with(0x8000 | a << 9 | sz << 6, false); break;
            case 11: with(0xB100 | a << 9 | sz << 6); break;
            case 12: with(0xB000 | a << 9 | sz << 6, false); break;
            case 13: { static const uint16_t im[6] = { 0x0000, 0x0200, 0x0400, 0x0600, 0x0A00, 0x0C00 }; const uint32_t e = ea(); op(im[rnd(6)] | sz << 6 | e); if (sz == 2) ol(rnd()); else op(sz ? rnd() : rnd() & 0xFF); emit(e); break; }
            case 14: with(0x5000 | rnd(8) << 9 | rnd(2) << 8 | sz << 6); break;                                    // addq/subq
            case 15: { static const uint16_t un[5] = { 0x4000, 0x4200, 0x4400, 0x4600, 0x4A00 }; with(un[rnd(5)] | sz << 6); break; }
            case 16: op(0xD108 | sz << 6 | 4 << 9 | 5); break;                                                     // addx -(a5),-(a4)
            case 17: op(0x9108 | sz << 6 | 5 << 9 | 4); break;
            case 18: op((rnd(2) ? 0xC108 : 0x8108) | 5 << 9 | 4); break;                                           // abcd/sbcd
            case 19: op(0xB108 | sz << 6 | 5 << 9 | 4); break;                                                     // cmpm
            case 20: with(0xE0C0 | rnd(8) << 8); break;                                                            // shift one word in memory
            case 21: op(0xE000 | rnd(8) << 9 | rnd(2) << 8 | sz << 6 | rnd(8) << 3 | b); break;
            case 22: with((rnd(2) ? 0xC0C0 : 0xC1C0) | a << 9, false); break;                                      // mulu/muls.w
            case 23: with((rnd(2) ? 0x80C0 : 0x81C0) | a << 9, false); break;                                      // divu/divs.w, by zero too
            case 24: { const uint32_t e = ea(false); op(0x4C00 | rnd(2) << 6 | e); op(a << 12 | rnd(4) << 10 | dn()); emit(e); break; }   // mul/div long
            case 25: op(0x48A0 | rnd(2) << 6 | 5); op(rnd() & 0xFFFF & 0xFCFF); break;                             // movem list,-(a5)
            case 26: op(0x4C98 | rnd(2) << 6 | 4); op(rnd(64)); break;                                             // movem (a4)+,d0-d5
            case 27: { const uint32_t e = ea(true, true); op(0x48C0 | e); op(rnd() & 0xFFFF); emit(e); break; }
            case 28: case 29: { static const uint8_t bf[8] = { 8, 9, 10, 11, 12, 13, 14, 15 }; const uint32_t e = ea(true, true); op(0xE0C0 | bf[rnd(8)] << 8 | e); op(a << 12 | rnd(32) << 6 | rnd(32)); emit(e); break; }
            case 30: { const uint32_t e = ea(); op(0x08C0 | (sz + 1) << 9 | e); op(a << 6 | b); emit(e); break; }   // cas
            case 31: op(sz == 2 ? 0x0EFC : 0x0CFC); op(0x8000 | rnd(4) << 12 | a << 6 | b); op(0x8000 | rnd(4) << 12 | dn() << 6 | dn()); break;   // cas2
            case 32: with(0x4AC0); break;                                                                          // tas
            case 33: op(0x0108 | a << 9 | rnd(4) << 6 | rnd(4)); op(rnd(64)); break;                               // movep
            case 34: op((rnd(2) ? 0x8148 : 0x8188) | 5 << 9 | 4); op(rnd()); break;                                // pack/unpk
            case 35: with(0x50C0 | rnd(16) << 8); break;                                                           // scc
            case 36: op(0x6000 | (2 + rnd(14)) << 8 | 2 * (1 + rnd(3))); op(0x5280 | a); op(0x4840 | b); op(0x4680 | a); break;   // bcc over 1..3 words
            case 37: op(0x7E00 | rnd(5)); op(0x5298 | 4); op(0x51CF); op(0xFFFC); break;                           // dbf loop: addq.l #1,(a4)+
            case 38: op(0x4850); op(0x2000 | a << 9 | 0x1F); break;                                                // pea (a0) ; move.l (a7)+,dn
            case 39: with(0x0100 | a << 9 | rnd(4) << 6); break;                                                   // btst/bchg/bclr/bset dn,ea
            case 40: { const uint32_t e = ea(false, true); op(0x00C0 | sz << 9 | e); op(a << 12 | rnd(2) << 11); emit(e); break; }   // cmp2/chk2
            case 41: {                                                                                             // caches: on, off, frozen, cleared. What was off has to be cleared
                const uint32_t v = ((rnd(2) ? 0x1111u : 0x3111u) & (rnd() | rnd())) | (rnd(3) ? 0u : 0x0808u);
                op(0x2E3C); ol(v | (data_cache ? 0 : 0x0800)); op(0x4E7B); op(0x7002); data_cache = v & 0x0100; break;
            }
            case 42: op(0x4E40 | rnd(16)); break;
            case 43: op(0x7E05); op(0x4E7B); op(0x7000); op(0x4E7B); op(0x7001); { const uint32_t e = ea(true, false); op(0x0E00 | sz << 6 | e); op(a << 12 | rnd(2) << 11); emit(e); } break;   // moves
        }
    }
    uint32_t fp_operand(int fmt) { return OPERANDS + 0x80 * (uint32_t)fmt + (fmt == 2 || fmt == 3 ? 12 : 8) * rnd(10); }
    void floating() {
        static const uint8_t ops[44] = { 0x00, 0x01, 0x03, 0x04, 0x18, 0x1A, 0x3A, 0x38, 0x02, 0x06, 0x08, 0x09, 0x0A, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x14, 0x15, 0x16, 0x19, 0x1C, 0x1D, 0x33, 0x1E, 0x1F, 0x26, 0x20, 0x21, 0x24, 0x22, 0x23, 0x27, 0x25, 0x28, 0x20, 0x22, 0x23, 0x28, 0x22, 0x23 };
        const uint32_t o = ops[rnd(44)], src = rnd(8), dst = rnd(8), fmt = rnd(7);
        switch (rnd(12)) {
            case 0: case 1: case 2: op(0xF200); op(src << 10 | dst << 7 | o); break;
            case 3: case 4: case 5: {                                                                              // operand from memory
                const uint32_t a = fp_operand((int)fmt), n = fmt == 2 || fmt == 3 ? 12 : fmt == 5 ? 8 : fmt == 4 ? 2 : fmt == 6 ? 1 : 4, way = rnd(fmt == 3 ? 3 : 4);
                op(0x41F8); op(way == 1 ? a + n : way == 3 ? a - 20 : a);
                op(0xF200 | (way == 0 ? 0x10 : way == 1 ? 0x20 : way == 2 ? 0x18 : 0x28)); op(0x4000 | fmt << 10 | dst << 7 | o); if (way == 3) op(20); break;
            }
            case 6:                                                                                                // operand in the instruction or in a data register
                if (rnd(2)) { const uint32_t f = (uint32_t[]){ 0, 1, 4, 6 }[rnd(4)]; if (f == 1) { op(0x2438); op(fp_operand(1)); op(0xF202); op(0x4000 | f << 10 | dst << 7 | o); } else { op(0xF200 | dn()); op(0x4000 | f << 10 | dst << 7 | o); } }
                else { const uint32_t f = (uint32_t[]){ 0, 1, 2, 4, 5, 6 }[rnd(6)]; const uint32_t a = fp_operand((int)f); op(0xF23C); op(0x4000 | f << 10 | dst << 7 | o); for (uint32_t i = 0; i < (f == 2 ? 6u : f == 5 ? 4u : f == 4 || f == 6 ? 1u : 2u); i++) op(mem[a + 2 * i] << 8 | mem[a + 2 * i + 1]); }
                break;
            case 7: {                                                                                              // results to memory
                const uint32_t f = (uint32_t[]){ 0, 1, 2, 5, 3 }[rnd(5)], way = rnd(3);
                op(0xF200 | (way == 0 ? 0x10 | rnd(4) : way == 1 ? 0x1C : 0x25)); op(0x6000 | f << 10 | src << 7 | (f == 3 ? rnd(2) ? rnd(18) : 128 - rnd(20) : 0)); break;
            }
            case 8: op(0xF200 | dn()); op(0x4000 | (uint32_t[]){ 0, 4, 6 }[rnd(3)] << 10 | dst << 7); op(0xF200 | (rnd(2) ? dn() : 0x10 | rnd(4))); op(0x6000 | (rnd(2) ? 4 : 6) << 10 | dst << 7); break;   // back as a byte or word, too big at times
            case 9: if (rnd(2)) { op(0xF225); op(0xE000 | rnd(256)); } else { op(0xF200 | 0x28 | rnd(4)); op(0xF000 | rnd(256)); op(rnd(64)); }     // fmovem out ...
                    if (rnd(2)) { op(0x7E00 | rnd(128)); op(0xF210 | rnd(4)); op(0xF800 | 7 << 4); } break;                                         // ... and with the list in d7
            case 10: if (rnd(2)) { op(0xF23C); op(0x9000); ol(rnd(4) << 4); } else { op(0xF225); op(0xA000 | 4 << 10); } break;      // rounding; control registers out
            case 11: { const uint32_t c = rnd(16);
                switch (rnd(3)) { case 0: op(0xF280 | c); op(4); op(0x5280 | dn()); break; case 1: op(0xF2C0 | c); ol(6); op(0x4680 | dn()); break; default: op(0xF240 | dn()); op(c); } break; }
        }
    }

    RandomProgram(uint32_t number, bool with_fp) : s(0x9E3779B97F4A7C15ull * (number + 1)), fp(with_fp), data_cache(number / 2 % 4) {
        for (int i = 0; i < 8; i++) rnd();
        l(0, 0x7F00); l(4, START);
        for (uint32_t v = 2; v < 256; v++) l(4 * v, HANDLER);
        w(HANDLER, 0x52B8); w(HANDLER + 2, TRAPS); w(HANDLER + 4, 0x4E73);                                         // every trap: counted, then on
        for (uint32_t a = DATA; a < DATA_END; a++) mem[a] = (uint8_t)rnd();
        for (int i = 0; i < 64; i++) l(POINTERS + 4 * i, DATA + 0x100 + rnd(0xD00));
        for (int i = 0; i < 10; i++) {                                                                             // sensible numbers in all seven formats
            double d = std::ldexp((double)(int32_t)rnd() / 3.0, (int)rnd(40) - 45); if (rnd(12) == 0) d = 0; if (rnd(12) == 0) d = rnd(2) ? INFINITY : -INFINITY; if (rnd(8) == 0) d = (int)rnd(20) - 10;
            const float f = (float)d; uint32_t u; std::memcpy(&u, &f, 4); uint64_t q; std::memcpy(&q, &d, 8);
            l(OPERANDS + 8 * i, rnd() >> rnd(30)); l(OPERANDS + 0x80 + 8 * i, u); l(OPERANDS + 0x280 + 8 * i, (uint32_t)(q >> 32)); l(OPERANDS + 0x284 + 8 * i, (uint32_t)q);
            w(OPERANDS + 0x200 + 8 * i, rnd()); w(OPERANDS + 0x300 + 8 * i, rnd());
            const uint32_t x = OPERANDS + 0x100 + 12 * i, p = OPERANDS + 0x180 + 12 * i, e = q >> 52 & 0x7FF;
            const uint64_t m = e ? 1ull << 63 | q << 11 >> 1 << 1 : 0;
            w(x, (q >> 63) << 15 | (e == 0x7FF ? 0x7FFF : e ? e - 1023 + 16383 : 0)); l(x + 4, (uint32_t)((e == 0x7FF ? 0 : m) >> 32)); l(x + 8, (uint32_t)(e == 0x7FF ? 0 : m));
            l(p, (uint32_t)rnd(2) << 31 | (uint32_t)rnd(2) << 30 | rnd(3) << 20 | rnd(10) << 16 | rnd(10));
            uint32_t y = 0, z = 0; for (int k = 0; k < 8; k++) { y = y << 4 | rnd(10); z = z << 4 | rnd(10); } l(p + 4, y); l(p + 8, z);
        }
        for (int i = 0; i < 6; i++) { op(0x203C | i << 9); ol(rnd() >> rnd(32)); }
        static const uint16_t caches[4] = { 0, 0x0101, 0x2101, 0x0100 };
        op(0x2E3C); ol(caches[number / 2 % 4]); op(0x4E7B); op(0x7002);
        if (fp) { op(0xF23C); op(0x9800); ol(0); ol(0); }
        if (fp) for (int i = 0; i < 8; i++) { op(0xF23C); op(0x4000 | i << 7); ol(rnd() >> rnd(28)); }
        for (int block = 0; block < 12; block++) { pointers(); for (int i = 0; i < 7; i++) if (fp && rnd(3)) floating(); else integer(); }
        op(0x40F8); op(RESULT + 0x40); op(0x48F8); op(0x7FFF); op(RESULT);                                         // sr, d0-a6, fp0-fp7, fpcr, fpsr
        if (fp) { op(0xF238); op(0xF0FF); op(RESULT + 0x50); op(0xF238); op(0xB800); op(RESULT + 0xB0); }
        op(0x4E72); op(0x2700);
        while (pc & 15) op(0x4E71);
        for (int i = 0; i < 16; i++) op(0x4E71);
    }
    // What is compared: all memory but the program and the stack; accrued exceptions are the chip's own business
    static void tidy(std::vector<uint8_t> &m) { for (int i = 0; i < 4; i++) if (i != 0) m[RESULT + 0xB4 + i] = 0; std::memset(&m[0x7000], 0, 0xF00); }
};
