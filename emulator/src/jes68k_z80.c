/*
 * JES-68K — Clean-Room Zilog Z80 CPU Emulator Core (C11)
 * Implements the full Z80 ISA (main, CB, ED, DD, FD, DDCB, FDCB, IXH/IXL/IYH/IYL,
 * SLL, EI delay, HALT, IM 0/1/2) for Genesis / Mega Drive Z80 sound drivers.
 */
#include "jes68k_z80.h"

#include <string.h>

enum {
    FLAG_C = 0x01u,
    FLAG_N = 0x02u,
    FLAG_P = 0x04u,
    FLAG_V = 0x04u,
    FLAG_X = 0x08u,
    FLAG_H = 0x10u,
    FLAG_Y = 0x20u,
    FLAG_Z = 0x40u,
    FLAG_S = 0x80u,
};

static uint8_t g_szp[256];
static bool    g_szp_init = false;

static void init_szp_table(void) {
    if (g_szp_init) return;
    for (int i = 0; i < 256; i++) {
        uint8_t v = (uint8_t)i;
        uint8_t f = v & (FLAG_S | FLAG_Y | FLAG_X);
        if (v == 0u) f |= FLAG_Z;
        uint8_t p = v;
        p ^= (uint8_t)(p >> 4);
        p ^= (uint8_t)(p >> 2);
        p ^= (uint8_t)(p >> 1);
        if ((p & 1u) == 0u) f |= FLAG_P;
        g_szp[i] = f;
    }
    g_szp_init = true;
}

static inline uint8_t rd8(jes68k_z80_t *z, uint16_t addr) {
    return z->mem_read ? z->mem_read(z->ctx, addr) : 0xFFu;
}

static inline void wr8(jes68k_z80_t *z, uint16_t addr, uint8_t val) {
    if (z->mem_write) z->mem_write(z->ctx, addr, val);
}

static inline uint16_t rd16(jes68k_z80_t *z, uint16_t addr) {
    uint8_t lo = rd8(z, addr);
    uint8_t hi = rd8(z, (uint16_t)(addr + 1u));
    return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static inline void wr16(jes68k_z80_t *z, uint16_t addr, uint16_t val) {
    wr8(z, addr, (uint8_t)(val & 0xFFu));
    wr8(z, (uint16_t)(addr + 1u), (uint8_t)(val >> 8));
}

static inline uint8_t fetch8(jes68k_z80_t *z) {
    return rd8(z, z->pc++);
}

static inline uint16_t fetch16(jes68k_z80_t *z) {
    uint8_t lo = fetch8(z);
    uint8_t hi = fetch8(z);
    return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static inline void push16(jes68k_z80_t *z, uint16_t val) {
    z->sp = (uint16_t)(z->sp - 2u);
    wr16(z, z->sp, val);
}

static inline uint16_t pop16(jes68k_z80_t *z) {
    uint16_t v = rd16(z, z->sp);
    z->sp = (uint16_t)(z->sp + 2u);
    return v;
}

static inline void inc_r(jes68k_z80_t *z) {
    z->r = (uint8_t)((z->r & 0x80u) | ((z->r + 1u) & 0x7Fu));
}

static inline uint16_t get_bc(const jes68k_z80_t *z) { return (uint16_t)(((uint16_t)z->b << 8) | z->c); }
static inline uint16_t get_de(const jes68k_z80_t *z) { return (uint16_t)(((uint16_t)z->d << 8) | z->e); }
static inline uint16_t get_hl(const jes68k_z80_t *z) { return (uint16_t)(((uint16_t)z->h << 8) | z->l); }
static inline uint16_t get_af(const jes68k_z80_t *z) { return (uint16_t)(((uint16_t)z->a << 8) | z->f); }

static inline void set_bc(jes68k_z80_t *z, uint16_t v) { z->b = (uint8_t)(v >> 8); z->c = (uint8_t)(v & 0xFFu); }
static inline void set_de(jes68k_z80_t *z, uint16_t v) { z->d = (uint8_t)(v >> 8); z->e = (uint8_t)(v & 0xFFu); }
static inline void set_hl(jes68k_z80_t *z, uint16_t v) { z->h = (uint8_t)(v >> 8); z->l = (uint8_t)(v & 0xFFu); }
static inline void set_af(jes68k_z80_t *z, uint16_t v) { z->a = (uint8_t)(v >> 8); z->f = (uint8_t)(v & 0xFFu); }

static inline uint16_t get_hl_idx(const jes68k_z80_t *z, int idx_mode) {
    if (idx_mode == 1) return z->ix;
    if (idx_mode == 2) return z->iy;
    return get_hl(z);
}

static inline void set_hl_idx(jes68k_z80_t *z, int idx_mode, uint16_t v) {
    if (idx_mode == 1) z->ix = v;
    else if (idx_mode == 2) z->iy = v;
    else set_hl(z, v);
}

static inline uint16_t get_rp(const jes68k_z80_t *z, int rp, int idx_mode) {
    switch (rp & 3) {
        case 0: return get_bc(z);
        case 1: return get_de(z);
        case 2: return get_hl_idx(z, idx_mode);
        default: return z->sp;
    }
}

static inline void set_rp(jes68k_z80_t *z, int rp, int idx_mode, uint16_t v) {
    switch (rp & 3) {
        case 0: set_bc(z, v); break;
        case 1: set_de(z, v); break;
        case 2: set_hl_idx(z, idx_mode, v); break;
        default: z->sp = v; break;
    }
}

static inline uint16_t get_rp2(const jes68k_z80_t *z, int rp, int idx_mode) {
    if ((rp & 3) == 3) return get_af(z);
    return get_rp(z, rp, idx_mode);
}

static inline void set_rp2(jes68k_z80_t *z, int rp, int idx_mode, uint16_t v) {
    if ((rp & 3) == 3) set_af(z, v);
    else set_rp(z, rp, idx_mode, v);
}

static inline uint8_t get_r8_raw(const jes68k_z80_t *z, int r, int idx_mode) {
    switch (r & 7) {
        case 0: return z->b;
        case 1: return z->c;
        case 2: return z->d;
        case 3: return z->e;
        case 4: return (idx_mode == 1) ? (uint8_t)(z->ix >> 8) : (idx_mode == 2) ? (uint8_t)(z->iy >> 8) : z->h;
        case 5: return (idx_mode == 1) ? (uint8_t)(z->ix & 0xFFu) : (idx_mode == 2) ? (uint8_t)(z->iy & 0xFFu) : z->l;
        case 7: return z->a;
        default: return 0u;
    }
}

static inline void set_r8_raw(jes68k_z80_t *z, int r, int idx_mode, uint8_t v) {
    switch (r & 7) {
        case 0: z->b = v; break;
        case 1: z->c = v; break;
        case 2: z->d = v; break;
        case 3: z->e = v; break;
        case 4:
            if (idx_mode == 1) z->ix = (uint16_t)((z->ix & 0x00FFu) | ((uint16_t)v << 8));
            else if (idx_mode == 2) z->iy = (uint16_t)((z->iy & 0x00FFu) | ((uint16_t)v << 8));
            else z->h = v;
            break;
        case 5:
            if (idx_mode == 1) z->ix = (uint16_t)((z->ix & 0xFF00u) | v);
            else if (idx_mode == 2) z->iy = (uint16_t)((z->iy & 0xFF00u) | v);
            else z->l = v;
            break;
        case 7: z->a = v; break;
        default: break;
    }
}

static inline bool cond_met(const jes68k_z80_t *z, int cc) {
    switch (cc & 7) {
        case 0: return (z->f & FLAG_Z) == 0u; /* NZ */
        case 1: return (z->f & FLAG_Z) != 0u; /* Z  */
        case 2: return (z->f & FLAG_C) == 0u; /* NC */
        case 3: return (z->f & FLAG_C) != 0u; /* C  */
        case 4: return (z->f & FLAG_P) == 0u; /* PO */
        case 5: return (z->f & FLAG_P) != 0u; /* PE */
        case 6: return (z->f & FLAG_S) == 0u; /* P  */
        default: return (z->f & FLAG_S) != 0u; /* M */
    }
}

/* --- 8-bit & 16-bit ALU helpers --- */
static inline void alu_add8(jes68k_z80_t *z, uint8_t b, uint8_t cy) {
    uint16_t a = z->a;
    uint16_t res = (uint16_t)(a + b + cy);
    uint8_t r8 = (uint8_t)(res & 0xFFu);
    uint8_t f = (uint8_t)(r8 & (FLAG_S | FLAG_Y | FLAG_X));
    if (r8 == 0u) f |= FLAG_Z;
    if (((a ^ b ^ res) & 0x10u) != 0u) f |= FLAG_H;
    if ((((~(a ^ b)) & (a ^ res)) & 0x80u) != 0u) f |= FLAG_V;
    if (res > 0xFFu) f |= FLAG_C;
    z->a = r8;
    z->f = f;
}

static inline void alu_sub8(jes68k_z80_t *z, uint8_t b, uint8_t cy, bool store_a) {
    int a = (int)z->a;
    int res = a - (int)b - (int)cy;
    uint8_t r8 = (uint8_t)(res & 0xFF);
    uint8_t f = FLAG_N | (uint8_t)(r8 & FLAG_S);
    f |= store_a ? (uint8_t)(r8 & (FLAG_Y | FLAG_X)) : (uint8_t)(b & (FLAG_Y | FLAG_X));
    if (r8 == 0u) f |= FLAG_Z;
    if (((a ^ (int)b ^ res) & 0x10) != 0) f |= FLAG_H;
    if ((((a ^ (int)b) & (a ^ res)) & 0x80) != 0) f |= FLAG_V;
    if (res < 0) f |= FLAG_C;
    if (store_a) z->a = r8;
    z->f = f;
}

static inline void alu_op8(jes68k_z80_t *z, int op, uint8_t b) {
    switch (op & 7) {
        case 0: alu_add8(z, b, 0u); break;
        case 1: alu_add8(z, b, (uint8_t)(z->f & FLAG_C)); break;
        case 2: alu_sub8(z, b, 0u, true); break;
        case 3: alu_sub8(z, b, (uint8_t)(z->f & FLAG_C), true); break;
        case 4: z->a &= b; z->f = (uint8_t)(g_szp[z->a] | FLAG_H); break;
        case 5: z->a ^= b; z->f = g_szp[z->a]; break;
        case 6: z->a |= b; z->f = g_szp[z->a]; break;
        default: alu_sub8(z, b, 0u, false); break; /* CP */
    }
}

static inline uint8_t alu_inc8(jes68k_z80_t *z, uint8_t v) {
    uint8_t r = (uint8_t)(v + 1u);
    uint8_t f = (uint8_t)((z->f & FLAG_C) | (r & (FLAG_S | FLAG_Y | FLAG_X)));
    if (r == 0u) f |= FLAG_Z;
    if ((v & 0x0Fu) == 0x0Fu) f |= FLAG_H;
    if (v == 0x7Fu) f |= FLAG_V;
    z->f = f;
    return r;
}

static inline uint8_t alu_dec8(jes68k_z80_t *z, uint8_t v) {
    uint8_t r = (uint8_t)(v - 1u);
    uint8_t f = (uint8_t)((z->f & FLAG_C) | FLAG_N | (r & (FLAG_S | FLAG_Y | FLAG_X)));
    if (r == 0u) f |= FLAG_Z;
    if ((v & 0x0Fu) == 0x00u) f |= FLAG_H;
    if (v == 0x80u) f |= FLAG_V;
    z->f = f;
    return r;
}

static inline uint16_t alu_add16(jes68k_z80_t *z, uint16_t a, uint16_t b) {
    uint32_t res = (uint32_t)a + (uint32_t)b;
    uint8_t f = (uint8_t)(z->f & (FLAG_S | FLAG_Z | FLAG_P));
    f |= (uint8_t)((res >> 8) & (FLAG_Y | FLAG_X));
    if (((a & 0x0FFFu) + (b & 0x0FFFu)) > 0x0FFFu) f |= FLAG_H;
    if (res > 0xFFFFu) f |= FLAG_C;
    z->f = f;
    return (uint16_t)(res & 0xFFFFu);
}

static inline uint16_t alu_adc16(jes68k_z80_t *z, uint16_t a, uint16_t b) {
    uint32_t cy = (uint32_t)(z->f & FLAG_C);
    uint32_t res = (uint32_t)a + (uint32_t)b + cy;
    uint16_t r16 = (uint16_t)(res & 0xFFFFu);
    uint8_t f = (uint8_t)((r16 >> 8) & (FLAG_S | FLAG_Y | FLAG_X));
    if (r16 == 0u) f |= FLAG_Z;
    if (((a & 0x0FFFu) + (b & 0x0FFFu) + cy) > 0x0FFFu) f |= FLAG_H;
    if ((((~(a ^ b)) & (a ^ r16)) & 0x8000u) != 0u) f |= FLAG_V;
    if (res > 0xFFFFu) f |= FLAG_C;
    z->f = f;
    return r16;
}

static inline uint16_t alu_sbc16(jes68k_z80_t *z, uint16_t a, uint16_t b) {
    int cy = (int)(z->f & FLAG_C);
    int res = (int)a - (int)b - cy;
    uint16_t r16 = (uint16_t)(res & 0xFFFF);
    uint8_t f = FLAG_N | (uint8_t)((r16 >> 8) & (FLAG_S | FLAG_Y | FLAG_X));
    if (r16 == 0u) f |= FLAG_Z;
    if (((int)(a & 0x0FFFu) - (int)(b & 0x0FFFu) - cy) < 0) f |= FLAG_H;
    if ((((a ^ b) & (a ^ r16)) & 0x8000u) != 0u) f |= FLAG_V;
    if (res < 0) f |= FLAG_C;
    z->f = f;
    return r16;
}

static void alu_daa(jes68k_z80_t *z) {
    uint8_t a = z->a;
    uint8_t corr = 0u;
    bool carry = (z->f & FLAG_C) != 0u;
    bool half = (z->f & FLAG_H) != 0u;
    bool neg = (z->f & FLAG_N) != 0u;

    if (half || (a & 0x0Fu) > 9u) corr |= 0x06u;
    if (carry || a > 0x99u) {
        corr |= 0x60u;
        carry = true;
    }
    uint8_t res = neg ? (uint8_t)(a - corr) : (uint8_t)(a + corr);
    uint8_t f = g_szp[res] | (neg ? FLAG_N : 0u) | (carry ? FLAG_C : 0u);
    if (((a ^ res) & 0x10u) != 0u) f |= FLAG_H;
    z->a = res;
    z->f = f;
}

static uint8_t cb_rot_shift(jes68k_z80_t *z, int op, uint8_t v) {
    uint8_t c_in = (uint8_t)(z->f & FLAG_C);
    uint8_t c_out = 0u;
    uint8_t r = v;
    switch (op & 7) {
        case 0: /* RLC */
            c_out = (uint8_t)(v >> 7);
            r = (uint8_t)((v << 1) | c_out);
            break;
        case 1: /* RRC */
            c_out = (uint8_t)(v & 1u);
            r = (uint8_t)((v >> 1) | (c_out << 7));
            break;
        case 2: /* RL */
            c_out = (uint8_t)(v >> 7);
            r = (uint8_t)((v << 1) | c_in);
            break;
        case 3: /* RR */
            c_out = (uint8_t)(v & 1u);
            r = (uint8_t)((v >> 1) | (c_in << 7));
            break;
        case 4: /* SLA */
            c_out = (uint8_t)(v >> 7);
            r = (uint8_t)(v << 1);
            break;
        case 5: /* SRA */
            c_out = (uint8_t)(v & 1u);
            r = (uint8_t)((v >> 1) | (v & 0x80u));
            break;
        case 6: /* SLL (undocumented: shift left, bit 0 = 1) */
            c_out = (uint8_t)(v >> 7);
            r = (uint8_t)((v << 1) | 1u);
            break;
        default: /* SRL */
            c_out = (uint8_t)(v & 1u);
            r = (uint8_t)(v >> 1);
            break;
    }
    z->f = (uint8_t)(g_szp[r] | c_out);
    return r;
}

static int exec_cb(jes68k_z80_t *z, int idx_mode) {
    uint16_t ea = 0u;
    uint8_t op;
    if (idx_mode != 0) {
        int8_t disp = (int8_t)fetch8(z);
        ea = (uint16_t)(get_hl_idx(z, idx_mode) + (uint16_t)(int16_t)disp);
        op = fetch8(z);
    } else {
        inc_r(z);
        op = fetch8(z);
    }

    int group = (op >> 6) & 3;
    int y     = (op >> 3) & 7;
    int r     = op & 7;
    bool is_mem = (idx_mode != 0) || (r == 6);
    if (idx_mode == 0 && r == 6) ea = get_hl(z);

    uint8_t val = is_mem ? rd8(z, ea) : get_r8_raw(z, r, 0);

    if (group == 0) {
        uint8_t res = cb_rot_shift(z, y, val);
        if (is_mem) wr8(z, ea, res);
        if (r != 6) set_r8_raw(z, r, 0, res);
        return (idx_mode != 0) ? 23 : (r == 6 ? 15 : 8);
    } else if (group == 1) {
        /* BIT y, val */
        uint8_t bit = (uint8_t)(val & (1u << y));
        uint8_t f = (uint8_t)((z->f & FLAG_C) | FLAG_H);
        if (bit == 0u) f |= (FLAG_Z | FLAG_P);
        if (y == 7 && bit != 0u) f |= FLAG_S;
        if (!is_mem) f |= (uint8_t)(val & (FLAG_Y | FLAG_X));
        else f |= (uint8_t)((ea >> 8) & (FLAG_Y | FLAG_X));
        z->f = f;
        return (idx_mode != 0) ? 20 : (r == 6 ? 12 : 8);
    } else if (group == 2) {
        /* RES y, val */
        uint8_t res = (uint8_t)(val & ~(1u << y));
        if (is_mem) wr8(z, ea, res);
        if (r != 6) set_r8_raw(z, r, 0, res);
        return (idx_mode != 0) ? 23 : (r == 6 ? 15 : 8);
    } else {
        /* SET y, val */
        uint8_t res = (uint8_t)(val | (1u << y));
        if (is_mem) wr8(z, ea, res);
        if (r != 6) set_r8_raw(z, r, 0, res);
        return (idx_mode != 0) ? 23 : (r == 6 ? 15 : 8);
    }
}

static int exec_ed(jes68k_z80_t *z) {
    inc_r(z);
    uint8_t op = fetch8(z);

    if ((op & 0xC0u) == 0x40u) {
        int y = (op >> 3) & 7;
        int z3 = op & 7;
        int p = (op >> 4) & 3;
        int q = (op >> 3) & 1;
        switch (z3) {
            case 0: { /* IN r,(C) */
                uint16_t port = get_bc(z);
                uint8_t v = z->io_read ? z->io_read(z->ctx, port) : 0xFFu;
                if (y != 6) set_r8_raw(z, y, 0, v);
                z->f = (uint8_t)((z->f & FLAG_C) | g_szp[v]);
                return 12;
            }
            case 1: { /* OUT (C),r */
                uint16_t port = get_bc(z);
                uint8_t v = (y == 6) ? 0u : get_r8_raw(z, y, 0);
                if (z->io_write) z->io_write(z->ctx, port, v);
                return 12;
            }
            case 2: { /* SBC/ADC HL,rp */
                uint16_t hl = get_hl(z);
                uint16_t rr = get_rp(z, p, 0);
                set_hl(z, q ? alu_adc16(z, hl, rr) : alu_sbc16(z, hl, rr));
                return 15;
            }
            case 3: { /* LD (nn),rp / LD rp,(nn) */
                uint16_t nn = fetch16(z);
                if (q == 0) wr16(z, nn, get_rp(z, p, 0));
                else set_rp(z, p, 0, rd16(z, nn));
                return 20;
            }
            case 4: { /* NEG */
                uint8_t old_a = z->a;
                z->a = 0u;
                alu_sub8(z, old_a, 0u, true);
                return 8;
            }
            case 5: { /* RETN / RETI */
                z->iff1 = z->iff2;
                z->pc = pop16(z);
                return 14;
            }
            case 6: { /* IM 0/1/2 */
                static const uint8_t im_map[8] = { 0, 0, 1, 2, 0, 0, 1, 2 };
                z->im = im_map[y];
                return 8;
            }
            default: { /* LD I/R,A / LD A,I/R / RRD / RLD */
                switch (y) {
                    case 0: z->i = z->a; return 9;
                    case 1: z->r = z->a; return 9;
                    case 2:
                        z->a = z->i;
                        z->f = (uint8_t)((z->f & FLAG_C) | (z->a & (FLAG_S | FLAG_Y | FLAG_X)) |
                                         (z->a == 0u ? FLAG_Z : 0u) | (z->iff2 ? FLAG_P : 0u));
                        return 9;
                    case 3:
                        z->a = z->r;
                        z->f = (uint8_t)((z->f & FLAG_C) | (z->a & (FLAG_S | FLAG_Y | FLAG_X)) |
                                         (z->a == 0u ? FLAG_Z : 0u) | (z->iff2 ? FLAG_P : 0u));
                        return 9;
                    case 4: { /* RRD */
                        uint16_t hl = get_hl(z);
                        uint8_t m = rd8(z, hl);
                        uint8_t lo = z->a & 0x0Fu;
                        z->a = (uint8_t)((z->a & 0xF0u) | (m & 0x0Fu));
                        wr8(z, hl, (uint8_t)((m >> 4) | (lo << 4)));
                        z->f = (uint8_t)((z->f & FLAG_C) | g_szp[z->a]);
                        return 18;
                    }
                    case 5: { /* RLD */
                        uint16_t hl = get_hl(z);
                        uint8_t m = rd8(z, hl);
                        uint8_t lo = z->a & 0x0Fu;
                        z->a = (uint8_t)((z->a & 0xF0u) | (m >> 4));
                        wr8(z, hl, (uint8_t)((m << 4) | lo));
                        z->f = (uint8_t)((z->f & FLAG_C) | g_szp[z->a]);
                        return 18;
                    }
                    default: return 8;
                }
            }
        }
    }

    /* Block transfer / search / IO instructions (0xA0..0xBB) */
    switch (op) {
        case 0xA0u: case 0xA8u: case 0xB0u: case 0xB8u: { /* LDI, LDD, LDIR, LDDR */
            bool dec = (op & 0x08u) != 0u;
            bool rep = (op & 0x10u) != 0u;
            uint16_t hl = get_hl(z), de = get_de(z), bc = get_bc(z);
            uint8_t v = rd8(z, hl);
            wr8(z, de, v);
            hl = (uint16_t)(hl + (dec ? -1 : 1));
            de = (uint16_t)(de + (dec ? -1 : 1));
            bc = (uint16_t)(bc - 1u);
            set_hl(z, hl); set_de(z, de); set_bc(z, bc);
            uint8_t n = (uint8_t)(z->a + v);
            z->f = (uint8_t)((z->f & (FLAG_S | FLAG_Z | FLAG_C)) |
                             (n & FLAG_X) | ((n & 0x02u) ? FLAG_Y : 0u) |
                             (bc != 0u ? FLAG_P : 0u));
            if (rep && bc != 0u) {
                z->pc = (uint16_t)(z->pc - 2u);
                return 21;
            }
            return 16;
        }
        case 0xA1u: case 0xA9u: case 0xB1u: case 0xB9u: { /* CPI, CPD, CPIR, CPDR */
            bool dec = (op & 0x08u) != 0u;
            bool rep = (op & 0x10u) != 0u;
            uint16_t hl = get_hl(z), bc = get_bc(z);
            uint8_t v = rd8(z, hl);
            uint8_t old_c = z->f & FLAG_C;
            int diff = (int)z->a - (int)v;
            uint8_t r8 = (uint8_t)(diff & 0xFF);
            bool h = (((int)z->a ^ (int)v ^ diff) & 0x10) != 0;
            hl = (uint16_t)(hl + (dec ? -1 : 1));
            bc = (uint16_t)(bc - 1u);
            set_hl(z, hl); set_bc(z, bc);
            uint8_t n = (uint8_t)(r8 - (h ? 1u : 0u));
            z->f = (uint8_t)(old_c | FLAG_N | (r8 & FLAG_S) |
                             (r8 == 0u ? FLAG_Z : 0u) | (h ? FLAG_H : 0u) |
                             (n & FLAG_X) | ((n & 0x02u) ? FLAG_Y : 0u) |
                             (bc != 0u ? FLAG_P : 0u));
            if (rep && bc != 0u && r8 != 0u) {
                z->pc = (uint16_t)(z->pc - 2u);
                return 21;
            }
            return 16;
        }
        case 0xA2u: case 0xAAu: case 0xB2u: case 0xBAu: { /* INI, IND, INIR, INDR */
            bool dec = (op & 0x08u) != 0u;
            bool rep = (op & 0x10u) != 0u;
            uint8_t v = z->io_read ? z->io_read(z->ctx, get_bc(z)) : 0xFFu;
            uint16_t hl = get_hl(z);
            wr8(z, hl, v);
            set_hl(z, (uint16_t)(hl + (dec ? -1 : 1)));
            z->b = (uint8_t)(z->b - 1u);
            z->f = (uint8_t)((z->b == 0u ? FLAG_Z : 0u) | FLAG_N);
            if (rep && z->b != 0u) { z->pc = (uint16_t)(z->pc - 2u); return 21; }
            return 16;
        }
        case 0xA3u: case 0xABu: case 0xB3u: case 0xBBu: { /* OUTI, OUTD, OTIR, OTDR */
            bool dec = (op & 0x08u) != 0u;
            bool rep = (op & 0x10u) != 0u;
            uint16_t hl = get_hl(z);
            uint8_t v = rd8(z, hl);
            z->b = (uint8_t)(z->b - 1u);
            if (z->io_write) z->io_write(z->ctx, get_bc(z), v);
            set_hl(z, (uint16_t)(hl + (dec ? -1 : 1)));
            z->f = (uint8_t)((z->b == 0u ? FLAG_Z : 0u) | FLAG_N);
            if (rep && z->b != 0u) { z->pc = (uint16_t)(z->pc - 2u); return 21; }
            return 16;
        }
        default:
            return 8;
    }
}

static int exec_main(jes68k_z80_t *z, int idx_mode) {
    uint8_t op = fetch8(z);
    inc_r(z);

    /* Handle chained DD/FD prefixes cleanly without recursing indefinitely */
    int extra = 0;
    while (op == 0xDDu || op == 0xFDu) {
        idx_mode = (op == 0xDDu) ? 1 : 2;
        extra += 4;
        op = fetch8(z);
        inc_r(z);
    }

    int x  = (op >> 6) & 3;
    int y  = (op >> 3) & 7;
    int z3 = op & 7;
    int p  = (op >> 4) & 3;
    int q  = (op >> 3) & 1;

    if (x == 0) {
        switch (z3) {
            case 0:
                switch (y) {
                    case 0: return 4 + extra; /* NOP */
                    case 1: { /* EX AF, AF' */
                        uint8_t ta = z->a, tf = z->f;
                        z->a = z->a2; z->f = z->f2;
                        z->a2 = ta;   z->f2 = tf;
                        return 4 + extra;
                    }
                    case 2: { /* DJNZ d */
                        int8_t d = (int8_t)fetch8(z);
                        z->b = (uint8_t)(z->b - 1u);
                        if (z->b != 0u) { z->pc = (uint16_t)(z->pc + (uint16_t)(int16_t)d); return 13 + extra; }
                        return 8 + extra;
                    }
                    case 3: { /* JR d */
                        int8_t d = (int8_t)fetch8(z);
                        z->pc = (uint16_t)(z->pc + (uint16_t)(int16_t)d);
                        return 12 + extra;
                    }
                    default: { /* JR cc, d */
                        int8_t d = (int8_t)fetch8(z);
                        if (cond_met(z, y - 4)) { z->pc = (uint16_t)(z->pc + (uint16_t)(int16_t)d); return 12 + extra; }
                        return 7 + extra;
                    }
                }
            case 1:
                if (q == 0) { /* LD rp, nn */
                    set_rp(z, p, idx_mode, fetch16(z));
                    return 10 + extra;
                } else { /* ADD HL/IX/IY, rp */
                    uint16_t a = get_hl_idx(z, idx_mode);
                    uint16_t b = get_rp(z, p, idx_mode);
                    set_hl_idx(z, idx_mode, alu_add16(z, a, b));
                    return 11 + extra;
                }
            case 2:
                switch (y) {
                    case 0: wr8(z, get_bc(z), z->a); return 7 + extra;
                    case 1: z->a = rd8(z, get_bc(z)); return 7 + extra;
                    case 2: wr8(z, get_de(z), z->a); return 7 + extra;
                    case 3: z->a = rd8(z, get_de(z)); return 7 + extra;
                    case 4: { uint16_t nn = fetch16(z); wr16(z, nn, get_hl_idx(z, idx_mode)); return 16 + extra; }
                    case 5: { uint16_t nn = fetch16(z); set_hl_idx(z, idx_mode, rd16(z, nn)); return 16 + extra; }
                    case 6: { uint16_t nn = fetch16(z); wr8(z, nn, z->a); return 13 + extra; }
                    default: { uint16_t nn = fetch16(z); z->a = rd8(z, nn); return 13 + extra; }
                }
            case 3:
                if (q == 0) set_rp(z, p, idx_mode, (uint16_t)(get_rp(z, p, idx_mode) + 1u));
                else        set_rp(z, p, idx_mode, (uint16_t)(get_rp(z, p, idx_mode) - 1u));
                return 6 + extra;
            case 4: /* INC r */
                if (y == 6) {
                    uint16_t ea = (idx_mode != 0) ? (uint16_t)(get_hl_idx(z, idx_mode) + (uint16_t)(int16_t)(int8_t)fetch8(z)) : get_hl(z);
                    wr8(z, ea, alu_inc8(z, rd8(z, ea)));
                    return (idx_mode != 0 ? 19 : 11) + extra;
                }
                set_r8_raw(z, y, idx_mode, alu_inc8(z, get_r8_raw(z, y, idx_mode)));
                return 4 + extra;
            case 5: /* DEC r */
                if (y == 6) {
                    uint16_t ea = (idx_mode != 0) ? (uint16_t)(get_hl_idx(z, idx_mode) + (uint16_t)(int16_t)(int8_t)fetch8(z)) : get_hl(z);
                    wr8(z, ea, alu_dec8(z, rd8(z, ea)));
                    return (idx_mode != 0 ? 19 : 11) + extra;
                }
                set_r8_raw(z, y, idx_mode, alu_dec8(z, get_r8_raw(z, y, idx_mode)));
                return 4 + extra;
            case 6: /* LD r, n */
                if (y == 6) {
                    uint16_t ea = (idx_mode != 0) ? (uint16_t)(get_hl_idx(z, idx_mode) + (uint16_t)(int16_t)(int8_t)fetch8(z)) : get_hl(z);
                    wr8(z, ea, fetch8(z));
                    return (idx_mode != 0 ? 15 : 10) + extra;
                }
                set_r8_raw(z, y, idx_mode, fetch8(z));
                return 7 + extra;
            default: /* RLCA, RRCA, RLA, RRA, DAA, CPL, SCF, CCF */
                switch (y) {
                    case 0: { /* RLCA */
                        uint8_t c = z->a >> 7;
                        z->a = (uint8_t)((z->a << 1) | c);
                        z->f = (uint8_t)((z->f & (FLAG_S | FLAG_Z | FLAG_P)) | (z->a & (FLAG_Y | FLAG_X)) | c);
                        return 4 + extra;
                    }
                    case 1: { /* RRCA */
                        uint8_t c = z->a & 1u;
                        z->a = (uint8_t)((z->a >> 1) | (c << 7));
                        z->f = (uint8_t)((z->f & (FLAG_S | FLAG_Z | FLAG_P)) | (z->a & (FLAG_Y | FLAG_X)) | c);
                        return 4 + extra;
                    }
                    case 2: { /* RLA */
                        uint8_t c = z->a >> 7;
                        z->a = (uint8_t)((z->a << 1) | (z->f & FLAG_C));
                        z->f = (uint8_t)((z->f & (FLAG_S | FLAG_Z | FLAG_P)) | (z->a & (FLAG_Y | FLAG_X)) | c);
                        return 4 + extra;
                    }
                    case 3: { /* RRA */
                        uint8_t c = z->a & 1u;
                        z->a = (uint8_t)((z->a >> 1) | ((z->f & FLAG_C) << 7));
                        z->f = (uint8_t)((z->f & (FLAG_S | FLAG_Z | FLAG_P)) | (z->a & (FLAG_Y | FLAG_X)) | c);
                        return 4 + extra;
                    }
                    case 4: alu_daa(z); return 4 + extra;
                    case 5: /* CPL */
                        z->a = (uint8_t)~z->a;
                        z->f = (uint8_t)((z->f & (FLAG_S | FLAG_Z | FLAG_P | FLAG_C)) | FLAG_H | FLAG_N | (z->a & (FLAG_Y | FLAG_X)));
                        return 4 + extra;
                    case 6: /* SCF */
                        z->f = (uint8_t)((z->f & (FLAG_S | FLAG_Z | FLAG_P)) | (z->a & (FLAG_Y | FLAG_X)) | FLAG_C);
                        return 4 + extra;
                    default: { /* CCF */
                        uint8_t old_c = z->f & FLAG_C;
                        z->f = (uint8_t)((z->f & (FLAG_S | FLAG_Z | FLAG_P)) | (z->a & (FLAG_Y | FLAG_X)) |
                                         (old_c ? FLAG_H : FLAG_C));
                        return 4 + extra;
                    }
                }
        }
    }

    if (x == 1) {
        if (op == 0x76u) {
            z->halted = true;
            return 4 + extra;
        }
        /* LD r[y], r[z3] — if either operand is (IX+d)/(IY+d), the other uses real H/L! */
        if (y == 6) {
            uint16_t ea = (idx_mode != 0) ? (uint16_t)(get_hl_idx(z, idx_mode) + (uint16_t)(int16_t)(int8_t)fetch8(z)) : get_hl(z);
            wr8(z, ea, get_r8_raw(z, z3, 0));
            return (idx_mode != 0 ? 15 : 7) + extra;
        }
        if (z3 == 6) {
            uint16_t ea = (idx_mode != 0) ? (uint16_t)(get_hl_idx(z, idx_mode) + (uint16_t)(int16_t)(int8_t)fetch8(z)) : get_hl(z);
            set_r8_raw(z, y, 0, rd8(z, ea));
            return (idx_mode != 0 ? 15 : 7) + extra;
        }
        set_r8_raw(z, y, idx_mode, get_r8_raw(z, z3, idx_mode));
        return 4 + extra;
    }

    if (x == 2) {
        /* ALU A, r[z3] */
        uint8_t v;
        int cyc = 4;
        if (z3 == 6) {
            uint16_t ea = (idx_mode != 0) ? (uint16_t)(get_hl_idx(z, idx_mode) + (uint16_t)(int16_t)(int8_t)fetch8(z)) : get_hl(z);
            v = rd8(z, ea);
            cyc = (idx_mode != 0) ? 15 : 7;
        } else {
            v = get_r8_raw(z, z3, idx_mode);
        }
        alu_op8(z, y, v);
        return cyc + extra;
    }

    /* x == 3 */
    switch (z3) {
        case 0: /* RET cc */
            if (cond_met(z, y)) { z->pc = pop16(z); return 11 + extra; }
            return 5 + extra;
        case 1:
            if (q == 0) { set_rp2(z, p, idx_mode, pop16(z)); return 10 + extra; }
            switch (p) {
                case 0: z->pc = pop16(z); return 10 + extra; /* RET */
                case 1: { /* EXX */
                    uint8_t t;
                    t = z->b; z->b = z->b2; z->b2 = t;
                    t = z->c; z->c = z->c2; z->c2 = t;
                    t = z->d; z->d = z->d2; z->d2 = t;
                    t = z->e; z->e = z->e2; z->e2 = t;
                    t = z->h; z->h = z->h2; z->h2 = t;
                    t = z->l; z->l = z->l2; z->l2 = t;
                    return 4 + extra;
                }
                case 2: z->pc = get_hl_idx(z, idx_mode); return 4 + extra; /* JP (HL/IX/IY) */
                default: z->sp = get_hl_idx(z, idx_mode); return 6 + extra; /* LD SP, HL/IX/IY */
            }
        case 2: { /* JP cc, nn */
            uint16_t nn = fetch16(z);
            if (cond_met(z, y)) z->pc = nn;
            return 10 + extra;
        }
        case 3:
            switch (y) {
                case 0: z->pc = fetch16(z); return 10 + extra; /* JP nn */
                case 1: return exec_cb(z, idx_mode) + extra;   /* CB prefix */
                case 2: { /* OUT (n), A */
                    uint8_t n = fetch8(z);
                    if (z->io_write) z->io_write(z->ctx, (uint16_t)(((uint16_t)z->a << 8) | n), z->a);
                    return 11 + extra;
                }
                case 3: { /* IN A, (n) */
                    uint8_t n = fetch8(z);
                    z->a = z->io_read ? z->io_read(z->ctx, (uint16_t)(((uint16_t)z->a << 8) | n)) : 0xFFu;
                    return 11 + extra;
                }
                case 4: { /* EX (SP), HL/IX/IY */
                    uint16_t top = rd16(z, z->sp);
                    wr16(z, z->sp, get_hl_idx(z, idx_mode));
                    set_hl_idx(z, idx_mode, top);
                    return 19 + extra;
                }
                case 5: { /* EX DE, HL (never affected by DD/FD) */
                    uint16_t de = get_de(z);
                    set_de(z, get_hl(z));
                    set_hl(z, de);
                    return 4 + extra;
                }
                case 6: z->iff1 = false; z->iff2 = false; return 4 + extra; /* DI */
                default: z->iff1 = true; z->iff2 = true; z->ei_delay = true; return 4 + extra; /* EI */
            }
        case 4: { /* CALL cc, nn */
            uint16_t nn = fetch16(z);
            if (cond_met(z, y)) { push16(z, z->pc); z->pc = nn; return 17 + extra; }
            return 10 + extra;
        }
        case 5:
            if (q == 0) { push16(z, get_rp2(z, p, idx_mode)); return 11 + extra; }
            if (p == 0) { uint16_t nn = fetch16(z); push16(z, z->pc); z->pc = nn; return 17 + extra; } /* CALL nn */
            if (p == 2) return exec_ed(z) + extra; /* ED prefix (ignores DD/FD) */
            return 4 + extra;
        case 6: /* ALU A, n */
            alu_op8(z, y, fetch8(z));
            return 7 + extra;
        default: /* RST y*8 */
            push16(z, z->pc);
            z->pc = (uint16_t)(y * 8);
            return 11 + extra;
    }
}

void jes68k_z80_init(
    jes68k_z80_t *z,
    void *ctx,
    jes68k_z80_read_fn mem_read,
    jes68k_z80_write_fn mem_write,
    jes68k_z80_in_fn io_read,
    jes68k_z80_out_fn io_write
) {
    init_szp_table();
    memset(z, 0, sizeof(*z));
    z->ctx = ctx;
    z->mem_read = mem_read;
    z->mem_write = mem_write;
    z->io_read = io_read;
    z->io_write = io_write;
    jes68k_z80_reset(z);
}

void jes68k_z80_reset(jes68k_z80_t *z) {
    z->a = 0xFFu; z->f = 0xFFu;
    z->b = z->c = z->d = z->e = z->h = z->l = 0u;
    z->a2 = z->f2 = z->b2 = z->c2 = z->d2 = z->e2 = z->h2 = z->l2 = 0u;
    z->ix = z->iy = 0xFFFFu;
    z->sp = 0xFFFFu;
    z->pc = 0x0000u;
    z->i = 0u; z->r = 0u;
    z->im = 0u;
    z->iff1 = false; z->iff2 = false;
    z->ei_delay = false;
    z->halted = false;
    z->irq_line = false;
    z->nmi_pending = false;
}

void jes68k_z80_set_irq(jes68k_z80_t *z, bool level) {
    z->irq_line = level;
}

void jes68k_z80_pulse_nmi(jes68k_z80_t *z) {
    z->nmi_pending = true;
}

int jes68k_z80_step(jes68k_z80_t *z) {
    if (z->nmi_pending) {
        z->nmi_pending = false;
        z->halted = false;
        z->iff2 = z->iff1;
        z->iff1 = false;
        inc_r(z);
        push16(z, z->pc);
        z->pc = 0x0066u;
        z->total_cycles += 11u;
        return 11;
    }

    if (z->ei_delay) {
        z->ei_delay = false;
    } else if (z->irq_line && z->iff1) {
        z->halted = false;
        z->iff1 = false;
        z->iff2 = false;
        inc_r(z);
        push16(z, z->pc);
        if (z->im == 2u) {
            uint16_t vec = (uint16_t)(((uint16_t)z->i << 8) | 0xFFu);
            z->pc = rd16(z, vec);
            z->total_cycles += 19u;
            return 19;
        }
        z->pc = 0x0038u; /* IM 0 (0xFF = RST 38) & IM 1 */
        z->total_cycles += 13u;
        return 13;
    }

    if (z->halted) {
        inc_r(z);
        z->total_cycles += 4u;
        return 4;
    }

    int cyc = exec_main(z, 0);
    z->total_cycles += (uint64_t)cyc;
    return cyc;
}

int jes68k_z80_exec(jes68k_z80_t *z, int cycles) {
    int ran = 0;
    while (ran < cycles) {
        ran += jes68k_z80_step(z);
    }
    return ran;
}
