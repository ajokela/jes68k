/*
 * JES-68K — Sega Genesis / Mega Drive Hardware Core (MC68000 @ 7.67 MHz)
 * Implements:
 *   - 24-bit Genesis 68000 bus map (4-8 MB SSF2 ROM + 64 KB SRAM + 64 KB WRAM + 8 KB Z80 RAM)
 *   - Auto-detection & deinterleaving of .smd (Super Magic Drive) & raw .md/.bin/.gen carts
 *   - Sega 315-5313 VDP: H40 (320x224) & H32 (256x224), Plane A/B, Window, 80 Sprites,
 *     full/cell/line HScroll, full/column VScroll, 68k->VDP / Fill / Copy DMA, HInt & VInt
 *   - 3-Button & 6-Button Joypad TH toggle state machine ($A10003 / $A10005)
 *   - SN76489 PSG (3 square + 1 noise) & YM2612 (6-Ch 4-Op FM + Ch6 DAC) -> 44.1 kHz Stereo PCM
 *   - Built-in 100% original open-source native 68000 Sega Genesis interactive demo cartridge
 */
#include "jes68k_genesis.h"
#include "jes68k_font8x8.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ============================================================================
 * 1. SN76489 PSG Audio Core (3.579545 MHz / 32 = 111860.8 Hz tick rate)
 * ============================================================================ */
static const float k_psg_vol[16] = {
    1.0000f, 0.7943f, 0.6310f, 0.5012f, 0.3981f, 0.3162f, 0.2512f, 0.1995f,
    0.1585f, 0.1259f, 0.1000f, 0.0794f, 0.0631f, 0.0501f, 0.0398f, 0.0000f
};

static void psg_reset(jes68k_psg_t *p) {
    memset(p, 0, sizeof(*p));
    for (int i = 0; i < 4; i++) p->vol[i] = 15u; /* Muted */
    for (int i = 0; i < 3; i++) { p->tone_period[i] = 1u; p->tone_out[i] = 1; }
    p->noise_lfsr = 0x8000u;
}

void jes68k_psg_write(jes68k_psg_t *p, uint8_t val) {
    p->writes++;
    if (val & 0x80u) {
        uint8_t reg = (val >> 4) & 0x07u;
        p->latch_reg = reg;
        uint8_t ch = reg >> 1;
        if (reg & 1u) {
            p->vol[ch] = val & 0x0Fu;
        } else if (ch < 3u) {
            p->tone_period[ch] = (p->tone_period[ch] & 0x3F0u) | (val & 0x0Fu);
        } else {
            p->noise_ctrl = val & 0x07u;
            p->noise_lfsr = 0x8000u;
        }
    } else {
        uint8_t reg = p->latch_reg;
        uint8_t ch = reg >> 1;
        if (reg & 1u) {
            p->vol[ch] = val & 0x0Fu;
        } else if (ch < 3u) {
            p->tone_period[ch] = (p->tone_period[ch] & 0x00Fu) | ((uint16_t)(val & 0x3Fu) << 4);
        } else {
            p->noise_ctrl = val & 0x07u;
            p->noise_lfsr = 0x8000u;
        }
    }
}

static float psg_sample(jes68k_psg_t *p) {
    /* Advance PSG internal clock by (3579545 / 32) / 44100 = 2.536526 ticks per audio sample */
    p->clock_accum += (3579545.0 / 32.0) / (double)JES68K_AUDIO_RATE;
    int ticks = (int)p->clock_accum;
    p->clock_accum -= (double)ticks;

    for (int t = 0; t < ticks; t++) {
        for (int c = 0; c < 3; c++) {
            if (p->tone_cnt[c] > 0u) p->tone_cnt[c]--;
            if (p->tone_cnt[c] == 0u) {
                uint16_t per = p->tone_period[c];
                p->tone_cnt[c] = (per == 0u) ? 1u : per;
                if (per > 1u) p->tone_out[c] = (int8_t)-p->tone_out[c];
                else p->tone_out[c] = 1;
            }
        }
        if (p->noise_cnt > 0u) p->noise_cnt--;
        if (p->noise_cnt == 0u) {
            uint8_t r = p->noise_ctrl & 3u;
            uint16_t nper = (r == 0u) ? 0x10u : (r == 1u) ? 0x20u : (r == 2u) ? 0x40u : p->tone_period[2];
            p->noise_cnt = (nper == 0u) ? 1u : nper;
            uint16_t fb = (p->noise_ctrl & 4u)
                ? ((p->noise_lfsr & 1u) ^ ((p->noise_lfsr >> 3) & 1u))
                : (p->noise_lfsr & 1u);
            p->noise_lfsr = (uint16_t)((p->noise_lfsr >> 1) | (fb << 15));
        }
    }

    float mix = 0.0f;
    /* Authentic Model 1 Genesis balance: PSG sits ~6-8 dB below YM2612 FM carriers */
    for (int c = 0; c < 3; c++) {
        mix += (float)p->tone_out[c] * k_psg_vol[p->vol[c]] * 0.068f;
    }
    mix += ((p->noise_lfsr & 1u) ? 1.0f : -1.0f) * k_psg_vol[p->vol[3]] * 0.068f;
    return mix;
}

/* ============================================================================
 * 2. Yamaha YM2612 (OPN2) 6-Channel 4-Op Logarithmic FM Synth + Ch6 PCM DAC
 * ============================================================================ */
static void ym_reset(jes68k_ym2612_t *y) {
    memset(y, 0, sizeof(*y));
    y->dac_sample = 0x80u;
    for (int c = 0; c < 6; c++) {
        y->ch[c].pan = 0xC0u; /* Both L + R enabled by default */
        for (int o = 0; o < 4; o++) {
            y->ch[c].op[o].tl = 127u; /* Silent */
            y->ch[c].op[o].att = 1023.0;
            y->ch[c].op[o].env_state = 0u;
            y->ch[c].op[o].key_on = false;
        }
    }
}

/* Map YM2612 register slot offset (0->Op1/S1, 1->Op3/S3, 2->Op2/S2, 3->Op4/S4) */
static const uint8_t k_ym_slot_map[4] = { 0, 2, 1, 3 };

/* Yamaha OPN2 Detune (DT1) lookup table (phase-step offsets by keycode 0..31) */
static const uint8_t k_ym_dt_tab[4][32] = {
    { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 },
    { 0,0,0,0,1,1,1,1,1,1,1,1,2,2,2,2,2,3,3,3,4,4,4,5,5,6,6,7,8,8,8,8 },
    { 1,1,1,1,2,2,2,2,2,3,3,3,4,4,4,5,5,6,6,7,8,8,9,10,11,12,13,14,16,16,16,16 },
    { 2,2,2,2,2,3,3,3,4,4,4,5,5,6,6,7,8,8,9,10,11,12,13,14,16,17,19,20,22,22,22,22 },
};

/* Average hardware EG attenuation step per 44.1 kHz sample for effective rate 0..63 */
static double ym_eg_inc_per_sample(int rate) {
    if (rate <= 1) return 0.0;
    if (rate >= 63) return 1023.0;
    /* Hardware EG ticks at 53267.04 / 3 = 17755.68 Hz -> 0.402623 EG ticks per 44.1 kHz sample.
     * At rate = 48 (4*12), shift = 0 and step = 1.0/tick -> 0.402623 att-units/sample.
     * Each +4 rate doubles speed; sub-steps 0..3 interpolate 1.0, 1.125, 1.25, 1.5 */
    static const double k_frac[4] = { 1.0, 1.125, 1.25, 1.5 };
    int shift = 11 - (rate >> 2);
    double step_per_eg;
    if (shift >= 0) {
        step_per_eg = k_frac[rate & 3] / (double)(1 << shift);
    } else {
        /* Rates 48..63 advance 2..8 units per EG tick */
        static const double k_hi[16] = {
            1.0, 1.25, 1.5, 1.75,
            2.0, 2.5,  3.0, 3.5,
            4.0, 5.0,  6.0, 7.0,
            8.0, 8.0,  8.0, 8.0
        };
        step_per_eg = k_hi[rate - 48];
    }
    return step_per_eg * (53267.04 / (3.0 * (double)JES68K_AUDIO_RATE));
}

void jes68k_ym2612_write(jes68k_ym2612_t *y, uint32_t port, uint8_t val) {
    port &= 3u;
    if ((port & 1u) == 0u) {
        y->addr_latch[port >> 1] = val;
        return;
    }
    y->writes++;
    uint8_t bank = (uint8_t)(port >> 1);
    uint8_t reg  = y->addr_latch[bank];

    if (bank == 0u && reg < 0x30u) {
        switch (reg) {
            case 0x24u: y->timer_a_hi = val; break;
            case 0x25u: y->timer_a_lo = val; break;
            case 0x26u: y->timer_b    = val; break;
            case 0x27u: {
                uint8_t prev = y->timer_ctrl;
                y->timer_ctrl = val;
                if (val & 0x10u) y->status &= (uint8_t)~0x01u; /* Reset Timer A flag */
                if (val & 0x20u) y->status &= (uint8_t)~0x02u; /* Reset Timer B flag */
                if ((val & 0x01u) && !(prev & 0x01u)) {
                    uint32_t ta = ((uint32_t)y->timer_a_hi << 2) | (y->timer_a_lo & 3u);
                    y->timer_a_cnt = 18.77 * (double)(1024u - ta);
                }
                if ((val & 0x02u) && !(prev & 0x02u)) {
                    y->timer_b_cnt = 300.3 * (double)(256u - y->timer_b);
                }
                break;
            }
            case 0x28u: { /* Key On / Off (strict edge-triggered per operator!) */
                uint8_t ch_bits = val & 7u;
                uint8_t ch_idx = (ch_bits >= 4u) ? (uint8_t)((ch_bits & 3u) + 3u) : ch_bits;
                if (ch_idx < 6u) {
                    uint8_t mask = val >> 4;
                    for (int s = 0; s < 4; s++) {
                        jes68k_ym_op_t *op = &y->ch[ch_idx].op[s];
                        bool want_on = (mask & (1u << s)) != 0u;
                        if (want_on && !op->key_on) {
                            op->key_on = true;
                            op->phase = 0.0;
                            op->last_out = 0.0;
                            op->prev_out = 0.0;
                            uint8_t ar = op->ks_ar & 0x1Fu;
                            if (ar >= 31u) {
                                op->att = 0.0;
                                op->env_state = 2u; /* Instant attack -> DECAY */
                            } else if (ar > 0u) {
                                op->env_state = 1u; /* ATTACK */
                            }
                        } else if (!want_on && op->key_on) {
                            op->key_on = false;
                            if (op->env_state != 0u) op->env_state = 4u; /* RELEASE */
                        }
                    }
                }
                break;
            }
            case 0x2Au: y->dac_sample = val; break;
            case 0x2Bu: y->dac_enable = (val & 0x80u) != 0u; break;
            default: break;
        }
        return;
    }

    /* Ch3 Special Mode per-operator frequency registers ($A8..$AE on bank 0) */
    if (bank == 0u && reg >= 0xA8u && reg <= 0xAEu) {
        /* Hardware slot mapping: A8/AC=Op3(2), A9/AD=Op1(0), AA/AE=Op2(1) */
        static const int k_ch3_map[3] = { 2, 0, 1 };
        uint8_t idx = reg & 3u;
        if (idx < 3u) {
            int oi = k_ch3_map[idx];
            jes68k_ym_ch_t *ch3 = &y->ch[2];
            if (reg >= 0xACu) {
                ch3->op_fnum_hi[oi] = val;
            } else {
                ch3->op_fnum[oi]  = (uint16_t)((((uint16_t)(ch3->op_fnum_hi[oi] & 7u)) << 8) | val);
                ch3->op_block[oi] = (ch3->op_fnum_hi[oi] >> 3) & 7u;
            }
        }
        return;
    }

    uint8_t ch_lo = reg & 3u;
    if (ch_lo == 3u) return;
    uint8_t ch_idx = (uint8_t)(bank * 3u + ch_lo);
    jes68k_ym_ch_t *ch = &y->ch[ch_idx];

    if (reg >= 0x30u && reg < 0xA0u) {
        uint8_t op_idx = k_ym_slot_map[(reg >> 2) & 3u];
        jes68k_ym_op_t *op = &ch->op[op_idx];
        switch (reg & 0xF0u) {
            case 0x30u: op->dt_mul = val; break;
            case 0x40u: op->tl     = val & 0x7Fu; break;
            case 0x50u: op->ks_ar  = val; break;
            case 0x60u: op->am_d1r = val; break;
            case 0x70u: op->d2r    = val; break;
            case 0x80u: op->d1l_rr = val; break;
            case 0x90u: op->ssg_eg = val; break;
            default: break;
        }
    } else if (reg >= 0xA0u && reg <= 0xB6u) {
        switch (reg & 0xFCu) {
            case 0xA0u:
                ch->fnum  = (uint16_t)((((uint16_t)(ch->fnum_hi_latch & 7u)) << 8) | val);
                ch->block = (ch->fnum_hi_latch >> 3) & 7u;
                ch->op_fnum[3]  = ch->fnum;
                ch->op_block[3] = ch->block;
                break;
            case 0xA4u:
                ch->fnum_hi_latch = val;
                break;
            case 0xB0u:
                ch->fb_alg = val & 0x3Fu;
                break;
            case 0xB4u:
                ch->pan = val;
                break;
            default: break;
        }
    }
}

static double ym_op_step(jes68k_ym_op_t *op, uint16_t fnum, uint8_t block, double mod_rad) {
    if (op->env_state == 0u) return 0.0;

    /* Yamaha OPN2 Key Code (0..31) & Key Scale Rate */
    uint8_t kc = (uint8_t)((block << 2) | ((fnum >> 9) & 3u));
    uint8_t ksr = (uint8_t)(kc >> (3u - ((op->ks_ar >> 6) & 3u)));

    uint8_t ar  = op->ks_ar & 0x1Fu;
    uint8_t d1r = op->am_d1r & 0x1Fu;
    uint8_t d2r = op->d2r & 0x1Fu;
    uint8_t rr  = op->d1l_rr & 0x0Fu;
    uint8_t sl  = (op->d1l_rr >> 4) & 0x0Fu;
    double  sl_att = (sl == 15u) ? 1023.0 : (double)sl * 32.0;

    switch (op->env_state) {
        case 1u: { /* ATTACK: exponential decay of attenuation toward 0.0 dB */
            if (ar == 0u) break;
            int rate = (int)(ar * 2u + ksr);
            if (rate >= 62) {
                op->att = 0.0;
                op->env_state = 2u;
            } else {
                double inc = ym_eg_inc_per_sample(rate);
                op->att -= ((op->att + 16.0) * inc) / 16.0;
                if (op->att <= 0.0) {
                    op->att = 0.0;
                    op->env_state = (sl == 0u) ? 3u : 2u;
                }
            }
            break;
        }
        case 2u: { /* DECAY 1: linear attenuation rise in dB -> sustain level */
            if (d1r > 0u) {
                int rate = (int)(d1r * 2u + ksr);
                if (rate > 63) rate = 63;
                op->att += ym_eg_inc_per_sample(rate);
            }
            if (op->att >= sl_att) {
                op->att = sl_att;
                op->env_state = 3u;
            }
            if (op->att >= 1023.0) { op->att = 1023.0; op->env_state = 0u; }
            break;
        }
        case 3u: { /* SUSTAIN (DECAY 2) */
            if (d2r > 0u) {
                int rate = (int)(d2r * 2u + ksr);
                if (rate > 63) rate = 63;
                op->att += ym_eg_inc_per_sample(rate);
                if (op->att >= 1023.0) { op->att = 1023.0; op->env_state = 0u; }
            }
            break;
        }
        case 4u: { /* RELEASE */
            int rate = (int)(rr * 4u + 2u + ksr);
            if (rate > 63) rate = 63;
            op->att += ym_eg_inc_per_sample(rate);
            if (op->att >= 1023.0) { op->att = 1023.0; op->env_state = 0u; }
            break;
        }
        default: break;
    }

    /* Phase increment with exact OPN2 DT1 detune & MUL multiplier */
    uint8_t dt_raw = (op->dt_mul >> 4) & 7u;
    int32_t dt_delta = (int32_t)k_ym_dt_tab[dt_raw & 3u][kc];
    if (dt_raw & 4u) dt_delta = -dt_delta;

    /* 20-bit hardware phase increment per 53267.04 Hz YM sample -> scaled to 44100 Hz */
    int32_t base_inc = ((int32_t)fnum << block) >> 1;
    base_inc += dt_delta;
    if (base_inc < 0) base_inc = 0;
    uint8_t mul_raw = op->dt_mul & 0x0Fu;
    double mul = (mul_raw == 0u) ? 0.5 : (double)mul_raw;
    double dphase = ((double)base_inc * mul) * (2.0 * M_PI * 53267.04 / (1048576.0 * (double)JES68K_AUDIO_RATE));
    op->phase += dphase;
    if (op->phase >= 2.0 * M_PI) op->phase -= 2.0 * M_PI * floor(op->phase / (2.0 * M_PI));

    /* Total attenuation = EG (0..1023) + TL*8 (0..1016), 64 units = 6 dB (factor of 2) */
    double total_att = op->att + (double)op->tl * 8.0;
    double gain = (total_att >= 960.0) ? 0.0 : pow(2.0, -total_att / 64.0);
    double out = sin(op->phase + mod_rad) * gain;
    op->prev_out = op->last_out;
    op->last_out = out;
    return out;
}

static void ym_sample(jes68k_ym2612_t *y, float *out_l, float *out_r) {
    float l = 0.0f, r = 0.0f;
    bool ch3_special = (y->timer_ctrl & 0xC0u) != 0u;
    /* Hardware YM2612 modulation index: full-scale modulator (1.0) shifts carrier by 4*PI radians! */
    const double MOD = 4.0 * M_PI;

    for (int c = 0; c < 6; c++) {
        jes68k_ym_ch_t *ch = &y->ch[c];
        float ch_out = 0.0f;
        if (c == 5 && y->dac_enable) {
            ch_out = ((float)y->dac_sample - 128.0f) / 128.0f * 0.42f;
        } else {
            bool any_active = (ch->op[0].env_state | ch->op[1].env_state |
                               ch->op[2].env_state | ch->op[3].env_state) != 0u;
            if (any_active) {
                uint16_t fn0 = (c == 2 && ch3_special) ? ch->op_fnum[0]  : ch->fnum;
                uint8_t  bl0 = (c == 2 && ch3_special) ? ch->op_block[0] : ch->block;
                uint16_t fn1 = (c == 2 && ch3_special) ? ch->op_fnum[1]  : ch->fnum;
                uint8_t  bl1 = (c == 2 && ch3_special) ? ch->op_block[1] : ch->block;
                uint16_t fn2 = (c == 2 && ch3_special) ? ch->op_fnum[2]  : ch->fnum;
                uint8_t  bl2 = (c == 2 && ch3_special) ? ch->op_block[2] : ch->block;
                uint16_t fn3 = ch->fnum;
                uint8_t  bl3 = ch->block;

                uint8_t fb = (ch->fb_alg >> 3) & 7u;
                double fb_mod = (fb == 0u) ? 0.0
                    : (ch->op[0].last_out + ch->op[0].prev_out) * (M_PI / (double)(1u << (7u - fb)));
                double s1 = ym_op_step(&ch->op[0], fn0, bl0, fb_mod);
                double s2, s3, s4, mix = 0.0;
                switch (ch->fb_alg & 7u) {
                    case 0u: s2 = ym_op_step(&ch->op[1], fn1, bl1, s1 * MOD);
                             s3 = ym_op_step(&ch->op[2], fn2, bl2, s2 * MOD);
                             s4 = ym_op_step(&ch->op[3], fn3, bl3, s3 * MOD);
                             mix = s4; break;
                    case 1u: s2 = ym_op_step(&ch->op[1], fn1, bl1, 0.0);
                             s3 = ym_op_step(&ch->op[2], fn2, bl2, (s1 + s2) * MOD);
                             s4 = ym_op_step(&ch->op[3], fn3, bl3, s3 * MOD);
                             mix = s4; break;
                    case 2u: s2 = ym_op_step(&ch->op[1], fn1, bl1, 0.0);
                             s3 = ym_op_step(&ch->op[2], fn2, bl2, s2 * MOD);
                             s4 = ym_op_step(&ch->op[3], fn3, bl3, (s1 + s3) * MOD);
                             mix = s4; break;
                    case 3u: s2 = ym_op_step(&ch->op[1], fn1, bl1, s1 * MOD);
                             s3 = ym_op_step(&ch->op[2], fn2, bl2, 0.0);
                             s4 = ym_op_step(&ch->op[3], fn3, bl3, (s2 + s3) * MOD);
                             mix = s4; break;
                    case 4u: s2 = ym_op_step(&ch->op[1], fn1, bl1, s1 * MOD);
                             s3 = ym_op_step(&ch->op[2], fn2, bl2, 0.0);
                             s4 = ym_op_step(&ch->op[3], fn3, bl3, s3 * MOD);
                             mix = (s2 + s4) * 0.72; break;
                    case 5u: s2 = ym_op_step(&ch->op[1], fn1, bl1, s1 * MOD);
                             s3 = ym_op_step(&ch->op[2], fn2, bl2, s1 * MOD);
                             s4 = ym_op_step(&ch->op[3], fn3, bl3, s1 * MOD);
                             mix = (s2 + s3 + s4) * 0.56; break;
                    case 6u: s2 = ym_op_step(&ch->op[1], fn1, bl1, s1 * MOD);
                             s3 = ym_op_step(&ch->op[2], fn2, bl2, 0.0);
                             s4 = ym_op_step(&ch->op[3], fn3, bl3, 0.0);
                             mix = (s2 + s3 + s4) * 0.56; break;
                    default: s2 = ym_op_step(&ch->op[1], fn1, bl1, 0.0);
                             s3 = ym_op_step(&ch->op[2], fn2, bl2, 0.0);
                             s4 = ym_op_step(&ch->op[3], fn3, bl3, 0.0);
                             mix = (s1 + s2 + s3 + s4) * 0.45; break;
                }
                ch_out = (float)(mix * 0.40);
            }
        }
        if (ch->pan & 0x80u) l += ch_out;
        if (ch->pan & 0x40u) r += ch_out;
    }
    *out_l = l;
    *out_r = r;
}

uint8_t jes68k_ym2612_read_status(const jes68k_ym2612_t *y) {
    return y ? (uint8_t)(y->status & 0x03u) : 0u;
}

void jes68k_ym2612_tick_us(jes68k_ym2612_t *y, double us) {
    if (!y || us <= 0.0) return;
    if (y->timer_ctrl & 0x01u) {
        y->timer_a_cnt -= us;
        if (y->timer_a_cnt <= 0.0) {
            if (y->timer_ctrl & 0x04u) y->status |= 0x01u;
            uint32_t ta = ((uint32_t)y->timer_a_hi << 2) | (y->timer_a_lo & 3u);
            double period = 18.77 * (double)(1024u - ta);
            if (period < 18.77) period = 18.77;
            y->timer_a_cnt += period;
            if (y->timer_a_cnt <= 0.0) y->timer_a_cnt = period;
        }
    }
    if (y->timer_ctrl & 0x02u) {
        y->timer_b_cnt -= us;
        if (y->timer_b_cnt <= 0.0) {
            if (y->timer_ctrl & 0x08u) y->status |= 0x02u;
            double period = 300.3 * (double)(256u - y->timer_b);
            if (period < 300.3) period = 300.3;
            y->timer_b_cnt += period;
            if (y->timer_b_cnt <= 0.0) y->timer_b_cnt = period;
        }
    }
}

void jes68k_genesis_tick_audio(jes68k_genesis_t *gen, uint32_t samples) {
    for (uint32_t i = 0u; i < samples; i++) {
        float psg = psg_sample(&gen->psg);
        float yl = 0.0f, yr = 0.0f;
        ym_sample(&gen->ym, &yl, &yr);
        /* Authentic Model 1 Genesis gentle analog output filter (~10 kHz) + warm soft clipping */
        float raw_l = psg + yl;
        float raw_r = psg + yr;
        gen->ym.lp_l += 0.62f * (raw_l - gen->ym.lp_l);
        gen->ym.lp_r += 0.62f * (raw_r - gen->ym.lp_r);
        float fl = tanhf(gen->ym.lp_l);
        float fr = tanhf(gen->ym.lp_r);

        if (gen->audio_count == JES68K_AUDIO_RING_FRAMES) {
            gen->audio_head = (gen->audio_head + 1u) % JES68K_AUDIO_RING_FRAMES;
            gen->audio_count--;
        }
        gen->audio_l[gen->audio_tail] = (int16_t)(fl * 32767.0f);
        gen->audio_r[gen->audio_tail] = (int16_t)(fr * 32767.0f);
        gen->audio_tail = (gen->audio_tail + 1u) % JES68K_AUDIO_RING_FRAMES;
        gen->audio_count++;
    }
}

uint32_t jes68k_genesis_drain_audio_f32(jes68k_genesis_t *gen, float *out_l, float *out_r, uint32_t max_frames) {
    uint32_t n = 0u;
    while (n < max_frames && gen->audio_count > 0u) {
        out_l[n] = (float)gen->audio_l[gen->audio_head] / 32768.0f;
        out_r[n] = (float)gen->audio_r[gen->audio_head] / 32768.0f;
        gen->audio_head = (gen->audio_head + 1u) % JES68K_AUDIO_RING_FRAMES;
        gen->audio_count--;
        n++;
    }
    return n;
}

/* ============================================================================
 * 3. Sega 315-5313 VDP Core (Registers, DMA, Scanline Compositor -> 640x480)
 * ============================================================================ */
static const uint8_t k_cram_3to8[8] = { 0, 36, 73, 109, 146, 182, 219, 255 };

static inline uint32_t cram_word_to_rgba_sh(uint16_t w, int mode) {
    /* mode: 0 = shadow (half), 1 = normal, 2 = highlight (half + 128) */
    uint32_t r = k_cram_3to8[(w >> 1) & 7u];
    uint32_t g = k_cram_3to8[(w >> 5) & 7u];
    uint32_t b = k_cram_3to8[(w >> 9) & 7u];
    if (mode == 0) {
        r >>= 1; g >>= 1; b >>= 1;
    } else if (mode == 2) {
        r = (r >> 1) + 128u; if (r > 255u) r = 255u;
        g = (g >> 1) + 128u; if (g > 255u) g = 255u;
        b = (b >> 1) + 128u; if (b > 255u) b = 255u;
    }
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

static void vdp_write_cram(jes68k_vdp_t *v, uint16_t byte_addr, uint16_t val) {
    uint8_t idx = (uint8_t)((byte_addr >> 1) & 0x3Fu);
    v->cram[idx]             = val & 0x0EEEu;
    v->cram_rgba[idx]        = cram_word_to_rgba_sh(val, 1);
    v->cram_rgba_shadow[idx] = cram_word_to_rgba_sh(val, 0);
    v->cram_rgba_hilite[idx] = cram_word_to_rgba_sh(val, 2);
}

static uint16_t vdp_read_vram16(const jes68k_vdp_t *v, uint16_t addr) {
    uint16_t a = addr & 0xFFFEu;
    return (uint16_t)(((uint16_t)v->vram[a] << 8) | v->vram[a + 1u]);
}

static void vdp_write_vram16(jes68k_vdp_t *v, uint16_t addr, uint16_t val) {
    uint16_t a = addr & 0xFFFEu;
    if (addr & 1u) {
        /* Odd VRAM word writes swap bytes on real Genesis VDP */
        v->vram[a]      = (uint8_t)(val & 0xFFu);
        v->vram[a + 1u] = (uint8_t)(val >> 8);
    } else {
        v->vram[a]      = (uint8_t)(val >> 8);
        v->vram[a + 1u] = (uint8_t)(val & 0xFFu);
    }
}

static uint16_t gen_read_rom16_raw(const jes68k_genesis_t *gen, uint32_t addr24) {
    if (!gen->rom || gen->rom_size == 0u) return 0xFFFFu;
    addr24 &= 0x003FFFFEu;
    uint32_t bank = (addr24 >> 19) & 7u;
    uint32_t off  = ((uint32_t)gen->rom_banks[bank] << 19) | (addr24 & 0x7FFFFu);
    if (off + 1u >= gen->rom_size) {
        off %= gen->rom_size;
        if (off + 1u >= gen->rom_size) return 0u;
    }
    return (uint16_t)(((uint16_t)gen->rom[off] << 8) | gen->rom[off + 1u]);
}

static uint16_t gen_dma_source_read16(const jes68k_genesis_t *gen, uint32_t addr24) {
    addr24 &= 0x00FFFFFEu;
    if (addr24 < 0x400000u) {
        if (addr24 >= 0x200000u && addr24 < 0x240000u &&
            (gen->sram_enabled || (gen->sram_present && gen->rom_size <= 0x200000u))) {
            uint32_t o = (addr24 - 0x200000u) & (JES68K_GEN_SRAM_SIZE - 1u);
            return (uint16_t)(((uint16_t)gen->sram[o] << 8) | gen->sram[(o + 1u) & (JES68K_GEN_SRAM_SIZE - 1u)]);
        }
        return gen_read_rom16_raw(gen, addr24);
    }
    if (addr24 >= 0xE00000u) {
        uint16_t o = (uint16_t)(addr24 & 0xFFFEu);
        return (uint16_t)(((uint16_t)gen->wram[o] << 8) | gen->wram[o + 1u]);
    }
    return 0u;
}

static void vdp_run_dma(jes68k_genesis_t *gen) {
    jes68k_vdp_t *v = &gen->vdp;
    if ((v->reg[1] & 0x10u) == 0u) return; /* DMA disabled */

    uint32_t len = (uint32_t)v->reg[19] | ((uint32_t)v->reg[20] << 8);
    if (len == 0u) len = 0x10000u;
    uint8_t mode = v->reg[23] >> 6;
    uint8_t inc  = v->reg[15];

    if (mode < 2u) {
        /* 68k -> VDP Memory DMA */
        uint32_t src_lo = ((uint32_t)v->reg[21] | ((uint32_t)v->reg[22] << 8)) << 1;
        uint32_t src_hi = ((uint32_t)(v->reg[23] & 0x7Fu)) << 17;
        uint8_t target  = v->cmd_code & 0x0Fu;
        for (uint32_t i = 0u; i < len; i++) {
            uint16_t word = gen_dma_source_read16(gen, src_hi | (src_lo & 0x1FFFFu));
            src_lo = (src_lo + 2u) & 0x1FFFFu;
            if (target == 1u) {
                vdp_write_vram16(v, v->cmd_addr, word);
            } else if (target == 3u) {
                vdp_write_cram(v, v->cmd_addr, word);
            } else if (target == 5u) {
                uint8_t vi = (uint8_t)((v->cmd_addr >> 1) & 0x3Fu);
                if (vi < 40u) v->vsram[vi] = word & 0x03FFu;
            }
            v->cmd_addr = (uint16_t)(v->cmd_addr + inc);
        }
        v->reg[19] = v->reg[20] = 0u;
        v->reg[21] = (uint8_t)((src_lo >> 1) & 0xFFu);
        v->reg[22] = (uint8_t)((src_lo >> 9) & 0xFFu);
        v->dma_transfers++;
    } else if (mode == 2u) {
        /* VRAM Fill DMA: waits for next VDP Data Port write */
        v->dma_fill_pending = true;
    } else {
        /* VRAM Copy DMA */
        uint16_t src = (uint16_t)((uint16_t)v->reg[21] | ((uint16_t)v->reg[22] << 8));
        for (uint32_t i = 0u; i < len; i++) {
            uint8_t b = v->vram[src ^ 1u];
            v->vram[v->cmd_addr ^ 1u] = b;
            src++;
            v->cmd_addr = (uint16_t)(v->cmd_addr + inc);
        }
        v->reg[19] = v->reg[20] = 0u;
        v->reg[21] = (uint8_t)(src & 0xFFu);
        v->reg[22] = (uint8_t)(src >> 8);
        v->dma_transfers++;
    }
}

static uint16_t vdp_data_read16(jes68k_genesis_t *gen) {
    jes68k_vdp_t *v = &gen->vdp;
    v->cmd_pending = false;
    uint16_t res = 0u;
    switch (v->cmd_code & 0x0Fu) {
        case 0u: res = vdp_read_vram16(v, v->cmd_addr); break;
        case 8u: res = v->cram[(v->cmd_addr >> 1) & 0x3Fu]; break;
        case 4u: {
            uint8_t idx = (uint8_t)((v->cmd_addr >> 1) & 0x3Fu);
            res = (idx < 40u) ? v->vsram[idx] : 0u;
            break;
        }
        default: break;
    }
    v->cmd_addr = (uint16_t)(v->cmd_addr + v->reg[15]);
    return res;
}

static void vdp_data_write16(jes68k_genesis_t *gen, uint16_t val) {
    jes68k_vdp_t *v = &gen->vdp;
    v->cmd_pending = false;
    if (v->dma_fill_pending) {
        v->dma_fill_pending = false;
        uint32_t len = (uint32_t)v->reg[19] | ((uint32_t)v->reg[20] << 8);
        if (len == 0u) len = 0x10000u;
        uint8_t inc = v->reg[15];
        v->vram[v->cmd_addr] = (uint8_t)(val & 0xFFu);
        uint8_t fill_b = (uint8_t)(val >> 8);
        for (uint32_t i = 0u; i < len; i++) {
            v->vram[v->cmd_addr ^ 1u] = fill_b;
            v->cmd_addr = (uint16_t)(v->cmd_addr + inc);
        }
        v->reg[19] = v->reg[20] = 0u;
        v->dma_transfers++;
        return;
    }

    switch (v->cmd_code & 0x0Fu) {
        case 1u: vdp_write_vram16(v, v->cmd_addr, val); break;
        case 3u: vdp_write_cram(v, v->cmd_addr, val); break;
        case 5u: {
            uint8_t idx = (uint8_t)((v->cmd_addr >> 1) & 0x3Fu);
            if (idx < 40u) v->vsram[idx] = val & 0x03FFu;
            break;
        }
        default: break;
    }
    v->cmd_addr = (uint16_t)(v->cmd_addr + v->reg[15]);
}

static uint16_t vdp_ctrl_read16(jes68k_genesis_t *gen) {
    jes68k_vdp_t *v = &gen->vdp;
    v->cmd_pending = false;
    uint16_t st = 0x3600u; /* FIFO empty (0x0200), unused bits high like hardware */
    if (v->cur_line >= 224u || (v->reg[1] & 0x40u) == 0u) st |= 0x0008u; /* VBlank */
    if (v->h_counter >= 160u) st |= 0x0004u; /* HBlank */
    if (v->vint_pending) st |= 0x0080u;
    st |= (v->status & 0x0060u); /* Sprite overflow / collision */
    v->status &= (uint16_t)~0x0060u;
    return st;
}

static void vdp_ctrl_write16(jes68k_genesis_t *gen, uint16_t val) {
    jes68k_vdp_t *v = &gen->vdp;
    if (!v->cmd_pending) {
        if ((val & 0xC000u) == 0x8000u) {
            uint8_t r = (uint8_t)((val >> 8) & 0x1Fu);
            if (r < 24u) v->reg[r] = (uint8_t)(val & 0xFFu);
            v->cmd_code = 0u;
            return;
        }
        v->cmd_latch   = val;
        v->cmd_pending = true;
        v->cmd_addr    = (uint16_t)((v->cmd_addr & 0xC000u) | (val & 0x3FFFu));
        v->cmd_code    = (uint8_t)((v->cmd_code & 0x3Cu) | ((val >> 14) & 0x03u));
    } else {
        v->cmd_pending = false;
        v->cmd_addr    = (uint16_t)((v->cmd_latch & 0x3FFFu) | ((val & 0x0003u) << 14));
        v->cmd_code    = (uint8_t)(((v->cmd_latch >> 14) & 0x03u) | ((val >> 2) & 0x3Cu));
        if (v->cmd_code & 0x20u) {
            vdp_run_dma(gen);
        }
    }
}

/* Scanline renderer: renders line `line` (0..223) with optional Shadow/Highlight -> 640x480 RGBA */
static void vdp_draw_plane_line(const jes68k_vdp_t *v, uint16_t line, uint16_t nt_base,
                                int hscroll, int vscroll_col_idx, bool is_window,
                                int scr_w, uint8_t *px_buf, uint8_t *pri_buf, uint8_t *sh_buf,
                                int x_start, int x_end) {
    static const int k_plane_dim[4] = { 32, 64, 32, 128 };
    int pw = is_window ? ((scr_w == 320) ? 64 : 32) : k_plane_dim[v->reg[16] & 3u];
    int ph = is_window ? 32 : k_plane_dim[(v->reg[16] >> 4) & 3u];
    int pw_px = pw * 8;
    int ph_px = ph * 8;
    bool col_vscroll = (!is_window) && ((v->reg[11] & 4u) != 0u);

    for (int sx = x_start; sx < x_end; sx++) {
        int col2 = sx >> 4;
        int vs = 0;
        if (!is_window) {
            int vi = col_vscroll ? ((col2 * 2) + vscroll_col_idx) : vscroll_col_idx;
            if (vi < 40) vs = (int)(v->vsram[vi] & 0x3FFu);
        }
        int wx = is_window ? sx : ((sx - hscroll) & (pw_px - 1));
        int wy = is_window ? (int)line : (((int)line + vs) & (ph_px - 1));

        uint16_t nt_addr = (uint16_t)((nt_base + (uint16_t)(((wy >> 3) * pw + (wx >> 3)) * 2)) & 0xFFFEu);
        uint16_t entry   = vdp_read_vram16(v, nt_addr);
        uint8_t  pri     = (entry & 0x8000u) ? 2u : 1u;
        uint8_t  pal     = (uint8_t)((entry >> 13) & 3u);
        bool     vflip   = (entry & 0x1000u) != 0u;
        bool     hflip   = (entry & 0x0800u) != 0u;
        uint16_t tile    = entry & 0x07FFu;

        /* In Shadow/Highlight mode, any high-priority plane tile lifts pixel from shadow to normal */
        if (sh_buf && pri == 2u) sh_buf[sx] = 1u;

        int ty = vflip ? (7 - (wy & 7)) : (wy & 7);
        int tx = hflip ? (7 - (wx & 7)) : (wx & 7);
        uint8_t byte = v->vram[((uint32_t)tile * 32u + (uint32_t)ty * 4u + (uint32_t)(tx >> 1)) & 0xFFFFu];
        uint8_t ci = (tx & 1) ? (byte & 0x0Fu) : (byte >> 4);
        if (ci != 0u && pri >= pri_buf[sx]) {
            px_buf[sx]  = (uint8_t)((pal << 4) | ci);
            pri_buf[sx] = pri;
        }
    }
}

void jes68k_genesis_render_scanline(jes68k_genesis_t *gen, uint16_t line, uint32_t *fb_rgba_640x480) {
    if (line >= 224u) return;
    jes68k_vdp_t *v = &gen->vdp;
    bool h40 = (v->reg[12] & 1u) != 0u;
    bool sh_en = (v->reg[12] & 0x08u) != 0u;
    int scr_w = h40 ? 320 : 256;
    uint8_t bg_idx = v->reg[7] & 0x3Fu;
    uint32_t bg_rgba = sh_en ? v->cram_rgba_shadow[bg_idx] : v->cram_rgba[bg_idx];

    uint32_t line_rgba[320];
    if ((v->reg[1] & 0x40u) == 0u) {
        /* Display disabled: backdrop only */
        for (int x = 0; x < scr_w; x++) line_rgba[x] = v->cram_rgba[bg_idx];
    } else {
        uint8_t px_buf[320];
        uint8_t pri_buf[320];
        uint8_t sh_buf[320];
        memset(px_buf, 0, sizeof(px_buf));
        memset(pri_buf, 0, sizeof(pri_buf));
        if (sh_en) memset(sh_buf, 0, sizeof(sh_buf));

        /* HScroll table lookup */
        uint16_t hsc_base = (uint16_t)((v->reg[13] & 0x3Fu) << 10);
        uint16_t hsc_idx = 0u;
        switch (v->reg[11] & 3u) {
            case 0u: hsc_idx = 0u; break;
            case 2u: hsc_idx = (uint16_t)((line & ~7u) * 4u); break;
            default: hsc_idx = (uint16_t)(line * 4u); break;
        }
        int hsc_a = (int16_t)((vdp_read_vram16(v, (uint16_t)(hsc_base + hsc_idx)) & 0x3FFu));
        int hsc_b = (int16_t)((vdp_read_vram16(v, (uint16_t)(hsc_base + hsc_idx + 2u)) & 0x3FFu));

        uint16_t nt_a = (uint16_t)((v->reg[2] & 0x38u) << 10);
        uint16_t nt_w = (uint16_t)((v->reg[3] & (h40 ? 0x3Cu : 0x3Eu)) << 10);
        uint16_t nt_b = (uint16_t)((v->reg[4] & 0x07u) << 13);
        uint8_t *sh_ptr = sh_en ? sh_buf : NULL;

        /* 1. Plane B */
        vdp_draw_plane_line(v, line, nt_b, hsc_b, 1, false, scr_w, px_buf, pri_buf, sh_ptr, 0, scr_w);

        /* 2. Plane A / Window split */
        int wy_split = (v->reg[18] & 0x1Fu) * 8;
        bool w_down  = (v->reg[18] & 0x80u) != 0u;
        bool full_win_y = w_down ? ((int)line >= wy_split) : ((int)line < wy_split);
        if (full_win_y) {
            vdp_draw_plane_line(v, line, nt_w, 0, 0, true, scr_w, px_buf, pri_buf, sh_ptr, 0, scr_w);
        } else {
            int wx_split = (v->reg[17] & 0x1Fu) * 16;
            if (wx_split > scr_w) wx_split = scr_w;
            bool w_right = (v->reg[17] & 0x80u) != 0u;
            if (w_right) {
                if (wx_split > 0)     vdp_draw_plane_line(v, line, nt_a, hsc_a, 0, false, scr_w, px_buf, pri_buf, sh_ptr, 0, wx_split);
                if (wx_split < scr_w) vdp_draw_plane_line(v, line, nt_w, 0,     0, true,  scr_w, px_buf, pri_buf, sh_ptr, wx_split, scr_w);
            } else {
                if (wx_split > 0)     vdp_draw_plane_line(v, line, nt_w, 0,     0, true,  scr_w, px_buf, pri_buf, sh_ptr, 0, wx_split);
                if (wx_split < scr_w) vdp_draw_plane_line(v, line, nt_a, hsc_a, 0, false, scr_w, px_buf, pri_buf, sh_ptr, wx_split, scr_w);
            }
        }

        /* 3. Sprites (up to 80 in H40 / 64 in H32, 20 per line, 320 sprite pixels/line) */
        uint16_t sat_base = (uint16_t)((v->reg[5] & (h40 ? 0x7Eu : 0x7Fu)) << 9);
        int max_spr  = h40 ? 80 : 64;
        int max_line = h40 ? 20 : 16;
        uint8_t spr_drawn[320];
        memset(spr_drawn, 0, sizeof(spr_drawn));

        int idx = 0, on_line = 0, visited = 0, spr_px_used = 0;
        bool saw_nonzero_x = false;
        while (visited < max_spr) {
            visited++;
            uint16_t sa = (uint16_t)((sat_base + (uint16_t)idx * 8u) & 0xFFF8u);
            int sy = (int)(vdp_read_vram16(v, sa) & 0x3FFu) - 128;
            uint16_t w1 = vdp_read_vram16(v, (uint16_t)(sa + 2u));
            int sw_tiles = ((w1 >> 10) & 3) + 1;
            int sh_tiles = ((w1 >> 8) & 3) + 1;
            int link     = w1 & 0x7Fu;
            int sh_px    = sh_tiles * 8;

            if ((int)line >= sy && (int)line < sy + sh_px) {
                on_line++;
                int sw_px = sw_tiles * 8;
                if (on_line > max_line || spr_px_used >= scr_w) { v->status |= 0x0040u; break; }
                spr_px_used += sw_px;
                uint16_t w2 = vdp_read_vram16(v, (uint16_t)(sa + 4u));
                uint16_t w3 = vdp_read_vram16(v, (uint16_t)(sa + 6u));
                int raw_x = (int)(w3 & 0x1FFu);
                if (raw_x == 0 && saw_nonzero_x) break; /* Hardware sprite masking */
                if (raw_x != 0) saw_nonzero_x = true;

                int sx = raw_x - 128;
                uint8_t pri   = (w2 & 0x8000u) ? 2u : 1u;
                uint8_t pal   = (uint8_t)((w2 >> 13) & 3u);
                bool    vflip = (w2 & 0x1000u) != 0u;
                bool    hflip = (w2 & 0x0800u) != 0u;
                uint16_t base_tile = w2 & 0x07FFu;

                int py = vflip ? (sh_px - 1 - ((int)line - sy)) : ((int)line - sy);
                int row_t = py >> 3;
                int ty    = py & 7;
                for (int px = 0; px < sw_px; px++) {
                    int dx = sx + px;
                    if (dx < 0 || dx >= scr_w) continue;
                    int spx   = hflip ? (sw_px - 1 - px) : px;
                    int col_t = spx >> 3;
                    int tx    = spx & 7;
                    uint16_t tile = (uint16_t)((base_tile + (uint16_t)(col_t * sh_tiles + row_t)) & 0x07FFu);
                    uint8_t byte = v->vram[((uint32_t)tile * 32u + (uint32_t)ty * 4u + (uint32_t)(tx >> 1)) & 0xFFFFu];
                    uint8_t ci = (tx & 1) ? (byte & 0x0Fu) : (byte >> 4);
                    if (ci != 0u) {
                        if (spr_drawn[dx]) {
                            v->status |= 0x0020u; /* Sprite collision */
                        } else {
                            spr_drawn[dx] = 1u;
                            if (pri >= pri_buf[dx]) {
                                if (sh_en && pal == 3u && ci == 14u) {
                                    if (sh_buf[dx] < 2u) sh_buf[dx]++;
                                } else if (sh_en && pal == 3u && ci == 15u) {
                                    if (sh_buf[dx] > 0u) sh_buf[dx]--;
                                } else {
                                    px_buf[dx]  = (uint8_t)((pal << 4) | ci);
                                    pri_buf[dx] = pri;
                                    if (sh_en && (pri == 2u || ci == 14u)) sh_buf[dx] = 1u;
                                }
                            }
                        }
                    }
                }
            }
            if (link == 0 || link >= max_spr) break;
            idx = link;
        }

        if (!sh_en) {
            for (int x = 0; x < scr_w; x++) {
                line_rgba[x] = (px_buf[x] == 0u) ? v->cram_rgba[bg_idx] : v->cram_rgba[px_buf[x] & 0x3Fu];
            }
        } else {
            for (int x = 0; x < scr_w; x++) {
                uint8_t cidx = (px_buf[x] == 0u) ? bg_idx : (px_buf[x] & 0x3Fu);
                uint8_t sh = sh_buf[x];
                line_rgba[x] = (sh == 0u) ? v->cram_rgba_shadow[cidx]
                             : (sh == 2u) ? v->cram_rgba_hilite[cidx]
                                          : v->cram_rgba[cidx];
            }
        }
    }

    /* 2x Crisp Integer Upscale centered inside 640x480 RGBA (640x448 or 512x448 letterboxed) */
    uint32_t y_out = 16u + (uint32_t)line * 2u;
    uint32_t *row0 = fb_rgba_640x480 + y_out * 640u;
    uint32_t *row1 = row0 + 640u;
    if (h40) {
        for (int x = 0; x < 320; x++) {
            uint32_t c = line_rgba[x];
            row0[x * 2]     = c; row0[x * 2 + 1] = c;
            row1[x * 2]     = c; row1[x * 2 + 1] = c;
        }
    } else {
        for (int x = 0; x < 64; x++) {
            row0[x] = bg_rgba; row1[x] = bg_rgba;
            row0[576 + x] = bg_rgba; row1[576 + x] = bg_rgba;
        }
        for (int x = 0; x < 256; x++) {
            uint32_t c = line_rgba[x];
            row0[64 + x * 2]     = c; row0[64 + x * 2 + 1] = c;
            row1[64 + x * 2]     = c; row1[64 + x * 2 + 1] = c;
        }
    }
}

void jes68k_genesis_fill_overscan(jes68k_genesis_t *gen, uint32_t *fb_rgba_640x480) {
    uint32_t bg = gen->vdp.cram_rgba[gen->vdp.reg[7] & 0x3Fu];
    for (uint32_t y = 0u; y < 16u; y++) {
        uint32_t *top = fb_rgba_640x480 + y * 640u;
        uint32_t *bot = fb_rgba_640x480 + (464u + y) * 640u;
        for (uint32_t x = 0u; x < 640u; x++) {
            top[x] = bg;
            bot[x] = bg;
        }
    }
}

/* ============================================================================
 * 4. 3/6-Button Joypad TH Toggle State Machine ($A10003 / $A10005)
 * ============================================================================ */
static uint8_t pad_read_byte(const jes68k_genesis_t *gen, int port) {
    uint16_t b = gen->pad_state[port & 1]; /* Active-high host bits */
    bool th = (gen->io_data[port] & 0x40u) != 0u;
    uint8_t step = gen->pad_th_cnt[port & 1];
    uint8_t out = th ? 0x40u : 0x00u;
    uint8_t lo = 0x3Fu; /* Active-low buttons */

    if (step == 3u && !th) {
        /* 6-button signature: bits 3..0 = 0000 when TH=0 on 3rd falling edge */
        lo = 0x30u;
        if (b & JES68K_PAD_A)     lo &= (uint8_t)~0x10u;
        if (b & JES68K_PAD_START) lo &= (uint8_t)~0x20u;
    } else if (step == 3u && th) {
        /* 6-button extra buttons: Z, Y, X, Mode on bits 0..3 */
        if (b & JES68K_PAD_Z)    lo &= (uint8_t)~0x01u;
        if (b & JES68K_PAD_Y)    lo &= (uint8_t)~0x02u;
        if (b & JES68K_PAD_X)    lo &= (uint8_t)~0x04u;
        if (b & JES68K_PAD_MODE) lo &= (uint8_t)~0x08u;
        if (b & JES68K_PAD_B)    lo &= (uint8_t)~0x10u;
        if (b & JES68K_PAD_C)    lo &= (uint8_t)~0x20u;
    } else if (step >= 4u && !th) {
        /* 6-button 4th TH=0 phase: bits 3..0 = 1111, plus A & Start */
        lo = 0x3Fu;
        if (b & JES68K_PAD_A)     lo &= (uint8_t)~0x10u;
        if (b & JES68K_PAD_START) lo &= (uint8_t)~0x20u;
    } else if (th) {
        /* Standard TH=1: Up(0), Down(1), Left(2), Right(3), B(4), C(5) */
        if (b & JES68K_PAD_UP)    lo &= (uint8_t)~0x01u;
        if (b & JES68K_PAD_DOWN)  lo &= (uint8_t)~0x02u;
        if (b & JES68K_PAD_LEFT)  lo &= (uint8_t)~0x04u;
        if (b & JES68K_PAD_RIGHT) lo &= (uint8_t)~0x08u;
        if (b & JES68K_PAD_B)     lo &= (uint8_t)~0x10u;
        if (b & JES68K_PAD_C)     lo &= (uint8_t)~0x20u;
    } else {
        /* Standard TH=0: Up(0), Down(1), 0(2), 0(3), A(4), Start(5) */
        lo &= (uint8_t)~0x0Cu; /* Bits 2 & 3 always 0 -> controller present! */
        if (b & JES68K_PAD_UP)    lo &= (uint8_t)~0x01u;
        if (b & JES68K_PAD_DOWN)  lo &= (uint8_t)~0x02u;
        if (b & JES68K_PAD_A)     lo &= (uint8_t)~0x10u;
        if (b & JES68K_PAD_START) lo &= (uint8_t)~0x20u;
    }
    return (uint8_t)(out | lo);
}

static void pad_write_byte(jes68k_genesis_t *gen, int port, uint8_t val) {
    uint8_t old_th = gen->io_data[port] & 0x40u;
    gen->io_data[port] = val;
    if (port < 2 && old_th && !(val & 0x40u)) {
        if (gen->pad_th_cnt[port] < 4u) gen->pad_th_cnt[port]++;
    }
}

void jes68k_genesis_set_pad(jes68k_genesis_t *gen, int port, uint16_t buttons) {
    if (!gen || port < 0 || port > 1) return;
    gen->pad_state[port] = buttons;
}

/* ============================================================================
 * 5. Authentic 24-Bit Genesis MC68000 Bus Decode
 * ============================================================================ */
uint8_t jes68k_genesis_peek8(const jes68k_genesis_t *gen, uint32_t addr) {
    addr &= 0x00FFFFFFu;
    if (addr < 0x400000u) {
        if (!gen->rom || gen->rom_size == 0u) return 0u;
        uint32_t bank = (addr >> 19) & 7u;
        uint32_t off  = ((uint32_t)gen->rom_banks[bank] << 19) | (addr & 0x7FFFFu);
        return (off < gen->rom_size) ? gen->rom[off] : 0u;
    }
    if (addr >= 0xE00000u) return gen->wram[addr & 0xFFFFu];
    return 0u;
}

uint8_t jes68k_genesis_read8(jes68k_genesis_t *gen, uint32_t addr) {
    addr &= 0x00FFFFFFu;
    /* Cartridge ROM / Battery SRAM */
    if (addr < 0x400000u) {
        if (addr >= 0x200000u && addr < 0x240000u && (gen->sram_enabled || (gen->sram_present && gen->rom_size <= 0x200000u))) {
            return gen->sram[(addr - 0x200000u) & (JES68K_GEN_SRAM_SIZE - 1u)];
        }
        return jes68k_genesis_peek8(gen, addr);
    }
    /* 68000 Work RAM (64 KB mirrored across 0xE00000..0xFFFFFF) */
    if (addr >= 0xE00000u) {
        return gen->wram[addr & 0xFFFFu];
    }
    /* VDP & PSG (0xC00000..0xDFFFFF) */
    if ((addr & 0xE700E0u) == 0xC00000u) {
        uint32_t reg = addr & 0x1Fu;
        if (reg < 4u) {
            uint16_t w = vdp_data_read16(gen);
            return (reg & 1u) ? (uint8_t)(w & 0xFFu) : (uint8_t)(w >> 8);
        }
        if (reg < 8u) {
            uint16_t w = vdp_ctrl_read16(gen);
            return (reg & 1u) ? (uint8_t)(w & 0xFFu) : (uint8_t)(w >> 8);
        }
        if (reg < 0x10u) {
            uint8_t vcnt = (uint8_t)(gen->vdp.cur_line & 0xFFu);
            uint8_t hcnt = (uint8_t)((gen->vdp.h_counter++) & 0xFFu);
            return (reg & 1u) ? hcnt : vcnt;
        }
        return 0xFFu;
    }
    /* Z80 Address Window (0xA00000..0xA0FFFF) */
    if (addr >= 0xA00000u && addr < 0xA10000u) {
        uint16_t za = (uint16_t)(addr & 0xFFFFu);
        if (za < 0x4000u) return gen->z80_ram[za & 0x1FFFu];
        if (za >= 0x4000u && za < 0x6000u) return jes68k_ym2612_read_status(&gen->ym);
        return 0xFFu;
    }
    /* I/O & System Control (0xA10000..0xA1FFFF) */
    if (addr >= 0xA10000u && addr < 0xA10020u) {
        switch (addr & 0x1Eu) {
            case 0x00u: return 0xA0u; /* Overseas/USA, NTSC, No Expansion */
            case 0x02u: return pad_read_byte(gen, 0);
            case 0x04u: return pad_read_byte(gen, 1);
            case 0x06u: return 0x7Fu;
            case 0x08u: return gen->io_ctrl[0];
            case 0x0Au: return gen->io_ctrl[1];
            case 0x0Cu: return gen->io_ctrl[2];
            default:    return 0x00u;
        }
    }
    if (addr == 0xA11100u) return gen->z80_busreq ? 0x00u : 0x01u;
    if (addr == 0xA11101u) return 0x00u;
    if (addr == 0xA11200u) return gen->z80_reset_n ? 0x01u : 0x00u;
    return 0xFFu;
}

uint16_t jes68k_genesis_read16(jes68k_genesis_t *gen, uint32_t addr) {
    addr &= 0x00FFFFFFu;
    if (addr < 0x400000u) {
        if (addr >= 0x200000u && addr < 0x240000u && (gen->sram_enabled || (gen->sram_present && gen->rom_size <= 0x200000u))) {
            uint32_t o = (addr - 0x200000u) & (JES68K_GEN_SRAM_SIZE - 1u);
            return (uint16_t)(((uint16_t)gen->sram[o] << 8) | gen->sram[(o + 1u) & (JES68K_GEN_SRAM_SIZE - 1u)]);
        }
        return gen_read_rom16_raw(gen, addr);
    }
    if (addr >= 0xE00000u) {
        uint16_t o = (uint16_t)(addr & 0xFFFFu);
        return (uint16_t)(((uint16_t)gen->wram[o] << 8) | gen->wram[(o + 1u) & 0xFFFFu]);
    }
    if ((addr & 0xE700E0u) == 0xC00000u) {
        uint32_t reg = addr & 0x1Eu;
        if (reg < 4u) return vdp_data_read16(gen);
        if (reg < 8u) return vdp_ctrl_read16(gen);
        if (reg < 0x10u) {
            uint8_t vcnt = (uint8_t)(gen->vdp.cur_line & 0xFFu);
            uint8_t hcnt = (uint8_t)((gen->vdp.h_counter++) & 0xFFu);
            return (uint16_t)(((uint16_t)vcnt << 8) | hcnt);
        }
        return 0xFFFFu;
    }
    if (addr == 0xA11100u) return gen->z80_busreq ? 0x0000u : 0x0100u;
    return (uint16_t)(((uint16_t)jes68k_genesis_read8(gen, addr) << 8) |
                       (uint16_t)jes68k_genesis_read8(gen, addr + 1u));
}

uint32_t jes68k_genesis_read32(jes68k_genesis_t *gen, uint32_t addr) {
    return ((uint32_t)jes68k_genesis_read16(gen, addr) << 16) |
            (uint32_t)jes68k_genesis_read16(gen, addr + 2u);
}

void jes68k_genesis_write8(jes68k_genesis_t *gen, uint32_t addr, uint8_t val) {
    addr &= 0x00FFFFFFu;
    if (addr >= 0xE00000u) {
        gen->wram[addr & 0xFFFFu] = val;
        return;
    }
    if (addr >= 0x200000u && addr < 0x240000u && gen->sram_writable && (gen->sram_enabled || gen->sram_present)) {
        gen->sram[(addr - 0x200000u) & (JES68K_GEN_SRAM_SIZE - 1u)] = val;
        return;
    }
    if ((addr & 0xE700E0u) == 0xC00000u) {
        uint32_t reg = addr & 0x1Fu;
        if (reg == 0x11u || reg == 0x13u || reg == 0x15u || reg == 0x17u) {
            jes68k_psg_write(&gen->psg, val);
            return;
        }
        uint16_t w = (uint16_t)(((uint16_t)val << 8) | val);
        if (reg < 4u) vdp_data_write16(gen, w);
        else if (reg < 8u) vdp_ctrl_write16(gen, w);
        return;
    }
    if (addr >= 0xA00000u && addr < 0xA10000u) {
        uint16_t za = (uint16_t)(addr & 0xFFFFu);
        if (za < 0x4000u) { gen->z80_ram[za & 0x1FFFu] = val; return; }
        if (za >= 0x4000u && za < 0x6000u) { jes68k_ym2612_write(&gen->ym, za & 3u, val); return; }
        if (za >= 0x6000u && za < 0x6100u) {
            gen->z80_bank = (uint16_t)(((gen->z80_bank >> 1) | ((uint16_t)(val & 1u) << 8)) & 0x1FFu);
            return;
        }
        if (za == 0x7F11u) { jes68k_psg_write(&gen->psg, val); return; }
        return;
    }
    if (addr >= 0xA10000u && addr < 0xA10020u) {
        switch (addr & 0x1Eu) {
            case 0x02u: pad_write_byte(gen, 0, val); break;
            case 0x04u: pad_write_byte(gen, 1, val); break;
            case 0x08u: gen->io_ctrl[0] = val; break;
            case 0x0Au: gen->io_ctrl[1] = val; break;
            case 0x0Cu: gen->io_ctrl[2] = val; break;
            default: break;
        }
        return;
    }
    if (addr == 0xA11100u) { gen->z80_busreq = (val & 1u) != 0u; return; }
    if (addr == 0xA11200u) {
        bool nrst = (val & 1u) != 0u;
        if (!nrst || (nrst && !gen->z80_reset_n)) {
            jes68k_z80_reset(&gen->z80);
            gen->z80_bank = 0u;
        }
        gen->z80_reset_n = nrst;
        return;
    }
    if (addr == 0xA130F1u) {
        gen->sram_enabled  = (val & 1u) != 0u;
        gen->sram_writable = (val & 2u) == 0u;
        return;
    }
    if (addr >= 0xA130F3u && addr <= 0xA130FFu && (addr & 1u)) {
        uint32_t slot = ((addr - 0xA130F1u) >> 1) & 7u;
        if (slot > 0u) gen->rom_banks[slot] = val & 0x0Fu;
        return;
    }
    if (addr >= 0xA14000u && addr < 0xA14004u) return; /* TMSS 'SEGA' unlock */
}

void jes68k_genesis_write16(jes68k_genesis_t *gen, uint32_t addr, uint16_t val) {
    addr &= 0x00FFFFFFu;
    if (addr >= 0xE00000u) {
        uint16_t o = (uint16_t)(addr & 0xFFFFu);
        gen->wram[o] = (uint8_t)(val >> 8);
        gen->wram[(o + 1u) & 0xFFFFu] = (uint8_t)(val & 0xFFu);
        return;
    }
    if ((addr & 0xE700E0u) == 0xC00000u) {
        uint32_t reg = addr & 0x1Eu;
        if (reg < 4u) { vdp_data_write16(gen, val); return; }
        if (reg < 8u) { vdp_ctrl_write16(gen, val); return; }
        if (reg == 0x10u || reg == 0x12u || reg == 0x14u || reg == 0x16u) {
            jes68k_psg_write(&gen->psg, (uint8_t)(val & 0xFFu));
            return;
        }
        return;
    }
    if (addr == 0xA11100u) { gen->z80_busreq = (val & 0x0100u) != 0u; return; }
    if (addr == 0xA11200u) {
        bool nrst = (val & 0x0100u) != 0u;
        if (!nrst || (nrst && !gen->z80_reset_n)) {
            jes68k_z80_reset(&gen->z80);
            gen->z80_bank = 0u;
        }
        gen->z80_reset_n = nrst;
        return;
    }
    if (addr >= 0xA14000u && addr < 0xA14004u) return; /* TMSS 'SEGA' unlock */
    jes68k_genesis_write8(gen, addr, (uint8_t)(val >> 8));
    jes68k_genesis_write8(gen, addr + 1u, (uint8_t)(val & 0xFFu));
}

/* ============================================================================
 * 5b. Z80 Sound Co-Processor Bus Map & Execution (3.579545 MHz)
 * ============================================================================ */
static uint8_t z80_bus_read(void *ctx, uint16_t addr) {
    jes68k_genesis_t *gen = (jes68k_genesis_t *)ctx;
    if (addr < 0x4000u) return gen->z80_ram[addr & 0x1FFFu];
    if (addr < 0x6000u) return jes68k_ym2612_read_status(&gen->ym);
    if (addr >= 0x7F00u && addr < 0x8000u) {
        uint8_t reg = (uint8_t)(addr & 0x1Fu);
        if (reg == 0x08u) return (uint8_t)(gen->vdp.cur_line & 0xFFu);
        if (reg == 0x09u) return (uint8_t)(gen->vdp.h_counter & 0xFFu);
        return 0xFFu;
    }
    if (addr >= 0x8000u) {
        uint32_t m68k_addr = ((uint32_t)gen->z80_bank << 15) | (uint32_t)(addr & 0x7FFFu);
        if (m68k_addr < 0x400000u || m68k_addr >= 0xE00000u) {
            return jes68k_genesis_peek8(gen, m68k_addr);
        }
    }
    return 0xFFu;
}

static void z80_bus_write(void *ctx, uint16_t addr, uint8_t val) {
    jes68k_genesis_t *gen = (jes68k_genesis_t *)ctx;
    if (addr < 0x4000u) {
        gen->z80_ram[addr & 0x1FFFu] = val;
        return;
    }
    if (addr < 0x6000u) {
        jes68k_ym2612_write(&gen->ym, addr & 3u, val);
        return;
    }
    if (addr < 0x6100u) {
        gen->z80_bank = (uint16_t)(((gen->z80_bank >> 1) | ((uint16_t)(val & 1u) << 8)) & 0x1FFu);
        return;
    }
    if (addr >= 0x7F00u && addr < 0x8000u) {
        uint8_t reg = (uint8_t)(addr & 0x1Fu);
        if (reg == 0x11u || reg == 0x13u || reg == 0x15u || reg == 0x17u) {
            jes68k_psg_write(&gen->psg, val);
        }
        return;
    }
    if (addr >= 0x8000u) {
        uint32_t m68k_addr = ((uint32_t)gen->z80_bank << 15) | (uint32_t)(addr & 0x7FFFu);
        if (m68k_addr >= 0xE00000u) {
            gen->wram[m68k_addr & 0xFFFFu] = val;
        }
    }
}

static uint8_t z80_io_read(void *ctx, uint16_t port) { (void)ctx; (void)port; return 0xFFu; }
static void    z80_io_write(void *ctx, uint16_t port, uint8_t val) { (void)ctx; (void)port; (void)val; }

void jes68k_genesis_step_z80(jes68k_genesis_t *gen, int cycles) {
    if (!gen || cycles <= 0) return;
    if (gen->z80_reset_n && !gen->z80_busreq) {
        (void)jes68k_z80_exec(&gen->z80, cycles);
    }
}

void jes68k_genesis_write32(jes68k_genesis_t *gen, uint32_t addr, uint32_t val) {
    jes68k_genesis_write16(gen, addr, (uint16_t)(val >> 16));
    jes68k_genesis_write16(gen, addr + 2u, (uint16_t)(val & 0xFFFFu));
}

int jes68k_genesis_active_ipl(const jes68k_genesis_t *gen) {
    if (gen->vdp.vint_pending && (gen->vdp.reg[1] & 0x20u)) return 6;
    if (gen->vdp.hint_pending && (gen->vdp.reg[0] & 0x10u)) return 4;
    return 0;
}

void jes68k_genesis_int_ack(jes68k_genesis_t *gen, int level) {
    if (level == 6) gen->vdp.vint_pending = false;
    else if (level == 4) gen->vdp.hint_pending = false;
}

/* ============================================================================
 * 6. Lifecycle, Cartridge Loader (.md/.bin/.gen/.smd) & Built-in 68k Demo Cart
 * ============================================================================ */
void jes68k_genesis_init(jes68k_genesis_t *gen) {
    memset(gen, 0, sizeof(*gen));
    jes68k_genesis_reset(gen);
}

void jes68k_genesis_destroy(jes68k_genesis_t *gen) {
    if (!gen) return;
    if (gen->rom) { free(gen->rom); gen->rom = NULL; }
    gen->rom_size = 0u;
    gen->rom_loaded = false;
}

void jes68k_genesis_reset(jes68k_genesis_t *gen) {
    memset(gen->wram, 0, sizeof(gen->wram));
    memset(gen->z80_ram, 0, sizeof(gen->z80_ram));
    memset(&gen->vdp, 0, sizeof(gen->vdp));
    psg_reset(&gen->psg);
    ym_reset(&gen->ym);
    jes68k_z80_init(&gen->z80, gen, z80_bus_read, z80_bus_write, z80_io_read, z80_io_write);

    for (uint8_t i = 0u; i < 8u; i++) gen->rom_banks[i] = i;
    gen->sram_enabled  = false;
    gen->sram_writable = true;
    gen->z80_bank      = 0u;
    gen->z80_busreq    = false;
    gen->z80_reset_n   = false;
    gen->z80_irq_lines = 0u;
    gen->io_data[0] = gen->io_data[1] = gen->io_data[2] = 0x40u;
    gen->io_ctrl[0] = gen->io_ctrl[1] = gen->io_ctrl[2] = 0x00u; /* Must be 0 on cold boot (tst.l $A10008) */
    gen->pad_th_cnt[0] = gen->pad_th_cnt[1] = 0u;

    gen->vdp.reg[15] = 2u; /* Default auto-increment */
    for (int i = 0; i < 64; i++) {
        gen->vdp.cram_rgba[i]        = 0xFF000000u;
        gen->vdp.cram_rgba_shadow[i] = 0xFF000000u;
        gen->vdp.cram_rgba_hilite[i] = 0xFF808080u;
    }
    gen->audio_head = gen->audio_tail = gen->audio_count = 0u;
    gen->audio_phase = 0.0;
}

bool jes68k_genesis_load_rom(jes68k_genesis_t *gen, const uint8_t *data, size_t len) {
    if (!gen || !data || len < 512u || len > JES68K_GEN_MAX_ROM_SIZE + 512u) return false;

    /* Detect & deinterleave Super Magic Drive (.smd) format (512B header + 16KB odd/even blocks) */
    bool is_smd = (len >= 16384u + 512u && ((len - 512u) % 16384u) == 0u &&
                   data[8] == 0xAAu && data[9] == 0xBBu);
    size_t raw_len = is_smd ? (len - 512u) : len;
    size_t alloc_len = (raw_len + 0xFFFFu) & ~0xFFFFu; /* Pad to 64 KB */
    if (alloc_len < 65536u) alloc_len = 65536u;

    uint8_t *buf = (uint8_t *)calloc(1u, alloc_len);
    if (!buf) return false;

    if (is_smd) {
        size_t blocks = raw_len / 16384u;
        for (size_t b = 0u; b < blocks; b++) {
            const uint8_t *src = data + 512u + b * 16384u;
            uint8_t *dst = buf + b * 16384u;
            for (size_t i = 0u; i < 8192u; i++) {
                dst[i * 2u + 1u] = src[i];          /* Odd bytes first in SMD */
                dst[i * 2u]      = src[8192u + i];  /* Even bytes second */
            }
        }
    } else {
        memcpy(buf, data, raw_len);
    }

    if (gen->rom) free(gen->rom);
    gen->rom         = buf;
    gen->rom_size    = (uint32_t)alloc_len;
    gen->rom_loaded  = true;
    gen->is_demo_rom = false;
    gen->sram_present = (raw_len >= 0x1B2u && buf[0x1B0] == 'R' && buf[0x1B1] == 'A');

    /* Extract domestic/overseas cartridge title from $120..$14F */
    memset(gen->cart_title, 0, sizeof(gen->cart_title));
    if (raw_len >= 0x150u) {
        size_t k = 0u;
        for (size_t i = 0x120u; i < 0x150u && k < 48u; i++) {
            uint8_t c = buf[i];
            gen->cart_title[k++] = (c >= 0x20u && c < 0x7Fu) ? (char)c : ' ';
        }
        while (k > 0u && gen->cart_title[k - 1u] == ' ') gen->cart_title[--k] = '\0';
    }
    if (gen->cart_title[0] == '\0') memcpy(gen->cart_title, "GENESIS CARTRIDGE", 18u);

    jes68k_genesis_reset(gen);
    return true;
}

/* --- Tiny Big-Endian 68000 Assembler Helpers for Built-In Demo ROM --- */
typedef struct {
    uint8_t *buf;
    uint32_t pc;
} m68k_asm_t;

static void a_w16(m68k_asm_t *a, uint16_t w) {
    a->buf[a->pc++] = (uint8_t)(w >> 8);
    a->buf[a->pc++] = (uint8_t)(w & 0xFFu);
}
static void a_w32(m68k_asm_t *a, uint32_t l) {
    a_w16(a, (uint16_t)(l >> 16));
    a_w16(a, (uint16_t)(l & 0xFFFFu));
}
static void a_patch16(m68k_asm_t *a, uint32_t pos, int16_t disp) {
    a->buf[pos]     = (uint8_t)((uint16_t)disp >> 8);
    a->buf[pos + 1] = (uint8_t)((uint16_t)disp & 0xFFu);
}
static void wr_be16(uint8_t *b, uint32_t off, uint16_t w) {
    b[off] = (uint8_t)(w >> 8); b[off + 1] = (uint8_t)(w & 0xFFu);
}
static void wr_be32(uint8_t *b, uint32_t off, uint32_t l) {
    wr_be16(b, off, (uint16_t)(l >> 16)); wr_be16(b, off + 2u, (uint16_t)(l & 0xFFFFu));
}

/*
 * Build a 100% original open-source native MC68000 Sega Genesis cartridge ROM!
 * Exercises:
 *   - Authentic Sega Genesis Header + valid 68000 ROM checksum
 *   - H40 (320x224) VDP init, 4 CRAM palettes, 128 4bpp tiles (font + checkerboard + 2x2 ship)
 *   - Smooth diagonal Plane B scrolling via HScroll + VSRAM
 *   - Live Plane A HUD title + 60fps hex frame counter
 *   - D-Pad controlled 2x2 Golden Rocket/Star Sprite via authentic TH=1/TH=0 joypad reads
 *   - Real SN76489 PSG ($C00011) + YM2612 FM ($A04000..$A04001) sound on A / B / C / Start!
 */
bool jes68k_genesis_load_demo_rom(jes68k_genesis_t *gen) {
    const uint32_t ROM_LEN = 65536u;
    uint8_t *rom = (uint8_t *)calloc(1u, ROM_LEN);
    if (!rom) return false;

    /* 1. Data tables at fixed ROM addresses */
    const uint32_t ADDR_PAL    = 0x1000u; /* 64 CRAM words (128 bytes) */
    const uint32_t ADDR_TILES  = 0x1100u; /* 128 tiles * 32 bytes = 4096 bytes */
    const uint32_t ADDR_STR1   = 0x2200u;
    const uint32_t ADDR_STR2   = 0x2240u;
    const uint32_t ADDR_STR3   = 0x2280u;
    const uint32_t ADDR_STR4   = 0x22C0u;
    const uint32_t ADDR_VDPREG = 0x2300u;

    /* CRAM Palettes (9-bit 0x0BGR, bits 11..9=B, 7..5=G, 3..1=R) */
    static const uint16_t pal[64] = {
        /* Palette 0: Deep Sega Sky & Checkerboard */
        0x0400, 0x0620, 0x0840, 0x0A62, 0x0EE4, 0x0EEE, 0x02AE, 0x02C4,
        0x022E, 0x0A2A, 0x0E82, 0x0468, 0x0888, 0x0CCC, 0x008E, 0x0EEE,
        /* Palette 1: Crisp HUD Font & Rainbow Banner */
        0x0000, 0x0200, 0x0EEE, 0x02EE, 0x04E6, 0x026E, 0x022E, 0x0C4C,
        0x0EA2, 0x0EE4, 0x0888, 0x0CCC, 0x006A, 0x04AE, 0x06E2, 0x0EEE,
        /* Palette 2: Golden 68k Starfighter Sprite */
        0x0000, 0x0200, 0x02CE, 0x026E, 0x022E, 0x0EE4, 0x0EEE, 0x0EA2,
        0x04E6, 0x0888, 0x0CCC, 0x004A, 0x008E, 0x04AE, 0x08EC, 0x0EEE,
        /* Palette 3: Extra Accent */
        0x0000, 0x0200, 0x04E6, 0x0EE4, 0x02CE, 0x022E, 0x0C4C, 0x0EEE,
        0x0444, 0x0888, 0x0CCC, 0x0246, 0x0468, 0x068A, 0x08AC, 0x0EEE,
    };
    for (int i = 0; i < 64; i++) wr_be16(rom, ADDR_PAL + (uint32_t)i * 2u, pal[i]);

    /* Tile 1: solid color 1 */
    memset(rom + ADDR_TILES + 1u * 32u, 0x11, 32u);
    /* Tile 2: vibrant 8x8 Sega blue checkerboard (colors 1 & 2, subtle highlight 3) */
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x += 2) {
            uint8_t c0 = ((x < 4) ^ (y < 4)) ? 2u : 1u;
            uint8_t c1 = (((x + 1) < 4) ^ (y < 4)) ? 2u : 1u;
            if ((x == 0 || y == 0) && c0 == 2u) c0 = 3u;
            rom[ADDR_TILES + 2u * 32u + (uint32_t)y * 4u + (uint32_t)(x >> 1)] = (uint8_t)((c0 << 4) | c1);
        }
    }
    /* Tile 3: dark glass HUD backing box */
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 4; x++) {
            rom[ADDR_TILES + 3u * 32u + (uint32_t)y * 4u + (uint32_t)x] = 0x11u;
        }
    }
    /* Tiles 4..7: 16x16 (2x2) Golden 68k Starfighter Sprite (stored column-major for VDP!)
     * Tile 4 = Top-Left, Tile 5 = Bottom-Left, Tile 6 = Top-Right, Tile 7 = Bottom-Right */
    static const char *k_ship[16] = {
        ".......66.......",
        "......6556......",
        ".....655556.....",
        ".....622226.....",
        "....16266261....",
        "...1262552621...",
        "..122625526221..",
        ".12236222263221.",
        "1233362222633321",
        "1234462222644321",
        "1144412222144411",
        ".11111233211111.",
        ".....124421.....",
        "....134..431....",
        "....14....41....",
        "................",
    };
    for (int col_t = 0; col_t < 2; col_t++) {
        for (int row_t = 0; row_t < 2; row_t++) {
            uint32_t tbase = ADDR_TILES + (uint32_t)(4 + col_t * 2 + row_t) * 32u;
            for (int y = 0; y < 8; y++) {
                const char *s = k_ship[row_t * 8 + y] + col_t * 8;
                for (int x = 0; x < 8; x += 2) {
                    uint8_t c0 = (s[x] == '.')     ? 0u : (uint8_t)(s[x] - '0');
                    uint8_t c1 = (s[x + 1] == '.') ? 0u : (uint8_t)(s[x + 1] - '0');
                    rom[tbase + (uint32_t)y * 4u + (uint32_t)(x >> 1)] = (uint8_t)((c0 << 4) | c1);
                }
            }
        }
    }
    /* Tiles 8..13: 6-stripe JES/Apple Rainbow accents */
    static const uint8_t k_rb_col[6] = { 4u, 3u, 5u, 6u, 7u, 8u };
    for (int i = 0; i < 6; i++) {
        uint8_t c = k_rb_col[i];
        memset(rom + ADDR_TILES + (uint32_t)(8 + i) * 32u, (uint8_t)((c << 4) | c), 32u);
    }
    /* Tiles 32..127: 4bpp ASCII 8x8 bitmap font with dark drop-shadow (color 1) & bright fill (color 2) */
    for (int ch = 32; ch < 128; ch++) {
        uint32_t tbase = ADDR_TILES + (uint32_t)ch * 32u;
        for (int y = 0; y < 8; y++) {
            uint8_t row = JES68K_FONT8X8[ch - 32][y];
            uint8_t prv = (y > 0) ? JES68K_FONT8X8[ch - 32][y - 1] : 0u;
            for (int x = 0; x < 8; x += 2) {
                uint8_t p0 = ((row >> (7 - x)) & 1u) ? 2u : (((prv >> (7 - x)) & 1u) ? 1u : 0u);
                uint8_t p1 = ((row >> (6 - x)) & 1u) ? 2u : (((prv >> (6 - x)) & 1u) ? 1u : 0u);
                rom[tbase + (uint32_t)y * 4u + (uint32_t)(x >> 1)] = (uint8_t)((p0 << 4) | p1);
            }
        }
    }

    /* HUD text strings (NUL-terminated) */
    memcpy(rom + ADDR_STR1, "  JES-68K SEGA GENESIS (MC68000)", 33u);
    memcpy(rom + ADDR_STR2, "  VDP 320x224 + PSG + YM2612 FM ", 33u);
    memcpy(rom + ADDR_STR3, "  ARROWS: FLY   Z/X/C: A/B/C SFX", 33u);
    memcpy(rom + ADDR_STR4, "  DROP ANY .MD/.BIN/.GEN/.SMD!  ", 33u);

    /* VDP init register table (19 register commands) */
    static const uint16_t k_vdp_init[19] = {
        0x8004, /* R0: Mode 5 */
        0x8174, /* R1: DISP=1, VINT=1, DMA=1, M5=1 */
        0x8230, /* R2: Plane A @ 0xC000 */
        0x832C, /* R3: Window  @ 0xB000 */
        0x8407, /* R4: Plane B @ 0xE000 */
        0x857C, /* R5: SAT     @ 0xF800 */
        0x8700, /* R7: Backdrop = CRAM[0] */
        0x8AFF, /* R10: HInt counter */
        0x8B00, /* R11: Full-screen H/V scroll */
        0x8C81, /* R12: H40 (320x224) */
        0x8D3F, /* R13: HScroll @ 0xFC00 */
        0x8F02, /* R15: Auto-inc = 2 */
        0x9001, /* R16: Plane size 64x32 */
        0x9100, /* R17: Window H=0 */
        0x9200, /* R18: Window V=0 */
        0x9300, 0x9400, 0x9500, 0x9600
    };
    for (int i = 0; i < 19; i++) wr_be16(rom, ADDR_VDPREG + (uint32_t)i * 2u, k_vdp_init[i]);

    /* 2. Assemble Native 68000 Code @ 0x0200 */
    const uint32_t ADDR_RTE  = 0x01FCu;
    wr_be16(rom, ADDR_RTE, 0x4E73u); /* RTE */

    m68k_asm_t a = { rom, 0x0200u };

    /* VBlank ISR @ 0x0200: addq.w #1, ($0000).w ; move.w #1, ($0004).w ; rte */
    /* Wait: on 68000, short address ($0000).w sign-extends! $FF0000 is ($0000).l? NO, use .l ($00FF0000)! */
    const uint32_t ADDR_VINT = a.pc;
    a_w16(&a, 0x5279u); a_w32(&a, 0x00FF0000u); /* addq.w #1, $00FF0000 (frame_cnt) */
    a_w16(&a, 0x33FCu); a_w16(&a, 0x0001u); a_w32(&a, 0x00FF0004u); /* move.w #1, $00FF0004 (vblank_flag) */
    a_w16(&a, 0x4E73u); /* rte */

    /* Main Entry @ ADDR_MAIN */
    const uint32_t ADDR_MAIN = a.pc;
    /* move #$2700, sr */
    a_w16(&a, 0x46FCu); a_w16(&a, 0x2700u);
    /* lea $00C00004, a5 (VDP_CTRL) ; lea $00C00000, a6 (VDP_DATA) */
    a_w16(&a, 0x4BF9u); a_w32(&a, 0x00C00004u);
    a_w16(&a, 0x4DF9u); a_w32(&a, 0x00C00000u);

    /* Init VDP registers: lea ADDR_VDPREG, a0 ; moveq #18, d0 ; loop: move.w (a0)+, (a5) ; dbf d0, loop */
    a_w16(&a, 0x41F9u); a_w32(&a, ADDR_VDPREG);
    a_w16(&a, 0x7012u); /* moveq #18, d0 */
    uint32_t lbl_vreg = a.pc;
    a_w16(&a, 0x3A98u); /* move.w (a0)+, (a5) */
    a_w16(&a, 0x51C8u); a_w16(&a, (uint16_t)(lbl_vreg - a.pc)); /* dbf d0, lbl_vreg */

    /* Load 64 CRAM words: move.l #$C0000000, (a5) ; lea ADDR_PAL, a0 ; moveq #63, d0 ; loop */
    a_w16(&a, 0x2ABC); a_w32(&a, 0xC0000000u);
    a_w16(&a, 0x41F9u); a_w32(&a, ADDR_PAL);
    a_w16(&a, 0x703Fu);
    uint32_t lbl_pal = a.pc;
    a_w16(&a, 0x3C98u); /* move.w (a0)+, (a6) */
    a_w16(&a, 0x51C8u); a_w16(&a, (uint16_t)(lbl_pal - a.pc));

    /* Load 128 tiles (2048 words) into VRAM @ 0x0000: move.l #$40000000, (a5) */
    a_w16(&a, 0x2ABC); a_w32(&a, 0x40000000u);
    a_w16(&a, 0x41F9u); a_w32(&a, ADDR_TILES);
    a_w16(&a, 0x303Cu); a_w16(&a, 2047u); /* move.w #2047, d0 */
    uint32_t lbl_tile = a.pc;
    a_w16(&a, 0x3C98u);
    a_w16(&a, 0x51C8u); a_w16(&a, (uint16_t)(lbl_tile - a.pc));

    /* Fill Plane B (VRAM 0xE000 -> cmd 0x60000003) with 64x32 = 2048 checkerboard tiles (tile #2, pal 0) */
    a_w16(&a, 0x2ABC); a_w32(&a, 0x60000003u);
    a_w16(&a, 0x303Cu); a_w16(&a, 2047u);
    uint32_t lbl_plb = a.pc;
    a_w16(&a, 0x3CBCu); a_w16(&a, 0x0002u); /* move.w #$0002, (a6) */
    a_w16(&a, 0x51C8u); a_w16(&a, (uint16_t)(lbl_plb - a.pc));

    /* Clear Plane A (VRAM 0xC000 -> cmd 0x40000003) with 2048 blank tiles */
    a_w16(&a, 0x2ABC); a_w32(&a, 0x40000003u);
    a_w16(&a, 0x303Cu); a_w16(&a, 2047u);
    uint32_t lbl_pla = a.pc;
    a_w16(&a, 0x3CBCu); a_w16(&a, 0x0000u);
    a_w16(&a, 0x51C8u); a_w16(&a, (uint16_t)(lbl_pla - a.pc));

    /* Draw 6 Rainbow Stripes on Plane A Row 1 Cols 4..35 (VRAM 0xC000 + 1*128 + 8 = 0xC088 -> cmd 0x40880003) */
    a_w16(&a, 0x2ABC); a_w32(&a, 0x40880003u);
    a_w16(&a, 0x701Du); /* 30 tiles */
    a_w16(&a, 0x7208u); /* moveq #8, d1 */
    uint32_t lbl_rb = a.pc;
    a_w16(&a, 0x3401u); /* move.w d1, d2 */
    a_w16(&a, 0x0042u); a_w16(&a, 0xA000u); /* ori.w #$A000, d2 (pri=1, pal=1) */
    a_w16(&a, 0x3C82u); /* move.w d2, (a6) */
    a_w16(&a, 0x5241u); /* addq.w #1, d1 */
    a_w16(&a, 0x0C41u); a_w16(&a, 14u); /* cmpi.w #14, d1 */
    a_w16(&a, 0x6602u); /* bne.s +2 */
    a_w16(&a, 0x7208u); /* moveq #8, d1 */
    a_w16(&a, 0x51C8u); a_w16(&a, (uint16_t)(lbl_rb - a.pc));

    /* Helper macro inline: print string at (addr, row, col) to Plane A with pri=1, pal=1 (0xA000) */
    const uint32_t str_addrs[4] = { ADDR_STR1, ADDR_STR2, ADDR_STR3, ADDR_STR4 };
    const uint32_t str_vram[4]  = { 0xC000u + 2u * 128u + 4u * 2u,
                                    0xC000u + 4u * 128u + 4u * 2u,
                                    0xC000u + 23u * 128u + 4u * 2u,
                                    0xC000u + 25u * 128u + 4u * 2u };
    for (int s = 0; s < 4; s++) {
        uint32_t va  = str_vram[s];
        uint32_t cmd = ((va & 0x3FFFu) << 16) | 0x40000000u | ((va >> 14) & 3u);
        a_w16(&a, 0x2ABCu); a_w32(&a, cmd); /* move.l #cmd, (a5) */
        a_w16(&a, 0x41F9u); a_w32(&a, str_addrs[s]);
        a_w16(&a, 0x701Fu); /* 32 chars */
        uint32_t lbl_s = a.pc;
        a_w16(&a, 0x7200u); /* moveq #0, d1 */
        a_w16(&a, 0x1218u); /* move.b (a0)+, d1 */
        a_w16(&a, 0x0041u); a_w16(&a, 0xA000u); /* ori.w #$A000, d1 (pri=1, pal=1) */
        a_w16(&a, 0x3C81u); /* move.w d1, (a6) */
        a_w16(&a, 0x51C8u); a_w16(&a, (uint16_t)(lbl_s - a.pc));
    }

    /* Setup Joypad 1 TH pin as output: move.b #$40, $00A10009 */
    a_w16(&a, 0x13FCu); a_w16(&a, 0x0040u); a_w32(&a, 0x00A10009u);

    /* The YM2612 shares its reset with the Z80: stop the Z80 (BUSREQ), then release the reset, or the real chip
     * ignores everything written to it. The Z80 stays stopped; this cartridge has no program for it. */
    a_w16(&a, 0x33FCu); a_w16(&a, 0x0100u); a_w32(&a, 0x00A11100u); /* move.w #$0100, $00A11100 */
    a_w16(&a, 0x33FCu); a_w16(&a, 0x0100u); a_w32(&a, 0x00A11200u); /* move.w #$0100, $00A11200 */

    /* Init YM2612 Channel 0 FM synth patch (bright electric brass/lead!) */
    static const uint8_t k_ym_patch[][2] = {
        { 0xB0, 0x34 }, /* Alg 4 (2-op + 2-op), FB=6 */
        { 0xB4, 0xC0 }, /* L + R Pan */
        { 0x30, 0x02 }, { 0x40, 0x1C }, { 0x50, 0x1F }, { 0x60, 0x0A }, { 0x80, 0x4F },
        { 0x38, 0x01 }, { 0x48, 0x08 }, { 0x58, 0x1F }, { 0x68, 0x06 }, { 0x88, 0x2F },
        { 0x34, 0x03 }, { 0x44, 0x24 }, { 0x54, 0x1F }, { 0x64, 0x0C }, { 0x84, 0x5F },
        { 0x3C, 0x01 }, { 0x4C, 0x0A }, { 0x5C, 0x1F }, { 0x6C, 0x08 }, { 0x8C, 0x2F },
    };
    for (size_t i = 0; i < sizeof(k_ym_patch) / sizeof(k_ym_patch[0]); i++) {
        a_w16(&a, 0x13FCu); a_w16(&a, k_ym_patch[i][0]); a_w32(&a, 0x00A04000u);
        a_w16(&a, 0x13FCu); a_w16(&a, k_ym_patch[i][1]); a_w32(&a, 0x00A04001u);
    }

    /* Init player sprite coordinates in WRAM: X=152 ($FF0010), Y=104 ($FF0012), prev_btn=0 ($FF0014) */
    a_w16(&a, 0x33FCu); a_w16(&a, 152u); a_w32(&a, 0x00FF0010u);
    a_w16(&a, 0x33FCu); a_w16(&a, 104u); a_w32(&a, 0x00FF0012u);
    a_w16(&a, 0x33FCu); a_w16(&a, 0u);   a_w32(&a, 0x00FF0014u);

    /* Enable VBlank interrupts: move #$2000, sr */
    a_w16(&a, 0x46FCu); a_w16(&a, 0x2000u);

    /* === 60 Hz Main Loop === */
    uint32_t lbl_loop = a.pc;
    /* Wait for VBlank flag ($00FF0004 != 0) */
    a_w16(&a, 0x4A79u); a_w32(&a, 0x00FF0004u); /* tst.w $00FF0004 */
    a_w16(&a, 0x67F8u); /* beq.s -8 */
    a_w16(&a, 0x4279u); a_w32(&a, 0x00FF0004u); /* clr.w $00FF0004 */

    /* Read Joypad 1 into D3 (active-HIGH: bit0=U,1=D,2=L,3=R,4=B,5=C,6=A,7=Start) */
    a_w16(&a, 0x13FCu); a_w16(&a, 0x0040u); a_w32(&a, 0x00A10003u); /* TH=1 */
    a_w16(&a, 0x4E71u); a_w16(&a, 0x4E71u); /* nop; nop */
    a_w16(&a, 0x1639u); a_w32(&a, 0x00A10003u); /* move.b $A10003, d3 */
    a_w16(&a, 0x0243u); a_w16(&a, 0x003Fu);     /* andi.w #$003F, d3 */
    a_w16(&a, 0x13FCu); a_w16(&a, 0x0000u); a_w32(&a, 0x00A10003u); /* TH=0 */
    a_w16(&a, 0x4E71u); a_w16(&a, 0x4E71u);
    a_w16(&a, 0x1839u); a_w32(&a, 0x00A10003u); /* move.b $A10003, d4 */
    a_w16(&a, 0x0244u); a_w16(&a, 0x0030u);     /* andi.w #$0030, d4 (A, Start) */
    a_w16(&a, 0xE54Cu);                         /* lsl.w #2, d4 -> bits 6,7 */
    a_w16(&a, 0x8644u);                         /* or.w d4, d3 */
    a_w16(&a, 0x0A43u); a_w16(&a, 0x00FFu);     /* eori.w #$00FF, d3 (active-high!) */

    /* Update Sprite X/Y from D-Pad (D3 bits 0..3: U/D/L/R) */
    a_w16(&a, 0x3039u); a_w32(&a, 0x00FF0010u); /* move.w X, d0 */
    a_w16(&a, 0x3239u); a_w32(&a, 0x00FF0012u); /* move.w Y, d1 */
    /* Up (bit 0) */
    a_w16(&a, 0x0803u); a_w16(&a, 0u);          /* btst #0, d3 */
    a_w16(&a, 0x6708u);                         /* beq.s +8 */
    a_w16(&a, 0x0C41u); a_w16(&a, 48u);         /* cmpi.w #48, d1 */
    a_w16(&a, 0x6F02u);                         /* ble.s +2 */
    a_w16(&a, 0x5541u);                         /* subq.w #2, d1 */
    /* Down (bit 1) */
    a_w16(&a, 0x0803u); a_w16(&a, 1u);
    a_w16(&a, 0x6708u);
    a_w16(&a, 0x0C41u); a_w16(&a, 168u);
    a_w16(&a, 0x6C02u);                         /* bge.s +2 */
    a_w16(&a, 0x5441u);                         /* addq.w #2, d1 */
    /* Left (bit 2) */
    a_w16(&a, 0x0803u); a_w16(&a, 2u);
    a_w16(&a, 0x6708u);
    a_w16(&a, 0x0C40u); a_w16(&a, 16u);
    a_w16(&a, 0x6F02u);
    a_w16(&a, 0x5540u);                         /* subq.w #2, d0 */
    /* Right (bit 3) */
    a_w16(&a, 0x0803u); a_w16(&a, 3u);
    a_w16(&a, 0x6708u);
    a_w16(&a, 0x0C40u); a_w16(&a, 288u);
    a_w16(&a, 0x6C02u);
    a_w16(&a, 0x5440u);                         /* addq.w #2, d0 */
    /* Save X, Y */
    a_w16(&a, 0x33C0u); a_w32(&a, 0x00FF0010u);
    a_w16(&a, 0x33C1u); a_w32(&a, 0x00FF0012u);

    /* Write Sprite 0 (2x2 starfighter, tile 4, pal 2, pri 1) to SAT @ VRAM 0xF800 (cmd 0x78000003) */
    a_w16(&a, 0x2ABCu); a_w32(&a, 0x78000003u);
    a_w16(&a, 0x0641u); a_w16(&a, 128u);        /* addi.w #128, d1 (VDP Y) */
    a_w16(&a, 0x3C81u);                         /* move.w d1, (a6) */
    a_w16(&a, 0x3CBCu); a_w16(&a, 0x0500u);     /* size 2x2 (0x05), link=0 */
    a_w16(&a, 0x3CBCu); a_w16(&a, 0xC004u);     /* pri=1, pal=2 (0xC000) | tile 4 */
    a_w16(&a, 0x0640u); a_w16(&a, 128u);        /* addi.w #128, d0 (VDP X) */
    a_w16(&a, 0x3C80u);                         /* move.w d0, (a6) */

    /* Scroll Plane B diagonally via HScroll (VRAM 0xFC00 -> cmd 0x7C000003) & VSRAM (cmd 0x40000010) */
    a_w16(&a, 0x3039u); a_w32(&a, 0x00FF0000u); /* move.w frame_cnt, d0 */
    a_w16(&a, 0x2ABCu); a_w32(&a, 0x7C000003u); /* HScroll @ 0xFC00 */
    a_w16(&a, 0x3CBCu); a_w16(&a, 0x0000u);     /* Plane A HScroll = 0 */
    a_w16(&a, 0x3C80u);                         /* Plane B HScroll = frame_cnt */
    a_w16(&a, 0x2ABCu); a_w32(&a, 0x40000010u); /* VSRAM @ 0x0000 */
    a_w16(&a, 0x3CBCu); a_w16(&a, 0x0000u);     /* Plane A VScroll = 0 */
    a_w16(&a, 0xE248u);                         /* lsr.w #1, d0 */
    a_w16(&a, 0x3C80u);                         /* Plane B VScroll = frame_cnt / 2 */

    /* Audio SFX on buttons A(6), B(4), C(5), Start(7): trigger PSG + YM2612 on rising edge! */
    a_w16(&a, 0x3439u); a_w32(&a, 0x00FF0014u); /* move.w prev_btn, d2 */
    a_w16(&a, 0x33C3u); a_w32(&a, 0x00FF0014u); /* move.w d3, prev_btn */
    a_w16(&a, 0x4642u);                         /* not.w d2 */
    a_w16(&a, 0xC443u);                         /* and.w d3, d2 (newly pressed!) */
    /* If any of A/B/C/Start newly pressed (bits 4..7): play YM2612 + PSG tone */
    a_w16(&a, 0x0242u); a_w16(&a, 0x00F0u);     /* andi.w #$00F0, d2 */
    a_w16(&a, 0x6700u); uint32_t patch_nosfx = a.pc; a_w16(&a, 0u); /* beq.w skip_sfx */
    /* Pick pitch based on button: PSG ch0 tone + vol=4, YM2612 ch0 key-on */
    a_w16(&a, 0x13FCu); a_w16(&a, 0x008Au); a_w32(&a, 0x00C00011u); /* PSG ch0 tone lo */
    a_w16(&a, 0x13FCu); a_w16(&a, 0x000Fu); a_w32(&a, 0x00C00011u); /* PSG ch0 tone hi (~440 Hz) */
    a_w16(&a, 0x13FCu); a_w16(&a, 0x0093u); a_w32(&a, 0x00C00011u); /* PSG ch0 vol=3 */
    a_w16(&a, 0x13FCu); a_w16(&a, 0x00A4u); a_w32(&a, 0x00A04000u);
    a_w16(&a, 0x13FCu); a_w16(&a, 0x0022u); a_w32(&a, 0x00A04001u); /* Block 4, Fnum hi */
    a_w16(&a, 0x13FCu); a_w16(&a, 0x00A0u); a_w32(&a, 0x00A04000u);
    a_w16(&a, 0x13FCu); a_w16(&a, 0x0080u); a_w32(&a, 0x00A04001u); /* Fnum lo */
    a_w16(&a, 0x13FCu); a_w16(&a, 0x0028u); a_w32(&a, 0x00A04000u);
    a_w16(&a, 0x13FCu); a_w16(&a, 0x00F0u); a_w32(&a, 0x00A04001u); /* Key-on ch0 all ops */
    uint32_t lbl_nosfx = a.pc;
    a_patch16(&a, patch_nosfx, (int16_t)(lbl_nosfx - patch_nosfx));

    /* If NO action button currently held (d3 & 0xF0 == 0), mute PSG & key-off YM2612 */
    a_w16(&a, 0x3403u);                         /* move.w d3, d2 */
    a_w16(&a, 0x0242u); a_w16(&a, 0x00F0u);
    a_w16(&a, 0x6600u); uint32_t patch_keep = a.pc; a_w16(&a, 0u); /* bne.w keep_sfx */
    a_w16(&a, 0x13FCu); a_w16(&a, 0x009Fu); a_w32(&a, 0x00C00011u); /* PSG ch0 mute */
    a_w16(&a, 0x13FCu); a_w16(&a, 0x0028u); a_w32(&a, 0x00A04000u);
    a_w16(&a, 0x13FCu); a_w16(&a, 0x0000u); a_w32(&a, 0x00A04001u); /* Key-off ch0 */
    uint32_t lbl_keep = a.pc;
    a_patch16(&a, patch_keep, (int16_t)(lbl_keep - patch_keep));

    /* Jump back to main loop: jmp lbl_loop */
    a_w16(&a, 0x4EF9u); a_w32(&a, lbl_loop);

    /* 3. Populate 68000 Exception Vectors (0x000..0x0FF) & Authentic Genesis Header (0x100..0x1FF) */
    wr_be32(rom, 0x000u, 0x00FFFFF0u); /* Initial SSP */
    wr_be32(rom, 0x004u, ADDR_MAIN);   /* Initial PC */
    for (uint32_t v = 2u; v < 64u; v++) wr_be32(rom, v * 4u, ADDR_RTE);
    wr_be32(rom, 0x078u, ADDR_VINT);   /* Level 6 Autovector = VBlank ISR */

    memcpy(rom + 0x100u, "SEGA GENESIS    ", 16u);
    memcpy(rom + 0x110u, "(C)JES68K 2026  ", 16u);
    memcpy(rom + 0x120u, "JES-68K GENESIS DEMO CART                       ", 48u);
    memcpy(rom + 0x150u, "JES-68K GENESIS DEMO CART                       ", 48u);
    memcpy(rom + 0x180u, "GM JES-0016-00", 14u);
    memcpy(rom + 0x190u, "J               ", 16u);
    wr_be32(rom, 0x1A0u, 0x00000000u);
    wr_be32(rom, 0x1A4u, ROM_LEN - 1u);
    wr_be32(rom, 0x1A8u, 0x00FF0000u);
    wr_be32(rom, 0x1ACu, 0x00FFFFFFu);
    memcpy(rom + 0x1F0u, "JUE             ", 16u);

    /* Compute authentic 16-bit Genesis ROM checksum over 0x0200..ROM_LEN */
    uint16_t csum = 0u;
    for (uint32_t i = 0x200u; i < ROM_LEN; i += 2u) {
        csum = (uint16_t)(csum + (uint16_t)(((uint16_t)rom[i] << 8) | rom[i + 1u]));
    }
    wr_be16(rom, 0x18Eu, csum);

    bool ok = jes68k_genesis_load_rom(gen, rom, ROM_LEN);
    free(rom);
    if (ok) gen->is_demo_rom = true;
    return ok;
}
