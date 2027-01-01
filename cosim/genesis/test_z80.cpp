// The sound processor (rtl/genesis/jes68k_gen_z80.v) against our emulator.
//
// One instruction at a time: chip and emulator start with the same registers
// and memory. Afterwards all registers, every bus access in its order and the
// number of clock periods must be the same. Memory answers after a random time.
//
//   test_z80 [rounds] [seed]     rounds per opcode and prefix, default 400
//
// Where emulator/src/jes68k_z80.c differs from the documented Z80, documented()
// replaces its answer by the documented one; each case has a comment and is
// counted. Sources of these rules: Zilog's manual, "The Undocumented Z80
// Documented" (Sean Young) and the published measurements of the internal
// register WZ (MEMPTR) and of the flags while a block instruction repeats.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <utility>
#include "Vjes68k_gen_z80.h"
#include "Vjes68k_gen_z80___024root.h"
#include "verilated.h"
extern "C" {
#include "jes68k_z80.h"
}

enum { FC = 1, FN = 2, FP = 4, FX = 8, FH = 16, FY = 32, FZ = 64, FS = 128 };

struct Access { char kind; uint16_t a; uint8_t d; };           // R, W, I (IN), O (OUT)
struct Log {
    int n; Access e[256];
    void add(char k, uint16_t a, uint8_t d) { if (n < 256) e[n++] = { k, a, d }; }
};

static Vjes68k_gen_z80 *dut;
#define CORE(name) (dut->rootp->jes68k_gen_z80__DOT__##name)

static uint8_t  mem_ref[65536], mem_dut[65536];
static Log      ref, got;
static jes68k_z80_t z;                                          // the emulator's Z80
static uint16_t ref_wz;                                        // WZ, which the emulator does not have
static uint32_t io_seed;
static long     clocks, instrs, intr_taken, grants;
static int      bad;
static int      used;                                          // clocks without the memory for one instruction
static double   room = 1e9;                                    // clocks that the memory may take per bus cycle at 3.58 MHz
static int      room_op;

// ---------------------------------------------------------------------------
static uint32_t rnd_state = 1;
static uint32_t rnd32() { rnd_state ^= rnd_state << 13; rnd_state ^= rnd_state >> 17; rnd_state ^= rnd_state << 5; return rnd_state; }
static int rnd(int n) { return (int)((rnd32() >> 3) % (uint32_t)n); }
static uint8_t rnd8() {                                        // the edges more often than by chance
    static const uint8_t edge[12] = { 0, 1, 2, 0x0F, 0x10, 0x7F, 0x80, 0x81, 0x99, 0xF0, 0xFE, 0xFF };
    return rnd(4) ? rnd(256) : edge[rnd(12)];
}
static uint16_t rnd16() { return rnd(16) ? (uint16_t)(rnd8() << 8 | rnd8()) : (uint16_t)rnd(3); }

static void fail(const char *what) { if (bad++ < 20) printf("  %s\n", what); }

static uint8_t io_value(uint16_t port) { uint32_t h = (io_seed ^ port) * 2654435761u; uint8_t v = h >> 24; return (h & 7) ? v : (h & 8) ? 0 : 0x80; }

// ---------------------------------------------------------------------------
// The bus around the chip, and the rules that hold on every clock
// ---------------------------------------------------------------------------
enum { CEN_ALWAYS, CEN_RANDOM, CEN_REAL, CEN_OFF };
static int  cen_mode = CEN_ALWAYS, max_wait = 3;
static bool random_grants, slow_bus;
static bool in_cycle; static int wait_left;
static Access cyc_now; static bool was_done;
static int  no_grant, no_release;
static int  cen_acc;
static int  balance; static long cens, cycles_done;            // our own account of the speed
static bool check_speed, fresh_instr; static int idle_since, latest;

static void tick() {
    dut->ack = 0; dut->rdata = rnd(256);
    if (dut->req) {
        char k = dut->io ? (dut->we ? 'O' : 'I') : (dut->we ? 'W' : 'R');
        if (!in_cycle) {
            in_cycle = true; cyc_now = { k, dut->addr, dut->wdata };
            wait_left = slow_bus ? 40 : rnd(max_wait + 1);
        } else if (cyc_now.kind != k || cyc_now.a != dut->addr || (dut->we && cyc_now.d != dut->wdata)) fail("a bus cycle changes before the answer");
        if (dut->busack) fail("a bus cycle while the bus is granted");
        if (wait_left == 0) {
            uint8_t v = k == 'R' ? mem_dut[dut->addr] : k == 'I' ? io_value(dut->addr) : dut->wdata;
            if (k == 'W') mem_dut[dut->addr] = v;
            if (!dut->we) dut->rdata = v;
            got.add(k, dut->addr, v);
            dut->ack = 1; in_cycle = false;
        } else wait_left--;
    } else if (in_cycle) { fail("a bus cycle ends without an answer"); in_cycle = false; }

    if (random_grants) { if (dut->busreq ? rnd(12) == 0 : rnd(40) == 0) dut->busreq = !dut->busreq; }
    no_grant   = (dut->busreq && !dut->req && !dut->busack) ? no_grant + 1 : 0;
    no_release = (!dut->busreq && dut->busack) ? no_release + 1 : 0;
    if (no_grant == 3) fail("the bus is free but not granted");
    if (no_release == 3) fail("the grant does not end");

    switch (cen_mode) {
        case CEN_ALWAYS: dut->cen = 1; break;
        case CEN_RANDOM: dut->cen = rnd(2); break;
        case CEN_REAL:   cen_acc += 3579545; dut->cen = cen_acc >= 50000000; if (dut->cen) cen_acc -= 50000000; break;
        default:         dut->cen = 0;
    }
    bool had_req = dut->req, had_ack = dut->busack;
    dut->clk = 0; dut->eval();
    dut->clk = 1; dut->eval();
    clocks++;

    if (check_speed) {
        // an instruction begins with its first bus cycle
        if (fresh_instr && dut->req && !had_req) {
            if (balance > 0) fail("an instruction starts too early");
            if (balance < latest) latest = balance;
            fresh_instr = false; idle_since = 0;
        } else if (fresh_instr && balance <= 0 && !dut->busreq && !had_ack && ++idle_since == 8) fail("an instruction starts too late");
    }
    if (dut->cen) { cens++; if (balance > -32) balance--; }
    if (dut->instr_done) {
        if (was_done) fail("instr_done for more than one clock");
        balance += dut->instr_cycles; cycles_done += dut->instr_cycles;
        fresh_instr = !dut->halted; idle_since = 0;
    }
    was_done = dut->instr_done;
    if (dut->busack && !had_ack) grants++;
}

// The chip up to the end of one instruction. A second DD or FD in front of an
// instruction counts as an instruction of its own there, but not in the
// emulator: add them up.
static int run_instr() {
    int c = 0; bool on = false; used = 0;
    for (int t = 0; ; t++) {
        bool waiting = dut->req;
        tick();
        dut->nmi = 0;
        if (dut->req) on = true;
        if (on && !waiting && !dut->busack && !dut->busreq) used++;
        if (dut->instr_done) {
            c += dut->instr_cycles;
            if (!CORE(chain)) return c;
        }
        if (t > 60000) { printf("[FAIL] an instruction never ends (%02X %02X %02X %02X)\n", got.e[0].d, got.e[1].d, got.e[2].d, got.e[3].d); exit(1); }
    }
}

// ---------------------------------------------------------------------------
// Registers of the chip. BC, DE, HL and their second set are in one small
// memory; EXX and EX DE,HL only change which entry is which.
// ---------------------------------------------------------------------------
static int at_bc(int set) { return set * 4; }
static int at_de(int set) { return set * 4 + ((CORE(sw) >> set & 1) ? 2 : 1); }
static int at_hl(int set) { return set * 4 + ((CORE(sw) >> set & 1) ? 1 : 2); }
enum { AT_SP = 3, AT_AF2 = 7, AT_IX = 10, AT_IY = 11 };
static uint16_t rf(int n) { return (uint16_t)(CORE(rfh)[n] << 8 | CORE(rfl)[n]); }
static void rf(int n, uint8_t h, uint8_t l) { CORE(rfh)[n] = h; CORE(rfl)[n] = l; }

static void put_state(const jes68k_z80_t &s, uint16_t wz) {
    int k = rnd(2); CORE(bank) = k; CORE(sw) = rnd(4);
    CORE(acc) = s.a; CORE(flg) = s.f; rf(AT_AF2, s.a2, s.f2);
    rf(at_bc(k), s.b, s.c); rf(at_de(k), s.d, s.e); rf(at_hl(k), s.h, s.l);
    rf(at_bc(!k), s.b2, s.c2); rf(at_de(!k), s.d2, s.e2); rf(at_hl(!k), s.h2, s.l2);
    rf(AT_IX, s.ix >> 8, s.ix); rf(AT_IY, s.iy >> 8, s.iy); rf(AT_SP, s.sp >> 8, s.sp);
    CORE(pc) = s.pc; CORE(wz) = wz; CORE(ireg) = s.i; CORE(rreg) = s.r;
    CORE(im) = s.im; CORE(iff1) = s.iff1; CORE(iff2) = s.iff2; CORE(eidly) = s.ei_delay;
}

struct Field { const char *name; uint16_t want, have; };
static int fields(Field *f) {
    int k = CORE(bank), n = 0;
    auto add = [&](const char *name, uint16_t want, uint16_t have) { f[n++] = { name, want, have }; };
    auto w = [](uint8_t h, uint8_t l) { return (uint16_t)(h << 8 | l); };
    add("A", z.a, CORE(acc)); add("F", z.f, CORE(flg)); add("AF'", w(z.a2, z.f2), rf(AT_AF2));
    add("BC", w(z.b, z.c), rf(at_bc(k))); add("DE", w(z.d, z.e), rf(at_de(k))); add("HL", w(z.h, z.l), rf(at_hl(k)));
    add("BC'", w(z.b2, z.c2), rf(at_bc(!k))); add("DE'", w(z.d2, z.e2), rf(at_de(!k))); add("HL'", w(z.h2, z.l2), rf(at_hl(!k)));
    add("IX", z.ix, rf(AT_IX)); add("IY", z.iy, rf(AT_IY)); add("SP", z.sp, rf(AT_SP)); add("PC", z.pc, CORE(pc));
    add("WZ", ref_wz, CORE(wz)); add("I", z.i, CORE(ireg)); add("R", z.r, CORE(rreg)); add("IM", z.im, CORE(im));
    add("IFF1", z.iff1, CORE(iff1)); add("IFF2", z.iff2, CORE(iff2)); add("EI delay", z.ei_delay, CORE(eidly)); add("halted", z.halted, dut->halted);
    return n;
}

// ---------------------------------------------------------------------------
// The documented Z80 where the emulator differs
// ---------------------------------------------------------------------------
enum { D_DDCB, D_BIT, D_REP, D_BLOCKIO, D_NMI, D_PUSH, D_EXSP, D_COUNT };
static const char *const diff_name[D_COUNT] = {
    "DD CB / FD CB take 4 clock periods too many",
    "BIT n,(HL): flags 3 and 5 from H instead of WZ",
    "LDIR/LDDR/CPIR/CPDR while repeating: flags 3 and 5 not from PC",
    "INI/IND/OUTI/OUTD and repeating forms: S, H, P, N, C, 3, 5 simplified",
    "NMI overwrites IFF2",
    "PUSH, CALL, RST, interrupts: low byte written before the high byte",
    "EX (SP),HL/IX/IY: low byte written before the high byte" };
static long diff_seen[D_COUNT];

static bool even(int v) { v &= 0xFF; v ^= v >> 4; v ^= v >> 2; v ^= v >> 1; return !(v & 1); }
static void set_f(int d, uint8_t f) { if (z.f != f) { diff_seen[d]++; z.f = f; } }
static void high_byte_first(int d, int at) { diff_seen[d]++; std::swap(ref.e[at], ref.e[at + 1]); }

static void documented(const jes68k_z80_t &b, int &cyc) {
    // An NMI only clears IFF1. IFF2 keeps its value, or a second NMI would lose it.
    if (b.nmi_pending) {
        if (z.iff2 != b.iff2) { diff_seen[D_NMI]++; z.iff2 = b.iff2; }
        z.ei_delay = false;                                    // no effect: interrupts are off now
        high_byte_first(D_PUSH, 0); ref_wz = z.pc; return;
    }
    if (b.irq_line && b.iff1 && !b.ei_delay) { high_byte_first(D_PUSH, 0); ref_wz = z.pc; return; }
    if (b.halted) return;

    int i = 0, idx = 0;
    while (ref.e[i].d == 0xDD || ref.e[i].d == 0xFD) idx = ref.e[i++].d == 0xDD ? 1 : 2;
    const uint8_t op = ref.e[i].d, n1 = ref.e[i + 1].d, n2 = ref.e[i + 2].d, n3 = ref.e[i + 3].d;
    const uint16_t bc = b.b << 8 | b.c, de = b.d << 8 | b.e, hl0 = b.h << 8 | b.l;
    const uint16_t hl = idx == 1 ? b.ix : idx == 2 ? b.iy : hl0;
    const uint16_t ea = hl + (int8_t)n1, nn = n2 << 8 | n1;
    const int x = op >> 6, y = op >> 3 & 7, r = op & 7;

    if (op == 0xCB && idx) {
        // 23 clock periods, 20 for BIT; the emulator counts the prefix twice.
        cyc -= 4; diff_seen[D_DDCB]++; ref_wz = ea; return;
    }
    if (op == 0xCB) {
        // BIT n,(HL): bits 3 and 5 are those of WZ, high byte.
        if ((n1 & 0xC7) == 0x46) set_f(D_BIT, (z.f & ~(FX | FY)) | (ref_wz >> 8 & (FX | FY)));
        return;
    }
    if (op == 0xED) {
        const int r2 = n1 & 7, y2 = n1 >> 3 & 7; const bool dec = n1 & 8, rep = z.pc == (uint16_t)(b.pc + i);
        if ((n1 & 0xC0) == 0x40) {
            if (r2 <= 1) ref_wz = bc + 1;
            else if (r2 == 2) ref_wz = hl0 + 1;
            else if (r2 == 3) ref_wz = (n3 << 8 | n2) + 1;
            else if (r2 == 5) ref_wz = z.pc;
            else if (r2 == 7 && (y2 == 4 || y2 == 5)) ref_wz = hl0 + 1;
        } else if ((n1 & 0xE4) == 0xA0) {
            if (r2 == 1) ref_wz += dec ? -1 : 1;
            if (r2 == 2) ref_wz = bc + (dec ? -1 : 1);
            if (r2 == 3) ref_wz = (z.b << 8 | z.c) + (dec ? -1 : 1);
            if (r2 >= 2) {
                // The byte is added to C+1 or C-1 (IN) or to the new L (OUT);
                // that sum gives C, H and P, the byte N, and the new B S, Z, 5, 3.
                int k = n2 + (r2 == 2 ? (uint8_t)(b.c + (dec ? -1 : 1)) : z.l);
                uint8_t f = (z.b & (FS | FY | FX)) | (z.b ? 0 : FZ) | (n2 & 0x80 ? FN : 0) | (k > 255 ? FH | FC : 0) | (even((k & 7) ^ z.b) ? FP : 0);
                if (rep) {
                    // While it repeats: 5 and 3 from PC, and H and P once more.
                    f = (f & ~(FX | FY)) | (z.pc >> 8 & (FX | FY));
                    int adj = !(f & FC) ? 0 : (n2 & 0x80) ? -1 : 1;
                    if (!even((z.b + adj) & 7)) f ^= FP;
                    f &= ~FH;
                    if (adj == -1 && (z.b & 15) == 0) f |= FH;
                    if (adj == 1 && (z.b & 15) == 15) f |= FH;
                }
                set_f(D_BLOCKIO, f);
            } else if (rep) {
                // LDIR, CPIR...: bits 5 and 3 come from PC as long as it repeats.
                set_f(D_REP, (z.f & ~(FX | FY)) | (z.pc >> 8 & (FX | FY)));
            }
            if (rep) ref_wz = z.pc + 1;
        }
        return;
    }

    if (idx && ((x == 0 && (r >= 4 && r <= 6) && y == 6) || (x == 1 && (y == 6) != (r == 6)) || (x == 2 && r == 6))) ref_wz = ea;
    else if (op == 0x02 || op == 0x12) ref_wz = b.a << 8 | (uint8_t)((y ? de : bc) + 1);
    else if (op == 0x0A || op == 0x1A) ref_wz = (y == 3 ? de : bc) + 1;
    else if (op == 0x22 || op == 0x2A || op == 0x3A) ref_wz = nn + 1;
    else if (op == 0x32) ref_wz = b.a << 8 | (uint8_t)(n1 + 1);
    else if (x == 0 && r == 1 && (y & 1)) ref_wz = hl + 1;
    else if (x == 0 && r == 0 && y >= 2) { if (y == 2 ? z.b != 0 : cyc == 12 + 4 * i) ref_wz = z.pc; }
    else if (op == 0xC9 || (x == 3 && r == 0 && cyc == 11 + 4 * i)) ref_wz = z.pc;
    else if (op == 0xC3 || op == 0xCD || (x == 3 && (r == 2 || r == 4))) ref_wz = nn;
    else if (x == 3 && r == 7) ref_wz = z.pc;
    else if (op == 0xD3) ref_wz = b.a << 8 | (uint8_t)(n1 + 1);
    else if (op == 0xDB) ref_wz = (b.a << 8 | n1) + 1;
    else if (op == 0xE3) ref_wz = idx == 1 ? z.ix : idx == 2 ? z.iy : (uint16_t)(z.h << 8 | z.l);

    // The stack grows down: the high byte is written first. This matters when
    // the stack lies on registers of another chip.
    if (x == 3 && (r == 7 || (r == 5 && !(y & 1)) || op == 0xCD || (r == 4 && cyc == 17 + 4 * i))) high_byte_first(D_PUSH, ref.n - 2);
    if (op == 0xE3) high_byte_first(D_EXSP, ref.n - 2);
}

// ---------------------------------------------------------------------------
// One instruction in both, then compare
// ---------------------------------------------------------------------------
static uint8_t ref_read(void *, uint16_t a) { ref.add('R', a, mem_ref[a]); return mem_ref[a]; }
static void    ref_write(void *, uint16_t a, uint8_t v) { ref.add('W', a, v); mem_ref[a] = v; }
static uint8_t ref_in(void *, uint16_t p) { uint8_t v = io_value(p); ref.add('I', p, v); return v; }
static void    ref_out(void *, uint16_t p, uint8_t v) { ref.add('O', p, v); }

static void step() {
    const jes68k_z80_t b = z; const uint16_t wz0 = ref_wz;
    ref.n = got.n = 0; io_seed = rnd32();
    int want = jes68k_z80_step(&z);
    if (b.nmi_pending || (b.irq_line && b.iff1 && !b.ei_delay)) intr_taken++;
    documented(b, want);
    int have = run_instr();
    instrs++;
    if (got.n) {                                               // 4: from instr_done to the first bus cycle
        double m = (have * 50.0 / 3.579545 - used - 4) / got.n;
        if (m < room) { room = m; room_op = got.e[0].d << 8 | got.e[1].d; }
    }

    char msg[1600]; int n = 0;
    Field f[32]; int nf = fields(f);
    for (int i = 0; i < nf; i++) if (f[i].want != f[i].have) n += snprintf(msg + n, sizeof msg - n, " %s=%04X, should be %04X;", f[i].name, f[i].have, f[i].want);
    if (want != have) n += snprintf(msg + n, sizeof msg - n, " %d clock periods, should be %d;", have, want);
    bool same = ref.n == got.n;
    for (int i = 0; same && i < ref.n; i++) same = ref.e[i].kind == got.e[i].kind && ref.e[i].a == got.e[i].a && ref.e[i].d == got.e[i].d;
    if (!same) {
        n += snprintf(msg + n, sizeof msg - n, " bus");
        for (int i = 0; i < got.n && i < 12; i++) n += snprintf(msg + n, sizeof msg - n, " %c%04X=%02X", got.e[i].kind, got.e[i].a, got.e[i].d);
        n += snprintf(msg + n, sizeof msg - n, ", should be");
        for (int i = 0; i < ref.n && i < 12; i++) n += snprintf(msg + n, sizeof msg - n, " %c%04X=%02X", ref.e[i].kind, ref.e[i].a, ref.e[i].d);
    }
    if (n) {
        char line[2000]; const char *what = b.nmi_pending ? "NMI" : (b.irq_line && b.iff1 && !b.ei_delay) ? "interrupt" : b.halted ? "HALT" : "opcode";
        snprintf(line, sizeof line, "%s %02X %02X %02X %02X (A=%02X F=%02X BC=%02X%02X DE=%02X%02X HL=%02X%02X WZ=%04X):%s", what, ref.e[0].d, ref.e[1].d, ref.e[2].d, ref.e[3].d, b.a, b.f, b.b, b.c, b.d, b.e, b.h, b.l, wz0, msg);
        fail(line);
        if (bad >= 20) { printf("[FAIL] sound processor: stopped after %d differences\n", bad); exit(1); }
        // go on from the same state
        put_state(z, ref_wz); memcpy(mem_dut, mem_ref, 65536);
        CORE(hlt) = z.halted;
    }
}

static void reset_both() {
    dut->z_reset = 1; tick(); while (dut->req) tick();
    tick(); dut->z_reset = 0;
    jes68k_z80_reset(&z); ref_wz = 0; dut->irq = 0;
    memcpy(mem_ref, mem_dut, 65536);
}
static void same_memory(const char *where) { if (memcmp(mem_ref, mem_dut, 65536)) { char b[80]; snprintf(b, 80, "memory differs after %s", where); fail(b); } }
static void poke(uint16_t a, uint8_t v) { mem_ref[a] = mem_dut[a] = v; }
static void random_state() {
    z.a = rnd8(); z.f = rnd(256); z.b = rnd8(); z.c = rnd8(); z.d = rnd8(); z.e = rnd8(); z.h = rnd8(); z.l = rnd8();
    z.a2 = rnd(256); z.f2 = rnd(256); z.b2 = rnd(256); z.c2 = rnd(256); z.d2 = rnd(256); z.e2 = rnd(256); z.h2 = rnd(256); z.l2 = rnd(256);
    if (!rnd(6)) { z.b = 0; z.c = 1 + rnd(2); }                // the end of a block instruction
    if (!rnd(6)) z.b = 1;
    z.ix = rnd16(); z.iy = rnd16(); z.sp = rnd16(); z.pc = rnd16(); z.i = rnd8(); z.r = rnd8(); z.im = rnd(3);
    z.iff1 = rnd(2); z.iff2 = rnd(2); z.ei_delay = !rnd(8);
    ref_wz = rnd16();
}

// Every opcode behind every prefix
static void all_opcodes(int rounds) {
    static const uint8_t pre[7][2] = { {0, 0}, {0xCB, 0}, {0xED, 0}, {0xDD, 0}, {0xFD, 0}, {0xDD, 0xCB}, {0xFD, 0xCB} };
    static const char *const name[7] = { "no prefix", "CB", "ED", "DD", "FD", "DD CB", "FD CB" };
    for (int p = 0; p < 7; p++) {
        long before = bad;
        for (int k = 0; k < rounds; k++) for (int op = 0; op < 256; op++) {
            random_state();
            uint16_t a = z.pc;
            if (pre[p][0]) poke(a++, pre[p][0]);
            if (pre[p][1]) { poke(a++, pre[p][1]); poke(a++, rnd8()); }
            poke(a++, op); for (int i = 0; i < 3; i++) poke(a++, rnd8());
            z.irq_line = !rnd(32); dut->irq = z.irq_line;
            if (!rnd(64)) { z.nmi_pending = true; dut->nmi = 1; }
            put_state(z, ref_wz);
            max_wait = rnd(4) ? 3 : 15;
            step();
            if (z.halted) { z.halted = false; CORE(hlt) = 0; }
        }
        same_memory(name[p]);
        printf("  %-9s 256 opcodes, %d times each%s\n", name[p], rounds, bad == before ? "" : ": differences");
    }
    z.irq_line = false; dut->irq = 0;
}

// Random programs with interrupts, bus grants and resets; nothing is set from
// outside between the instructions
static void programs(int count) {
    for (int k = 0; k < count; k++) {
        for (int i = 0; i < 65536; i++) mem_dut[i] = rnd(256);
        for (int i = 0; i < 9000; i++) {
            static const uint8_t often[24] = { 0xCB, 0xED, 0xDD, 0xFD, 0xFB, 0xFB, 0xFB, 0x76, 0xD9, 0xEB, 0x08, 0xE3, 0xC9, 0xC5, 0xF1, 0x10, 0x7E, 0x77, 0xED, 0xDD, 0xFB, 0xE1, 0x46, 0x34 };
            mem_dut[rnd(65536)] = often[rnd(24)];
        }
        random_grants = false; dut->busreq = 0; while (dut->busack) tick();
        reset_both();
        random_grants = k & 1; cen_mode = k % 3 == 2 ? CEN_RANDOM : CEN_ALWAYS; max_wait = rnd(3) ? 2 : 12;
        for (int i = 0; i < 500; i++) {
            if (!rnd(6)) { z.irq_line = rnd(2); dut->irq = z.irq_line; }
            if (!rnd(50)) { z.nmi_pending = true; dut->nmi = 1; }
            step();
            // a reset in the middle of an instruction
            if (!rnd(200)) { for (int c = rnd(30); c > 0; c--) tick(); reset_both(); }
            if (z.halted && !z.irq_line && !rnd(5)) { z.irq_line = true; dut->irq = 1; }
        }
        same_memory("a program");
    }
    random_grants = false; dut->busreq = 0; dut->irq = 0; z.irq_line = false; cen_mode = CEN_ALWAYS; max_wait = 3;
    printf("  %d random programs of 500 instructions\n", count);
}

// ---------------------------------------------------------------------------
// Single cases with the expected result written down here
// ---------------------------------------------------------------------------
static void check(bool ok, const char *what) { char b[300]; snprintf(b, 300, "WRONG: %s", what); if (ok) printf("  ok: %s\n", what); else fail(b); }
static void start(std::initializer_list<int> code) {
    memset(mem_dut, 0, 65536); uint16_t a = 0; for (int v : code) mem_dut[a++] = v;
    dut->busreq = 0; dut->irq = 0; dut->nmi = 0; cen_mode = CEN_ALWAYS;
    reset_both();
}
static int run(int n) { int c = 0; got.n = 0; while (n--) c += run_instr(); return c; }
static bool did(int at, char kind, uint16_t a, int d = -1) { return at < got.n && got.e[at].kind == kind && got.e[at].a == a && (d < 0 || got.e[at].d == d); }

static void until_req() {
    for (int i = 0; !dut->req; i++) { if (i > 1000) { printf("[FAIL] the chip starts no bus cycle\n"); exit(1); } tick(); }
}
static void single_cases() {
    // LD SP,8000 ; IM 1 ; EI ; NOP ; NOP
    start({ 0x31, 0x00, 0x80, 0xED, 0x56, 0xFB, 0x00, 0x00 });
    dut->irq = 1; run(3); run(1);
    bool ok = got.n == 1 && did(0, 'R', 6); int c = run(1);
    check(ok && c == 13 && did(0, 'W', 0x7FFF, 0) && did(1, 'W', 0x7FFE, 7) && CORE(pc) == 0x38 && !CORE(iff1), "after EI one more instruction, then the interrupt (IM 1, 13 clock periods)");

    // LD SP,8000 ; EI ; EI ; EI ; NOP ; NOP
    start({ 0x31, 0x00, 0x80, 0xFB, 0xFB, 0xFB, 0x00, 0x00 });
    dut->irq = 1; run(1); run(4); ok = got.n == 4 && did(3, 'R', 6); run(1);
    check(ok && did(1, 'W', 0x7FFE, 7), "a row of EI holds the interrupt back");

    // LD SP,8000 ; LD A,12 ; LD I,A ; IM 2 ; EI ; NOP
    start({ 0x31, 0x00, 0x80, 0x3E, 0x12, 0xED, 0x47, 0xED, 0x5E, 0xFB, 0x00 });
    mem_dut[0x12FF] = 0x34; mem_dut[0x1300] = 0x56; dut->irq = 1; run(6); c = run(1);
    check(c == 19 && did(0, 'W', 0x7FFF, 0) && did(1, 'W', 0x7FFE, 11) && did(2, 'R', 0x12FF) && did(3, 'R', 0x1300) && CORE(pc) == 0x5634, "IM 2 takes the address at I:FF (19 clock periods)");

    start({ 0x31, 0x00, 0x80, 0xFB, 0x00 }); dut->irq = 1; run(3); c = run(1);
    check(c == 13 && CORE(pc) == 0x38, "IM 0 with FF on the bus is RST 38 (13 clock periods)");

    // LD SP,8000 ; IM 1 ; EI ; HALT ; NOP
    start({ 0x31, 0x00, 0x80, 0xED, 0x56, 0xFB, 0x76, 0x00 });
    run(3); ok = !dut->halted; run(1); ok = ok && dut->halted; int r0 = CORE(rreg); c = run(5);
    ok = ok && dut->halted && c == 20 && got.n == 0 && CORE(rreg) == r0 + 5; dut->irq = 1; run(1);
    check(ok && !dut->halted && did(1, 'W', 0x7FFE, 7) && CORE(pc) == 0x38, "HALT waits, counts R and ends with an interrupt");

    // LD SP,8000 ; HALT ; interrupts off
    start({ 0x31, 0x00, 0x80, 0x76, 0x00 });
    run(2); dut->irq = 1; run(3); ok = dut->halted && got.n == 0; dut->nmi = 1; c = run(1);
    check(ok && !dut->halted && c == 11 && did(1, 'W', 0x7FFE, 4) && CORE(pc) == 0x66, "HALT with interrupts off ends only with an NMI (11 clock periods)");

    // LD SP,8000 ; IM 1 ; EI ; NOP... ; an RETN at 66
    start({ 0x31, 0x00, 0x80, 0xED, 0x56, 0xFB }); mem_dut[0x66] = 0x00; mem_dut[0x67] = 0xED; mem_dut[0x68] = 0x45;
    run(4); dut->nmi = 1; run(1); ok = CORE(pc) == 0x66 && !CORE(iff1) && CORE(iff2); dut->irq = 1; run(1);
    ok = ok && got.n == 1 && did(0, 'R', 0x66); dut->nmi = 1; run(1); ok = ok && CORE(pc) == 0x66 && CORE(iff2);
    run(2); ok = ok && CORE(iff1) && CORE(pc) == 0x67; run(1);
    check(ok && CORE(pc) == 0x38, "NMI in an NMI keeps IFF2, RETN brings interrupts back");

    start({ 0x31, 0x00, 0x80, 0xFB, 0x00, 0x00 }); run(3); dut->irq = 1; dut->nmi = 1; run(1);
    check(CORE(pc) == 0x66 && !dut->halted, "an NMI goes before an interrupt");

    // an interrupt line that is active only during an instruction is not remembered, an NMI edge is
    start({ 0x31, 0x00, 0x80, 0xFB, 0x00, 0x21, 0, 0, 0x00 }); run(3); slow_bus = true; got.n = 0;
    for (int i = 0; i < 50; i++) tick();
    dut->irq = 1; for (int i = 0; i < 10; i++) tick(); dut->irq = 0;
    slow_bus = false; run(1); got.n = 0; run(1);
    check(got.n == 1 && did(0, 'R', 8), "a short interrupt signal during an instruction is not remembered");
    start({ 0x31, 0x00, 0x80, 0x21, 0, 0, 0x00, 0x00 }); run(1); slow_bus = true;
    for (int i = 0; i < 50; i++) tick();
    dut->nmi = 1; for (int i = 0; i < 10; i++) tick(); dut->nmi = 0;
    slow_bus = false; run(1); run(1); ok = CORE(pc) == 0x66;
    dut->nmi = 1; got.n = 0; for (int i = 0; got.n < 5 && i < 400; i++) tick();        // held for several instructions
    ok = ok && did(0, 'W', 0x7FFD, 0) && did(1, 'W', 0x7FFC, 0x66) && did(2, 'R', 0x66) && did(3, 'R', 0x67) && did(4, 'R', 0x68);
    dut->nmi = 0;
    check(ok, "an NMI edge is remembered and counts once, however long it is");

    // DD FD DD in front of LD HL,nn: the last one counts, no interrupt in between
    start({ 0x31, 0x00, 0x80, 0xFB, 0xDD, 0xFD, 0xDD, 0x21, 0x34, 0x12, 0x00 }); dut->irq = 1; run(2); c = run(1);
    ok = c == 22 && got.n == 6 && rf(AT_IX) == 0x1234 && rf(at_hl(0)) == 0 && rf(AT_IY) == 0xFFFF && CORE(rreg) == 6; run(1);
    check(ok && CORE(pc) == 0x38, "several DD/FD: the last one counts, no interrupt in between");

    // bus grant: not before the answer to a running bus cycle, then no new one
    start({ 0x21, 0x34, 0x12, 0x22, 0x00, 0x40, 0x00 }); slow_bus = true; until_req(); for (int i = 0; i < 5; i++) tick();
    dut->busreq = 1; int t = 0; while (!dut->busack && t < 200) { if (!dut->req) break; tick(); t++; }
    ok = t > 20 && dut->busack && !dut->req; slow_bus = false; got.n = 0; for (int i = 0; i < 500; i++) { tick(); if (dut->req || !dut->busack) ok = false; }
    dut->busreq = 0; got.n = 0; run(2);
    check(ok && mem_dut[0x4000] == 0x34 && mem_dut[0x4001] == 0x12, "a bus grant waits for the running bus cycle and stops the processor");

    // reset during a bus cycle: the cycle still ends in order
    start({ 0x3E, 0x55, 0xFB, 0xD9, 0x01, 0x34, 0x12, 0x32, 0x00, 0x50, 0x00 }); run(4); slow_bus = true; got.n = 0;
    for (int i = 0; got.n < 3 && i < 1000; i++) tick(); until_req(); for (int i = 0; i < 3; i++) tick();
    ok = dut->req && dut->we && dut->addr == 0x5000; dut->z_reset = 1; tick(); dut->z_reset = 0; for (int i = 0; i < 20; i++) tick();
    ok = ok && dut->req && dut->we; slow_bus = false; wait_left = 0; tick(); got.n = 0; t = 0; while (!dut->req && t < 100) { tick(); t++; }
    jes68k_z80_reset(&z); ref_wz = 0; Field f[32]; int nf = fields(f);
    for (int i = 0; i < nf; i++) if (f[i].want != f[i].have && strcmp(f[i].name, "PC") && strcmp(f[i].name, "R")) ok = false;
    ok = ok && CORE(pc) == 1 && CORE(rreg) == 1;               // the first instruction has begun
    check(ok && dut->req && !dut->we && dut->addr == 0, "a reset of one clock during a bus cycle: the cycle ends, all registers as after power on, start at 0");
    dut->z_reset = 1; for (int i = 0; i < 100; i++) { tick(); if (i > 5 && dut->req) ok = false; }
    dut->busreq = 1; tick(); tick(); ok = ok && dut->busack; dut->z_reset = 0; for (int i = 0; i < 100; i++) { tick(); if (dut->req || !dut->busack) ok = false; }
    dut->busreq = 0; run(1);
    check(ok && did(0, 'R', 0) && did(1, 'R', 1, 0x55), "no bus cycle during reset, and a bus grant is possible then");
}

// ---------------------------------------------------------------------------
// Speed: 3.58 MHz at a 50 MHz clock
// ---------------------------------------------------------------------------
static void speed(int count) {
    for (int i = 0; i < 65536; i++) { do mem_dut[i] = rnd(256); while (mem_dut[i] == 0x76); }
    dut->busreq = 0; reset_both(); cen_mode = CEN_OFF; step();
    balance = dut->instr_cycles; cens = 0; cycles_done = dut->instr_cycles; check_speed = true; fresh_instr = true; idle_since = 0; cen_mode = CEN_REAL; max_wait = 8;
    long n0 = instrs; latest = 0;
    for (int i = 0; i < count; i++) {
        if (z.halted) { z.nmi_pending = true; dut->nmi = 1; }
        step();
    }
    long ahead = cycles_done - cens; char b[200];
    snprintf(b, 200, "3.58 MHz: %ld instructions, %ld clock periods in %ld (an instruction starts at most %d too late)", instrs - n0, cycles_done, cens, -latest);
    check(ahead >= -32 && ahead <= 60 && latest >= -2, b);

    // a long bus grant is not caught up
    check_speed = false; dut->busreq = 1; for (int i = 0; i < 200000; i++) tick();
    cen_mode = CEN_OFF; tick(); long c0 = cycles_done; dut->busreq = 0; got.n = 0; for (int i = 0; i < 5000; i++) tick();
    snprintf(b, 200, "after a bus grant of 14000 clock periods only %ld are caught up", cycles_done - c0);
    check(cycles_done - c0 >= 20 && cycles_done - c0 <= 32 + 23, b);
    cen_mode = CEN_ALWAYS; max_wait = 3; memcpy(mem_ref, mem_dut, 65536);
}

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 400; if (argc > 2) rnd_state = atoi(argv[2]) | 1;
    dut = new Vjes68k_gen_z80;
    jes68k_z80_init(&z, nullptr, ref_read, ref_write, ref_in, ref_out);
    dut->rst_n = 0; dut->eval(); for (int i = 0; i < 4; i++) tick(); dut->rst_n = 1;
    if (dut->req) fail("a bus cycle during reset");
    ref_wz = 0; step();                                        // memory is empty: a NOP, and all registers after reset

    single_cases();
    reset_both(); step();
    all_opcodes(rounds);
    programs(rounds);
    speed(30000);

    printf("  %ld instructions, %ld interrupts, %ld bus grants, %ld clocks; at full speed a bus cycle may take %.0f clocks (%04X)\n", instrs, intr_taken, grants, clocks, room, room_op);
    printf("  the emulator differs from the documented Z80, how often seen:\n");
    for (int i = 0; i < D_COUNT; i++) printf("    %8ld  %s\n", diff_seen[i], diff_name[i]);
    if (bad || room < 20) { printf("[FAIL] sound processor against the emulator: %d differences\n", bad); return 1; }
    printf("[PASS] sound processor does the same as the emulator\n");
    return 0;
}
