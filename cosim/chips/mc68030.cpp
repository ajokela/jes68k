#include "mc68030.h"
#include <csetjmp>
#include "m68k.h"

extern "C" {
int  mc68030_core_stopped(void);
int  mc68030_core_mask(void);
int  mc68030_core_waiting(void);
void mc68030_core_abort(void);
void mc68030_core_go(unsigned pc);
int  m68kx_translate(unsigned la, unsigned fc, int is_write, int is_rmw, unsigned *pa, int *ci);
void m68kx_raise_data(unsigned la, unsigned fc, int is_write, unsigned size, int is_rmw);
void m68kx_raise_fetch(unsigned la, unsigned fc);
}
static Mc68030 *chip;
static jmp_buf  leave;                            // out of an instruction: 1 = /RESET, 2 = double bus fault, 3 = /HALT does not end

enum { EI = 1, FI = 2, CEI = 4, CI = 8, ED = 0x100, FD = 0x200, CED = 0x400, CD = 0x800, WA = 0x2000 };

Mc68030::Mc68030(std::function<bool()> s, Timing t) : step(std::move(s)), tm(t) {
    chip = this;
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68030);
    m68k_set_int_ack_callback([](int level) { return chip->iack(level); });
    m68k_set_bkpt_ack_callback([](unsigned n) { chip->breakpoint((int)n); });
    m68k_set_reset_instr_callback([] { chip->reset_instruction(); });
}

// ------------------------------------------------------------------------------------------------ time, clock and pins
void Mc68030::complain(const char *what, uint32_t a) {
    if (complaints.size() >= 100) return;
    char s[200]; std::snprintf(s, sizeof s, "%s (address %08X, clock %llu)", what, a, (unsigned long long)clocks);
    complaints.push_back(s);
}

void Mc68030::tick() {
    while (Bus *b = w_bus.take(now)) { out.a = b->a; out.fc = b->fc; out.siz = b->siz; out.rw = b->rw; out.ciout_n = b->ciout_n; if (!b->rmc_n) out.rmc_n = false; out.off = false; }
    while (bool *b = w_rmc.take(now))  out.rmc_n = *b;
    while (bool *b = w_ecs.take(now))  out.ecs_n = *b;
    while (bool *b = w_dben.take(now)) out.dben_n = *b;
    while (bool *b = w_ds.take(now))   out.ds_n = *b;
    while (bool *b = w_as.take(now)) {
        if (*b && !out.as_n) { answer_gone = false; as_high_at = now; if (latched && seen_at(tm.in).d != latched_d) complain("read data does not hold until /AS goes high", out.a); latched = false; }
        out.as_n = *b;
    }
    while (uint64_t *d = w_d.take(now)) { out.d_oe = *d >> 32 & 1; out.d = (uint32_t)*d; }

    clk = step(); now++;
    pos = (pos + 7) & 7; seen[pos] = in;

    if (!answer_gone) {                           // specification 28: 40 ns for /DSACK, /BERR and /AVEC to go
        const In &i = seen_at(tm.in);
        if (i.dsack0_n && i.dsack1_n && i.berr_n && i.avec_n) answer_gone = true;
        else if (now - as_high_at > 8u + (unsigned)tm.in) { answer_gone = true; complain("the answer stays longer than 40 ns after /AS", out.a); }
    }
    if (ciin_check) {                             // specification 61: /CIIN holds for 8 ns after a rising edge while /AS is low
        ciin_check = false;
        if (sampled().ciin_n != ciin_at_edge) complain("/CIIN changes within 8 ns after a rising clock edge", out.a);
    }
}

void Mc68030::fall() {
    do tick(); while (clk);
    if (fell()) longjmp(leave, 1);
}
bool Mc68030::fell() {
    const In &i = sampled();
    const uint8_t level = 7 - (i.ipl_n & 7);
    if (level == ipl_was) ipl = level;            // the same on two falling edges in a row
    ipl_was = level;
    if (i.reset_n || own_reset) { reset_low_for = 0; return false; }
    return ++reset_low_for >= 2 && !in_reset;
}

void Mc68030::rise() {
    do tick(); while (!clk);
    rose();
}
void Mc68030::rose() {
    clocks++;
    const In &i = sampled();
    if (in_cycle && !out.as_n && out.rw && out.fc != 7) { ciin_check = true; ciin_at_edge = i.ciin_n; }
    br_for = i.br_n ? 0 : br_for + 1;
    if (!out.bg_n) { if (i.br_n && i.bgack_n) out.bg_n = true; }
    else if (br_for >= 2 && !in_cycle && out.rmc_n) { out.bg_n = false; out.off = true; }
}

void Mc68030::release() {
    w_bus.n = w_as.n = w_ds.n = w_ecs.n = w_dben.n = w_rmc.n = w_d.n = 0;
    out = Out(); out.a = 0xFFFFFFFF; answer_gone = true; latched = ciin_check = false;
    in_cycle = rmc_on = walking = own_reset = starting = false; pipe_n = 0; br_for = 0;
}
void Mc68030::halt() { longjmp(leave, 2); }

void Mc68030::wait_for_bus() {
    for (uint64_t n = 0; !out.bg_n || (br_for >= 2 && out.rmc_n) || !sampled().halt_n; n++) {
        if (n > hold_patience && !sampled().halt_n) longjmp(leave, 3);
        clock();
    }
}

// ---------------------------------------------------------------------------------------------------------- one bus cycle
// Comes and goes right after a rising edge: the place where S0 begins
Mc68030::Answer Mc68030::cycle(const Cycle &c) {
    for (;;) {
        wait_for_bus();
        Answer r{ Answer::OK, 4, 0, false };
        bool again = false;
        in_cycle = true;
        w_bus.put({ c.a, c.fc, c.siz, !c.wr, !c.rmc, !c.ciout }, now + tm.addr);                    // S0
        w_ecs.put(false, now + tm.addr);
        fall();                                                                                     // S1
        w_ecs.put(true, now + tm.strobe); w_as.put(false, now + tm.strobe);
        if (!c.wr) w_ds.put(false, now + tm.strobe);
        if (c.wr) w_dben.put(false, now + tm.strobe);
        rise();                                                                                     // S2
        if (c.wr) w_d.put(1ull << 32 | c.d, now + tm.data); else w_dben.put(false, now + tm.addr);
        for (uint64_t waited = 0;; waited++) {
            fall();                                                                                 // S3, or the second half of a wait state
            if (c.wr && !waited) w_ds.put(false, now + tm.strobe);
            const In &i = sampled();
            const bool d0 = !i.dsack0_n, d1 = !i.dsack1_n;
            if (!i.berr_n) { r.kind = Answer::BERR; again = !i.halt_n; break; }
            if (d0 || d1) { r.port = d0 && d1 ? 4 : d1 ? 2 : 1; break; }
            if (c.fc == 7 && !i.avec_n) { r.kind = Answer::AVEC; break; }
            if (waited > patience) { complain("nobody ends this bus cycle", c.a); halt(); }
            rise();
        }
        rise();                                                                                     // S4
        r.ciin = !sampled().ciin_n;
        fall();                                                                                     // S5
        r.d = sampled().d;
        if (!sampled().berr_n) { r.kind = Answer::BERR; again = !sampled().halt_n; }                // a late bus error
        if (!c.wr && r.kind == Answer::OK) { latched = true; latched_d = r.d; }
        w_as.put(true, now + tm.strobe); w_ds.put(true, now + tm.strobe);
        rise();
        w_dben.put(true, now + tm.addr);
        if (c.wr) w_d.put(0, now + tm.data);
        in_cycle = false;
        if (r.kind == Answer::BERR) { if (again) count.retry++; else count.berr++; }
        if (!again) { if (c.fc != 7) (c.wr ? count.write : count.read)++; return r; }
        while (!sampled().berr_n) clock();
    }
}

// What the 68030 puts on D31..D0 ("Internal to External Data Bus Multiplexer")
static uint32_t lanes(uint32_t v, int left, uint32_t a) {
    uint8_t b[4]; for (int i = 0; i < 4; i++) b[i] = i < left ? v >> (8 * (left - 1 - i)) : 0;
    if (left == 1) return b[0] * 0x01010101u;
    uint8_t l1, l2, l3;
    switch (a & 3) {
        case 0:  l1 = b[1]; l2 = left > 2 ? b[2] : b[0]; l3 = left > 3 ? b[3] : left == 3 ? b[0] : b[1]; break;
        case 1:  l1 = b[0]; l2 = b[1]; l3 = left > 2 ? b[2] : b[0]; break;
        case 2:  l1 = b[1]; l2 = b[0]; l3 = b[1]; break;
        default: l1 = b[0]; l2 = b[1]; l3 = b[0]; break;
    }
    return (uint32_t)b[0] << 24 | (uint32_t)l1 << 16 | (uint32_t)l2 << 8 | l3;
}

// -------------------------------------------------------------------------------------------------------- data and caches
void Mc68030::put(Line *l, uint32_t tag, int lw, uint32_t v, uint32_t pa) {
    l->pa = pa & ~15u;
    if (l->tag != tag) { l->v[0] = l->v[1] = l->v[2] = l->v[3] = false; l->tag = tag; }
    l->v[lw] = true; l->d[lw] = v;
}

void Mc68030::hit(bool data, const Line *l, int lw) {
    if (!memory || stale.size() >= 1000) return;
    const uint32_t pa = l->pa | (uint32_t)lw << 2;
    uint32_t real = 0;
    if (memory(pa, real) && real != l->d[lw]) stale.push_back({ data, pa, l->d[lw], real, m68k_get_reg(NULL, M68K_REG_PC), clocks });
}

uint32_t Mc68030::read(uint32_t la, int size, int fc) {
    const int whole = size; const uint32_t start = la;
    uint32_t v = 0;
    for (int left = size; left > 0; ) {
        const int off = la & 3, part = 4 - off < left ? 4 - off : left, lw = la >> 2 & 3;
        const bool cache = (cacr & ED) && fc != 7;
        Line *l = line(dc, la);
        uint32_t word = 0;
        if (cache && !rmc_on && l->tag == dtag(la, fc) && l->v[lw]) { word = l->d[lw]; count.dhit++; hit(true, l, lw); }
        else {
            unsigned pa; int ci;
            if (m68kx_translate(la, (unsigned)fc, 0, rmc_on, &pa, &ci)) fault_data(start, fc, false, whole);
            if (cache) count.dmiss++;
            bool keep = cache && !ci && !(cacr & FD), have[4] = {};
            uint8_t b[4] = {};
            const uint32_t base = pa & ~3u;
            // first the bytes of the operand, then what is missing in the cache entry, going around at the end of the long word
            for (int o = off, need = part, rest = left; ; ) {
                const bool filling = need <= 0;
                if (filling) { if (!keep) break; int k = 0; while (k < 4 && have[(o + k) & 3]) k++; if (k == 4) break; o = (o + k) & 3; rest = 1; while (o + rest < 4 && !have[o + rest]) rest++; }
                const Answer a = cycle({ base + (uint32_t)o, (uint8_t)fc, (uint8_t)(rest & 3), false, 0, rmc_on, ci != 0 });
                if (a.kind != Answer::OK) { if (!filling) fault_data(start, fc, false, whole); if (l->tag == dtag(la, fc)) l->v[lw] = false; keep = false; break; }
                if (a.ciin) keep = false;
                const int first = o & ~(a.port - 1), took = a.port - (o & (a.port - 1));
                for (int i = 0; i < a.port; i++) { b[(first + i) & 3] = (uint8_t)(a.d >> (24 - 8 * (a.port == 4 ? (first + i) & 3 : i))); have[(first + i) & 3] = true; }
                o += took; need -= took; rest -= took; if (o > 3) o &= 3;
            }
            word = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
            if (keep) put(l, dtag(la, fc), lw, word, base);
        }
        for (int i = 0; i < part; i++) v = v << 8 | (word >> (24 - 8 * (off + i)) & 0xFF);
        la += (uint32_t)part; left -= part;
    }
    return v;
}

void Mc68030::write(uint32_t la, int size, int fc, uint32_t v) {
    const uint32_t start = la;
    if (size < 4) v &= (1u << 8 * size) - 1;
    for (int left = size; left > 0; ) {
        const int off = la & 3, part = 4 - off < left ? 4 - off : left, lw = la >> 2 & 3;
        unsigned pa; int ci;
        if (m68kx_translate(la, (unsigned)fc, 1, rmc_on, &pa, &ci)) fault_data(start, fc, true, size);
        for (int done = 0; done < part; ) {
            const Answer a = cycle({ pa + (uint32_t)done, (uint8_t)fc, (uint8_t)((left - done) & 3), true, lanes(v, left - done, pa + (uint32_t)done), rmc_on, ci != 0 });
            if (a.kind != Answer::OK) fault_data(start, fc, true, size);
            done += a.port - ((off + done) & (a.port - 1));
        }
        if ((cacr & ED) && !ci && fc != 7) {
            Line *l = line(dc, la);
            if (l->tag == dtag(la, fc) && l->v[lw]) {
                for (int i = 0; i < part; i++) { const int s = 24 - 8 * (off + i); l->d[lw] = (l->d[lw] & ~(0xFFu << s)) | (v >> (8 * (left - 1 - i)) & 0xFF) << s; }
            } else if ((cacr & WA) && !(cacr & FD)) {
                if (part == 4) put(l, dtag(la, fc), lw, v, pa);
                else l->v[lw] = false;
            }
        }
        la += (uint32_t)part; left -= part;
        if (left > 0) v &= (1u << 8 * left) - 1;
    }
}

void Mc68030::rmc(bool on) {
    rmc_on = on;
    if (!on) w_rmc.put(true, now + tm.addr);
}

void Mc68030::cacr_written(uint32_t v, uint32_t caar) {
    const int lw = caar >> 2 & 3;
    cacr = v & 0x3313;
    if (v & CI)  for (Line &l : ic) for (bool &b : l.v) b = false;
    if (v & CD)  for (Line &l : dc) for (bool &b : l.v) b = false;
    if (v & CEI) line(ic, caar)->v[lw] = false;
    if (v & CED) line(dc, caar)->v[lw] = false;
}

// ------------------------------------------------------------------------------------------------------------ instructions
Mc68030::Slot Mc68030::prefetch(uint32_t la, int fc) {
    Slot s{ la, { 0, 0 }, { 0, 0 } };
    const int lw = la >> 2 & 3; const bool cache = cacr & EI;
    Line *l = line(ic, la);
    uint32_t w = 0;
    if (cache && l->tag == itag(la, fc) && l->v[lw]) { w = l->d[lw]; count.ihit++; hit(false, l, lw); }
    else {
        unsigned pa; int ci;
        if (cache) count.imiss++;
        if (m68kx_translate(la, (unsigned)fc, 0, 0, &pa, &ci)) { s.bad[0] = s.bad[1] = 2; return s; }
        bool keep = cache && !ci && !(cacr & FI);
        for (int o = 0; o < 4; ) {
            const Answer a = cycle({ pa + (uint32_t)o, (uint8_t)fc, (uint8_t)((4 - o) & 3), false, 0, false, ci != 0 });
            if (a.kind != Answer::OK) { s.bad[1] = 1; if (o < 2) s.bad[0] = 1; keep = false; break; }
            if (a.ciin) keep = false;
            for (int i = 0; i < a.port; i++) w |= (a.d >> (24 - 8 * i) & 0xFF) << (24 - 8 * (o + i));
            o += a.port;
        }
        if (keep) put(l, itag(la, fc), lw, w, pa); else if (cache && s.bad[1] == 1 && l->tag == itag(la, fc)) l->v[lw] = false;
    }
    s.w[0] = (uint16_t)(w >> 16); s.w[1] = (uint16_t)w;
    return s;
}

// The word at the program counter. The pipe keeps the two words behind it ready.
uint32_t Mc68030::fetch16(uint32_t la, int fc) {
    const uint32_t at = la & ~3u; const int k = la >> 1 & 1;
    int f = 0; while (f < pipe_n && pipe[f].la != at) f++;
    if (f == pipe_n) { pipe_n = 0; pipe[0] = prefetch(at, fc); pipe_n = 1; }
    else if (f) { for (int i = f; i < pipe_n; i++) pipe[i - f] = pipe[i]; pipe_n -= f; }
    if (pipe[0].bad[k]) fault_fetch(la, fc);
    first_after_fault = false;
    const uint16_t w = pipe[0].w[k];
    while (pipe_n < 3 && (int32_t)(la + 4 - (pipe[pipe_n - 1].la + 4)) >= 0) { const Slot s = prefetch(pipe[pipe_n - 1].la + 4, fc); pipe[pipe_n++] = s; }
    return w;
}

// ---------------------------------------------------------------------------------------------- table searches, CPU space
uint32_t Mc68030::table(uint32_t pa, bool wr, uint32_t v, bool *berr) {
    if (*berr) return 0;
    walking = true; count.table++;
    uint32_t r = 0;
    for (int o = 0; o < 4; ) {
        const Answer a = cycle({ pa + (uint32_t)o, 5, (uint8_t)((4 - o) & 3), wr, wr ? lanes(v & (o ? (1u << 8 * (4 - o)) - 1 : ~0u), 4 - o, (uint32_t)o) : 0, true, false });
        if (a.kind != Answer::OK) { *berr = true; return 0; }
        for (int i = 0; i < a.port; i++) r |= (a.d >> (24 - 8 * i) & 0xFF) << (24 - 8 * (o + i));
        o += a.port;
    }
    return r;
}
void Mc68030::table_end() {
    if (walking && !rmc_on) w_rmc.put(true, now + tm.addr);
    walking = false;
}

int Mc68030::iack(int level) {
    count.iack++; out.ipend_n = true;
    const Answer a = cycle({ 0xFFFFFFF1u | (uint32_t)level << 1, 7, 1, false, 0, false, false });
    if (a.kind == Answer::AVEC) return (int)M68K_INT_ACK_AUTOVECTOR;
    if (a.kind == Answer::BERR) return (int)M68K_INT_ACK_SPURIOUS;
    return (int)(a.d >> (a.port == 4 ? 0 : a.port == 2 ? 16 : 24) & 0xFF);
}
void Mc68030::breakpoint(int n) {
    const Answer a = cycle({ (uint32_t)(n & 7) << 2, 7, 2, false, 0, false, false });
    if (a.kind != Answer::BERR) complain("the board answers a breakpoint with an instruction, which this model cannot carry out", (uint32_t)n << 2);
}
void Mc68030::reset_instruction() {
    own_reset = out.reset_low = true; idle(512); out.reset_low = false; idle(2); own_reset = false;
}

// -------------------------------------------------------------------------------------------------------------- exceptions
void Mc68030::fault_data(uint32_t la, int fc, bool wr, int size) {
    const bool locked = rmc_on;
    mc68030_core_abort();
    if (rmc_on) rmc(false);
    if (starting) halt();
    raised = true;
    m68kx_raise_data(la, (unsigned)fc, wr, (unsigned)size, locked);
    halt();                                       // it only comes back from a double bus fault
}
void Mc68030::fault_fetch(uint32_t la, int fc) {
    if (starting || first_after_fault) halt();
    mc68030_core_abort();
    raised = true;
    m68kx_raise_fetch(la, (unsigned)fc);
    halt();
}

void Mc68030::power_up() {
    in_reset = halted = held = false; starting = true; cacr = 0; out.status_n = true; raised = first_after_fault = false;
    for (int i = 0; i < 16; i++) ic[i] = dc[i] = Line();
    m68k_set_irq(0);
    m68k_pulse_reset();
    starting = false;
}

void Mc68030::run() {
    switch (setjmp(leave)) {
        case 0:  break;
        case 1:  release(); in_reset = true; halted = held = false; return;
        case 3:  held = true; in_cycle = false; return;
        default: release(); halted = true; out.status_n = false; return;
    }
    align();
    if (held) {
        clock();
        if (sampled().halt_n && sampled().reset_n) { complain("/HALT ends after a long time without /RESET, and this model cannot go on", out.a); held = false; halt(); }
        return;
    }
    if (in_reset) { clock(); if (sampled().reset_n && reset_low_for == 0) power_up(); return; }
    if (halted)   { clock(); return; }
    first_after_fault = raised; raised = false;
    const uint64_t c0 = clocks;
    out.ipend_n = ipl <= mc68030_core_mask() && ipl != 7;
    m68k_set_irq(mc68030_core_waiting() ? 0 : ipl);
    const int internal = m68k_execute(1);
    instructions++;
    if (mc68030_core_stopped()) clock();
    else while (clocks - c0 < (uint64_t)(internal > 0 ? internal : 1)) clock();
}

// ----------------------------------------------------------------------------------------------------------- for the test bench
void Mc68030::pause(uint64_t steps) {
    while (steps-- > 0) {
        const bool was = clk;
        tick();
        at_edge = !was && clk;
        if (at_edge) rose();
        else if (was && !clk && fell()) { release(); in_reset = true; halted = held = false; }
    }
}
bool Mc68030::on_the_bench(const std::function<void()> &cycles) {
    bench_failed = true;
    if (in_reset || halted || held) return false;
    switch (setjmp(leave)) {
        case 0:  break;
        case 1:  release(); in_reset = true; return false;
        case 3:  held = true; in_cycle = false; return false;
        default: release(); halted = true; out.status_n = false; return false;
    }
    align();
    cycles();
    return !bench_failed;
}
uint32_t Mc68030::bench(uint32_t pa, int size, int fc, bool wr, uint32_t v) {
    uint32_t r = 0;
    on_the_bench([&] {
        for (int left = size; left > 0; ) {
            const Answer a = cycle({ pa, (uint8_t)fc, (uint8_t)(left & 3), wr, wr ? lanes(left < 4 ? v & ((1u << 8 * left) - 1) : v, left, pa) : 0, false, false });
            if (a.kind != Answer::OK) return;
            const int off = (int)pa & (a.port - 1), took = a.port - off < left ? a.port - off : left;
            for (int i = 0; i < took; i++) r = r << 8 | (a.d >> (24 - 8 * (off + i)) & 0xFF);
            pa += (uint32_t)took; left -= took;
        }
        bench_failed = false;
    });
    return bench_failed ? 0 : r;
}
uint8_t Mc68030::bench_tas(uint32_t pa, int fc) {
    uint8_t v = 0;
    on_the_bench([&] {
        rmc(true);
        const Answer a = cycle({ pa, (uint8_t)fc, 1, false, 0, true, false });
        v = (uint8_t)(a.d >> (24 - 8 * ((int)pa & (a.port - 1))));
        if (a.kind == Answer::OK) bench_failed = cycle({ pa, (uint8_t)fc, 1, true, lanes(v | 0x80u, 1, pa), true, false }).kind != Answer::OK;
        rmc(false);
    });
    return v;
}
int Mc68030::bench_iack(int level) {
    int v = 0;
    on_the_bench([&] {
        const Answer a = cycle({ 0xFFFFFFF1u | (uint32_t)level << 1, 7, 1, false, 0, false, false });
        v = a.kind == Answer::AVEC ? -1 : (int)(a.d >> (a.port == 4 ? 0 : a.port == 2 ? 16 : 24) & 0xFF);
        bench_failed = a.kind == Answer::BERR;
    });
    return v;
}
void Mc68030::jump(uint32_t pc) { mc68030_core_go(pc); refill(); }

// ------------------------------------------------------------------------------------------------ called by the instruction core
extern "C" {
unsigned m68kx_fetch16(unsigned la, unsigned fc)                          { return chip->fetch16(la, (int)fc); }
unsigned m68kx_read(unsigned la, unsigned size, unsigned fc)              { return chip->read(la, (int)size, (int)fc); }
void     m68kx_write(unsigned la, unsigned size, unsigned fc, unsigned v) { chip->write(la, (int)size, (int)fc, v); }
void     m68kx_refill(void)                                               { chip->refill(); }
void     m68kx_rmc(int on)                                                { chip->rmc(on != 0); }
void     m68kx_cacr(unsigned v, unsigned caar)                            { chip->cacr_written(v, caar); }
unsigned m68kx_table(unsigned pa, int wr, unsigned v, int *berr)          { bool b = *berr != 0; const unsigned r = chip->table(pa, wr != 0, v, &b); *berr = b; return r; }
void     m68kx_table_end(void)                                            { chip->table_end(); }
int      m68kx_cp(unsigned id, unsigned reg, int wr, unsigned size, unsigned *v) {
    uint32_t r = 0;
    for (int left = (int)size; left > 0; ) {
        const uint32_t a = 0x20000u | id << 13 | (reg + size - (unsigned)left);
        const Mc68030::Answer x = chip->cycle({ a, 7, (uint8_t)(left & 3), wr != 0, lanes(left < 4 ? *v & ((1u << 8 * left) - 1) : *v, left, a), false, false });
        if (x.kind != Mc68030::Answer::OK) return 1;
        const int off = (int)a & (x.port - 1), took = x.port - off < left ? x.port - off : left;
        for (int i = 0; i < took; i++) r = r << 8 | (x.d >> (24 - 8 * (off + i)) & 0xFF);
        left -= took;
    }
    if (!wr) *v = r;
    return 0;
}
void     m68kx_cp_fault(unsigned la, int wr, unsigned size)               { chip->fault_data(la, 7, wr != 0, (int)size); }
int      m68kx_irq(void)                                                  { return chip->pending_level(); }
}
