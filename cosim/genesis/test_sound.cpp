// The sound chips (rtl/genesis/jes68k_gen_ym2612.v, jes68k_gen_psg.v and
// jes68k_gen_sound.v) against the documents and against our emulator.
//
//   test_sound                              all tests of the chips
//   test_sound <group> ...                  only these groups (names: see main)
//   test_sound music <file.gen> [s] [dir]   the music of a cartridge through both,
//                                           s seconds, WAV files into dir
//
// Three yardsticks:
//   - formulas and tables from the documents of the chips
//   - "Paper": the whole FM chip as documented, in integers, one sample at a time;
//     the FPGA version must give the same numbers
//   - our emulator (jes68k_genesis.c). It is simplified in some places. There the
//     chip counts, and the test checks that the difference is the known one:
//       - modulation and feedback are half as deep as on the chip
//       - algorithms 4..7 are turned down, and a channel has no limit at 9 bits
//       - envelopes below rate 48 run 1.7 to 2 times too fast
//       - square waves of the PSG sound an octave too low; periods 0 and 1 stand still
//       - no LFO, no SSG-EG, no CSM, no busy flag
//       - the key code takes bit 9 of the F-number instead of bits 7 to 10
//       - each half of the FM chip has its own register number; the chip has one for both
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include "Vjes68k_gen_ym2612.h"
#include "Vjes68k_gen_psg.h"
#include "Vjes68k_gen_sound.h"
#include "verilated.h"
extern "C" {
#include "jes68k_emu.h"
#include "m68k.h"
// jes68k_genesis.c is compiled with these two names for its own functions; its
// calls to jes68k_ym2612_write and jes68k_psg_write arrive here
void own_ym2612_write(jes68k_ym2612_t *y, uint32_t port, uint8_t v);
void own_psg_write(jes68k_psg_t *p, uint8_t v);
void tap_ym2612_tick_us(jes68k_ym2612_t *y, double us);
}

double sc_time_stamp() { return 0; }

typedef std::vector<double> Wave;
typedef std::complex<double> Cx;
static const double PI = 3.14159265358979323846;
static const double CLK = 50e6, YM_HZ = 7670454.0, PSG_HZ = 3579545.0;
static const double FS = YM_HZ / 144;                 // samples of the FM chip
static const double PCM = CLK / 1024;                 // samples to the converter
static const double FULL = 8168.0 / 8192 * 4096;      // one operator at full level at out_l

static int bad, good;
static bool check(bool ok, const char *fmt, ...) {
    if (ok) { good++; return true; }
    if (bad++ < 40) { va_list a; va_start(a, fmt); printf("  wrong: "); vprintf(fmt, a); printf("\n"); va_end(a); }
    return false;
}
static double db(double x) { return 20 * std::log10(std::max(x, 1e-9)); }
static double cents(double a, double b) { return 1200 * std::log2(a / b); }
static int rnd(int n) { return (int)((rand() >> 4) % n); }

// ---------------------------------------------------------------- measuring
// Peak level and phase of the sine at frequency f (Hann window)
static Cx tone(const Wave &w, double fs, double f, size_t from, size_t n) {
    Cx s = 0, r = std::polar(1.0, -2 * PI * f / fs), p = std::polar(1.0, -2 * PI * f / fs * (double)from);
    for (size_t i = 0; i < n; i++, p *= r) s += w[from + i] * (0.5 - 0.5 * std::cos(2 * PI * (i + 0.5) / n)) * p;
    return s * (4.0 / n);
}
// Exact frequency near f, from the phases of two halves
static double freq(const Wave &w, double fs, double f, size_t from, size_t n) {
    Cx a = tone(w, fs, f, from, n / 2), b = tone(w, fs, f, from + n / 2, n / 2);
    return f + std::arg(b * std::conj(a)) / (2 * PI * (n / 2) / fs);
}
static double rms(const Wave &w, size_t from, size_t n) {
    double m = 0, s = 0;
    for (size_t i = from; i < from + n; i++) m += w[i];
    m /= n;
    for (size_t i = from; i < from + n; i++) s += (w[i] - m) * (w[i] - m);
    return std::sqrt(s / n);
}
static void fft(std::vector<Cx> &a) {
    size_t n = a.size(); for (size_t i = 1, j = 0; i < n; i++) { size_t b = n >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b; if (i < j) std::swap(a[i], a[j]); }
    for (size_t len = 2; len <= n; len <<= 1) { Cx wl = std::polar(1.0, -2 * PI / len); for (size_t i = 0; i < n; i += len) { Cx w = 1; for (size_t k = 0; k < len / 2; k++, w *= wl) { Cx u = a[i + k], v = a[i + k + len / 2] * w; a[i + k] = u + v; a[i + k + len / 2] = u - v; } } }
}
static double peak(const Wave &w) { double p = 0; for (double x : w) p = std::max(p, std::fabs(x)); return p; }

// ---------------------------------------------------------------- the FM chip
struct Fm {
    VerilatedContext ctx; Vjes68k_gen_ym2612 *d = new Vjes68k_gen_ym2612(&ctx);
    long clocks = 0;
    Fm() { d->rst_n = 0; idle(4); d->rst_n = 1; idle(50); }
    ~Fm() { delete d; }
    bool tick() { d->clk = 0; d->eval(); d->clk = 1; d->eval(); clocks++; return d->out_valid; }
    void idle(int n) { while (n--) tick(); }
    void bus(int a, int v) { d->wr = 1; d->addr = a; d->wdata = v; tick(); d->wr = 0; }
    void w(int part, int reg, int v) { bus(part * 2, reg); bus(part * 2 + 1, v); }
    void sample() { for (int i = 0; i < 4000; i++) if (tick()) return; printf("[FAIL] the FM chip gives no samples\n"); exit(1); }
    int l() { return (int16_t)d->out_l; }
    int r() { return (int16_t)d->out_r; }
    Wave run(int n, bool right = false) { Wave o; for (int i = 0; i < n; i++) { sample(); o.push_back(right ? r() : l()); } return o; }
    void run2(int n, Wave &a, Wave &b) { a.clear(); b.clear(); for (int i = 0; i < n; i++) { sample(); a.push_back(l()); b.push_back(r()); } }
};

// Detune in steps of the phase, by key code; from the YM2608 manual
static const int k_detune[4][32] = {
    {0},
    {0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 8, 8},
    {1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 16, 16, 16},
    {2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 20, 22, 22, 22, 22}};
static int key_code(int fnum, int block) {
    int f11 = fnum >> 10 & 1, f10 = fnum >> 9 & 1, f9 = fnum >> 8 & 1, f8 = fnum >> 7 & 1;
    return block << 2 | f11 << 1 | ((f11 & (f10 | f9 | f8)) | ((f11 ^ 1) & f10 & f9 & f8));
}
static int phase_step(int fnum, int block, int dt, int mul) {      // of 2^20 per sample
    int s = (fnum << block) >> 1, d = k_detune[dt & 3][key_code(fnum, block)];
    s = (s + (dt & 4 ? -d : d)) & 0x1FFFF;
    return (mul ? s * mul : s >> 1) & 0xFFFFF;
}

// ---------------------------------------------------------------- Paper
struct Paper {
    enum { ATTACK, DECAY, SUSTAIN, RELEASE };
    struct Op { int r[10] = {0}; uint32_t ph = 0; int att = 1023, st = RELEASE; bool inv = false, on = false, again = false; } op[6][4];
    struct Ch { int fnum = 0, block = 0, alg = 0, fb = 0, pan = 3, ams = 0, pms = 0, h1[2] = {0, 0}, h2 = 0; } ch[6];
    int f3[3] = {0, 0, 0}, b3[3] = {0, 0, 0}, sel = 0, a4 = 0, ac = 0, keys[6] = {0};
    int ta = 0, tb = 0, mode = 0, ca = 0, cb = 0, pre = 0, flags = 0, dac = 128, lfo = 0, lfo_q = 0, lfo_n = 0, eg = 0, eg3 = 0;
    bool dac_on = false, csm = false, eg_tick = false;
    int l = 0, r = 0, logsin[256], power[256];
    Paper() {
        for (int i = 0; i < 256; i++) {
            logsin[i] = (int)std::lround(-std::log2(std::sin((2 * i + 1) * PI / 1024)) * 256);
            power[i] = (int)std::lround(std::pow(2.0, -(i + 1) / 256.0) * 2048);
        }
    }
    void w(int part, int reg, int v) { bus(part * 2, reg); bus(part * 2 + 1, v); }
    void bus(int a, int v) {
        if (!(a & 1)) { sel = (a >> 1) << 8 | v; return; }
        int reg = sel & 0xFF, part = sel >> 8, c = (reg & 3) + part * 3;
        if (reg < 0x30) {
            if (part) return;
            if (reg == 0x22) lfo = v;
            if (reg == 0x24) ta = (ta & 3) | v << 2;
            if (reg == 0x25) ta = (ta & 0x3FC) | (v & 3);
            if (reg == 0x26) tb = v;
            if (reg == 0x27) {
                if ((v & 1) && !(mode & 1)) ca = ta;
                if ((v & 2) && !(mode & 2)) cb = tb;
                flags &= ~(v >> 4 & 3); mode = v;
            }
            if (reg == 0x28 && (v & 3) != 3) {
                int k = (v & 3) + (v & 4 ? 3 : 0);
                for (int s = 0; s < 4; s++) if (!(v >> 4 >> s & 1)) op[k][s].again = true;
                keys[k] = v >> 4;
            }
            if (reg == 0x2A) dac = v;
            if (reg == 0x2B) dac_on = v & 0x80;
            return;
        }
        if ((reg & 3) == 3) return;
        static const int order[4] = {0, 2, 1, 3};
        if (reg < 0xA0) { op[c][order[reg >> 2 & 3]].r[reg >> 4] = v; return; }
        static const int slot3[3] = {2, 0, 1};
        switch (reg & 0xFC) {
            case 0xA0: ch[c].fnum = (a4 & 7) << 8 | v; ch[c].block = a4 >> 3 & 7; break;
            case 0xA4: a4 = v; break;
            case 0xA8: if (!part) { f3[slot3[reg & 3]] = (ac & 7) << 8 | v; b3[slot3[reg & 3]] = ac >> 3 & 7; } break;
            case 0xAC: ac = v; break;
            case 0xB0: ch[c].alg = v & 7; ch[c].fb = v >> 3 & 7; break;
            case 0xB4: ch[c].pan = v >> 6; ch[c].ams = v >> 4 & 3; ch[c].pms = v & 7; break;
        }
    }
    // How far the envelope moves at this tick: 0, 1, 2, 4 or 8
    static int eg_step(int rate, int count) {
        static const char *slow[4] = {"01010101", "01011101", "01110111", "01111111"};
        static const char *fast[4] = {"11111111", "11121112", "12121212", "12221222"};
        if (rate < 48) {
            int sh = 11 - rate / 4;
            return (count & ((1 << sh) - 1)) ? 0 : slow[rate & 3][count >> sh & 7] - '0';
        }
        return rate >= 60 ? 8 : (fast[rate & 3][count & 7] - '0') << (rate / 4 - 12);
    }
    static int rate_of(int r, int ks, int kc) { return r ? std::min(63, 2 * r + (kc >> (3 - ks))) : 0; }
    // One operator, one sample; out: 14 bits
    int operate(int c, int s, int mod) {
        Op &o = op[c][s]; Ch &h = ch[c];
        bool own = c == 2 && (mode & 0xC0) && s < 3;
        int fnum = own ? f3[s] : h.fnum, block = own ? b3[s] : h.block, kc = key_code(fnum, block);
        int ks = o.r[5] >> 6, ssg = o.r[9], at = rate_of(o.r[5] & 31, ks, kc);
        bool key = (keys[c] >> s & 1) || (c == 2 && csm), ssg_on = ssg & 8;
        bool press = key && (!o.on || o.again), let_go = !key && o.on;
        o.on = key; o.again = false;
        if (press) { o.st = ATTACK; o.inv = false; o.ph = 0; if (at >= 62) o.att = 0; }
        else if (let_go) {
            o.st = RELEASE;
            if (ssg_on && (o.inv != !!(ssg & 4))) o.att = (512 - o.att) & 1023;
            o.inv = false;
        } else if (key && ssg_on && o.att >= 512) {
            if (ssg & 2) o.inv = (ssg & 1) ? true : !o.inv;
            if (!(ssg & 1)) { if (!(ssg & 2)) o.ph = 0; o.st = ATTACK; if (at >= 62) o.att = 0; }
            else if (o.st != ATTACK && o.inv == !!(ssg & 4)) o.att = 1023;
        }
        int sl = o.r[8] >> 4; sl = sl == 15 ? 31 * 32 : sl * 32;
        if (o.st == ATTACK && o.att == 0) o.st = DECAY;
        else if (o.st == DECAY && o.att >= sl) o.st = SUSTAIN;
        else if (o.st == RELEASE && ssg_on && o.att >= 512) o.att = 1023;
        if (eg_tick) {
            int r = o.st == ATTACK ? o.r[5] & 31 : o.st == DECAY ? o.r[6] & 31 : o.st == SUSTAIN ? o.r[7] & 31 : (o.r[8] & 15) * 2 + 1;
            int rate = rate_of(r, ks, kc), st = rate < 2 ? 0 : eg_step(rate, eg);
            if (o.st == ATTACK) { if (rate < 62) o.att += (~o.att * st) >> 4; }
            else if (!ssg_on) o.att = std::min(1023, o.att + st);
            else if (o.att < 512) o.att += st * 4;
        }
        int level = (ssg_on && key && (o.inv != !!(ssg & 4))) ? (512 - o.att) & 1023 : o.att;
        int tri = lfo_n < 64 ? (63 - lfo_n) * 2 : (lfo_n - 64) * 2;
        static const int am_shift[4] = {8, 3, 1, 0};
        if (o.r[6] & 0x80) level += tri >> am_shift[h.ams];
        level = std::min(1023, level + (o.r[4] & 127) * 8);

        // frequency, bent by the LFO: up and down in 32 steps, by the upper 7 bits
        static const int bend[8][8] = {{0}, {0,0,0,0,1,1,1,1}, {0,0,0,1,1,1,2,2}, {0,0,1,1,2,2,3,3}, {0,0,1,2,2,2,3,4}, {0,0,2,3,4,4,5,6}, {0,0,2,3,4,4,5,6}, {0,0,2,3,4,4,5,6}};
        int q = lfo_n >> 2, dep = bend[h.pms][(q & 8) ? 7 - (q & 7) : q & 7], hi = fnum >> 4;
        int b = (dep & 4 ? hi : 0) + (dep & 2 ? hi >> 1 : 0) + (dep & 1 ? hi >> 2 : 0);
        b = (h.pms == 7 ? b * 4 : h.pms == 6 ? b * 2 : b) >> 2;
        int f12 = (fnum * 2 + (q & 16 ? -b : b)) & 0xFFF, dt = o.r[3] >> 4 & 7, d = k_detune[dt & 3][kc];
        int step = (((f12 << block) >> 2) + (dt & 4 ? -d : d)) & 0x1FFFF, mul = o.r[3] & 15;
        int p = ((int)(o.ph >> 10) + mod) & 1023;
        o.ph = (o.ph + (mul ? step * mul : step >> 1)) & 0xFFFFF;

        int a = logsin[p & 256 ? 255 - (p & 255) : p & 255] + level * 4;
        int m = (a >> 8) > 12 ? 0 : (power[a & 255] * 4) >> (a >> 8);
        return p & 512 ? -m : m;
    }
    void sample() {
        csm = false;
        if (mode & 1) { if (ca == 1023) { ca = ta; if (mode & 4) flags |= 1; csm = (mode & 0xC0) == 0x80; } else ca++; }
        if (++pre == 16) { pre = 0; if (mode & 2) { if (cb == 255) { cb = tb; if (mode & 8) flags |= 2; } else cb++; } }
        static const int every[8] = {108, 77, 71, 67, 62, 44, 8, 5};
        if (!(lfo & 8)) lfo_q = lfo_n = 0;
        else if (++lfo_q >= every[lfo & 7]) { lfo_q = 0; lfo_n = (lfo_n + 1) & 127; }
        eg_tick = false;
        if (++eg3 == 3) { eg3 = 0; eg_tick = true; eg = eg == 4095 ? 1 : eg + 1; }
        l = r = 0;
        for (int c = 0; c < 6; c++) {
            Ch &h = ch[c]; int old1 = h.h1[0], old2 = h.h2, alg = h.alg;
            int o1 = operate(c, 0, h.fb ? (h.h1[0] + h.h1[1]) >> (10 - h.fb) : 0);
            int o3 = operate(c, 2, (alg == 0 || alg == 2) ? old2 >> 1 : alg == 1 ? (old1 + old2) >> 1 : alg == 5 ? old1 >> 1 : 0);
            int o2 = operate(c, 1, (alg == 0 || (alg >= 3 && alg <= 6)) ? o1 >> 1 : 0);
            int o4 = operate(c, 3, alg == 2 ? (o1 + o3) >> 1 : alg == 3 ? (old2 + o3) >> 1 : (alg <= 1 || alg == 4) ? o3 >> 1 : alg == 5 ? o1 >> 1 : 0);
            h.h1[1] = h.h1[0]; h.h1[0] = o1; h.h2 = o2;
            int sum = 0;
            auto add = [&](int x) { sum = std::max(-256, std::min(255, sum + (x >> 5))); };
            if (alg == 7) add(o1);
            if (alg >= 5) add(o3);
            if (alg >= 4) add(o2);
            add(o4);
            if (c == 5 && dac_on) sum = (dac - 128) * 2;
            if (h.pan & 2) l += sum;
            if (h.pan & 1) r += sum;
        }
        l *= 16; r *= 16;
    }
};

// ---------------------------------------------------------------- the emulator
struct Emu {
    static constexpr double RATE = 44100;
    jes68k_genesis_t *g = (jes68k_genesis_t *)calloc(1, sizeof(jes68k_genesis_t));
    Emu() { jes68k_genesis_init(g); }
    ~Emu() { free(g); }
    void w(int part, int reg, int v) { own_ym2612_write(&g->ym, part * 2, reg); own_ym2612_write(&g->ym, part * 2 + 1, v); }
    void psg(int v) { own_psg_write(&g->psg, v); }
    // Without its soft limiter; 0.4 = one operator at full level
    Wave run(int n, bool right = false) {
        Wave o; float l[64], r[64];
        while (n > 0) { int k = std::min(n, 64); jes68k_genesis_tick_audio(g, k); jes68k_genesis_drain_audio_f32(g, l, r, k); for (int i = 0; i < k; i++) o.push_back(std::atanh(std::max(-0.99997, std::min(0.99997, (double)(right ? r : l)[i])))); n -= k; }
        return o;
    }
    static double filter(double f) { return 0.62 / std::abs(1.0 - 0.38 * std::polar(1.0, -2 * PI * f / RATE)); }   // its output filter
};

// ---------------------------------------------------------------- playing notes
struct Patch {
    int alg = 7, fb = 0, pan = 3, ams = 0, pms = 0;
    struct { int mul = 1, dt = 0, tl = 127, ks = 0, ar = 31, am = 0, d1r = 0, d2r = 0, sl = 0, rr = 15, ssg = 0; } op[4];     // S1..S4
};
template <class C> static void load(C &c, int ch, const Patch &p) {
    int part = ch / 3, n = ch % 3; static const int off[4] = {0, 8, 4, 12};
    for (int s = 0; s < 4; s++) {
        const auto &o = p.op[s]; int k = off[s] + n;
        c.w(part, 0x30 + k, o.dt << 4 | o.mul); c.w(part, 0x40 + k, o.tl); c.w(part, 0x50 + k, o.ks << 6 | o.ar);
        c.w(part, 0x60 + k, o.am << 7 | o.d1r); c.w(part, 0x70 + k, o.d2r); c.w(part, 0x80 + k, o.sl << 4 | o.rr); c.w(part, 0x90 + k, o.ssg);
    }
    c.w(part, 0xB0 + n, p.fb << 3 | p.alg); c.w(part, 0xB4 + n, p.pan << 6 | p.ams << 4 | p.pms);
}
template <class C> static void pitch(C &c, int ch, int fnum, int block) { c.w(ch / 3, 0xA4 + ch % 3, block << 3 | fnum >> 8); c.w(ch / 3, 0xA0 + ch % 3, fnum & 255); }
template <class C> static void key(C &c, int ch, int ops) { c.w(0, 0x28, ops << 4 | (ch >= 3 ? ch + 1 : ch)); }

// The loudness of a lone operator from its known phase, in steps of 6/64 dB
// below full level (0..1023); -1 where the sine is too close to zero
static Wave attenuation(const Wave &w, int step, int skip = 0) {
    Wave o; uint32_t ph = 0;
    for (size_t i = skip; i < w.size(); i++, ph = (ph + step) & 0xFFFFF) {
        double s = std::fabs(std::sin(2 * PI * ((ph >> 10) + 0.5) / 1024)), x = std::fabs(w[i] + 8) / FULL;      // + 8: the chip rounds down
        o.push_back(s < 0.5 ? -1 : -64 * std::log2(std::max(x / s, 1e-5)));
    }
    return o;
}

// ================================================================ the FM chip
static void t_reset() {
    Fm f; long n = 0; bool quiet = true;
    long t0 = f.clocks;
    while (f.clocks - t0 < 5000000) if (f.tick()) { n++; quiet &= f.l() == 0 && f.r() == 0; }
    check(std::fabs(n - 0.1 * FS) <= 1, "%ld samples in 0.1 s, should be %.1f", n, 0.1 * FS);
    check(quiet && f.d->status == 0, "not silent after reset");
    Patch p; for (auto &o : p.op) o.tl = 0;
    for (int c = 0; c < 6; c++) { load(f, c, p); pitch(f, c, 1100, 4); key(f, c, 15); }
    f.w(0, 0x22, 0x0F); f.w(0, 0x24, 255); f.w(0, 0x27, 0x0F); f.w(0, 0x2B, 0x80); f.w(0, 0x2A, 0xFF);
    check(peak(f.run(200)) > 8000, "no sound at all");
    f.d->chip_reset = 1; f.idle(2000); check(f.l() == 0 && f.r() == 0, "not silent in reset"); f.bus(0, 0x2A); f.bus(1, 0xFF);
    f.d->chip_reset = 0;
    // after the reset every register is 0 (both sides on): nothing sounds without an attack rate
    for (int c = 0; c < 6; c++) key(f, c, 15);
    check(peak(f.run(400)) == 0 && (f.d->status & 3) == 0, "sound or timer flags left after a reset of the chip");
    // a short reset, and writes right after it
    f.w(0, 0x2B, 0x80); f.w(0, 0x2A, 0x00); f.d->chip_reset = 1; f.idle(2); f.d->chip_reset = 0;
    f.w(0, 0x5C, 31); f.idle(2); f.w(0, 0x3C, 1); f.idle(2); pitch(f, 0, 1100, 4); key(f, 0, 8);
    Wave a = f.run(2000);
    check(std::fabs(freq(a, FS, 1100 * 8 / 1048576.0 * FS, 0, 2000) - 1100 * 8 / 1048576.0 * FS) < 0.1 && peak(a) > 4000, "writes right after a short reset are lost");
    printf("  reset: %ld samples in 0.1 s, silent; registers cleared by a reset of the chip\n", n);
}

static void t_pitch() {
    struct N { int fnum, block, mul, dt; }; std::vector<N> v;
    for (int b = 0; b < 8; b++) for (int f : {644, 1000, 1287, 2047}) v.push_back({f, b, b < 2 ? 8 : b < 4 ? 2 : 1, 0});
    for (int m = 0; m < 16; m++) v.push_back({900, 4, m, 0});
    for (int d = 1; d < 8; d++) for (int b : {1, 3, 5, 7}) v.push_back({d & 1 ? 1100 : 760, b, b == 1 ? 7 : 1, d});
    for (int i = 0; i < 24; i++) v.push_back({500 + rnd(1548), 2 + rnd(5), 1 + rnd(3), rnd(8)});
    double worst = 0, worst_e = 0; int same = 0, other = 0;
    Fm f; if (v.size() & 1) v.push_back(v[0]);
    for (size_t i = 0; i < v.size(); i += 2) {
        Wave w[2]; Emu e[2];
        for (int k = 0; k < 2; k++) {
            Patch p; p.alg = 0; p.pan = k ? 1 : 2; p.op[3].tl = 0; p.op[3].mul = v[i + k].mul; p.op[3].dt = v[i + k].dt;
            key(f, k * 4, 0); load(f, k * 4, p); load(e[k], 0, p);
            pitch(f, k * 4, v[i + k].fnum, v[i + k].block); pitch(e[k], 0, v[i + k].fnum, v[i + k].block); key(e[k], 0, 8);
        }
        f.sample(); key(f, 0, 8); key(f, 4, 8);
        f.run2(4096, w[0], w[1]);
        for (int k = 0; k < 2; k++) {
            N &n = v[i + k]; double want = phase_step(n.fnum, n.block, n.dt, n.mul) / 1048576.0 * FS;
            if (want < 100 || want > 20000) continue;
            double got = freq(w[k], FS, want, 0, 4096), c = cents(got, want), lev = std::abs(tone(w[k], FS, want, 0, 4096)) / FULL;
            worst = std::max(worst, std::fabs(c));
            check(std::fabs(c) < 1 && lev > 0.95, "F-number %d block %d multiple %d detune %d: %.3f Hz, should be %.3f (level %.2f)", n.fnum, n.block, n.mul, n.dt, got, want, lev);
            // the emulator takes bit 9 of the F-number as the lowest bit of the key code
            bool kc_same = k_detune[n.dt & 3][key_code(n.fnum, n.block)] == k_detune[n.dt & 3][n.block << 2 | (n.fnum >> 9 & 3)];
            double fe = freq(e[k].run(4096, k), Emu::RATE, want, 0, 4096), ce = cents(got, fe);
            if (kc_same) { same++; worst_e = std::max(worst_e, std::fabs(ce)); check(std::fabs(ce) < 1, "F-number %d block %d multiple %d detune %d: %.3f Hz, the emulator %.3f", n.fnum, n.block, n.mul, n.dt, got, fe); }
            else other++;
        }
    }
    printf("  pitch: %d notes within %.3f cents of the formula and %.3f cents of the emulator (%d with another key code there)\n", same + other, worst, worst_e, other);
}

static void t_level() {
    double worst = 0, worst_e = 0;
    Fm f;
    for (int tl = 0; tl <= 42; tl += 3) {
        Patch p; p.alg = 0; p.op[3].tl = tl; Emu e;
        key(f, 0, 0); f.sample(); load(f, 0, p); pitch(f, 0, 1200, 4); key(f, 0, 8); load(e, 0, p); pitch(e, 0, 1200, 4); key(e, 0, 8);
        double hz = 1200 * 8 / 1048576.0 * FS;
        double a = db(std::abs(tone(f.run(2048), FS, hz, 0, 2048)) / FULL), b = db(std::abs(tone(e.run(2048), Emu::RATE, hz, 0, 2048)) / 0.4 / Emu::filter(hz));
        worst = std::max(worst, std::fabs(a + tl * 0.75257)); worst_e = std::max(worst_e, std::fabs(a - b));
        check(std::fabs(a + tl * 0.75257) < 0.3, "total level %d: %.2f dB, should be %.2f", tl, a, -tl * 0.75257);
        check(std::fabs(a - b) < 0.3, "total level %d: %.2f dB, the emulator %.2f", tl, a, b);
    }
    // four operators together stop at the end of the 9-bit converter, without wrapping round
    Patch p; for (auto &o : p.op) o.tl = 0;
    key(f, 0, 0); f.sample(); load(f, 0, p); key(f, 0, 15);
    Wave w = f.run(400); double hi = *std::max_element(w.begin(), w.end()), lo = *std::min_element(w.begin(), w.end());
    check(hi == 255 * 16 && lo == -256 * 16, "four operators at full level: %.0f to %.0f", lo, hi);
    for (int c = 0; c < 6; c++) { load(f, c, p); pitch(f, c, 1200, 4); key(f, c, 0); }
    f.sample(); for (int c = 0; c < 6; c++) key(f, c, 15);
    w = f.run(400);
    hi = *std::max_element(w.begin(), w.end()); lo = *std::min_element(w.begin(), w.end());
    check(hi == 6 * 255 * 16 && lo == -6 * 256 * 16, "all channels at full level: %.0f to %.0f", lo, hi);
    printf("  level: 15 total levels within %.2f dB of 0.75 dB steps, %.2f dB of the emulator; six channels %.0f to %.0f\n", worst, worst_e, lo, hi);
}

// Average movement of the envelope per second at a rate
static double eg_speed(int rate) {
    double s = rate >= 60 ? 8 : rate >= 48 ? (1 << (rate / 4 - 12)) * (1 + (rate & 3) / 4.0) : (4 + (rate & 3)) / 8.0 / (1 << (11 - rate / 4));
    return s * FS / 3;
}
// Straight line through the attenuation between two values: steps per second
static double slope(const Wave &a, double from, double to, double fs) {
    double n = 0, sx = 0, sy = 0, xx = 0, xy = 0; bool in = false;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i] < 0) continue;
        if (a[i] >= from) in = true;
        if (a[i] > to) break;
        if (in) { double x = i / fs; n++; sx += x; sy += a[i]; xx += x * x; xy += x * a[i]; }
    }
    return n < 8 ? 0 : (n * xy - sx * sy) / (n * xx - sx * sx);
}
static void t_envelope() {
    // Paper against the formula, all rates; the FPGA version against the formula, some rates
    double worst = 0, worst_p = 0;
    for (int rate = 8; rate < 64; rate++) {
        int n = 0; double sum = 0; int cnt = 0; int ticks = std::max(4095 * 2, 1);
        for (; n < ticks; n++) { cnt = cnt == 4095 ? 1 : cnt + 1; sum += Paper::eg_step(rate, cnt); }
        double s = sum / n * FS / 3; worst_p = std::max(worst_p, std::fabs(s / eg_speed(rate) - 1));
        check(std::fabs(s / eg_speed(rate) - 1) < 0.01, "paper: rate %d moves %.1f steps a second, should be %.1f", rate, s, eg_speed(rate));
    }
    Fm f; Emu e;
    static const double emu_fast[4] = {2, 1.8, 1.6667, 1.7143};
    auto decay_test = [&](int rate, int block, const char *what, Patch p, int phase) {       // phase 1: decay, 2: second decay, 3: release
        int fnum = 2047, mul = 15; if (block > 3) mul = 1; p.op[3].mul = mul; p.op[3].tl = 0;
        int step = phase_step(fnum, block, 0, mul); double sp = eg_speed(rate);
        double to = std::min(320.0, 32 + sp * 0.6);
        key(f, 0, 0); f.w(0, 0x8C, 15); f.run(1100); load(f, 0, p); pitch(f, 0, fnum, block); key(f, 0, 8);
        Wave w; if (phase == 3) { w = f.run(64); key(f, 0, 0); }
        Wave w2 = f.run((int)((to + 60) / sp * FS) + 64); w.insert(w.end(), w2.begin(), w2.end());
        double s = slope(attenuation(w, step), 16, to, FS);
        worst = std::max(worst, std::fabs(s / sp - 1));
        check(std::fabs(s / sp - 1) < 0.04, "%s, rate %d: %.0f steps a second, should be %.0f", what, rate, s, sp);
        // the emulator shows its attenuation directly
        Emu m; load(m, 0, p); pitch(m, 0, fnum, block); key(m, 0, 8); m.run(64); if (phase == 3) key(m, 0, 0);
        double a0 = m.g->ym.ch[0].op[3].att; int n = 0; while (m.g->ym.ch[0].op[3].att < a0 + 200 && n < 200000) { m.run(1); n++; }
        double es = (m.g->ym.ch[0].op[3].att - a0) / n * Emu::RATE, known = rate < 48 ? emu_fast[rate & 3] : 1;
        check(std::fabs(es / s / known - 1) < 0.06, "%s, rate %d: the emulator %.0f steps a second, the chip %.0f; expected %.2f times", what, rate, es, s, known);
    };
    for (int rate : {30, 36, 44, 48, 52, 56, 60}) { Patch p; p.op[3].d1r = rate / 2; p.op[3].sl = 15; decay_test(rate, 1, "decay", p, 1); }
    for (int rate : {33, 39, 45, 49, 51, 55}) { Patch p; p.op[3].d1r = (rate - 1) / 2; p.op[3].sl = 15; decay_test(rate, 3, "decay", p, 1); }
    for (int rate : {38, 50}) { Patch p; p.op[3].d2r = rate / 2; decay_test(rate, 1, "second decay", p, 2); }
    for (int rr : {8, 11, 13}) { Patch p; p.op[3].rr = rr; decay_test(rr * 4 + 2, 1, "release", p, 3); }
    for (int ks = 0; ks < 4; ks++) { Patch p; p.op[3].ks = ks; p.op[3].d1r = 18; p.op[3].sl = 15; decay_test(36 + (key_code(2047, 5) >> (3 - ks)), 5, "key scaling", p, 1); }
    // sustain level: 3 dB steps, 15 = off
    for (int sl : {0, 1, 3, 6, 9, 15}) {
        Patch p; p.op[3].tl = 0; p.op[3].d1r = 28; p.op[3].sl = sl; p.op[3].mul = 15; key(f, 0, 0); f.run(400); load(f, 0, p); pitch(f, 0, 2047, 1); key(f, 0, 8);
        Wave a = f.run(1500); double lev = sl == 15 ? 0 : -db(std::sqrt(2.0) * rms(a, 1000, 500) / FULL);
        check(sl == 15 ? rms(a, 1000, 500) < 9 : std::fabs(lev - sl * 32 * 6.0206 / 64) < 0.5, "sustain level %d: %.1f dB down", sl, lev);
    }
    // attack: the curve in integers from 1023 to 0
    std::string times;
    for (int rate : {34, 40, 46, 48, 53, 58, 60, 62}) {
        Patch p; p.op[3].ar = rate / 2; p.op[3].tl = 0; p.op[3].mul = 15; int block = rate & 1 ? 3 : 1, r = rate;
        key(f, 0, 0); f.w(0, 0x8C, 15); f.run(1100); load(f, 0, p); pitch(f, 0, 2047, block); key(f, 0, 8);
        double want = 0; if (r < 62) { int att = 1023, c = 0; long t = 0; for (int s = 0; s < 8; s++) { att = 1023; c = s * 512; long k = 0; while (att > 32) { c = c % 4095 + 1; att += (~att * Paper::eg_step(r, c)) >> 4; k++; } t += k; } want = t / 8.0 * 3 / FS; }
        Wave a = attenuation(f.run((int)(want * 1.3 * FS) + 200), phase_step(2047, block, 0, 15));
        size_t i = 0; while (i < a.size() && (a[i] < 0 || a[i] > 34)) i++;
        double got = i / FS;
        check(std::fabs(got - want) < 0.05 * want + 20 / FS, "attack, rate %d: %.2f ms to -3 dB, should be %.2f", rate, got * 1000, want * 1000);
        Emu m; load(m, 0, p); pitch(m, 0, 2047, block); key(m, 0, 8); int n = 0; while (m.g->ym.ch[0].op[3].att > 32 && n < 100000) { m.run(1); n++; }
        double es = n / Emu::RATE; char b[80]; snprintf(b, 80, " %d: %.1f/%.1f", rate, got * 1000, es * 1000); times += b;
        if (r < 62) { double known = r < 48 ? emu_fast[r & 3] : 1; check(std::fabs(want / es / known - 1) < 0.15 || std::fabs(want - es * known) < 0.0005, "attack, rate %d: the emulator %.2f ms, the chip %.2f", rate, es * 1000, want * 1000); }
    }
    printf("  envelope: 22 decays and releases within %.1f %% of the formula; ms of attack to -3 dB, chip/emulator:%s\n", worst * 100, times.c_str());
}

static void t_ssg() {
    // the eight shapes; D = down (loud to quiet), U = up, L = stays loud, S = silent
    static const char *shape[8] = {"DDDD", "DSSS", "DUDU", "DLLL", "UUUU", "ULLL", "UDUD", "USSS"};
    Fm f; double worst = 0;
    for (int m = 0; m < 8; m++) {
        Patch p; p.op[3].tl = 0; p.op[3].mul = 15; p.op[3].ssg = 8 + m; p.op[3].d1r = 20; p.op[3].sl = 15;       // rate 40: 0.5 every 2 ticks, 4 times that
        key(f, 0, 0); f.run(2000); load(f, 0, p); pitch(f, 0, 2047, 1); key(f, 0, 8);
        double ramp = 512 / (4 * eg_speed(40)) * FS;
        Wave w = f.run((int)(ramp * 4));
        // the plain sawtooth starts its sine again with each tooth
        for (int k = 0; k < 4; k++) {
            int seen = 0, wrong = 0; double most = 0;
            for (int i = (int)(ramp * k) + 30; i < (int)(ramp * (k + 1)) - 30; i++) {
                double x = i / ramp - k, want = shape[m][k] == 'D' ? 512 * x : shape[m][k] == 'U' ? 512 * (1 - x) : shape[m][k] == 'L' ? 0 : 1023;
                if (want == 1023) { seen++; if (std::fabs(w[i] + 8) > 25) wrong++; continue; }
                if (want > 260) continue;
                // loudest value around here: one period of the sine is 34 samples
                double top = 0; for (int j = i - 17; j <= i + 17; j++) top = std::max(top, std::fabs(w[j] + 8));
                double got = -64 * std::log2(std::max(top / FULL, 1e-5)); seen++;
                if (std::fabs(got - want) > 24) wrong++; most = std::max(most, std::fabs(got - want));
            }
            worst = std::max(worst, most);
            check(seen > 100 && wrong * 50 < seen, "SSG-EG shape %d, part %d should be %c: %d of %d samples off, up to %.0f steps", 8 + m, k + 1, shape[m][k], wrong, seen, most);
        }
    }
    printf("  SSG-EG: eight shapes as in the documents (up to %.0f of 512 steps off)\n", worst);
}

static void t_algorithms() {
    // Same notes on the chip and in the emulator. The emulator modulates half as deep:
    // its modulators play 6 dB louder here. Its carriers are turned down in 4..7.
    static const double carrier[8] = {1, 1, 1, 1, 0.72, 0.56, 0.56, 0.45};
    static const int is_carrier[8] = {8, 8, 8, 8, 10, 14, 14, 15};
    double worst = 0; int lines = 0;
    for (int alg = 0; alg < 8; alg++) for (int var = 0; var < 2; var++) {
        Fm f; Emu e; Patch p, q; p.alg = alg;
        static const int muls[2][4] = {{1, 2, 3, 1}, {3, 1, 1, 2}}, tls[2][4] = {{30, 34, 33, 10}, {26, 31, 38, 12}};
        for (int s = 0; s < 4; s++) { p.op[s].mul = muls[var][s]; bool c = is_carrier[alg] >> s & 1; p.op[s].tl = c ? 14 + 2 * s : tls[var][s]; }
        q = p; for (int s = 0; s < 4; s++) if (!(is_carrier[alg] >> s & 1)) q.op[s].tl -= 8;
        load(f, 0, p); load(e, 0, q); pitch(f, 0, 1100, 2); pitch(e, 0, 1100, 2); key(f, 0, 15); key(e, 0, 15);      // low: the emulator has no delays of a sample
        double hz = 1100 * 2 / 1048576.0 * FS; Wave a = f.run(8192), b = e.run(6780);
        double x[16], y[16], top = 0;
        for (int k = 1; k < 16; k++) { x[k] = std::abs(tone(a, FS, k * hz, 0, 8192)) / FULL; y[k] = std::abs(tone(b, Emu::RATE, k * hz, 0, 6780)) / 0.4 / Emu::filter(k * hz) / carrier[alg]; top = std::max(top, x[k]); }
        for (int k = 1; k < 16; k++) {
            if (db(x[k] / top) < -26 && db(y[k] / top) < -26) continue;
            double d = db(x[k]) - db(y[k]); lines++; worst = std::max(worst, std::fabs(d));
            check(std::fabs(d) < 1.5, "algorithm %d, patch %d, harmonic %d: %.1f dB, the emulator %.1f", alg, var, k, db(x[k]), db(y[k]));
        }
    }
    // feedback n on the chip = feedback n + 1 in the emulator
    for (int fb = 0; fb < 7; fb++) {
        Fm f; Emu e; Patch p; p.op[0].tl = 6; p.fb = fb; Patch q = p; q.fb = fb ? fb + 1 : 0;
        load(f, 0, p); load(e, 0, q); pitch(f, 0, 1100, 3); pitch(e, 0, 1100, 3); key(f, 0, 1); key(e, 0, 1);
        double hz = 1100 * 4 / 1048576.0 * FS; Wave a = f.run(8192), b = e.run(6780); double x1 = 0;
        for (int k = 1; k < 10; k++) {
            double x = std::abs(tone(a, FS, k * hz, 0, 8192)) / FULL, y = std::abs(tone(b, Emu::RATE, k * hz, 0, 6780)) / 0.4 / Emu::filter(k * hz) / 0.45;
            if (k == 1) x1 = x;
            if (db(x / x1) < -28 && db(y / x1) < -28) continue;
            lines++; worst = std::max(worst, std::fabs(db(x) - db(y)));
            check(std::fabs(db(x) - db(y)) < 1.5, "feedback %d, harmonic %d: %.1f dB, the emulator %.1f", fb, k, db(x), db(y));
        }
    }
    printf("  algorithms: 16 patches and 7 feedbacks, %d harmonics within %.2f dB of the emulator (with twice its modulation)\n", lines, worst);
}

static void t_lfo() {
    static const int every[8] = {108, 77, 71, 67, 62, 44, 8, 5};
    Fm f; int step = phase_step(2047, 1, 0, 15); std::string s;
    for (int n = 0; n < 8; n++) {
        Patch p; p.op[3].tl = 0; p.op[3].mul = 15; p.op[3].am = 1; p.ams = 2;
        key(f, 0, 0); f.w(0, 0x22, 0); f.sample(); load(f, 0, p); pitch(f, 0, 2047, 1); key(f, 0, 8); f.w(0, 0x22, 8 | n);
        double hz = FS / every[n] / 128; int len = std::max(4096, (int)(2.2 * FS / hz)) & ~1;
        Wave a = attenuation(f.run(len), step); double last = 0, m = 0; for (double &x : a) { if (x < 0) x = last; else last = x; m += x; } m /= a.size(); for (double &x : a) x -= m;
        double got = freq(a, FS, hz, 0, len);
        check(std::fabs(got / hz - 1) < 0.01, "LFO setting %d: %.3f Hz, should be %.3f", n, got, hz);
        char b[20]; snprintf(b, 20, " %.2f", got); s += b;
    }
    static const double am[4] = {0, 1.4, 5.9, 11.8}, pm[8] = {0, 3.4, 6.7, 10, 14, 20, 40, 80};
    std::string sa, sp;
    for (int n = 0; n < 4; n++) {
        Patch p; p.op[3].tl = 0; p.op[3].mul = 15; p.op[3].am = 1; p.ams = n;
        key(f, 0, 0); f.w(0, 0x22, 0); f.sample(); load(f, 0, p); pitch(f, 0, 2047, 1); key(f, 0, 8); f.w(0, 0x22, 13);
        Wave a = attenuation(f.run(44 * 128), step); double lo = 1e9, hi = 0; for (double x : a) if (x >= 0) { lo = std::min(lo, x); hi = std::max(hi, x); }
        double depth = (hi - lo) * 6.0206 / 64;
        check(std::fabs(depth - am[n]) < 0.35 && lo < 4, "tremolo setting %d: %.1f dB, should be %.1f", n, depth, am[n]);
        char b[20]; snprintf(b, 20, " %.1f", depth); sa += b;
    }
    // without its AM bit an operator does not follow; vibrato in cents, up first, then down
    for (int n = 0; n < 8; n++) {
        Patch p; p.op[3].tl = 0; p.op[3].mul = 2; p.ams = 3; p.pms = n;
        key(f, 0, 0); f.w(0, 0x22, 0); f.sample(); load(f, 0, p); pitch(f, 0, 1024, 5); key(f, 0, 8); f.w(0, 0x22, 13);
        double hz = 1024 * 16 * 2 / 1048576.0 * FS; Wave w = f.run(44 * 128); int q = 44 * 4;
        double up = cents(freq(w, FS, hz, 7 * q + 4, 2 * q - 8), hz), down = cents(freq(w, FS, hz, 23 * q + 4, 2 * q - 8), hz);
        check(std::fabs(up - pm[n]) < 0.05 * pm[n] + 0.15 && std::fabs(down + pm[n]) < 0.05 * pm[n] + 0.15, "vibrato setting %d: %+.1f and %+.1f cents, should be %.1f", n, up, down, pm[n]);
        check(std::fabs(db(std::sqrt(2.0) * rms(w, 0, w.size()) / FULL)) < 0.2, "an operator without AM bit follows the tremolo");
        char b[20]; snprintf(b, 20, " %.1f", up); sp += b;
    }
    printf("  LFO:%s Hz; tremolo%s dB; vibrato%s cents\n", s.c_str(), sa.c_str(), sp.c_str());
}

static void t_channel3() {
    // four operators, four frequencies; the same registers do nothing in the other modes
    int ok = 0;
    for (int mode : {0x40, 0xC0, 0x00}) {
        Fm f; Emu e; Patch p; double all = 0; for (int s = 0; s < 4; s++) { p.op[s].tl = 18 + 4 * s; all += std::pow(10, -p.op[s].tl * 0.75257 / 20); }      // so that a mix-up shows
        auto set = [&](auto &c) {
            load(c, 2, p); c.w(0, 0x27, mode); pitch(c, 2, 1300, 4);                       // S4
            c.w(0, 0xAC, 3 << 3 | 1000 >> 8); c.w(0, 0xA8, 1000 & 255);                    // S3
            c.w(0, 0xAD, 4 << 3 | 900 >> 8);  c.w(0, 0xA9, 900 & 255);                     // S1
            c.w(0, 0xAE, 5 << 3 | 1111 >> 8); c.w(0, 0xAA, 1111 & 255); key(c, 2, 15); };  // S2
        set(f); set(e); Wave a = f.run(8192), b = e.run(8192);
        static const int fn[4] = {900, 1111, 1000, 1300}, bl[4] = {4, 5, 3, 4};
        for (int s = 0; s < 4; s++) {
            double hz = phase_step(fn[s], bl[s], 0, 1) / 1048576.0 * FS, x = db(std::abs(tone(a, FS, hz, 0, 8192)) / FULL), y = db(std::abs(tone(b, Emu::RATE, hz, 0, 8192)) / 0.18 / Emu::filter(hz));
            double want = mode ? -p.op[s].tl * 0.75257 : s == 3 ? db(all) : -99;
            check(want < -90 ? x < -45 : std::fabs(x - want) < 0.4 && std::fabs(x - y) < 0.4, "channel 3 mode %02X, operator %d: %.1f dB, the emulator %.1f, should be %.1f", mode, s + 1, x, y, want); ok++;
        }
    }
    printf("  channel 3: own frequency for each operator, %d levels right\n", ok);
}

static void t_dac() {
    Fm f; Emu e; Patch p; p.op[3].tl = 0;
    load(f, 5, p); pitch(f, 5, 1200, 4); key(f, 5, 8); load(e, 5, p);
    check(rms(f.run(400), 0, 400) > 2000, "channel 6 does not play");
    f.w(0, 0x2B, 0x80); e.w(0, 0x2B, 0x80); int n = 0;
    for (int v : {0, 1, 64, 127, 128, 129, 200, 255}) {
        f.w(0, 0x2A, v); e.w(0, 0x2A, v); f.sample(); f.sample();
        double x = f.l() / 4096.0, y = e.run(60).back() / 0.42; n++;
        check(f.l() == (v - 128) * 32 && f.r() == f.l() && std::fabs(x - y) < 0.002, "DAC value %d gives %d, should be %d; the emulator %.3f", v, f.l(), (v - 128) * 32, y);
    }
    f.w(1, 0xB6, 0x40); f.sample(); f.sample(); check(f.l() == 0 && f.r() == 127 * 32, "stereo bits of the DAC");
    f.w(1, 0xB6, 0xC0); f.w(0, 0x2B, 0); check(rms(f.run(400), 0, 400) > 2000, "channel 6 does not come back after the DAC");
    printf("  DAC: %d values exact, stereo, channel 6 silent behind it\n", n);
}

static void t_timers() {
    Fm f; double worst = 0; int n = 0;
    auto wait = [&](int bit, long most) { long t = f.clocks; while (!(f.d->status & bit) && f.clocks - t < most) f.tick(); return f.clocks; };
    for (int v : {1023, 1020, 900, 512}) {
        f.w(0, 0x27, 0x30); f.w(0, 0x24, v >> 2); f.w(0, 0x25, v & 3); f.w(0, 0x27, 0x05); f.idle(5);
        double want = (1024 - v) * 144 / YM_HZ * CLK; long t0 = wait(1, 4000000), sum = 0;
        for (int i = 0; i < 4; i++) { f.w(0, 0x27, 0x15); f.idle(5); long t1 = wait(1, 4000000); sum += t1 - t0; t0 = t1; }
        double got = sum / 4.0; worst = std::max(worst, std::fabs(got - want)); n++;
        check(std::fabs(got - want) < 3 && std::fabs(got / CLK * 1e6 - 18.77 * (1024 - v)) < 0.001 * got / CLK * 1e6 + 0.1, "timer A at %d: %.2f us, should be %.2f", v, got / 50, want / 50);
    }
    for (int v : {255, 250, 200}) {
        f.w(0, 0x27, 0x30); f.w(0, 0x26, v); f.w(0, 0x27, 0x0A); f.idle(5);
        double want = (256 - v) * 16 * 144 / YM_HZ * CLK; long t0 = wait(2, 9000000), sum = 0;
        for (int i = 0; i < 3; i++) { f.w(0, 0x27, 0x2A); f.idle(5); long t1 = wait(2, 9000000); sum += t1 - t0; t0 = t1; }
        double got = sum / 3.0; worst = std::max(worst, std::fabs(got - want)); n++;
        check(std::fabs(got - want) < 3 && std::fabs(got / CLK * 1e6 - 300.3 * (256 - v)) < 0.001 * got / CLK * 1e6 + 0.1, "timer B at %d: %.2f us, should be %.2f", v, got / 50, want / 50);
    }
    // flags only when enabled; a flag stays until it is reset, also when the timer stops
    f.w(0, 0x27, 0x30); f.w(0, 0x24, 255); f.w(0, 0x25, 3); f.w(0, 0x26, 255); f.w(0, 0x27, 0x03); f.idle(40000); check((f.d->status & 3) == 0, "timer flags without being enabled");
    f.w(0, 0x27, 0x0F); f.idle(40000); check((f.d->status & 3) == 3, "no timer flags"); f.w(0, 0x27, 0); f.idle(3000); check((f.d->status & 3) == 3, "timer flags lost");
    f.w(0, 0x27, 0x10); f.idle(3); check((f.d->status & 3) == 2, "reset of flag A"); f.w(0, 0x27, 0x20); f.idle(3); check((f.d->status & 3) == 0, "reset of flag B");
    // busy: 32 cycles of 6 clocks after a data write, not after an address
    f.idle(2000); f.bus(0, 0x2A); f.idle(3); check(!(f.d->status & 0x80), "busy after an address");
    f.bus(1, 0x80); long t = f.clocks; f.idle(2); check(f.d->status & 0x80, "not busy after a write"); while ((f.d->status & 0x80) && f.clocks - t < 9000) f.tick();
    double busy = (f.clocks - t) / 50.0; check(std::fabs(busy - 192 / YM_HZ * 1e6) < 0.2, "busy for %.1f us, should be %.1f", busy, 192 / YM_HZ * 1e6);
    // CSM: timer A strikes all operators of channel 3
    Patch p; for (auto &o : p.op) { o.tl = 20; o.rr = 12; } load(f, 2, p); pitch(f, 2, 2000, 6);
    int v = 1024 - 400; f.w(0, 0x24, v >> 2); f.w(0, 0x25, v & 3); f.w(0, 0x27, 0x81);
    Wave w = f.run(4000); int hits = 0; for (size_t i = 60; i < w.size(); i++) { double b = 0, a = 0; for (int k = 0; k < 20; k++) { a += std::fabs(w[i - 40 + k]); b += std::fabs(w[i - 20 + k]); } if (b > 8 * a + 4000) { hits++; i += 200; } }
    check(hits >= 9 && hits <= 11, "CSM: %d strikes in 4000 samples, should be 10", hits);
    printf("  timers: %d periods within %.1f clocks of 50 MHz; flags; busy %.1f us; CSM\n", n, worst, busy);
}

static void t_keys() {
    Fm f; Patch p; for (auto &o : p.op) o.tl = 20;
    static const int muls[4] = {1, 2, 3, 4}; for (int s = 0; s < 4; s++) p.op[s].mul = muls[s];
    double hz = 1000 * 8 / 1048576.0 * FS;
    // each operator of each channel has its own key; channel codes 3 and 7 do not exist
    for (int c = 0; c < 6; c++) { load(f, c, p); pitch(f, c, 1000, 4); }
    f.w(0, 0x28, 0xF3); f.w(0, 0x28, 0xF7); check(peak(f.run(100)) == 0, "key on for a channel that does not exist");
    for (int c = 0; c < 6; c++) for (int s = 0; s < 4; s++) {
        key(f, c, 1 << s); f.sample(); Wave w = f.run(1024); bool ok = true;
        for (int k = 0; k < 4; k++) { double x = std::abs(tone(w, FS, hz * muls[k], 0, 1024)) / FULL; ok &= k == s ? x > 0.15 : x < 0.01; }
        check(ok, "key of channel %d operator %d", c + 1, s + 1); key(f, c, 0); f.run(300);
    }
    // stereo
    for (int c = 0; c < 6; c++) for (int pan = 0; pan < 4; pan++) {
        p.pan = pan; load(f, c, p); key(f, c, 15); f.run(20); Wave a, b; f.run2(300, a, b);
        check((peak(a) > 500) == !!(pan & 2) && (peak(b) > 500) == !!(pan & 1), "stereo bits %d of channel %d", pan, c + 1); p.pan = 3; load(f, c, p); key(f, c, 0); f.run(300);
    }
    // key on again while it is on changes nothing; off and on starts the note again, also within one sample
    Patch q; q.op[3].tl = 0; q.op[3].d1r = 24; q.op[3].sl = 15; load(f, 0, q); key(f, 0, 8); f.run(1500); key(f, 0, 8); check(peak(f.run(100)) < 200, "a second key on starts the note again");
    key(f, 0, 0); key(f, 0, 8); check(peak(f.run(100)) > 3000, "key off and on within one sample is lost");
    // the upper half of the frequency waits for the lower half
    q.op[3].d1r = 0; load(f, 0, q); pitch(f, 0, 1000, 4); key(f, 0, 0); f.run(300); key(f, 0, 8); f.w(0, 0xA4, 6 << 3 | 3); Wave w = f.run(2048);
    check(std::fabs(freq(w, FS, hz, 0, 2048) - hz) < 0.1, "the upper half of the frequency works alone");
    printf("  keys: 24 operators, 6 x 4 stereo settings, repeated notes\n");
}

static void t_paper() {
    long same = 0; int first = -1, kind = 0;
    for (int run = 0; run < 24; run++) {
        Fm f; Paper p; srand(1000 + run); kind = run % 3;
        auto w = [&](int part, int reg, int v) { f.w(part, reg, v); p.w(part, reg, v); };
        f.sample();
        // bring the slow counters of both to the same point: reset, then the first sample together
        f.d->chip_reset = 1; f.idle(3); f.d->chip_reset = 0; f.idle(100);
        int wrong = 0, n = run < 3 ? 14000 : 1500 + (run % 8) * 500;            // the counter of the envelopes comes round after 12285
        for (int i = 0; i < n && !wrong; i++) {
            if (i < 4 || i % 40 == 0) for (int k = 0; k < (i < 4 ? 100 : 8); k++) {       // no more than fit between two samples
                int part = rnd(2), reg = 0x30 + rnd(0x88), v = rnd(256);
                if (rnd(5) == 0) { part = 0; static const int g[9] = {0x22, 0x24, 0x25, 0x26, 0x27, 0x28, 0x28, 0x2A, 0x2B}; reg = g[rnd(9)]; }
                if (kind != 2) {                                     // sounds that can be heard, fast enough to move
                    int h = reg & 0xF0;
                    if (h == 0x40) v &= rnd(3) ? 0x1F : 0x7F;
                    if (h == 0x50) v |= rnd(4) ? 0x1F : 0x10;
                    if (h == 0x60 || h == 0x70) v = (v & 0x9F) | rnd(2) * 0x10;
                    if (h == 0x90) v = kind ? 8 | (v & 7) : 0;
                    if (reg == 0x28 && rnd(2)) v |= 0xF0;
                    if (reg == 0x2B) v = rnd(4) ? 0 : 0x80;
                    if (reg == 0x24) v |= 0xF0;
                }
                w(part, reg, v);
            }
            f.sample(); p.sample();
            if (f.l() != p.l || f.r() != p.r || (f.d->status & 3) != p.flags) { wrong++; first = i; } else same++;
        }
        check(!wrong, "random notes %d (kind %d): sample %d is %d %d flags %d, on paper %d %d flags %d", run, kind, first, f.l(), f.r(), f.d->status & 3, p.l, p.r, p.flags);
    }
    printf("  paper: %ld samples of random notes and registers, bit by bit the same\n", same);
}

// ================================================================ the PSG
struct Psg {
    VerilatedContext ctx; Vjes68k_gen_psg *d = new Vjes68k_gen_psg(&ctx); long clocks = 0;
    Psg() { d->rst_n = 0; run(4); d->rst_n = 1; }
    ~Psg() { delete d; }
    void tick() { d->clk = 0; d->eval(); d->clk = 1; d->eval(); clocks++; }
    void run(long n) { while (n--) tick(); }
    void w(int v) { d->wr = 1; d->wdata = v; tick(); d->wr = 0; tick(); }
    int out() { return (int16_t)d->out; }
};
static int psg_level(int v) { return v == 15 ? 0 : (int)std::lround(8191 * std::pow(10, -v / 10.0)); }
static void t_psg() {
    Psg p; bool quiet = true; for (int i = 0; i < 20000; i++) { p.tick(); quiet &= p.out() == 0; } check(quiet, "PSG not silent after reset");
    // pitch: time between rising edges
    double worst = 0; int notes = 0;
    for (int c = 0; c < 3; c++) for (int n : {1, 2, 5, 16, 100, 254, 511, 1023}) {
        p.w(0x80 | c << 5 | (n & 15)); p.w(n >> 4); p.w(0x90 | c << 5); p.run(n * 500 + 3000);
        int last = p.out(), edges = 0; long t0 = 0, t1 = 0, lim = p.clocks + 40000000;
        while (edges < (n < 20 ? 64 : 6) && p.clocks < lim) { p.tick(); if (p.out() > last) { if (!edges++) t0 = p.clocks; t1 = p.clocks; } last = p.out(); }
        double got = (edges - 1) / ((t1 - t0) / CLK), want = PSG_HZ / (32.0 * n); worst = std::max(worst, std::fabs(cents(got, want))); notes++;
        check(std::fabs(cents(got, want)) < 1, "PSG voice %d period %d: %.2f Hz, should be %.2f", c + 1, n, got, want);
        p.w(0x9F | c << 5);
    }
    // the emulator plays the squares an octave lower than the chip
    Emu e; e.psg(0x80 | 14); e.psg(15); e.psg(0x90); Wave a = e.run(16384); double low = PSG_HZ / 64 / 254, fe = freq(a, Emu::RATE, low, 0, 16384);
    check(std::fabs(cents(fe * 2, PSG_HZ / 32 / 254)) < 1, "the emulator's PSG no longer sounds an octave too low (%.1f Hz): adjust this test", fe);
    // a period of 0 is like 1
    p.w(0x80); p.w(0); p.w(0x90); p.run(240000); int hi = 0;           // the old period runs out first
     long up = 0; for (int i = 0; i < 200000; i++) { p.tick(); up += p.out() > 0; hi = std::max(hi, p.out()); } check(hi == 8191 && std::labs(up - 100000) < 2000, "PSG period 0"); p.w(0x9F);
    // volume: 2 dB steps, by a latch byte and by a data byte after it
    for (int c = 0; c < 4; c++) for (int v = 0; v < 16; v++) {
        if (v == 0) { if (c < 3) { p.w(0x80 | c << 5 | 2); p.w(0); } else p.w(0xE4); p.run(240000); }
        p.w(0x90 | c << 5 | (v & 1 ? 15 : v)); if (v & 1) p.w(v);
        int m = 0; for (int i = 0; i < (c == 3 ? 160000 : 2000); i++) { p.tick(); if (i > 16) m = std::max(m, p.out()); }
        check(std::abs(m - psg_level(v)) <= 1, "PSG voice %d volume %d: %d, should be %d", c + 1, v, m, psg_level(v)); p.w(0x9F | c << 5);
    }
    // noise: the 16 bits themselves, bit by bit, and the time of one step
    long steps = 0;
    for (int white = 0; white < 2; white++) for (int r = 0; r < 4; r++) {
        int n3 = 37; p.w(0xC0 | (n3 & 15)); p.w(n3 >> 4); p.w(0xF0); p.w(0xE0 | white << 2 | r); p.run(16);
        double step = r < 3 ? CLK / (PSG_HZ / (512 << r)) : CLK / (PSG_HZ / (32 * n3));
        unsigned s = 0x8000; auto next = [&] { unsigned b = white ? (s ^ s >> 3) & 1 : s & 1; s = s >> 1 | b << 15; };
        for (int i = 0; i < 15; i++) next();                         // the first 1 at the output
        long t = 0; while (p.out() == 0 && t < 40 * step) { p.tick(); t++; }
        check(std::fabs(t - 15 * step) < 1.2 * step, "noise %d: first pulse after %.1f steps", white * 4 + r, t / step);
        int wrong = 0, n = r == 3 ? 3000 : 400; double at = step / 2;
        long c0 = p.clocks; for (int i = 0; i < n; i++) { while (p.clocks - c0 < at) p.tick(); wrong += (p.out() > 0) != (int)(s & 1); next(); at += step; } steps += n;
        check(!wrong, "noise %d: %d of %d bits wrong", white * 4 + r, wrong, n);
    }
    // and the emulator: how many steps does its register make in a second
    for (int r = 0; r < 4; r++) {
        Emu m; m.psg(0xC0 | 5); m.psg(2); m.psg(0xE4 | r); m.run(4410); unsigned s = 0x8000; int k = 0; while (s != m.g->psg.noise_lfsr && k < 57337) { unsigned b = (s ^ s >> 3) & 1; s = s >> 1 | b << 15; k++; }
        double want = 0.1 * (r < 3 ? PSG_HZ / (512 << r) : PSG_HZ / 32 / 37); check(std::fabs(k - want) < 2, "noise %d in the emulator: %d steps in 0.1 s, the chip %.0f", r, k, want);
    }
    printf("  PSG: %d notes within %.3f cents, 64 volumes, %ld bits of noise; the emulator's squares are an octave low, its noise is right\n", notes, worst, steps);
}

// ================================================================ both together
struct Mix {
    VerilatedContext ctx; Vjes68k_gen_sound *d = new Vjes68k_gen_sound(&ctx); long clocks = 0; int div = 0; Wave left, right;
    Mix() { d->rst_n = 0; run(4); d->rst_n = 1; run(100); }
    ~Mix() { delete d; }
    // jes68k_hdmi_audio.v: every 1024 clocks it takes the two values and raises pcm_req
    void tick() {
        d->clk = 0; d->eval();
        if (div == 0) { left.push_back((int16_t)d->pcm_left); right.push_back((int16_t)d->pcm_right); }
        d->clk = 1; d->eval(); d->pcm_req = div == 0; div = (div + 1) & 1023; clocks++;
    }
    void run(long n) { while (n--) tick(); }
    void bus(int a, int v) { d->ym_wr = 1; d->ym_addr = a; d->wdata = v; tick(); d->ym_wr = 0; }
    void w(int part, int reg, int v) { bus(part * 2, reg); bus(part * 2 + 1, v); }
    void psg(int v) { d->psg_wr = 1; d->wdata = v; tick(); d->psg_wr = 0; }
    Wave take(int skip, int n) { run(1024L * skip); left.clear(); right.clear(); run(1024L * n); return left; }
};
static void t_mix() {
    Mix m; Wave w = m.take(0, 2000); check(peak(w) == 0 && peak(m.right) == 0, "not silent after reset");
    Patch p; p.alg = 0; p.op[3].tl = 0; load(m, 0, p); load(m, 3, p);
    // the frequency response, against the emulator's filter
    std::string resp; double ref = 0, ref_e = 0, noise = 0;
    static const int notes[6][2] = {{1200, 3}, {1200, 4}, {1300, 5}, {1700, 6}, {1400, 7}, {1900, 7}};
    for (auto &n : notes) {
        double hz = phase_step(n[0], n[1], 0, 1) / 1048576.0 * FS; Emu e; load(e, 0, p); pitch(e, 0, n[0], n[1]); key(e, 0, 8);
        pitch(m, 0, n[0], n[1]); key(m, 0, 0); m.run(3000); key(m, 0, 8);
        w = m.take(100, 4096); double a = std::abs(tone(w, PCM, hz, 0, 4096)), b = std::abs(tone(e.run(4096), Emu::RATE, hz, 0, 4096));
        check(std::fabs(cents(freq(w, PCM, hz, 0, 4096), hz)) < 0.2, "%.0f Hz comes out as %.2f Hz", hz, freq(w, PCM, hz, 0, 4096));
        if (ref == 0) { ref = a; ref_e = b; }
        double x = db(a / ref), y = db(b / ref_e); char t[60]; snprintf(t, 60, " %.0f: %.1f/%.1f", hz, x, y); resp += t;
        check(std::fabs(x - y) < 1.0, "%.0f Hz: %.1f dB, the emulator %.1f", hz, x, y);
        // the steps of the 53267 Hz must not come back as other tones
        for (double im : {FS - hz, FS + hz, 2 * FS - hz, 2 * FS + hz}) { double al = std::fabs(im - PCM * std::round(im / PCM)); if (std::fabs(al - hz) < 60 || al < 60) continue; double q = db(std::abs(tone(w, PCM, al, 0, 4096)) / ref); noise = std::max(noise == 0 ? -200 : noise, q); check(q < -62, "%.0f Hz leaves a tone of %.0f Hz at %.0f dB", hz, al, q); }
    }
    double fm = ref;
    // PSG beside FM: same proportion as the emulator, measured at the same frequency
    key(m, 0, 0); int n = 254; double hz = PSG_HZ / 32 / n, fme = 0, pse = 0;
    m.psg(0x80 | (n & 15)); m.psg(n >> 4); m.psg(0x90); w = m.take(3000, 8192); double ps = std::abs(tone(w, PCM, hz, 0, 8192));
    double lr = 0; for (size_t i = 0; i < m.left.size(); i++) lr = std::max(lr, std::fabs(m.left[i] - m.right[i])); check(lr == 0, "the PSG is not in the middle");
    { Emu e; e.psg(0x80 | (n / 2 & 15)); e.psg(n / 2 >> 4); e.psg(0x90); pse = std::abs(tone(e.run(8192), Emu::RATE, hz, 0, 8192)) / Emu::filter(hz); Emu g; load(g, 0, p); pitch(g, 0, 1200, 3); key(g, 0, 8); fme = std::abs(tone(g.run(4096), Emu::RATE, 1200 * 4 / 1048576.0 * FS, 0, 4096)); }
    double prop = db(ps / fm), prop_e = db(pse / fme); check(std::fabs(prop - prop_e) < 0.4, "a PSG voice is %.1f dB below an FM voice, in the emulator %.1f", -prop, -prop_e);
    double sq = std::abs(tone(w, PCM, 3 * hz, 0, 8192)) / ps * 3; check(std::fabs(db(sq)) < 0.5, "the square is not square (%.2f)", sq);
    // apart from its own harmonics a square of 5 kHz leaves nothing (the FM chip with its 9 bits is too rough for this)
    m.psg(0x80 | (22 & 15)); m.psg(22 >> 4); w = m.take(12000, 4096); double hz5 = PSG_HZ / 32 / 22, rest = 0;
    { std::vector<Cx> a(4096); for (int i = 0; i < 4096; i++) a[i] = w[i] * (0.5 - 0.5 * std::cos(2 * PI * i / 4096)); fft(a);
      for (int k = 8; k < 2048; k++) { bool own = false; for (int h = 1; h < 12; h += 2) own |= std::fabs(std::fabs(h * hz5 - PCM * std::round(h * hz5 / PCM)) - k * PCM / 4096) < 300; if (!own) rest += std::norm(a[k]); }
      rest = 10 * std::log10(rest * 2 / 0.375 / 4096 / 4096) - db(ps / std::sqrt(2.0)); }
    double mean = 0; for (double x : w) mean += x / w.size(); check(std::fabs(mean) < 10, "the PSG leaves a constant %.0f at the output", mean);
    check(rest < -62, "a square of %.0f Hz leaves noise at %.0f dB", hz5, rest);
    // a high square leaves nothing below itself
    m.psg(0x80 | 11); m.psg(0); w = m.take(3000, 4096); double hz2 = PSG_HZ / 32 / 11, below = 0; for (double q = 300; q < hz2 - 300; q += 100) below = std::max(below, std::abs(tone(w, PCM, q, 0, 4096)));
    check(db(below / fm) < -60, "a square of %.0f Hz leaves a tone at %.0f dB", hz2, db(below / fm));
    m.psg(0x9F); w = m.take(12000, 1000); check(peak(w) <= 1, "not silent after the notes (%.0f)", peak(w));
    // no clicks: a steady note bends only as fast as a sine of its size can
    pitch(m, 0, 1200, 3); key(m, 0, 8); w = m.take(3000, 20000); double hz3 = 1200 * 4 / 1048576.0 * FS, bend = 0, pk = peak(w);
    for (size_t i = 1; i + 1 < w.size(); i++) bend = std::max(bend, std::fabs(w[i + 1] - 2 * w[i] + w[i - 1]));
    double most = pk * std::pow(2 * PI * hz3 / PCM, 2); check(bend < most + pk * 0.012, "clicks in a steady note: bend %.0f, a sine %.0f", bend, most);
    // left and right
    for (int pan = 1; pan < 3; pan++) {
        Patch q = p; q.pan = pan; load(m, 0, q); m.take(12000, 500);
        check((pan == 2 ? peak(m.left) : peak(m.right)) > 4000 && (pan == 2 ? peak(m.right) : peak(m.left)) <= 1, "stereo bits %d: %.0f left, %.0f right", pan, peak(m.left), peak(m.right));
    }
    // everything at full level, then writes a few clocks apart to both chips
    Patch q; for (auto &o : q.op) o.tl = 0; for (int c = 0; c < 6; c++) { load(m, c, q); pitch(m, c, 1000, 3); } for (int c = 0; c < 6; c++) key(m, c, 15);
    for (int c = 0; c < 3; c++) { m.psg(0x80 | c << 5 | 12); m.psg(20); m.psg(0x90 | c << 5); }
    w = m.take(400, 8000); double jump = 0; for (size_t i = 1; i < w.size(); i++) jump = std::max(jump, std::fabs(w[i] - w[i - 1]));
    double hz4 = 1000 * 4 / 1048576.0 * FS; Cx t1 = tone(w, PCM, hz4, 0, 8000);
    check(pk < 32767 && peak(w) >= 32767 && std::abs(t1) > 30000 && jump < 30000, "at full level: peak %.0f, tone %.0f, largest step %.0f", peak(w), std::abs(t1), jump);
    // the reset of the FM chip leaves the PSG alone
    for (int c = 1; c < 3; c++) m.psg(0x9F | c << 5); m.psg(0x80 | 14); m.psg(15); m.d->ym_reset = 1; w = m.take(8000, 4096); m.d->ym_reset = 0;
    check(std::fabs(db(std::abs(tone(w, PCM, hz, 0, 4096)) / ps)) < 0.2 && std::fabs(rms(w, 0, 4096) / (ps * PI / 4) - 1) < 0.1, "ym_reset: the PSG alone should be left (%.0f, was %.0f, rms %.0f)", std::abs(tone(w, PCM, hz, 0, 4096)), ps, rms(w, 0, 4096));
    // a reset in the middle of loud music leaves nothing of it
    m.d->ym_reset = 0; m.run(100); load(m, 0, p); pitch(m, 0, 1200, 4); key(m, 0, 8); m.psg(0x90); w = m.take(200, 200); check(peak(w) > 5000, "no music before the reset");
    m.d->rst_n = 0; m.run(20); m.d->rst_n = 1; w = m.take(1, 400); check(peak(w) == 0 && peak(m.right) == 0, "the old music comes out after a reset (%.0f)", peak(w));
    printf("  mix: one FM voice peaks at %.0f; PSG voice %.1f dB below it, in the emulator %.1f; dB at Hz, chip/emulator:%s; false tones below %.0f dB, noise %.0f dB\n", pk, -prop, -prop_e, resp.c_str(), noise, rest);
}

// ================================================================ music
struct Event { double t; int psg, a, v; };
static std::vector<Event> tape;
static jes68k_emu_t emu;
static long slices; static uint64_t z80_from;
static void record(int psg, int a, int v) {
    double z = (double)(emu.gen.z80.total_cycles - z80_from) / 76, m = m68k_cycles_run() / 163.0, t = (slices + std::min(1.0, z > 0 ? z : m)) / (60.0 * 262 * 3);
    if (!tape.empty()) t = std::max(t, tape.back().t);
    tape.push_back({t, psg, a, v});
}
extern "C" {
void jes68k_ym2612_write(jes68k_ym2612_t *y, uint32_t p, uint8_t v) { record(0, p & 3, v); own_ym2612_write(y, p, v); }
void jes68k_psg_write(jes68k_psg_t *p, uint8_t v) { record(1, 0, v); own_psg_write(p, v); }
void tap_ym2612_tick_us(jes68k_ym2612_t *y, double us) { slices++; z80_from = emu.gen.z80.total_cycles; jes68k_ym2612_tick_us(y, us); }
}
static void write_wav(const std::string &name, const Wave &l, const Wave &r, int rate) {
    FILE *f = fopen(name.c_str(), "wb"); if (!f) { check(false, "cannot write %s", name.c_str()); return; }
    uint32_t n = l.size() * 4, h[11] = {0x46464952, 36 + n, 0x45564157, 0x20746D66, 16, 0x00020001, (uint32_t)rate, (uint32_t)rate * 4, 0x00100004, 0x61746164, n}; fwrite(h, 4, 11, f);
    for (size_t i = 0; i < l.size(); i++) { int16_t s[2] = {(int16_t)l[i], (int16_t)r[i]}; fwrite(s, 2, 2, f); } fclose(f);
    printf("  %s\n", name.c_str());
}
// Loudness in dB every 1/20 s
static Wave loudness(const Wave &w, double fs) { Wave o; size_t n = (size_t)(fs / 20); for (size_t i = 0; (i + 1) * fs / 20 + 1 < w.size(); i++) o.push_back(db(rms(w, (size_t)(i * fs / 20), n) + 3)); return o; }
static double correlation(const Wave &a, const Wave &b) {
    size_t n = std::min(a.size(), b.size()); double ma = 0, mb = 0, ab = 0, aa = 0, bb = 0;
    for (size_t i = 0; i < n; i++) { ma += a[i] / n; mb += b[i] / n; }
    for (size_t i = 0; i < n; i++) { ab += (a[i] - ma) * (b[i] - mb); aa += (a[i] - ma) * (a[i] - ma); bb += (b[i] - mb) * (b[i] - mb); }
    return ab / std::sqrt(aa * bb + 1e-12);
}
// Power in bands of a third of an octave from 100 Hz to 10 kHz, dB
static Wave bands(const Wave &w, double fs) {
    const size_t N = 8192; Wave p(21, 0.0);
    for (size_t at = 0; at + N < w.size(); at += N / 2) {
        std::vector<Cx> a(N); for (size_t i = 0; i < N; i++) a[i] = w[at + i] * (0.5 - 0.5 * std::cos(2 * PI * i / N)); fft(a);
        for (size_t k = 1; k < N / 2; k++) { int b = (int)std::floor(3 * std::log2(k * fs / N / 100) + 0.5); if (b >= 0 && b < 21) p[b] += std::norm(a[k]) / ((double)N * w.size()); }
    }
    for (double &x : p) x = 10 * std::log10(x + 1); return p;
}
// The writes for the emulator, changed so that its simplifications cancel out
struct Undo {
    int reg[2][256] = {{0}}, sel[2] = {0, 0}, latch = 0, per[3] = {1, 1, 1};
    void send(Emu &e, int part, int r) {
        static const int carriers[8] = {8, 8, 8, 8, 10, 14, 14, 15}, less[8] = {0, 0, 0, 0, 4, 7, 7, 9}, slot[4] = {0, 2, 1, 3};
        int v = reg[part][r], n = r & 3, h = r & 0xF0, alg = reg[part][0xB0 + n] & 7;
        if (h == 0x40) { int tl = v & 127; bool c = carriers[alg] >> slot[r >> 2 & 3] & 1; v = std::max(0, tl - (c ? less[alg] : 8)); }
        if (h == 0x50 || h == 0x60 || h == 0x70) { int x = v & 31, blk = 4; if (x > 2 && x * 2 + (blk >> 1) < 48) x = std::max(1, x - 2); v = (v & 0xE0) | x; }
        if (h == 0x80) { int x = v & 15; if (x && x * 4 + 2 < 48) x--; v = (v & 0xF0) | x; }
        if ((r & 0xFC) == 0xB0) { int fb = v >> 3 & 7; if (fb && fb < 7) fb++; v = fb << 3 | alg; }
        e.w(part, r, v);
    }
    void ym(Emu &e, int a, int v) {
        int part = a >> 1; if (!(a & 1)) { sel[part] = v; return; }
        int r = sel[part]; reg[part][r] = v;
        if (r < 0x30 || r >= 0xB4 || (r >= 0xA0 && r < 0xB0) || (r & 3) == 3) { e.w(part, r, v); return; }
        send(e, part, r); if ((r & 0xFC) == 0xB0) for (int s = 0; s < 4; s++) send(e, part, 0x40 + (r & 3) + s * 4);
    }
    void psg(Emu &e, int v) {                                         // half the period, one octave up
        if (v & 0x80) latch = v; int c = latch >> 5 & 3;
        if ((latch & 0x10) || c == 3) { e.psg(v); return; }
        if (v & 0x80) per[c] = (per[c] & 0x3F0) | (v & 15); else per[c] = (per[c] & 15) | (v & 63) << 4;
        int p = per[c] / 2; e.psg(0x80 | c << 5 | (p & 15)); e.psg(p >> 4);
        e.g->psg.latch_reg = latch >> 4 & 7;
    }
};
static void t_music(const char *file, int seconds, const std::string &dir) {
    jes68k_emu_init(&emu); FILE *f = fopen(file, "rb"); if (!f) { check(false, "%s is missing", file); return; }
    std::vector<uint8_t> rom(8 << 20); size_t len = fread(rom.data(), 1, rom.size(), f); fclose(f);
    if (!check(jes68k_emu_boot_genesis_rom(&emu, rom.data(), len), "the emulator does not start %s", file)) return;
    for (int i = 0; i < seconds * 60; i++) jes68k_emu_step_frame(&emu);
    long fm = 0, ps = 0; for (auto &e : tape) (e.psg ? ps : fm)++;
    printf("  %s: %d s, %ld writes to the YM2612, %ld to the PSG\n", file, seconds, fm, ps);
    check(fm > 100, "no music in it");

    Wave cl, cr, el, er, ul, ur; long same = 0, wrong = 0; double end = seconds;
    std::thread chip([&] {                                            // the FPGA version, writes at their time
        Mix m; m.left.clear(); m.right.clear(); long t0 = m.clocks;
        for (auto &e : tape) { long at = (long)(e.t * CLK); while (m.clocks - t0 < at) m.tick(); if (e.psg) m.psg(e.v); else m.bus(e.a, e.v); m.run(6); }
        while (m.clocks - t0 < end * CLK) m.tick();
        cl = m.left; cr = m.right; });
    std::thread paper([&] {                                           // the FM chip against Paper, bit by bit
        Fm c; Paper p; c.sample(); c.d->chip_reset = 1; c.idle(3); c.d->chip_reset = 0; c.idle(100); size_t k = 0;
        for (long i = 0; i < (long)(end * FS); i++) {
            while (k < tape.size() && tape[k].t * FS <= i) { if (!tape[k].psg) { c.bus(tape[k].a, tape[k].v); p.bus(tape[k].a, tape[k].v); } k++; }
            c.sample(); p.sample(); if (c.l() == p.l && c.r() == p.r) same++; else wrong++;
        } });
    auto play = [&](bool undo, Wave &l, Wave &r) {
        Emu e; Undo u; size_t k = 0; float a, b;
        for (long i = 0; i < (long)(end * Emu::RATE); i++) {
            while (k < tape.size() && tape[k].t * Emu::RATE <= i) {
                const Event &x = tape[k++];
                if (undo) { if (x.psg) u.psg(e, x.v); else u.ym(e, x.a, x.v); }
                else if (x.psg) e.psg(x.v); else own_ym2612_write(&e.g->ym, x.a, x.v);
            }
            jes68k_genesis_tick_audio(e.g, 1); jes68k_genesis_drain_audio_f32(e.g, &a, &b, 1); l.push_back(a * 32767); r.push_back(b * 32767);
        } };
    play(false, el, er); play(true, ul, ur);
    chip.join(); paper.join();
    std::string base = file; base = base.substr(base.find_last_of('/') + 1); base = base.substr(0, base.find('.'));
    if (!dir.empty()) { write_wav(dir + "/" + base + "_fpga.wav", cl, cr, (int)PCM); write_wav(dir + "/" + base + "_emulator.wav", el, er, 44100); write_wav(dir + "/" + base + "_emulator_corrected.wav", ul, ur, 44100); }
    check(wrong == 0, "%ld of %ld samples of the FM chip are not as on paper", wrong, same + wrong);
    double pk = std::max(peak(cl), peak(cr)); long top = 0; for (double x : cl) top += std::fabs(x) >= 32767;
    auto undo_limit = [](Wave w) { for (double &x : w) x = 32767 * std::atanh(std::max(-0.9999, std::min(0.9999, x / 32767))); return w; };
    Wave a = loudness(cl, PCM), b = loudness(undo_limit(el), 44100), c = loudness(undo_limit(ul), 44100), A = bands(cl, PCM), B = bands(undo_limit(el), 44100), C = bands(undo_limit(ul), 44100);
    auto mean = [](const Wave &x, const Wave &y) { double s = 0; size_t n = std::min(x.size(), y.size()); for (size_t i = 0; i < n; i++) s += (x[i] - y[i]) / n; return s; };
    double cb = correlation(a, b), cc = correlation(a, c), off = mean(a, c), sb = correlation(A, B), sc = correlation(A, C), worst = 0, bo = mean(A, C);
    printf("  FM chip: %ld samples bit by bit as on paper; peak %.0f, %ld samples at the limit\n", same, pk, top);
    printf("  loudness every 50 ms: correlation %.3f with the emulator, %.3f without its simplifications (%.1f dB apart)\n", cb, cc, off);
    printf("  spectrum in thirds of an octave: correlation %.3f and %.3f\n   Hz   ", sb, sc); for (int i = 0; i < 21; i += 2) printf("%6.0f", 100 * std::pow(2, i / 3.0));
    printf("\n   chip "); for (int i = 0; i < 21; i += 2) printf("%6.1f", A[i]); printf("\n   emu  "); for (int i = 0; i < 21; i += 2) printf("%6.1f", B[i]); printf("\n   emu* "); for (int i = 0; i < 21; i += 2) printf("%6.1f", C[i]); printf("\n");
    double strong = *std::max_element(A.begin(), A.end()); for (int i = 0; i < 21; i++) if (A[i] > strong - 25) worst = std::max(worst, std::fabs(A[i] - C[i] - bo));
    printf("  loud bands within %.1f dB of the emulator without its simplifications\n", worst);
    check(cc > 0.9, "loudness does not follow the emulator (%.3f)", cc); check(sc > 0.9 && worst < 6, "spectrum differs from the emulator (%.3f, %.1f dB)", sc, worst); check(top < 50, "%ld samples at the limit", top);
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string what = argc > 1 ? argv[1] : "";
    if (what == "music") {
        if (argc < 3) { printf("test_sound music <file.gen> [seconds] [directory]\n"); return 1; }
        t_music(argv[2], argc > 3 ? atoi(argv[3]) : 30, argc > 4 ? argv[4] : "");
    } else {
        struct { const char *name; void (*run)(); } groups[] = {{"reset", t_reset}, {"pitch", t_pitch}, {"level", t_level}, {"envelope", t_envelope}, {"ssg", t_ssg}, {"algorithms", t_algorithms},
            {"lfo", t_lfo}, {"channel3", t_channel3}, {"dac", t_dac}, {"timers", t_timers}, {"keys", t_keys}, {"paper", t_paper}, {"psg", t_psg}, {"mix", t_mix}};
        for (auto &g : groups) { bool on = argc < 2; for (int i = 1; i < argc; i++) on |= !strcmp(argv[i], g.name); if (on) { srand(68030); int was = bad; g.run(); if (bad != was) printf("[FAIL] %s: %d wrong\n", g.name, bad - was); } }
    }
    if (bad || !good) { printf("[FAIL] sound chips: %d of %d checks wrong\n", bad, bad + good); return 1; }
    printf("[PASS] sound chips: %d checks\n", good);
    return 0;
}
