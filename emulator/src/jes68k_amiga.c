/*
 * JES-68K — Commodore Amiga 3000 (MC68030 + ECS Agnus/Denise/Paula)
 *
 * Authentic A3000 chipset implementation engineered to boot BOTH open-source
 * AROS m68k Kickstart ROMs and real Commodore Amiga 3000 Kickstart 2.04 / 3.1
 * + standard 880 KB .ADF Workbench / game floppy disks!
 */
#include "jes68k_amiga.h"
#include "jes68k_emu.h"
#include "m68k.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * 1. Big-Endian Chip RAM Helpers & Color Conversion
 * ============================================================================ */
static inline uint16_t chip_r16(const uint8_t *ram, uint32_t addr) {
    addr &= (JES68K_AMIGA_CHIP_SIZE - 2u);
    return (uint16_t)(((uint16_t)ram[addr] << 8) | ram[addr + 1u]);
}

static inline void chip_w16(uint8_t *ram, uint32_t addr, uint16_t val) {
    addr &= (JES68K_AMIGA_CHIP_SIZE - 2u);
    ram[addr]      = (uint8_t)(val >> 8);
    ram[addr + 1u] = (uint8_t)(val & 0xFFu);
}

static inline uint32_t amiga_rgb12_to_rgba(uint16_t c) {
    uint32_t r = ((c >> 8) & 0xFu) * 17u;
    uint32_t g = ((c >> 4) & 0xFu) * 17u;
    uint32_t b = (c & 0xFu) * 17u;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

static inline uint32_t amiga_ehb_to_rgba(uint16_t c) {
    uint32_t r = (((c >> 8) & 0xFu) * 17u) >> 1;
    uint32_t g = (((c >> 4) & 0xFu) * 17u) >> 1;
    uint32_t b = ((c & 0xFu) * 17u) >> 1;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

/* ============================================================================
 * 2. Interrupt Priority Calculation (Paula INTENA/INTREQ + CIA-A/CIA-B)
 * ============================================================================ */
static void amiga_update_cia_irqs(jes68k_amiga_t *a) {
    if ((a->ciaa.icr_data & a->ciaa.icr_mask & 0x1Fu) ||
        ((a->sdmac_istr & 0x50u) && (a->sdmac_cntr & 0x04u))) {
        a->intreq |= (1u << 3);  /* PORTS -> Level 2 (CIA-A + A3000 SuperDMAC SCSI) */
    }
    if (a->ciab.icr_data & a->ciab.icr_mask & 0x1Fu) {
        a->intreq |= (1u << 13); /* EXTER -> Level 6 */
    }
}

int jes68k_amiga_active_ipl(const jes68k_amiga_t *a) {
    if (!a || !a->rom_loaded) return 0;
    if (!(a->intena & 0x4000u)) return 0; /* INTEN master enable */
    uint16_t active = a->intena & a->intreq;
    if (active & 0x2000u) return 6; /* bit 13: EXTER (CIA-B) */
    if (active & 0x1800u) return 5; /* bits 12..11: DSKSYN, RBF */
    if (active & 0x0780u) return 4; /* bits 10..7: AUD3..0 */
    if (active & 0x0070u) return 3; /* bits 6..4: BLIT, VERTB, COPER */
    if (active & 0x0008u) return 2; /* bit 3: PORTS (CIA-A) */
    if (active & 0x0007u) return 1; /* bits 2..0: SOFT, DSKBLK, TBE */
    return 0;
}

/* ============================================================================
 * 3. MOS 8520 CIA Timers, TOD, Keyboard Handshake & Floppy Control
 * ============================================================================ */
static void cia_raise_irq(jes68k_amiga_t *a, jes68k_cia8520_t *cia, bool is_ciab, uint8_t bit) {
    cia->icr_data |= bit;
    if (cia->icr_data & cia->icr_mask & 0x1Fu) {
        a->intreq |= is_ciab ? (1u << 13) : (1u << 3);
    }
}

static void cia_tick_eclk(jes68k_amiga_t *a, jes68k_cia8520_t *cia, bool is_ciab, uint32_t e_ticks) {
    if (e_ticks == 0u) return;

    /* Timer A (counts E-clock when CRA bit 0 = 1 and INMODE bit 5 = 0) */
    uint32_t ta_underflows = 0u;
    if ((cia->cra & 0x01u) && !(cia->cra & 0x20u)) {
        uint32_t rem = e_ticks;
        while (rem > 0u) {
            if (rem >= (uint32_t)cia->ta + 1u) {
                rem -= (uint32_t)cia->ta + 1u;
                cia->ta = cia->ta_latch;
                ta_underflows++;
                cia_raise_irq(a, cia, is_ciab, 0x01u);
                if (cia->cra & 0x08u) { /* One-shot */
                    cia->cra &= (uint8_t)~0x01u;
                    break;
                }
            } else {
                cia->ta = (uint16_t)(cia->ta - rem);
                rem = 0u;
            }
        }
    }

    /* Timer B (CRB bit 0 = 1; INMODE bits 6:5: 00 = E-clock, 10 = Timer A underflow) */
    if (cia->crb & 0x01u) {
        uint8_t inmode = (cia->crb >> 5) & 0x03u;
        uint32_t rem = (inmode == 0u) ? e_ticks : (inmode == 2u ? ta_underflows : 0u);
        while (rem > 0u) {
            if (rem >= (uint32_t)cia->tb + 1u) {
                rem -= (uint32_t)cia->tb + 1u;
                cia->tb = cia->tb_latch;
                cia_raise_irq(a, cia, is_ciab, 0x02u);
                if (cia->crb & 0x08u) { /* One-shot */
                    cia->crb &= (uint8_t)~0x01u;
                    break;
                }
            } else {
                cia->tb = (uint16_t)(cia->tb - rem);
                rem = 0u;
            }
        }
    }
}

static void cia_tick_tod(jes68k_amiga_t *a, jes68k_cia8520_t *cia, bool is_ciab) {
    if (cia->tod_stopped) return;
    cia->tod = (cia->tod + 1u) & 0x00FFFFFFu;
    if (cia->tod == cia->tod_alarm) {
        cia_raise_irq(a, cia, is_ciab, 0x04u);
    }
}

static void amiga_kbd_try_send(jes68k_amiga_t *a) {
    if (a->kbd_wait_ack || a->kbd_cnt == 0u) return;
    /* Only shift into CIA-A SDR when SPMODE = 0 (input mode) */
    if (a->ciaa.cra & 0x40u) return;
    uint8_t raw = a->kbd_q[a->kbd_head];
    a->kbd_head = (uint8_t)((a->kbd_head + 1u) % JES68K_AMIGA_KBD_Q_SIZE);
    a->kbd_cnt--;
    /* Amiga keyboard protocol: rotate left by 1 (bit0 = up/down), then bitwise invert! */
    uint8_t encoded = (uint8_t)~(((raw << 1) & 0xFEu) | ((raw >> 7) & 0x01u));
    a->ciaa.sdr = encoded;
    a->kbd_wait_ack = true;
    a->kbd_ack_timeout = 12u; /* Fallback release after 12 frames if OS doesn't handshake */
    cia_raise_irq(a, &a->ciaa, false, 0x08u); /* SP serial port IRQ -> Level 2 */
}

/* ============================================================================
 * 4. Standard Amiga 880 KB .ADF -> MFM Track Encoder (Paula DF0: DMA)
 * ============================================================================ */
static uint32_t mfm_add_clock_bits(uint32_t prev_bit, uint32_t data16) {
    /* Interleave 16 data bits with 16 MFM clock bits -> 32-bit MFM longword */
    uint32_t out = 0u;
    for (int i = 15; i >= 0; i--) {
        uint32_t d = (data16 >> i) & 1u;
        uint32_t c = (prev_bit == 0u && d == 0u) ? 1u : 0u;
        out = (out << 2) | (c << 1) | d;
        prev_bit = d;
    }
    return out;
}

static void mfm_encode_long(uint8_t *dst, uint32_t *pos, uint32_t *prev_bit, uint32_t odd_even_bits) {
    /* Encode 32 bits as two 16-bit MFM halves (4 bytes) */
    uint32_t hi = mfm_add_clock_bits(*prev_bit, (odd_even_bits >> 16) & 0xFFFFu);
    *prev_bit = hi & 1u;
    uint32_t lo = mfm_add_clock_bits(*prev_bit, odd_even_bits & 0xFFFFu);
    *prev_bit = lo & 1u;
    uint32_t p = *pos;
    dst[p + 0u] = (uint8_t)(hi >> 24);
    dst[p + 1u] = (uint8_t)(hi >> 16);
    dst[p + 2u] = (uint8_t)(hi >> 8);
    dst[p + 3u] = (uint8_t)(hi & 0xFFu);
    dst[p + 4u] = (uint8_t)(lo >> 24);
    dst[p + 5u] = (uint8_t)(lo >> 16);
    dst[p + 6u] = (uint8_t)(lo >> 8);
    dst[p + 7u] = (uint8_t)(lo & 0xFFu);
    *pos = p + 8u;
}

static void mfm_put_be32_raw(uint8_t *dst, uint32_t *pos, uint32_t *prev_bit, uint32_t w) {
    uint32_t p = *pos;
    dst[p + 0u] = (uint8_t)(w >> 24);
    dst[p + 1u] = (uint8_t)(w >> 16);
    dst[p + 2u] = (uint8_t)(w >> 8);
    dst[p + 3u] = (uint8_t)(w & 0xFFu);
    *prev_bit = w & 1u;
    *pos = p + 4u;
}

static void mfm_encode_amiga_block(uint8_t *dst, uint32_t *pos, uint32_t *prev_bit,
                                   const uint8_t *src, uint32_t n_bytes) {
    /* Amiga odd-then-even MFM encoding: first all odd bits (bits 31,29..1), then even bits (30,28..0) */
    for (int pass = 0; pass < 2; pass++) {
        uint32_t shift = (pass == 0) ? 1u : 0u;
        for (uint32_t i = 0u; i < n_bytes; i += 2u) {
            uint16_t raw = (uint16_t)(((uint16_t)src[i] << 8) | src[i + 1u]);
            uint16_t bits8 = 0u;
            for (int b = 7; b >= 0; b--) {
                bits8 = (uint16_t)((bits8 << 1) | ((raw >> (b * 2 + (int)shift)) & 1u));
            }
            /* Pack 2 bytes -> 16 MFM bits (2 output bytes) */
            uint32_t mfm16 = 0u;
            for (int b = 7; b >= 0; b--) {
                uint32_t d = (bits8 >> b) & 1u;
                uint32_t c = (*prev_bit == 0u && d == 0u) ? 1u : 0u;
                mfm16 = (mfm16 << 2) | (c << 1) | d;
                *prev_bit = d;
            }
            uint32_t p = *pos;
            dst[p + 0u] = (uint8_t)(mfm16 >> 8);
            dst[p + 1u] = (uint8_t)(mfm16 & 0xFFu);
            *pos = p + 2u;
        }
    }
}

static void amiga_df0_build_track(jes68k_amiga_floppy_t *f) {
    if (!f->inserted || !f->adf) {
        memset(f->mfm_track, 0xAA, 11968u);
        f->mfm_len = 11968u;
        f->mfm_cyl = -1;
        return;
    }
    if (f->mfm_cyl == (int)f->cyl && f->mfm_side == (int)f->side) return;

    uint32_t pos = 0u;
    uint32_t prev = 0u;
    uint32_t trk_num = (uint32_t)f->cyl * 2u + (uint32_t)f->side;

    /* 11 AmigaDOS sectors x 1088 MFM bytes = 11,968 bytes + 700-byte track gap */
    for (uint32_t sec = 0u; sec < 11u; sec++) {
        /* 0xAAAA_AAAA preamble + 0x4489_4489 sync mark */
        mfm_put_be32_raw(f->mfm_track, &pos, &prev, 0xAAAAAAAAu);
        mfm_put_be32_raw(f->mfm_track, &pos, &prev, 0x44894489u);

        uint32_t sec_start = pos;
        uint8_t hdr[20];
        memset(hdr, 0, sizeof(hdr));
        hdr[0] = 0xFFu;
        hdr[1] = (uint8_t)trk_num;
        hdr[2] = (uint8_t)sec;
        hdr[3] = (uint8_t)(11u - sec);

        /* Encode 4-byte info (8 MFM bytes) + 16-byte label (32 MFM bytes) */
        mfm_encode_amiga_block(f->mfm_track, &pos, &prev, hdr, 4u);
        mfm_encode_amiga_block(f->mfm_track, &pos, &prev, hdr + 4u, 16u);

        /* Header checksum: XOR of all 10 MFM longwords of info+label masked with 0x55555555 */
        uint32_t hsum = 0u;
        for (uint32_t i = 0u; i < 40u; i += 4u) {
            uint32_t w = ((uint32_t)f->mfm_track[sec_start + i] << 24) |
                         ((uint32_t)f->mfm_track[sec_start + i + 1u] << 16) |
                         ((uint32_t)f->mfm_track[sec_start + i + 2u] << 8) |
                         (uint32_t)f->mfm_track[sec_start + i + 3u];
            hsum ^= w;
        }
        hsum &= 0x55555555u;
        uint8_t hsum_b[4] = { (uint8_t)(hsum >> 24), (uint8_t)(hsum >> 16), (uint8_t)(hsum >> 8), (uint8_t)hsum };
        mfm_encode_amiga_block(f->mfm_track, &pos, &prev, hsum_b, 4u);

        /* Reserve 8 bytes for data checksum, encode 512-byte sector payload (1024 MFM bytes) */
        uint32_t dsum_pos = pos;
        pos += 8u;
        uint32_t data_start = pos;
        uint32_t adf_off = (trk_num * 11u + sec) * 512u;
        uint8_t sec_buf[512];
        if (adf_off + 512u <= f->adf_size) {
            memcpy(sec_buf, f->adf + adf_off, 512u);
        } else {
            memset(sec_buf, 0, sizeof(sec_buf));
        }
        uint32_t prev_before_data = prev;
        mfm_encode_amiga_block(f->mfm_track, &pos, &prev, sec_buf, 512u);

        /* Compute data checksum across 256 MFM longwords */
        uint32_t dsum = 0u;
        for (uint32_t i = 0u; i < 1024u; i += 4u) {
            uint32_t w = ((uint32_t)f->mfm_track[data_start + i] << 24) |
                         ((uint32_t)f->mfm_track[data_start + i + 1u] << 16) |
                         ((uint32_t)f->mfm_track[data_start + i + 2u] << 8) |
                         (uint32_t)f->mfm_track[data_start + i + 3u];
            dsum ^= w;
        }
        dsum &= 0x55555555u;
        uint8_t dsum_b[4] = { (uint8_t)(dsum >> 24), (uint8_t)(dsum >> 16), (uint8_t)(dsum >> 8), (uint8_t)dsum };
        uint32_t tmp_pos = dsum_pos;
        uint32_t tmp_prev = prev_before_data;
        mfm_encode_amiga_block(f->mfm_track, &tmp_pos, &tmp_prev, dsum_b, 4u);
    }
    /* Gap padding to standard ~12,668 bytes */
    while (pos < 12668u) {
        f->mfm_track[pos++] = 0xAAu;
    }
    f->mfm_len = pos;
    f->mfm_cyl = (int)f->cyl;
    f->mfm_side = (int)f->side;
    (void)mfm_encode_long;
}

static void amiga_df0_run_dma(jes68k_emu_t *emu) {
    jes68k_amiga_t *a = &emu->amiga;
    jes68k_amiga_floppy_t *f = &a->df0;
    if ((a->dmacon & 0x0210u) != 0x0210u) return; /* DMAEN + DSKEN */
    uint32_t words = (uint32_t)(f->dsklen & 0x3FFFu);
    if (words == 0u) return;

    if (f->dsklen & 0x4000u) {
        /* Disk write (stub: acknowledge cleanly without corrupting host image) */
        f->dskpt = (f->dskpt + words * 2u) & (JES68K_AMIGA_CHIP_SIZE - 2u);
        a->intreq |= (1u << 1); /* DSKBLK */
        return;
    }

    amiga_df0_build_track(f);
    uint32_t start_off = f->track_pos % f->mfm_len;
    /* If WORDSYNC (ADKCON bit 10) enabled, align right after 0x4489 sync mark! */
    if ((a->adkcon & 0x0400u) && f->inserted) {
        uint8_t sh = (uint8_t)(f->dsksync >> 8);
        uint8_t sl = (uint8_t)(f->dsksync & 0xFFu);
        for (uint32_t i = 0u; i < f->mfm_len; i++) {
            uint32_t idx = (start_off + i) % f->mfm_len;
            uint32_t nxt = (idx + 1u) % f->mfm_len;
            if (f->mfm_track[idx] == sh && f->mfm_track[nxt] == sl) {
                start_off = (idx + 2u) % f->mfm_len;
                a->intreq |= (1u << 12); /* DSKSYN */
                break;
            }
        }
    }

    for (uint32_t w = 0u; w < words; w++) {
        uint32_t i0 = (start_off + w * 2u) % f->mfm_len;
        uint32_t i1 = (i0 + 1u) % f->mfm_len;
        uint16_t val = (uint16_t)(((uint16_t)f->mfm_track[i0] << 8) | f->mfm_track[i1]);
        chip_w16(emu->ram, f->dskpt, val);
        f->dskpt = (f->dskpt + 2u) & (JES68K_AMIGA_CHIP_SIZE - 2u);
    }
    f->track_pos = (start_off + words * 2u) % f->mfm_len;
    a->intreq |= (1u << 1); /* DSKBLK */
}

static void amiga_ciab_prb_write(jes68k_amiga_t *a, uint8_t val) {
    jes68k_amiga_floppy_t *f = &a->df0;
    uint8_t prev = f->prev_prb;
    f->prev_prb = val;

    bool sel0 = ((val & 0x08u) == 0u);  /* /SEL0 active low */
    bool prev_sel0 = ((prev & 0x08u) == 0u);
    /* Motor latch updates on falling edge of /SEL0 (exact Amiga drive hardware!) */
    if (sel0 && !prev_sel0) {
        f->motor = ((val & 0x80u) == 0u); /* /MTR active low */
        if (!f->motor) {
            /* Drive ID sequence reset when deselected/reselected with motor off */
            f->id_bit_pos = (f->id_bit_pos + 1u) & 31u;
        } else {
            f->id_bit_pos = 0u;
        }
    }
    f->selected = sel0;
    f->side = ((val & 0x04u) == 0u) ? 1u : 0u; /* /SIDE: 0 = head 1, 1 = head 0 */

    /* Step head on falling edge of /STEP (bit 0) while DF0 selected */
    if (sel0 && (prev & 0x01u) && !(val & 0x01u)) {
        if (val & 0x02u) { /* DIR=1 -> outward toward track 0 */
            if (f->cyl > 0u) f->cyl--;
        } else {           /* DIR=0 -> inward toward track 79 */
            if (f->cyl < 79u) f->cyl++;
        }
        if (f->inserted) f->disk_changed = false; /* Step clears /CHNG when disk present */
    }
}

/* ============================================================================
 * 5. Full ECS Blitter (Area Mode + Fill + 256-Minterm + Bresenham Line Mode)
 * ============================================================================ */
static uint16_t blt_minterm(uint8_t lf, uint16_t a, uint16_t b, uint16_t c) {
    uint16_t d = 0u;
    if (lf & 0x01u) d |= (uint16_t)(~a & ~b & ~c);
    if (lf & 0x02u) d |= (uint16_t)(~a & ~b &  c);
    if (lf & 0x04u) d |= (uint16_t)(~a &  b & ~c);
    if (lf & 0x08u) d |= (uint16_t)(~a &  b &  c);
    if (lf & 0x10u) d |= (uint16_t)( a & ~b & ~c);
    if (lf & 0x20u) d |= (uint16_t)( a & ~b &  c);
    if (lf & 0x40u) d |= (uint16_t)( a &  b & ~c);
    if (lf & 0x80u) d |= (uint16_t)( a &  b &  c);
    return d;
}

static void amiga_blitter_execute(jes68k_emu_t *emu, uint32_t width_words, uint32_t height_lines) {
    jes68k_amiga_t *a = &emu->amiga;
    if (width_words == 0u || height_lines == 0u) return;
    a->blt_ops++;
    a->blt_zero = true;

    uint8_t lf = (uint8_t)(a->bltcon0 & 0xFFu);
    bool use_a = (a->bltcon0 & 0x0800u) != 0u;
    bool use_b = (a->bltcon0 & 0x0400u) != 0u;
    bool use_c = (a->bltcon0 & 0x0200u) != 0u;
    bool use_d = (a->bltcon0 & 0x0100u) != 0u;
    uint32_t ash = (a->bltcon0 >> 12) & 0xFu;
    uint32_t bsh = (a->bltcon1 >> 12) & 0xFu;

    /* ---- LINE DRAWING MODE (BLTCON1 bit 0 = 1) ---- */
    if (a->bltcon1 & 0x0001u) {
        int32_t apt = (int32_t)(a->bltapt & 0xFFFFu);
        if (apt & 0x8000) apt -= 65536;
        int16_t amod = a->bltamod;
        int16_t bmod = a->bltbmod;
        int16_t cmod = a->bltcmod;
        uint32_t cpt = a->bltcpt;
        uint32_t dpt = a->bltdpt;
        bool sign = (a->bltcon1 & 0x0040u) != 0u;
        bool sing = (a->bltcon1 & 0x0002u) != 0u;
        uint8_t oct = (uint8_t)((a->bltcon1 >> 2) & 0x07u);
        uint16_t bdat = a->bltbdat;
        bool onedot_drawn = false;

        for (uint32_t i = 0u; i < height_lines; i++) {
            uint16_t cval = use_c ? chip_r16(emu->ram, cpt) : a->bltcdat;
            uint16_t aval = (uint16_t)((a->bltadat & a->bltafwm) >> ash);
            uint16_t bval = ((bdat >> bsh) & 1u) ? 0xFFFFu : 0x0000u;
            if (sing && onedot_drawn) aval = 0u;
            uint16_t dval = blt_minterm(lf, aval, bval, cval);
            if (dval != 0u) a->blt_zero = false;
            if (use_d) {
                chip_w16(emu->ram, dpt, dval);
            }
            onedot_drawn = true;
            dpt = cpt;

            /* Octant step: SUD (oct bit 2), SUL (oct bit 1), AUL (oct bit 0) */
            bool sud = (oct & 4u) != 0u;
            bool sul = (oct & 2u) != 0u;
            bool aul = (oct & 1u) != 0u;

            bool step_x = false, step_y = false;
            int dx_dir = 0, dy_dir = 0;
            if (sud) {
                /* Major axis X */
                step_x = true;
                dx_dir = aul ? -1 : 1;
                if (!sign) { step_y = true; dy_dir = sul ? -1 : 1; }
            } else {
                /* Major axis Y */
                step_y = true;
                dy_dir = aul ? -1 : 1;
                if (!sign) { step_x = true; dx_dir = sul ? -1 : 1; }
            }

            if (step_x) {
                if (dx_dir > 0) {
                    ash++;
                    if (ash >= 16u) { ash = 0u; cpt += 2u; }
                } else {
                    if (ash == 0u) { ash = 15u; cpt -= 2u; } else { ash--; }
                }
            }
            if (step_y) {
                cpt = (uint32_t)((int32_t)cpt + dy_dir * (int32_t)cmod);
                onedot_drawn = false;
            }
            if (!sign) {
                apt += amod;
            } else {
                apt += bmod;
            }
            sign = (apt < 0);
            bsh = (bsh - 1u) & 0xFu;
        }
        a->bltapt = (uint32_t)(apt & 0xFFFF);
        a->bltcpt = cpt & (JES68K_AMIGA_CHIP_SIZE - 2u);
        a->bltdpt = dpt & (JES68K_AMIGA_CHIP_SIZE - 2u);
        a->bltcon0 = (uint16_t)((a->bltcon0 & 0x0FFFu) | (ash << 12));
        a->bltcon1 = (uint16_t)((a->bltcon1 & 0x0FBFu) | (bsh << 12) | (sign ? 0x0040u : 0u));
        a->intreq |= (1u << 6); /* BLIT */
        return;
    }

    /* ---- AREA MODE (Ascending or Descending + Optional Inclusive/Exclusive Fill) ---- */
    bool desc = (a->bltcon1 & 0x0002u) != 0u;
    bool ife  = (a->bltcon1 & 0x0008u) != 0u;
    bool efe  = (a->bltcon1 & 0x0010u) != 0u;
    bool fci  = (a->bltcon1 & 0x0004u) != 0u;
    bool do_fill = desc && (ife || efe);
    int32_t step = desc ? -2 : 2;
    int32_t amod = desc ? -(int32_t)a->bltamod : (int32_t)a->bltamod;
    int32_t bmod = desc ? -(int32_t)a->bltbmod : (int32_t)a->bltbmod;
    int32_t cmod = desc ? -(int32_t)a->bltcmod : (int32_t)a->bltcmod;
    int32_t dmod = desc ? -(int32_t)a->bltdmod : (int32_t)a->bltdmod;

    uint16_t prev_a = 0u, prev_b = 0u;
    uint16_t cur_a = a->bltadat;
    uint16_t cur_b = a->bltbdat;
    uint16_t cur_c = a->bltcdat;

    for (uint32_t y = 0u; y < height_lines; y++) {
        uint8_t fill_carry = fci ? 1u : 0u;
        for (uint32_t x = 0u; x < width_words; x++) {
            if (use_a) {
                cur_a = chip_r16(emu->ram, a->bltapt);
                a->bltapt = (uint32_t)((int32_t)a->bltapt + step) & (JES68K_AMIGA_CHIP_SIZE - 2u);
            }
            if (use_b) {
                cur_b = chip_r16(emu->ram, a->bltbpt);
                a->bltbpt = (uint32_t)((int32_t)a->bltbpt + step) & (JES68K_AMIGA_CHIP_SIZE - 2u);
            }
            if (use_c) {
                cur_c = chip_r16(emu->ram, a->bltcpt);
                a->bltcpt = (uint32_t)((int32_t)a->bltcpt + step) & (JES68K_AMIGA_CHIP_SIZE - 2u);
            }

            uint16_t masked_a = cur_a;
            if (x == 0u) masked_a &= a->bltafwm;
            if (x == width_words - 1u) masked_a &= a->bltalwm;

            uint16_t sh_a, sh_b;
            if (!desc) {
                sh_a = (ash == 0u) ? masked_a : (uint16_t)((((uint32_t)prev_a << 16) | masked_a) >> ash);
                sh_b = (bsh == 0u) ? cur_b    : (uint16_t)((((uint32_t)prev_b << 16) | cur_b)    >> bsh);
            } else {
                sh_a = (ash == 0u) ? masked_a : (uint16_t)((((uint32_t)masked_a << 16) | prev_a) >> (16u - ash));
                sh_b = (bsh == 0u) ? cur_b    : (uint16_t)((((uint32_t)cur_b    << 16) | prev_b) >> (16u - bsh));
            }
            prev_a = masked_a;
            prev_b = cur_b;

            uint16_t dval = blt_minterm(lf, sh_a, sh_b, cur_c);

            if (do_fill) {
                uint16_t filled = 0u;
                for (int bit = 0; bit < 16; bit++) {
                    uint8_t src_b = (uint8_t)((dval >> bit) & 1u);
                    uint8_t out_b = ife ? (uint8_t)(src_b | fill_carry) : (uint8_t)(src_b ^ fill_carry);
                    if (out_b) filled |= (uint16_t)(1u << bit);
                    fill_carry ^= src_b;
                }
                dval = filled;
            }

            if (dval != 0u) a->blt_zero = false;
            if (use_d) {
                chip_w16(emu->ram, a->bltdpt, dval);
                a->bltdpt = (uint32_t)((int32_t)a->bltdpt + step) & (JES68K_AMIGA_CHIP_SIZE - 2u);
            }
        }
        if (use_a) a->bltapt = (uint32_t)((int32_t)a->bltapt + amod) & (JES68K_AMIGA_CHIP_SIZE - 2u);
        if (use_b) a->bltbpt = (uint32_t)((int32_t)a->bltbpt + bmod) & (JES68K_AMIGA_CHIP_SIZE - 2u);
        if (use_c) a->bltcpt = (uint32_t)((int32_t)a->bltcpt + cmod) & (JES68K_AMIGA_CHIP_SIZE - 2u);
        if (use_d) a->bltdpt = (uint32_t)((int32_t)a->bltdpt + dmod) & (JES68K_AMIGA_CHIP_SIZE - 2u);
    }

    a->bltadat = cur_a;
    a->bltbdat = cur_b;
    a->bltcdat = cur_c;
    a->intreq |= (1u << 6); /* BLIT */
}

/* ============================================================================
 * 6. Custom Chip Register Read / Write (0x00DFF000..0x00DFF1FF)
 * ============================================================================ */
static void amiga_custom_write16(jes68k_emu_t *emu, uint32_t reg, uint16_t val);

static void amiga_copper_step_line(jes68k_emu_t *emu, uint16_t line) {
    jes68k_amiga_t *a = &emu->amiga;
    if ((a->dmacon & 0x0280u) != 0x0280u) return; /* DMAEN + COPEN */

    /* Cap Copper instructions per scanline to prevent infinite loops */
    for (int guard = 0; guard < 256; guard++) {
        if (a->cop_waiting) {
            uint16_t vp_now = line & a->cop_wait_vmask;
            uint16_t vp_tgt = a->cop_wait_vp & a->cop_wait_vmask;
            /* Ignore horizontal wait within a scanline once vp >= tgt (scanline-granularity) */
            if (vp_now < vp_tgt) return;
            if (a->cop_wait_vp == 0xFFu && a->cop_wait_hp == 0xFEu) return; /* End-of-frame WAIT */
            a->cop_waiting = false;
        }

        uint16_t ir1 = chip_r16(emu->ram, a->cop_pc);
        uint16_t ir2 = chip_r16(emu->ram, a->cop_pc + 2u);
        a->cop_pc = (a->cop_pc + 4u) & (JES68K_AMIGA_CHIP_SIZE - 2u);
        a->cop_instrs++;

        if ((ir1 & 0x0001u) == 0u) {
            /* MOVE: write ir2 to custom register (ir1 & 0x01FE) */
            uint32_t reg = ir1 & 0x01FEu;
            uint32_t min_reg = (a->copcon & 0x0002u) ? 0x040u : 0x080u;
            if (reg < min_reg) {
                /* Illegal Copper MOVE halts Copper until next VBlank */
                a->cop_waiting = true;
                a->cop_wait_vp = 0xFFu;
                a->cop_wait_hp = 0xFEu;
                a->cop_wait_vmask = 0xFFu;
                a->cop_wait_hmask = 0xFEu;
                return;
            }
            amiga_custom_write16(emu, reg, ir2);
        } else {
            uint16_t vp = (ir1 >> 8) & 0xFFu;
            uint16_t hp = ir1 & 0xFEu;
            uint16_t vm = ((ir2 >> 8) & 0x7Fu) | 0x80u;
            uint16_t hm = ir2 & 0xFEu;

            if (ir2 & 0x0001u) {
                /* SKIP: skip next instruction if beam >= (vp, hp) */
                if ((line & vm) >= (vp & vm)) {
                    a->cop_pc = (a->cop_pc + 4u) & (JES68K_AMIGA_CHIP_SIZE - 2u);
                }
            } else {
                /* WAIT */
                if (ir1 == 0xFFFFu && ir2 == 0xFFFEu) {
                    a->cop_waiting = true;
                    a->cop_wait_vp = 0xFFu;
                    a->cop_wait_hp = 0xFEu;
                    a->cop_wait_vmask = 0xFFu;
                    a->cop_wait_hmask = 0xFEu;
                    return;
                }
                if ((line & vm) < (vp & vm)) {
                    a->cop_waiting = true;
                    a->cop_wait_vp = vp;
                    a->cop_wait_hp = hp;
                    a->cop_wait_vmask = vm;
                    a->cop_wait_hmask = hm;
                    return;
                }
            }
        }
    }
}

static uint16_t amiga_custom_read16(jes68k_emu_t *emu, uint32_t reg) {
    jes68k_amiga_t *a = &emu->amiga;
    reg &= 0x1FEu;
    switch (reg) {
        case 0x002u: { /* DMACONR */
            uint16_t r = (uint16_t)(a->dmacon & 0x1FFFu);
            if (a->blt_zero) r |= 0x2000u; /* BZERO */
            return r;
        }
        case 0x004u: { /* VPOSR: ECS Agnus 2MB (0x31 NTSC / 0x21 PAL) + LOF + V8 */
            uint16_t id = a->pal_mode ? 0x2100u : 0x3100u;
            return (uint16_t)((a->lof ? 0x8000u : 0u) | id | ((a->vpos >> 8) & 1u));
        }
        case 0x006u: { /* VHPOSR */
            a->hpos = (uint16_t)((a->hpos + 3u) % 227u);
            return (uint16_t)(((a->vpos & 0xFFu) << 8) | (a->hpos & 0xFFu));
        }
        case 0x00Au: /* JOY0DAT (Mouse Y/X quadrature) */
            return (uint16_t)(((uint16_t)a->mouse_y << 8) | a->mouse_x);
        case 0x00Cu: { /* JOY1DAT (Amiga HRM Port 1 Digital Joystick from BT/USB Gamepad!) */
            bool up    = (a->joy1_mask & (1u << 0)) != 0u;
            bool down  = (a->joy1_mask & (1u << 1)) != 0u;
            bool left  = (a->joy1_mask & (1u << 2)) != 0u;
            bool right = (a->joy1_mask & (1u << 3)) != 0u;
            uint16_t j = 0u;
            if (right)        j |= 0x0002u; /* bit 1 = Right */
            if (down ^ right) j |= 0x0001u; /* bit 1 ^ bit 0 = Down */
            if (left)         j |= 0x0200u; /* bit 9 = Left */
            if (up ^ left)    j |= 0x0100u; /* bit 9 ^ bit 8 = Up */
            return j;
        }
        case 0x010u: /* ADKCONR */
            return a->adkcon;
        case 0x012u: /* POT0DAT */
        case 0x014u: /* POT1DAT */
            return 0u;
        case 0x016u: { /* POTGOR (bit 14=Joy1 Fire2, bit 10=RMB, bit 8=MMB — all active low) */
            uint16_t r = (uint16_t)((a->potgo & 0x5500u) | 0x5500u);
            if (a->mouse_rbtn) r &= (uint16_t)~0x0400u;
            if (a->mouse_mbtn) r &= (uint16_t)~0x0100u;
            if ((a->joy1_mask & ((1u << 5) | (1u << 10))) != 0u) r &= (uint16_t)~0x4000u; /* C/X -> Fire 2 */
            return r;
        }
        case 0x018u: /* SERDATR: TBE(13) + TSRE(12) always ready */
            return 0x3000u;
        case 0x01Au: /* DSKBYTR */
            return a->df0.dskbytr;
        case 0x01Cu: /* INTENAR */
            return (uint16_t)(a->intena & 0x7FFFu);
        case 0x01Eu: /* INTREQR */
            amiga_update_cia_irqs(a);
            return (uint16_t)(a->intreq & 0x7FFFu);
        case 0x07Cu: /* DENISEID: ECS Super Denise 8373 = 0xFFFC */
            return 0xFFFCu;
        default:
            return 0xFFFFu;
    }
}

static void amiga_custom_write16(jes68k_emu_t *emu, uint32_t reg, uint16_t val) {
    jes68k_amiga_t *a = &emu->amiga;
    reg &= 0x1FEu;

    /* Palette COLOR00..COLOR31 (0x180..0x1BE) */
    if (reg >= 0x180u && reg <= 0x1BEu) {
        a->color[(reg - 0x180u) >> 1] = val & 0x0FFFu;
        return;
    }
    /* Bitplane pointers BPL1..6PT (0x0E0..0x0F6) */
    if (reg >= 0x0E0u && reg <= 0x0F6u) {
        uint32_t idx = (reg - 0x0E0u) >> 2;
        if (idx < 6u) {
            if ((reg & 2u) == 0u) {
                a->bplpt[idx] = (a->bplpt[idx] & 0x0000FFFFu) | (((uint32_t)(val & 0x1Fu)) << 16);
            } else {
                a->bplpt[idx] = (a->bplpt[idx] & 0xFFFF0000u) | (uint32_t)(val & 0xFFFEu);
            }
        }
        return;
    }
    /* Sprite pointers SPR0..7PT (0x120..0x13E) */
    if (reg >= 0x120u && reg <= 0x13Eu) {
        uint32_t idx = (reg - 0x120u) >> 2;
        if ((reg & 2u) == 0u) {
            a->sprpt[idx] = (a->sprpt[idx] & 0x0000FFFFu) | (((uint32_t)(val & 0x1Fu)) << 16);
        } else {
            a->sprpt[idx] = (a->sprpt[idx] & 0xFFFF0000u) | (uint32_t)(val & 0xFFFEu);
        }
        return;
    }
    /* Sprite POS/CTL/DATA/DATB (0x140..0x17E) */
    if (reg >= 0x140u && reg <= 0x17Eu) {
        uint32_t idx = (reg - 0x140u) >> 3;
        switch (reg & 6u) {
            case 0u: a->sprpos[idx] = val; break;
            case 2u: a->sprctl[idx] = val; a->spr_armed[idx] = false; break;
            case 4u: a->sprdata[idx] = val; a->spr_armed[idx] = true; break;
            case 6u: a->sprdatb[idx] = val; break;
        }
        return;
    }
    /* Paula Audio Channels 0..3 (0x0A0..0x0DF) */
    if (reg >= 0x0A0u && reg <= 0x0DEu) {
        uint32_t ch = (reg - 0x0A0u) >> 4;
        jes68k_paula_ch_t *p = &a->aud[ch];
        switch (reg & 0x0Eu) {
            case 0x00u: p->lc  = (p->lc & 0x0000FFFFu) | (((uint32_t)(val & 0x1Fu)) << 16); break;
            case 0x02u: p->lc  = (p->lc & 0xFFFF0000u) | (uint32_t)(val & 0xFFFEu); break;
            case 0x04u: p->len = val; break;
            case 0x06u: p->per = val; break;
            case 0x08u: p->vol = (val > 64u) ? 64u : val; break;
            case 0x0Au: p->dat = val; break;
            default: break;
        }
        return;
    }

    switch (reg) {
        case 0x020u: a->df0.dskpt = (a->df0.dskpt & 0x0000FFFFu) | (((uint32_t)(val & 0x1Fu)) << 16); break;
        case 0x022u: a->df0.dskpt = (a->df0.dskpt & 0xFFFF0000u) | (uint32_t)(val & 0xFFFEu); break;
        case 0x024u: { /* DSKLEN: Amiga requires 2 consecutive writes with bit 15=1 to start DMA! */
            bool trigger = ((val & 0x8000u) != 0u) && ((a->df0.dsklen_prev & 0x8000u) != 0u);
            a->df0.dsklen_prev = val;
            a->df0.dsklen = val;
            if (trigger) {
                amiga_df0_run_dma(emu);
            }
            break;
        }
        case 0x02Au: /* VPOSW (ECS PAL/NTSC switch via bit 5 of BEAMCON0 or VPOSW LOF) */
            a->lof = (val & 0x8000u) != 0u;
            break;
        case 0x02Eu: a->copcon = val; break;
        case 0x030u: { /* SERDAT: capture ASCII debug console output from AROS / Kickstart! */
            uint8_t ch = (uint8_t)(val & 0xFFu);
            if (ch != 0u && a->ser_len + 1u < sizeof(a->ser_log)) {
                a->ser_log[a->ser_len++] = (char)ch;
                a->ser_log[a->ser_len] = '\0';
            }
            a->intreq |= (1u << 0); /* TBE */
            break;
        }
        case 0x034u: a->potgo = val; break;
        case 0x040u: a->bltcon0 = val; break;
        case 0x042u: a->bltcon1 = val; break;
        case 0x044u: a->bltafwm = val; break;
        case 0x046u: a->bltalwm = val; break;
        case 0x048u: a->bltcpt = (a->bltcpt & 0x0000FFFFu) | (((uint32_t)(val & 0x1Fu)) << 16); break;
        case 0x04Au: a->bltcpt = (a->bltcpt & 0xFFFF0000u) | (uint32_t)(val & 0xFFFEu); break;
        case 0x04Cu: a->bltbpt = (a->bltbpt & 0x0000FFFFu) | (((uint32_t)(val & 0x1Fu)) << 16); break;
        case 0x04Eu: a->bltbpt = (a->bltbpt & 0xFFFF0000u) | (uint32_t)(val & 0xFFFEu); break;
        case 0x050u: a->bltapt = (a->bltapt & 0x0000FFFFu) | (((uint32_t)(val & 0x1Fu)) << 16); break;
        case 0x052u: a->bltapt = (a->bltapt & 0xFFFF0000u) | (uint32_t)(val & 0xFFFEu); break;
        case 0x054u: a->bltdpt = (a->bltdpt & 0x0000FFFFu) | (((uint32_t)(val & 0x1Fu)) << 16); break;
        case 0x056u: a->bltdpt = (a->bltdpt & 0xFFFF0000u) | (uint32_t)(val & 0xFFFEu); break;
        case 0x058u: { /* BLTSIZE (OCS/ECS classic trigger) */
            uint32_t w = val & 0x3Fu; if (w == 0u) w = 64u;
            uint32_t h = (val >> 6) & 0x3FFu; if (h == 0u) h = 1024u;
            amiga_blitter_execute(emu, w, h);
            break;
        }
        case 0x05Au: a->bltcon0 = (uint16_t)((a->bltcon0 & 0xFF00u) | (val & 0xFFu)); break; /* BLTCON0L */
        case 0x05Cu: a->bltsizv = val & 0x7FFFu; break; /* ECS BLTSIZV */
        case 0x05Eu: { /* ECS BLTSIZH (triggers ECS big blit!) */
            uint32_t w = val & 0x7FFu; if (w == 0u) w = 2048u;
            uint32_t h = a->bltsizv;   if (h == 0u) h = 32768u;
            amiga_blitter_execute(emu, w, h);
            break;
        }
        case 0x060u: a->bltcmod = (int16_t)(val & 0xFFFEu); break;
        case 0x062u: a->bltbmod = (int16_t)(val & 0xFFFEu); break;
        case 0x064u: a->bltamod = (int16_t)(val & 0xFFFEu); break;
        case 0x066u: a->bltdmod = (int16_t)(val & 0xFFFEu); break;
        case 0x070u: a->bltcdat = val; break;
        case 0x072u: a->bltbdat = val; break;
        case 0x074u: a->bltadat = val; break;
        case 0x07Eu: a->df0.dsksync = val; break;
        case 0x080u: a->cop1lc = (a->cop1lc & 0x0000FFFFu) | (((uint32_t)(val & 0x1Fu)) << 16); break;
        case 0x082u: a->cop1lc = (a->cop1lc & 0xFFFF0000u) | (uint32_t)(val & 0xFFFEu); break;
        case 0x084u: a->cop2lc = (a->cop2lc & 0x0000FFFFu) | (((uint32_t)(val & 0x1Fu)) << 16); break;
        case 0x086u: a->cop2lc = (a->cop2lc & 0xFFFF0000u) | (uint32_t)(val & 0xFFFEu); break;
        case 0x088u: a->cop_pc = a->cop1lc; a->cop_waiting = false; break; /* COPJMP1 */
        case 0x08Au: a->cop_pc = a->cop2lc; a->cop_waiting = false; break; /* COPJMP2 */
        case 0x08Eu: a->diwstrt = val; a->diwhigh_written = false; break;
        case 0x090u: a->diwstop = val; a->diwhigh_written = false; break;
        case 0x092u: a->ddfstrt = val & 0x00FCu; break;
        case 0x094u: a->ddfstop = val & 0x00FCu; break;
        case 0x096u: { /* DMACON (SET/CLR) */
            uint16_t prev = a->dmacon;
            if (val & 0x8000u) a->dmacon |= (val & 0x7FFFu);
            else               a->dmacon &= (uint16_t)~(val & 0x7FFFu);
            /* Reload audio channel DMA pointer on 0->1 channel enable transition */
            for (int c = 0; c < 4; c++) {
                uint16_t bit = (uint16_t)(1u << c);
                bool was_on = (prev & 0x0200u) && (prev & bit);
                bool now_on = (a->dmacon & 0x0200u) && (a->dmacon & bit);
                if (now_on && !was_on) {
                    a->aud[c].ptr = a->aud[c].lc;
                    a->aud[c].cnt = a->aud[c].len ? a->aud[c].len : 1u;
                    a->aud[c].active = true;
                    a->aud[c].byte_sel = 0u;
                    a->aud[c].phase = 0.0;
                    a->aud[c].dat = chip_r16(emu->ram, a->aud[c].ptr);
                    a->intreq |= (uint16_t)(1u << (7 + c)); /* Reload IRQ */
                } else if (!now_on) {
                    a->aud[c].active = false;
                }
            }
            break;
        }
        case 0x09Au: /* INTENA */
            if (val & 0x8000u) a->intena |= (val & 0x7FFFu);
            else               a->intena &= (uint16_t)~(val & 0x7FFFu);
            break;
        case 0x09Cu: /* INTREQ */
            if (val & 0x8000u) a->intreq |= (val & 0x7FFFu);
            else               a->intreq &= (uint16_t)~(val & 0x7FFFu);
            break;
        case 0x09Eu: /* ADKCON */
            if (val & 0x8000u) a->adkcon |= (val & 0x7FFFu);
            else               a->adkcon &= (uint16_t)~(val & 0x7FFFu);
            break;
        case 0x100u: a->bplcon0 = val; break;
        case 0x102u: a->bplcon1 = val; break;
        case 0x104u: a->bplcon2 = val; break;
        case 0x106u: a->bplcon3 = val; break;
        case 0x108u: a->bpl1mod = (int16_t)(val & 0xFFFEu); break;
        case 0x10Au: a->bpl2mod = (int16_t)(val & 0xFFFEu); break;
        case 0x1DCu: /* BEAMCON0 (ECS): bit 5 = PAL (1=PAL 50Hz, 0=NTSC 60Hz) */
            a->pal_mode = (val & 0x0020u) != 0u;
            break;
        case 0x1E4u: a->diwhigh = val; a->diwhigh_written = true; break;
        default: break;
    }
}

/* ============================================================================
 * 7. Per-Scanline ECS Bitplane + Hardware Sprite Renderer -> 640x480 RGBA
 * ============================================================================ */
static void amiga_reload_sprites_vblank(jes68k_emu_t *emu) {
    jes68k_amiga_t *a = &emu->amiga;
    a->spr0_valid = false;
    if ((a->dmacon & 0x0220u) != 0x0220u) return; /* DMAEN + SPREN */
    for (int s = 0; s < 8; s++) {
        a->spr_armed[s] = false;
        uint32_t pt = a->sprpt[s];
        if (pt == 0u || pt >= JES68K_AMIGA_CHIP_SIZE) {
            a->sprpos[s] = 0u;
            a->sprctl[s] = 0u;
            continue;
        }
        a->sprpos[s] = chip_r16(emu->ram, pt);
        a->sprctl[s] = chip_r16(emu->ram, pt + 2u);
        a->sprpt[s]  = (pt + 4u) & (JES68K_AMIGA_CHIP_SIZE - 2u);
    }
    /* Capture live SPR0 (Amiga OS mouse pointer) 640x480 canvas position for closed-loop 1:1 sync! */
    uint16_t sp = a->sprpos[0];
    uint16_t sc = a->sprctl[0];
    uint16_t svstart = (uint16_t)(((sp >> 8) & 0xFFu) | ((sc & 0x04u) << 6));
    uint16_t svstop  = (uint16_t)(((sc >> 8) & 0xFFu) | ((sc & 0x02u) << 7));
    if (svstop > svstart) {
        int32_t shpos = (int32_t)(((sp & 0xFFu) << 1) | (sc & 1u));
        int32_t v_first = a->pal_mode ? 40 : 26;
        int32_t y_off   = a->pal_mode ? 0 : 4;
        a->spr0_cur_x = (shpos - 0x80) * 2;
        a->spr0_cur_y = ((int32_t)svstart - v_first) * 2 + y_off;
        a->spr0_valid = true;
    }
}

static void amiga_render_scanline(jes68k_emu_t *emu, uint16_t line, uint32_t *fb_rgba) {
    jes68k_amiga_t *a = &emu->amiga;
    /* Visible vertical window: NTSC lines 26..261 (236 lines), PAL lines 40..279 (240 lines) */
    uint16_t v_first = a->pal_mode ? 40u : 26u;
    uint16_t v_count = a->pal_mode ? 240u : 236u;
    if (line < v_first || line >= v_first + v_count) return;

    bool lace = (a->bplcon0 & 0x0004u) != 0u;
    uint32_t y_base = (uint32_t)(line - v_first) * 2u;
    if (!a->pal_mode) y_base += 4u; /* Center 472 lines inside 480px canvas */
    uint32_t y_draw = lace ? (y_base + (a->lof ? 0u : 1u)) : y_base;
    if (y_draw >= JES68K_EMU_FB_H) return;

    uint32_t row_px[JES68K_EMU_FB_W];
    uint32_t bg_col = amiga_rgb12_to_rgba(a->color[0]);
    for (uint32_t x = 0u; x < JES68K_EMU_FB_W; x++) row_px[x] = bg_col;

    /* Compute Display Window (DIW) vertical & horizontal bounds */
    uint16_t vstart = (a->diwstrt >> 8) & 0xFFu;
    uint16_t vstop  = (a->diwstop >> 8) & 0xFFu;
    if (a->diwhigh_written) {
        vstart |= (uint16_t)((a->diwhigh & 0x0007u) << 8);
        vstop  |= (uint16_t)((a->diwhigh & 0x0700u));
    } else {
        if ((vstop & 0x80u) == 0u) vstop |= 0x100u;
    }

    uint16_t hstart = a->diwstrt & 0xFFu;
    uint16_t hstop  = (a->diwstop & 0xFFu) | 0x100u;
    if (a->diwhigh_written) {
        hstart |= (uint16_t)(((a->diwhigh >> 5) & 1u) << 8);
        hstop   = (a->diwstop & 0xFFu) | (uint16_t)(((a->diwhigh >> 13) & 1u) << 8);
    }

    uint32_t bpu = (a->bplcon0 >> 12) & 0x07u;
    if (bpu > 6u) bpu = 6u;
    bool hires   = (a->bplcon0 & 0x8000u) != 0u;
    bool shres   = (a->bplcon0 & 0x0040u) != 0u;
    bool ham     = (a->bplcon0 & 0x0800u) != 0u;
    bool dualpf  = (a->bplcon0 & 0x0400u) != 0u;
    bool bpl_on  = ((a->dmacon & 0x0300u) == 0x0300u) && (bpu > 0u) && (line >= vstart) && (line < vstop);

    if (bpl_on && a->ddfstop >= a->ddfstrt) {
        /* Authentic Amiga Agnus Display Data Fetch word count (HRM Ch. 3):
         * Each 8-color-clock DMA slot fetches 1 word (16px) in Lores, 2 words (32px) in Hires,
         * or 4 words in SuperHires. */
        uint32_t ddf_blocks = ((uint32_t)(a->ddfstop - a->ddfstrt) + 4u) / 8u + 1u;
        uint32_t n_words = ddf_blocks * (shres ? 4u : (hires ? 2u : 1u));
        if (n_words > 80u) n_words = 80u;

        /* Horizontal start in 640px Hires coordinates (standard Hires DDFSTRT=0x3C -> pixel 0!) */
        int32_t ddf_x0_hires = ((int32_t)a->ddfstrt - 0x3Cu) * 4;
        if (!hires) ddf_x0_hires = ((int32_t)a->ddfstrt - 0x38u) * 4;
        int32_t diw_x0 = ((int32_t)hstart - 0x81) * 2;
        int32_t diw_x1 = ((int32_t)hstop  - 0x81) * 2;
        if (diw_x0 < 0) diw_x0 = 0;
        if (diw_x1 > (int32_t)JES68K_EMU_FB_W) diw_x1 = (int32_t)JES68K_EMU_FB_W;

        uint32_t pf1_sc = (a->bplcon1 & 0x0Fu) * (hires ? 1u : 2u);
        uint32_t pf2_sc = ((a->bplcon1 >> 4) & 0x0Fu) * (hires ? 1u : 2u);

        uint16_t words[6][80];
        for (uint32_t p = 0u; p < bpu; p++) {
            uint32_t ptr = a->bplpt[p];
            for (uint32_t w = 0u; w < n_words; w++) {
                words[p][w] = chip_r16(emu->ram, ptr);
                ptr = (ptr + 2u) & (JES68K_AMIGA_CHIP_SIZE - 2u);
            }
            int32_t mod = ((p & 1u) == 0u) ? (int32_t)a->bpl1mod : (int32_t)a->bpl2mod;
            a->bplpt[p] = (uint32_t)((int32_t)ptr + mod) & (JES68K_AMIGA_CHIP_SIZE - 2u);
        }

        uint32_t ham_r = ((a->color[0] >> 8) & 0xFu) * 17u;
        uint32_t ham_g = ((a->color[0] >> 4) & 0xFu) * 17u;
        uint32_t ham_b = (a->color[0] & 0xFu) * 17u;

        uint32_t pix_per_bit = shres ? 1u : (hires ? 1u : 2u);
        uint32_t total_bits = n_words * 16u;
        for (uint32_t bit = 0u; bit < total_bits; bit++) {
            uint32_t widx = bit >> 4;
            uint32_t bshift = 15u - (bit & 15u);
            uint32_t idx = 0u;
            for (uint32_t p = 0u; p < bpu; p++) {
                if ((words[p][widx] >> bshift) & 1u) idx |= (1u << p);
            }

            uint32_t rgba;
            if (ham && bpu == 6u) {
                uint32_t cmd = idx >> 4;
                uint32_t val4 = (idx & 0xFu) * 17u;
                if (cmd == 0u) {
                    uint16_t c = a->color[idx & 0xFu];
                    ham_r = ((c >> 8) & 0xFu) * 17u;
                    ham_g = ((c >> 4) & 0xFu) * 17u;
                    ham_b = (c & 0xFu) * 17u;
                } else if (cmd == 1u) {
                    ham_b = val4;
                } else if (cmd == 2u) {
                    ham_r = val4;
                } else {
                    ham_g = val4;
                }
                rgba = 0xFF000000u | (ham_b << 16) | (ham_g << 8) | ham_r;
            } else if (dualpf) {
                uint32_t c1 = ((idx & 1u) ? 1u : 0u) | ((idx & 4u) ? 2u : 0u) | ((idx & 16u) ? 4u : 0u);
                uint32_t c2 = ((idx & 2u) ? 1u : 0u) | ((idx & 8u) ? 2u : 0u) | ((idx & 32u) ? 4u : 0u);
                bool pf2pri = (a->bplcon2 & 0x0040u) != 0u;
                uint32_t col_i = pf2pri ? (c2 ? (8u + c2) : c1) : (c1 ? c1 : (c2 ? (8u + c2) : 0u));
                rgba = amiga_rgb12_to_rgba(a->color[col_i & 31u]);
            } else if (bpu == 6u && (idx & 32u)) {
                rgba = amiga_ehb_to_rgba(a->color[idx & 31u]);
            } else {
                rgba = amiga_rgb12_to_rgba(a->color[idx & 31u]);
            }

            int32_t sx = ddf_x0_hires + (int32_t)(bit * pix_per_bit) + (int32_t)pf1_sc;
            (void)pf2_sc;
            for (uint32_t dup = 0u; dup < pix_per_bit; dup++) {
                int32_t px = sx + (int32_t)dup;
                if (px >= diw_x0 && px < diw_x1) {
                    row_px[px] = rgba;
                }
            }
        }
    }

    /* Overlay 8 Hardware Sprites (SPR0..7 — mouse pointer is SPR0!) */
    if ((a->dmacon & 0x0220u) == 0x0220u) {
        for (int s = 7; s >= 0; s--) {
            uint16_t sp = a->sprpos[s];
            uint16_t sc = a->sprctl[s];
            uint16_t svstart = (uint16_t)(((sp >> 8) & 0xFFu) | ((sc & 0x04u) << 6));
            uint16_t svstop  = (uint16_t)(((sc >> 8) & 0xFFu) | ((sc & 0x02u) << 7));

            if (svstart == 0u && svstop == 0u) continue;
            if (line == svstop) {
                /* Load next sprite control pair from Chip RAM */
                uint32_t pt = a->sprpt[s];
                a->sprpos[s] = chip_r16(emu->ram, pt);
                a->sprctl[s] = chip_r16(emu->ram, pt + 2u);
                a->sprpt[s]  = (pt + 4u) & (JES68K_AMIGA_CHIP_SIZE - 2u);
                a->spr_armed[s] = false;
                continue;
            }
            if (line >= svstart && line < svstop) {
                uint32_t pt = a->sprpt[s];
                uint16_t da = chip_r16(emu->ram, pt);
                uint16_t db = chip_r16(emu->ram, pt + 2u);
                a->sprpt[s] = (pt + 4u) & (JES68K_AMIGA_CHIP_SIZE - 2u);
                a->sprdata[s] = da;
                a->sprdatb[s] = db;

                int32_t shpos = (int32_t)(((sp & 0xFFu) << 1) | (sc & 1u));
                int32_t sx0 = (shpos - 0x80) * 2;
                uint32_t pal_base = 16u + (uint32_t)((s >> 1) * 4);
                for (int bit = 0; bit < 16; bit++) {
                    uint32_t c = (((da >> (15 - bit)) & 1u) | (((db >> (15 - bit)) & 1u) << 1));
                    if (c == 0u) continue; /* Transparent */
                    uint32_t rgba = amiga_rgb12_to_rgba(a->color[pal_base + c]);
                    int32_t px0 = sx0 + bit * 2;
                    if (px0 >= 0 && px0 < (int32_t)JES68K_EMU_FB_W) row_px[px0] = rgba;
                    if (px0 + 1 >= 0 && px0 + 1 < (int32_t)JES68K_EMU_FB_W) row_px[px0 + 1] = rgba;
                }
            }
        }
    }

    memcpy(&fb_rgba[y_draw * JES68K_EMU_FB_W], row_px, sizeof(row_px));
    if (!lace && y_draw + 1u < JES68K_EMU_FB_H) {
        memcpy(&fb_rgba[(y_draw + 1u) * JES68K_EMU_FB_W], row_px, sizeof(row_px));
    }
}

/* ============================================================================
 * 8. Paula 4-Channel Stereo DMA Audio Mixer (44.1 kHz)
 * ============================================================================ */
static void amiga_tick_audio(jes68k_emu_t *emu, uint32_t n_samples) {
    jes68k_amiga_t *a = &emu->amiga;
    const double paula_clk_per_samp = 3579545.0 / 44100.0; /* ~81.1688 color clocks/sample */
    for (uint32_t s = 0u; s < n_samples; s++) {
        float acc_l = 0.0f, acc_r = 0.0f;
        for (int c = 0; c < 4; c++) {
            jes68k_paula_ch_t *ch = &a->aud[c];
            if (!ch->active || ch->per < 64u) continue;
            ch->phase += paula_clk_per_samp;
            while (ch->phase >= (double)ch->per) {
                ch->phase -= (double)ch->per;
                if (ch->byte_sel == 0u) {
                    ch->cur_samp = (int8_t)(ch->dat >> 8);
                    ch->byte_sel = 1u;
                } else {
                    ch->cur_samp = (int8_t)(ch->dat & 0xFFu);
                    ch->byte_sel = 0u;
                    ch->ptr = (ch->ptr + 2u) & (JES68K_AMIGA_CHIP_SIZE - 2u);
                    if (ch->cnt > 1u) {
                        ch->cnt--;
                    } else {
                        ch->ptr = ch->lc;
                        ch->cnt = ch->len ? ch->len : 1u;
                        a->intreq |= (uint16_t)(1u << (7 + c));
                    }
                    ch->dat = chip_r16(emu->ram, ch->ptr);
                }
            }
            float sample = ((float)ch->cur_samp / 128.0f) * ((float)ch->vol / 64.0f) * 0.45f;
            /* Authentic Amiga stereo panning: Ch 0 & 3 -> Left, Ch 1 & 2 -> Right */
            if (c == 0 || c == 3) acc_l += sample;
            else                  acc_r += sample;
        }
        uint32_t next_wr = (a->audio_wr + 1u) % JES68K_AMIGA_AUDIO_FRAMES;
        if (next_wr != a->audio_rd) {
            a->audio_l[a->audio_wr] = acc_l;
            a->audio_r[a->audio_wr] = acc_r;
            a->audio_wr = next_wr;
        }
    }
}

/* ============================================================================
 * 9. A3000 Ricoh RP5C01 Real-Time Clock (0x00DC0000)
 * ============================================================================ */
static void amiga_sync_rp5c01(jes68k_amiga_t *a) {
    uint64_t t = a->rtc_unix_sec;
    uint32_t sec  = (uint32_t)(t % 60ull); t /= 60ull;
    uint32_t min  = (uint32_t)(t % 60ull); t /= 60ull;
    uint32_t hour = (uint32_t)(t % 24ull); t /= 24ull;
    uint32_t days = (uint32_t)t;
    uint32_t dow  = (days + 4u) % 7u;
    uint32_t year = 1970u;
    for (;;) {
        bool leap = ((year % 4u == 0u) && (year % 100u != 0u)) || (year % 400u == 0u);
        uint32_t yd = leap ? 366u : 365u;
        if (days < yd) break;
        days -= yd;
        year++;
    }
    static const uint8_t mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    bool leap = ((year % 4u == 0u) && (year % 100u != 0u)) || (year % 400u == 0u);
    uint32_t mon = 1u;
    for (int m = 0; m < 12; m++) {
        uint32_t md = (uint32_t)mdays[m] + ((m == 1 && leap) ? 1u : 0u);
        if (days < md) break;
        days -= md;
        mon++;
    }
    uint32_t mday = days + 1u;
    uint32_t yr   = year % 100u;

    uint8_t *b0 = a->rtc_bank[0];
    b0[0]  = (uint8_t)(sec % 10u);  b0[1]  = (uint8_t)(sec / 10u);
    b0[2]  = (uint8_t)(min % 10u);  b0[3]  = (uint8_t)(min / 10u);
    b0[4]  = (uint8_t)(hour % 10u); b0[5]  = (uint8_t)(hour / 10u);
    b0[6]  = (uint8_t)dow;
    b0[7]  = (uint8_t)(mday % 10u); b0[8]  = (uint8_t)(mday / 10u);
    b0[9]  = (uint8_t)(mon % 10u);  b0[10] = (uint8_t)(mon / 10u);
    b0[11] = (uint8_t)(yr % 10u);   b0[12] = (uint8_t)(yr / 10u);
    a->rtc_bank[1][10] = 0x01u; /* 24-hour mode */
    a->rtc_bank[1][11] = (uint8_t)(year % 4u);
}

static uint8_t amiga_rtc_read(jes68k_amiga_t *a, uint32_t reg) {
    reg &= 0x0Fu;
    if (reg == 0x0Du) return a->rtc_mode & 0x0Fu;
    if (reg >= 0x0Eu) return 0u;
    uint8_t bank = a->rtc_mode & 0x03u;
    if (bank == 0u) amiga_sync_rp5c01(a);
    return a->rtc_bank[bank][reg] & 0x0Fu;
}

static void amiga_rtc_write(jes68k_amiga_t *a, uint32_t reg, uint8_t val) {
    reg &= 0x0Fu;
    val &= 0x0Fu;
    if (reg == 0x0Du) { a->rtc_mode = val; return; }
    if (reg >= 0x0Eu) return;
    uint8_t bank = a->rtc_mode & 0x03u;
    a->rtc_bank[bank][reg] = val;
}

/* ============================================================================
 * 10. CIA-A / CIA-B Register Read & Write
 * ============================================================================ */
static uint8_t amiga_cia_read(jes68k_amiga_t *a, bool is_ciab, uint32_t reg) {
    jes68k_cia8520_t *cia = is_ciab ? &a->ciab : &a->ciaa;
    reg &= 0x0Fu;
    switch (reg) {
        case 0x0u: { /* PRA */
            if (!is_ciab) {
                /* CIA-A PRA: bit7=/FIR1(Joy1 Fire), bit6=/FIR0(LMB), bit5=/RDY, bit4=/TK0, bit3=/WPRO, bit2=/CHNG, bit1=LED, bit0=OVL */
                uint8_t in_bits = 0xBCu; /* All active-low inputs HIGH (inactive) by default */
                if ((a->joy1_mask & ((1u << 4) | (1u << 6) | (1u << 7))) != 0u) {
                    in_bits &= (uint8_t)~0x80u; /* /FIR1 = 0 when BT/USB Gamepad B/A/Start pressed */
                }
                if (!a->mouse_lbtn) in_bits |= 0x40u; else in_bits &= (uint8_t)~0x40u;
                if (a->df0.selected) {
                    if (a->df0.motor) {
                        in_bits &= (uint8_t)~0x20u; /* /RDY = 0 (motor spinning, drive ready!) */
                    } else {
                        /* Standard 3.5" Amiga DD Drive ID = 0x00000000 -> /RDY stays 0! */
                        in_bits &= (uint8_t)~0x20u;
                    }
                    if (a->df0.cyl == 0u) in_bits &= (uint8_t)~0x10u; /* /TK0 = 0 */
                    if (a->df0.inserted && !a->df0.disk_changed) in_bits |= 0x04u; /* /CHNG = 1 (disk present) */
                    else in_bits &= (uint8_t)~0x04u;                               /* /CHNG = 0 (no disk) */
                    in_bits &= (uint8_t)~0x08u; /* /WPRO = 0 (read-only safe) */
                }
                return (uint8_t)((cia->pra & cia->ddra) | (in_bits & (uint8_t)~cia->ddra));
            }
            return (uint8_t)((cia->pra & cia->ddra) | (0xFFu & (uint8_t)~cia->ddra));
        }
        case 0x1u: return (uint8_t)((cia->prb & cia->ddrb) | (0xFFu & (uint8_t)~cia->ddrb));
        case 0x2u: return cia->ddra;
        case 0x3u: return cia->ddrb;
        case 0x4u: return (uint8_t)(cia->ta & 0xFFu);
        case 0x5u: return (uint8_t)(cia->ta >> 8);
        case 0x6u: return (uint8_t)(cia->tb & 0xFFu);
        case 0x7u: return (uint8_t)(cia->tb >> 8);
        case 0x8u: { uint32_t v = cia->tod_latched ? cia->tod_latch : cia->tod; cia->tod_latched = false; return (uint8_t)(v & 0xFFu); }
        case 0x9u: { uint32_t v = cia->tod_latched ? cia->tod_latch : cia->tod; return (uint8_t)((v >> 8) & 0xFFu); }
        case 0xAu: { cia->tod_latch = cia->tod; cia->tod_latched = true; return (uint8_t)((cia->tod_latch >> 16) & 0xFFu); }
        case 0xCu: return cia->sdr;
        case 0xDu: { /* ICR read clears all flags */
            uint8_t r = cia->icr_data & 0x1Fu;
            if (r & cia->icr_mask & 0x1Fu) r |= 0x80u;
            cia->icr_data = 0u;
            return r;
        }
        case 0xEu: return cia->cra;
        case 0xFu: return cia->crb;
        default:   return 0xFFu;
    }
}

static void amiga_cia_write(jes68k_amiga_t *a, bool is_ciab, uint32_t reg, uint8_t val) {
    jes68k_cia8520_t *cia = is_ciab ? &a->ciab : &a->ciaa;
    reg &= 0x0Fu;
    switch (reg) {
        case 0x0u: cia->pra = val; break;
        case 0x1u:
            cia->prb = val;
            if (is_ciab) amiga_ciab_prb_write(a, val);
            break;
        case 0x2u: cia->ddra = val; break;
        case 0x3u: cia->ddrb = val; break;
        case 0x4u: cia->ta_latch = (uint16_t)((cia->ta_latch & 0xFF00u) | val); break;
        case 0x5u:
            cia->ta_latch = (uint16_t)((cia->ta_latch & 0x00FFu) | ((uint16_t)val << 8));
            /* MOS 8520 Hardware Manual: writing TAHI reloads TA when stopped OR in one-shot mode,
             * and in one-shot mode (CRA bit 3 = 1) automatically starts the timer (CRA bit 0 = 1)! */
            if (!(cia->cra & 0x01u) || (cia->cra & 0x08u)) {
                cia->ta = cia->ta_latch;
            }
            if (cia->cra & 0x08u) {
                cia->cra |= 0x01u;
            }
            break;
        case 0x6u: cia->tb_latch = (uint16_t)((cia->tb_latch & 0xFF00u) | val); break;
        case 0x7u:
            cia->tb_latch = (uint16_t)((cia->tb_latch & 0x00FFu) | ((uint16_t)val << 8));
            if (!(cia->crb & 0x01u) || (cia->crb & 0x08u)) {
                cia->tb = cia->tb_latch;
            }
            if (cia->crb & 0x08u) {
                cia->crb |= 0x01u;
            }
            break;
        case 0x8u:
            if (cia->crb & 0x80u) cia->tod_alarm = (cia->tod_alarm & 0xFFFF00u) | val;
            else { cia->tod = (cia->tod & 0xFFFF00u) | val; cia->tod_stopped = false; }
            break;
        case 0x9u:
            if (cia->crb & 0x80u) cia->tod_alarm = (cia->tod_alarm & 0xFF00FFu) | ((uint32_t)val << 8);
            else cia->tod = (cia->tod & 0xFF00FFu) | ((uint32_t)val << 8);
            break;
        case 0xAu:
            if (cia->crb & 0x80u) cia->tod_alarm = (cia->tod_alarm & 0x00FFFFu) | ((uint32_t)val << 16);
            else { cia->tod = (cia->tod & 0x00FFFFu) | ((uint32_t)val << 16); cia->tod_stopped = true; }
            break;
        case 0xCu:
            cia->sdr = val;
            if (cia->cra & 0x40u) { /* Output mode shift complete */
                cia_raise_irq(a, cia, is_ciab, 0x08u);
            }
            break;
        case 0xDu: /* ICR mask SET/CLR */
            if (val & 0x80u) cia->icr_mask |= (val & 0x1Fu);
            else             cia->icr_mask &= (uint8_t)~(val & 0x1Fu);
            amiga_update_cia_irqs(a);
            break;
        case 0xEu: {
            uint8_t prev_cra = cia->cra;
            if (val & 0x10u) cia->ta = cia->ta_latch; /* LOAD strobe */
            cia->cra = (uint8_t)(val & ~0x10u);
            /* Keyboard handshake detection: CIA-A SPMODE (bit 6) 1 -> 0 releases wait_ack! */
            if (!is_ciab && (prev_cra & 0x40u) && !(val & 0x40u)) {
                a->kbd_wait_ack = false;
                amiga_kbd_try_send(a);
            }
            break;
        }
        case 0xFu:
            if (val & 0x10u) cia->tb = cia->tb_latch;
            cia->crb = (uint8_t)(val & ~0x10u);
            break;
        default: break;
    }
}

/* ============================================================================
 * 11. Amiga 3000 Physical Bus Decode (8 / 16 / 32-bit)
 * ============================================================================ */
static inline bool amiga_ovl_active(const jes68k_amiga_t *a) {
    /* OVL = CIA-A PRA bit 0 (1 on reset -> ROM mirrored at 0x00000000!) */
    return ((a->ciaa.pra & 0x01u) != 0u);
}

uint8_t jes68k_amiga_read8(jes68k_emu_t *emu, uint32_t addr) {
    jes68k_amiga_t *a = &emu->amiga;

    /* 0x00000000..0x001FFFFF: 2 MB Chip RAM (with Kickstart ROM overlay on reset) */
    if (addr < JES68K_AMIGA_CHIP_SIZE) {
        if (amiga_ovl_active(a) && addr < JES68K_AMIGA_ROM_SIZE && a->rom) {
            return a->rom[addr];
        }
        return emu->ram[addr];
    }
    /* 0x07000000..0x07FFFFFF: 16 MB 32-Bit A3000 Ramsey Motherboard Fast RAM */
    if (addr >= JES68K_AMIGA_FAST_BASE && addr < JES68K_AMIGA_FAST_BASE + JES68K_AMIGA_FAST_SIZE) {
        return emu->ram[JES68K_AMIGA_FAST_RAM_OFF + (addr - JES68K_AMIGA_FAST_BASE)];
    }
    /* 0x00F80000..0x00FFFFFF: 512 KB Main Kickstart ROM */
    if (addr >= 0x00F80000u && addr <= 0x00FFFFFFu) {
        return a->rom ? a->rom[addr - 0x00F80000u] : 0xFFu;
    }
    /* 0x00E00000..0x00E7FFFF: 512 KB Extended ROM (AROS aros-ext.bin) */
    if (addr >= 0x00E00000u && addr <= 0x00E7FFFFu) {
        return (a->ext_rom_loaded && a->ext_rom) ? a->ext_rom[addr - 0x00E00000u] : 0xFFu;
    }
    /* 0x00BFD000..0x00BFEFFF: Dual MOS 8520 CIAs */
    if (addr >= 0x00BFD000u && addr <= 0x00BFEFFFu) {
        uint32_t reg = (addr >> 8) & 0x0Fu;
        if ((addr & 0x003000u) == 0x002000u && (addr & 1u) != 0u) {
            return amiga_cia_read(a, false, reg); /* CIA-A (odd bytes) */
        }
        if ((addr & 0x003000u) == 0x001000u && (addr & 1u) == 0u) {
            return amiga_cia_read(a, true, reg);  /* CIA-B (even bytes) */
        }
        return 0xFFu;
    }
    /* 0x00DFF000..0x00DFFFFF: ECS Custom Chips */
    if (addr >= 0x00DFF000u && addr <= 0x00DFFFFFu) {
        uint16_t w = amiga_custom_read16(emu, addr & 0x1FEu);
        return (addr & 1u) ? (uint8_t)(w & 0xFFu) : (uint8_t)(w >> 8);
    }
    /* 0x00DC0000..0x00DCFFFF: A3000 RP5C01 BattClock RTC */
    if (addr >= 0x00DC0000u && addr <= 0x00DCFFFFu) {
        return amiga_rtc_read(a, (addr >> 2) & 0x0Fu);
    }
    /* 0x00DD0000..0x00DDFFFF: A3000 SuperDMAC + WD33C93A SCSI Controller */
    if (addr >= 0x00DD0000u && addr <= 0x00DDFFFFu) {
        uint32_t off = addr & 0xFFu;
        switch (off) {
            case 0x03u: return a->sdmac_dawr;
            case 0x04u: return (uint8_t)(a->sdmac_wtc >> 24);
            case 0x05u: return (uint8_t)(a->sdmac_wtc >> 16);
            case 0x06u: return (uint8_t)(a->sdmac_wtc >> 8);
            case 0x07u: return (uint8_t)(a->sdmac_wtc & 0xFFu);
            case 0x0Bu: return a->sdmac_cntr;
            case 0x1Fu: return a->sdmac_istr;
            case 0x41u:
            case 0x49u: return a->wd_aux; /* WD33C93A SASR (Aux Status) */
            case 0x43u:
            case 0x4Bu: { /* WD33C93A SCMD (Data Register) */
                uint8_t r = a->wd_addr & 0x1Fu;
                uint8_t v = a->wd_regs[r];
                if (r == 0x17u) { /* Reading SCSI_STATUS acknowledges WD33C93A IRQ */
                    a->wd_aux &= (uint8_t)~0x80u;
                    a->sdmac_istr &= (uint8_t)~0x50u;
                }
                if (r != 0x17u && r != 0x18u && r != 0x1Fu) {
                    a->wd_addr = (uint8_t)((r + 1u) & 0x1Fu);
                }
                return v;
            }
            default: return 0x00u;
        }
    }
    /* 0x00DE0000..0x00DEFFFF: A3000 Ramsey & Gary */
    if (addr >= 0x00DE0000u && addr <= 0x00DEFFFFu) {
        uint32_t off = addr & 0xFFu;
        if (off == 0x03u) return a->ramsey_ctrl;
        if (off == 0x43u) return a->ramsey_ver;
        if (off < 8u)     return a->gary_regs[off];
        return 0xFFu;
    }
    /* Unmapped Zorro-II/III / Autoconfig space: 0x00 / 0xFF open bus (no Autoconfig boards) */
    if (addr >= 0x00E80000u && addr <= 0x00E8FFFFu) return 0x00u;
    return 0xFFu;
}

uint16_t jes68k_amiga_read16(jes68k_emu_t *emu, uint32_t addr) {
    jes68k_amiga_t *a = &emu->amiga;
    if (addr + 1u < JES68K_AMIGA_CHIP_SIZE) {
        if (amiga_ovl_active(a) && addr + 1u < JES68K_AMIGA_ROM_SIZE && a->rom) {
            return (uint16_t)(((uint16_t)a->rom[addr] << 8) | a->rom[addr + 1u]);
        }
        return (uint16_t)(((uint16_t)emu->ram[addr] << 8) | emu->ram[addr + 1u]);
    }
    if (addr >= JES68K_AMIGA_FAST_BASE && addr + 1u < JES68K_AMIGA_FAST_BASE + JES68K_AMIGA_FAST_SIZE) {
        uint32_t o = JES68K_AMIGA_FAST_RAM_OFF + (addr - JES68K_AMIGA_FAST_BASE);
        return (uint16_t)(((uint16_t)emu->ram[o] << 8) | emu->ram[o + 1u]);
    }
    if (addr >= 0x00F80000u && addr + 1u <= 0x00FFFFFFu && a->rom) {
        uint32_t o = addr - 0x00F80000u;
        return (uint16_t)(((uint16_t)a->rom[o] << 8) | a->rom[o + 1u]);
    }
    if (addr >= 0x00E00000u && addr + 1u <= 0x00E7FFFFu && a->ext_rom_loaded && a->ext_rom) {
        uint32_t o = addr - 0x00E00000u;
        return (uint16_t)(((uint16_t)a->ext_rom[o] << 8) | a->ext_rom[o + 1u]);
    }
    if (addr >= 0x00DFF000u && addr <= 0x00DFFFFFu) {
        return amiga_custom_read16(emu, addr & 0x1FEu);
    }
    return (uint16_t)(((uint16_t)jes68k_amiga_read8(emu, addr) << 8) | jes68k_amiga_read8(emu, addr + 1u));
}

uint32_t jes68k_amiga_read32(jes68k_emu_t *emu, uint32_t addr) {
    jes68k_amiga_t *a = &emu->amiga;
    if (addr + 3u < JES68K_AMIGA_CHIP_SIZE) {
        if (amiga_ovl_active(a) && addr + 3u < JES68K_AMIGA_ROM_SIZE && a->rom) {
            return ((uint32_t)a->rom[addr] << 24) | ((uint32_t)a->rom[addr + 1u] << 16) |
                   ((uint32_t)a->rom[addr + 2u] << 8) | a->rom[addr + 3u];
        }
        return ((uint32_t)emu->ram[addr] << 24) | ((uint32_t)emu->ram[addr + 1u] << 16) |
               ((uint32_t)emu->ram[addr + 2u] << 8) | emu->ram[addr + 3u];
    }
    if (addr >= JES68K_AMIGA_FAST_BASE && addr + 3u < JES68K_AMIGA_FAST_BASE + JES68K_AMIGA_FAST_SIZE) {
        uint32_t o = JES68K_AMIGA_FAST_RAM_OFF + (addr - JES68K_AMIGA_FAST_BASE);
        return ((uint32_t)emu->ram[o] << 24) | ((uint32_t)emu->ram[o + 1u] << 16) |
               ((uint32_t)emu->ram[o + 2u] << 8) | emu->ram[o + 3u];
    }
    if (addr >= 0x00F80000u && addr + 3u <= 0x00FFFFFFu && a->rom) {
        uint32_t o = addr - 0x00F80000u;
        return ((uint32_t)a->rom[o] << 24) | ((uint32_t)a->rom[o + 1u] << 16) |
               ((uint32_t)a->rom[o + 2u] << 8) | a->rom[o + 3u];
    }
    if (addr >= 0x00E00000u && addr + 3u <= 0x00E7FFFFu && a->ext_rom_loaded && a->ext_rom) {
        uint32_t o = addr - 0x00E00000u;
        return ((uint32_t)a->ext_rom[o] << 24) | ((uint32_t)a->ext_rom[o + 1u] << 16) |
               ((uint32_t)a->ext_rom[o + 2u] << 8) | a->ext_rom[o + 3u];
    }
    return ((uint32_t)jes68k_amiga_read16(emu, addr) << 16) | jes68k_amiga_read16(emu, addr + 2u);
}

void jes68k_amiga_write8(jes68k_emu_t *emu, uint32_t addr, uint8_t val) {
    jes68k_amiga_t *a = &emu->amiga;
    if (addr < JES68K_AMIGA_CHIP_SIZE) {
        if (!amiga_ovl_active(a)) emu->ram[addr] = val;
        return;
    }
    if (addr >= JES68K_AMIGA_FAST_BASE && addr < JES68K_AMIGA_FAST_BASE + JES68K_AMIGA_FAST_SIZE) {
        emu->ram[JES68K_AMIGA_FAST_RAM_OFF + (addr - JES68K_AMIGA_FAST_BASE)] = val;
        return;
    }
    if (addr >= 0x00BFD000u && addr <= 0x00BFEFFFu) {
        uint32_t reg = (addr >> 8) & 0x0Fu;
        if ((addr & 0x003000u) == 0x002000u && (addr & 1u) != 0u) {
            amiga_cia_write(a, false, reg, val);
            jes68k_emu_update_irqs(emu);
            return;
        }
        if ((addr & 0x003000u) == 0x001000u && (addr & 1u) == 0u) {
            amiga_cia_write(a, true, reg, val);
            jes68k_emu_update_irqs(emu);
            return;
        }
        return;
    }
    if (addr >= 0x00DFF000u && addr <= 0x00DFFFFFu) {
        amiga_custom_write16(emu, addr & 0x1FEu, (uint16_t)(((uint16_t)val << 8) | val));
        jes68k_emu_update_irqs(emu);
        return;
    }
    if (addr >= 0x00DC0000u && addr <= 0x00DCFFFFu) {
        amiga_rtc_write(a, (addr >> 2) & 0x0Fu, val);
        return;
    }
    if (addr >= 0x00DD0000u && addr <= 0x00DDFFFFu) {
        uint32_t off = addr & 0xFFu;
        switch (off) {
            case 0x03u: a->sdmac_dawr = val; break;
            case 0x04u: a->sdmac_wtc = (a->sdmac_wtc & 0x00FFFFFFu) | ((uint32_t)val << 24); break;
            case 0x05u: a->sdmac_wtc = (a->sdmac_wtc & 0xFF00FFFFu) | ((uint32_t)val << 16); break;
            case 0x06u: a->sdmac_wtc = (a->sdmac_wtc & 0xFFFF00FFu) | ((uint32_t)val << 8); break;
            case 0x07u: a->sdmac_wtc = (a->sdmac_wtc & 0xFFFFFF00u) | (uint32_t)val; break;
            case 0x0Bu:
                a->sdmac_cntr = val;
                amiga_update_cia_irqs(a);
                jes68k_emu_update_irqs(emu);
                break;
            case 0x1Bu: /* CINT: clear SuperDMAC interrupt latches */
                a->sdmac_istr &= (uint8_t)~0x60u;
                break;
            case 0x41u:
            case 0x49u: a->wd_addr = val & 0x1Fu; break; /* WD33C93A Address Register */
            case 0x43u:
            case 0x4Bu: { /* WD33C93A Data Register */
                uint8_t r = a->wd_addr & 0x1Fu;
                a->wd_regs[r] = val;
                if (r == 0x18u) { /* COMMAND */
                    uint8_t cmd = val & 0x1Fu;
                    if (cmd == 0x00u) {
                        /* RESET: report WD33C93A advanced features (0x01) or basic reset (0x00) */
                        a->wd_regs[0x17u] = (a->wd_regs[0x00u] & 0x08u) ? 0x01u : 0x00u;
                    } else if (cmd == 0x06u || cmd == 0x07u || cmd == 0x08u || cmd == 0x09u) {
                        /* SELECT / SELECT & TRANSFER -> 0x42 = Selection Timeout (no SCSI target) */
                        a->wd_regs[0x17u] = 0x42u;
                    } else {
                        a->wd_regs[0x17u] = 0x16u; /* Command complete */
                    }
                    a->wd_aux |= 0x80u;
                    a->sdmac_istr |= 0x50u; /* INT_P | INTS */
                    amiga_update_cia_irqs(a);
                    jes68k_emu_update_irqs(emu);
                } else if (r != 0x17u && r != 0x1Fu) {
                    a->wd_addr = (uint8_t)((r + 1u) & 0x1Fu);
                }
                break;
            }
            default: break;
        }
        return;
    }
    if (addr >= 0x00DE0000u && addr <= 0x00DEFFFFu) {
        uint32_t off = addr & 0xFFu;
        if (off == 0x03u) a->ramsey_ctrl = (uint8_t)((a->ramsey_ctrl & 0x08u) | (val & ~0x08u));
        else if (off < 8u) a->gary_regs[off] = val;
        return;
    }
}

void jes68k_amiga_write16(jes68k_emu_t *emu, uint32_t addr, uint16_t val) {
    jes68k_amiga_t *a = &emu->amiga;
    if (addr + 1u < JES68K_AMIGA_CHIP_SIZE) {
        if (!amiga_ovl_active(a)) {
            emu->ram[addr]      = (uint8_t)(val >> 8);
            emu->ram[addr + 1u] = (uint8_t)(val & 0xFFu);
        }
        return;
    }
    if (addr >= JES68K_AMIGA_FAST_BASE && addr + 1u < JES68K_AMIGA_FAST_BASE + JES68K_AMIGA_FAST_SIZE) {
        uint32_t o = JES68K_AMIGA_FAST_RAM_OFF + (addr - JES68K_AMIGA_FAST_BASE);
        emu->ram[o]      = (uint8_t)(val >> 8);
        emu->ram[o + 1u] = (uint8_t)(val & 0xFFu);
        return;
    }
    if (addr >= 0x00DFF000u && addr <= 0x00DFFFFFu) {
        amiga_custom_write16(emu, addr & 0x1FEu, val);
        jes68k_emu_update_irqs(emu);
        return;
    }
    jes68k_amiga_write8(emu, addr, (uint8_t)(val >> 8));
    jes68k_amiga_write8(emu, addr + 1u, (uint8_t)(val & 0xFFu));
}

void jes68k_amiga_write32(jes68k_emu_t *emu, uint32_t addr, uint32_t val) {
    jes68k_amiga_t *a = &emu->amiga;
    if (addr + 3u < JES68K_AMIGA_CHIP_SIZE) {
        if (!amiga_ovl_active(a)) {
            emu->ram[addr]      = (uint8_t)(val >> 24);
            emu->ram[addr + 1u] = (uint8_t)((val >> 16) & 0xFFu);
            emu->ram[addr + 2u] = (uint8_t)((val >> 8) & 0xFFu);
            emu->ram[addr + 3u] = (uint8_t)(val & 0xFFu);
        }
        return;
    }
    if (addr >= JES68K_AMIGA_FAST_BASE && addr + 3u < JES68K_AMIGA_FAST_BASE + JES68K_AMIGA_FAST_SIZE) {
        uint32_t o = JES68K_AMIGA_FAST_RAM_OFF + (addr - JES68K_AMIGA_FAST_BASE);
        emu->ram[o]      = (uint8_t)(val >> 24);
        emu->ram[o + 1u] = (uint8_t)((val >> 16) & 0xFFu);
        emu->ram[o + 2u] = (uint8_t)((val >> 8) & 0xFFu);
        emu->ram[o + 3u] = (uint8_t)(val & 0xFFu);
        return;
    }
    jes68k_amiga_write16(emu, addr, (uint16_t)(val >> 16));
    jes68k_amiga_write16(emu, addr + 2u, (uint16_t)(val & 0xFFFFu));
}

uint8_t jes68k_amiga_peek8(const jes68k_emu_t *emu, uint32_t addr) {
    const jes68k_amiga_t *a = &emu->amiga;
    if (addr < JES68K_AMIGA_CHIP_SIZE) {
        if (amiga_ovl_active(a) && addr < JES68K_AMIGA_ROM_SIZE && a->rom) return a->rom[addr];
        return emu->ram[addr];
    }
    if (addr >= JES68K_AMIGA_FAST_BASE && addr < JES68K_AMIGA_FAST_BASE + JES68K_AMIGA_FAST_SIZE) {
        return emu->ram[JES68K_AMIGA_FAST_RAM_OFF + (addr - JES68K_AMIGA_FAST_BASE)];
    }
    if (addr >= 0x00F80000u && addr <= 0x00FFFFFFu && a->rom) return a->rom[addr - 0x00F80000u];
    if (addr >= 0x00E00000u && addr <= 0x00E7FFFFu && a->ext_rom_loaded && a->ext_rom) return a->ext_rom[addr - 0x00E00000u];
    return 0u;
}

/* ============================================================================
 * 12. Scanline Frame Loop (25 MHz MC68030 + ECS Copper + CIAs + Audio)
 * ============================================================================ */
void jes68k_amiga_step_frame(jes68k_emu_t *emu) {
    jes68k_amiga_t *a = &emu->amiga;
    if (!a->rom_loaded) return;

    uint16_t total_lines = a->pal_mode ? 312u : 262u;
    /* ~25 MHz MC68030 -> ~1,580 CPU cycles/scanline (60 Hz NTSC) */
    uint32_t cyc_per_line = (JES68K_EMU_CPU_HZ / JES68K_EMU_FPS) / total_lines;
    /* Authentic E-clock = 715.909 kHz / 15.734 kHz = ~45.5 E-clocks/scanline! */
    const uint32_t eclk_per_line = 45u;

    /* Closed-loop 1:1 mouse servo with 1-frame pipeline compensation (damped & unconditionally
     * stable for both 1x Workbench 3.1 and 2x-Y AROS interlaced screens -> zero bounce/flicker!). */
    if (a->mouse_abs_valid && a->spr0_valid) {
        int32_t ex = (a->mouse_abs_x - a->spr0_cur_x) - a->mouse_inflight_x;
        int32_t ey = (a->mouse_abs_y - a->spr0_cur_y) - a->mouse_inflight_y;
        int32_t dx = 0, dy = 0;
        if (ex > 2 || ex < -2) {
            dx = ex / 3;
            if (dx == 0) dx = (ex > 0) ? 1 : -1;
        }
        if (ey > 2 || ey < -2) {
            dy = ey / 5;
            if (dy == 0) dy = (ey > 0) ? 1 : -1;
        }
        if (dx > 40) dx = 40; else if (dx < -40) dx = -40;
        if (dy > 28) dy = 28; else if (dy < -28) dy = -28;
        a->mouse_x = (uint8_t)(a->mouse_x + dx);
        a->mouse_y = (uint8_t)(a->mouse_y + dy);
        a->mouse_inflight_x = dx;
        a->mouse_inflight_y = dy * 2; /* Conservative 2x-Y upper-bound compensation prevents any overshoot */
    } else {
        a->mouse_inflight_x = 0;
        a->mouse_inflight_y = 0;
    }

    /* Start of frame: reload Copper PC from COP1LC */
    a->cop_pc = a->cop1lc;
    a->cop_waiting = false;

    for (uint16_t line = 0u; line < total_lines; line++) {
        a->vpos = line;
        a->hpos = 0u;

        /* VBlank interrupt on scanline 0 */
        if (line == 0u) {
            a->intreq |= (1u << 5); /* VERTB -> Level 3 */
            cia_tick_tod(a, &a->ciaa, false); /* CIA-A TOD counts 50/60 Hz VSync! */
        }
        cia_tick_tod(a, &a->ciab, true); /* CIA-B TOD counts 15.7 kHz HSync! */

        /* Step Copper BEFORE rendering scanline so per-line palette & BPLxPT swaps take effect! */
        amiga_copper_step_line(emu, line);

        /* Real Agnus reloads Sprite DMA control words around line 25 (after Copper loads SPRxPT!) */
        if (line == 25u) {
            amiga_reload_sprites_vblank(emu);
        }

        /* Render scanline bitplanes + hardware sprites into 640x480 RGBA */
        amiga_render_scanline(emu, line, emu->vt.fb_rgba);

        /* Execute MC68030 slice for this scanline */
        jes68k_emu_update_irqs(emu);
        int ran = m68k_execute((int)cyc_per_line);
        if (ran > 0) emu->total_cycles += (uint64_t)ran;

        /* Advance CIA-A & CIA-B E-clock timers */
        cia_tick_eclk(a, &a->ciaa, false, eclk_per_line);
        cia_tick_eclk(a, &a->ciab, true,  eclk_per_line);
        amiga_update_cia_irqs(a);
    }

    a->lof = !a->lof;
    a->frame_cnt++;
    /* Authentic 300 RPM floppy /INDEX pulse on CIA-B FLAG (ICR bit 4) every ~12 frames */
    if (a->df0.inserted && a->df0.motor && (a->frame_cnt % 12u) == 0u) {
        cia_raise_irq(a, &a->ciab, true, 0x10u);
    }
    a->rtc_frame_cnt++;
    if (a->rtc_frame_cnt >= JES68K_EMU_FPS) {
        a->rtc_frame_cnt = 0u;
        a->rtc_unix_sec++;
    }

    if (a->kbd_wait_ack && a->kbd_ack_timeout > 0u) {
        a->kbd_ack_timeout--;
        if (a->kbd_ack_timeout == 0u) a->kbd_wait_ack = false;
    }
    amiga_kbd_try_send(a);

    /* Mix 1 frame of 44.1 kHz stereo Paula audio */
    amiga_tick_audio(emu, 44100u / JES68K_EMU_FPS);
    emu->cpu_idle = false;
    emu->led_mask = 0x03u | (a->df0.motor ? 0x08u : 0x00u); /* PWR + 68K + DF0 activity */
}

/* ============================================================================
 * 13. Lifecycle, Media Loaders, Input & Audio Drain
 * ============================================================================ */
bool jes68k_amiga_init(jes68k_amiga_t *a) {
    memset(a, 0, sizeof(*a));
    a->rom = (uint8_t *)calloc(1u, JES68K_AMIGA_ROM_SIZE);
    a->ext_rom = (uint8_t *)calloc(1u, JES68K_AMIGA_EXT_SIZE);
    if (!a->rom || !a->ext_rom) {
        jes68k_amiga_destroy(a);
        return false;
    }
    a->ramsey_ctrl = 0x08u; /* 1Mx4 -> 16 MB 32-bit Fast RAM */
    a->ramsey_ver  = 0x0Du; /* Ramsey Rev 04 (A3000) */
    a->rtc_mode    = 0x08u; /* Timer enable */
    a->df0.mfm_cyl = -1;
    a->df0.mfm_side = -1;
    a->df0.prev_prb = 0xFFu;
    return true;
}

void jes68k_amiga_destroy(jes68k_amiga_t *a) {
    if (!a) return;
    free(a->rom);     a->rom = NULL;
    free(a->ext_rom); a->ext_rom = NULL;
    free(a->df0.adf); a->df0.adf = NULL;
    a->rom_loaded = false;
    a->ext_rom_loaded = false;
}

void jes68k_amiga_cpu_reset_instr(jes68k_emu_t *emu) {
    jes68k_amiga_t *a = &emu->amiga;
    a->dmacon = 0u;
    a->intena = 0u;
    a->intreq = 0u;
    a->adkcon = 0u;
    memset(&a->ciaa, 0, sizeof(a->ciaa));
    memset(&a->ciab, 0, sizeof(a->ciab));
    a->ciaa.pra = 0x01u; /* OVL=1 on peripheral reset; Kickstart continues from $F80000! */
    a->ciaa.ddra = 0x03u;
    a->ciaa.ta = a->ciaa.ta_latch = 0xFFFFu;
    a->ciaa.tb = a->ciaa.tb_latch = 0xFFFFu;
    a->ciab.ta = a->ciab.ta_latch = 0xFFFFu;
    a->ciab.tb = a->ciab.tb_latch = 0xFFFFu;
    a->ciab.prb = 0xFFu;
    a->df0.prev_prb = 0xFFu;
}

void jes68k_amiga_reset(jes68k_emu_t *emu) {
    jes68k_amiga_t *a = &emu->amiga;
    /* Clear 2 MB Chip RAM + 16 MB Fast RAM */
    memset(emu->ram, 0, JES68K_AMIGA_CHIP_SIZE);
    memset(emu->ram + JES68K_AMIGA_FAST_RAM_OFF, 0, JES68K_AMIGA_FAST_SIZE);
    memset(emu->vt.fb_rgba, 0, sizeof(emu->vt.fb_rgba));

    jes68k_amiga_cpu_reset_instr(emu);
    a->ramsey_ctrl = 0x08u;
    a->ramsey_ver  = 0x0Du;
    a->sdmac_dawr  = 0u;
    a->sdmac_wtc   = 0u;
    a->sdmac_cntr  = 0u;
    a->sdmac_istr  = 0u;
    a->wd_addr     = 0u;
    a->wd_aux      = 0u;
    memset(a->wd_regs, 0, sizeof(a->wd_regs));
    a->rtc_mode    = 0x08u;
    a->rtc_unix_sec = jes68k_start_date(740000000ull, true); /* fixed: 1993-06-13 */
    a->pal_mode    = false;
    a->lof         = false;
    a->vpos        = 0u;
    a->hpos        = 0u;
    a->frame_cnt   = 0u;
    a->cop1lc = a->cop2lc = a->cop_pc = 0u;
    a->cop_waiting = true;
    a->cop_instrs = 0u;
    a->blt_ops = 0u;
    a->blt_zero = true;
    a->diwstrt = 0x2C81u;
    a->diwstop = 0xF4C1u;
    a->ddfstrt = 0x0038u;
    a->ddfstop = 0x00D0u;
    a->bplcon0 = 0u;
    a->bplcon1 = a->bplcon2 = a->bplcon3 = 0u;
    a->bpl1mod = a->bpl2mod = 0;
    memset(a->bplpt, 0, sizeof(a->bplpt));
    memset(a->color, 0, sizeof(a->color));
    memset(a->sprpt, 0, sizeof(a->sprpt));
    memset(a->sprpos, 0, sizeof(a->sprpos));
    memset(a->sprctl, 0, sizeof(a->sprctl));
    memset(a->aud, 0, sizeof(a->aud));
    a->audio_rd = a->audio_wr = 0u;
    a->kbd_head = a->kbd_tail = a->kbd_cnt = 0u;
    a->kbd_wait_ack = false;
    a->ser_len = 0u;
    a->ser_log[0] = '\0';
    a->df0.cyl = 0u;
    a->df0.side = 0u;
    a->df0.motor = false;
    a->df0.selected = false;
    a->df0.dsklen = a->df0.dsklen_prev = 0u;
    a->df0.dsksync = 0x4489u;
    a->mouse_abs_valid = false;
    a->spr0_valid = false;
}

bool jes68k_amiga_load_rom(jes68k_amiga_t *a, const uint8_t *rom, size_t len, const char *label) {
    if (!a || !a->rom || !rom || (len != 262144u && len != 524288u)) return false;
    if (len == 262144u) {
        /* Mirror 256 KB Kickstart 1.3 twice across 0xF80000..0xFFFFFF */
        memcpy(a->rom, rom, 262144u);
        memcpy(a->rom + 262144u, rom, 262144u);
    } else {
        memcpy(a->rom, rom, 524288u);
    }
    a->rom_loaded = true;
    snprintf(a->rom_label, sizeof(a->rom_label), "%s", (label && label[0]) ? label : "Amiga Kickstart ROM");
    return true;
}

bool jes68k_amiga_load_ext_rom(jes68k_amiga_t *a, const uint8_t *ext, size_t len) {
    if (!a || !a->ext_rom) return false;
    if (!ext || len == 0u) {
        a->ext_rom_loaded = false;
        return true;
    }
    if (len > JES68K_AMIGA_EXT_SIZE) return false;
    memset(a->ext_rom, 0xFF, JES68K_AMIGA_EXT_SIZE);
    memcpy(a->ext_rom, ext, len);
    a->ext_rom_loaded = true;
    return true;
}

bool jes68k_amiga_insert_adf(jes68k_amiga_t *a, const uint8_t *adf, size_t len) {
    if (!a || !adf || len < 1024u || len > 1048576u) return false;
    free(a->df0.adf);
    a->df0.adf = (uint8_t *)malloc(len);
    if (!a->df0.adf) return false;
    memcpy(a->df0.adf, adf, len);
    a->df0.adf_size = (uint32_t)len;
    a->df0.inserted = true;
    a->df0.disk_changed = false;
    a->df0.mfm_cyl = -1;
    a->df0.mfm_side = -1;
    return true;
}

void jes68k_amiga_eject_adf(jes68k_amiga_t *a) {
    if (!a) return;
    free(a->df0.adf);
    a->df0.adf = NULL;
    a->df0.adf_size = 0u;
    a->df0.inserted = false;
    a->df0.disk_changed = true;
    a->df0.mfm_cyl = -1;
}

uint32_t jes68k_amiga_drain_audio_f32(jes68k_amiga_t *a, float *out_l, float *out_r, uint32_t max_frames) {
    uint32_t n = 0u;
    while (n < max_frames && a->audio_rd != a->audio_wr) {
        out_l[n] = a->audio_l[a->audio_rd];
        out_r[n] = a->audio_r[a->audio_rd];
        a->audio_rd = (a->audio_rd + 1u) % JES68K_AMIGA_AUDIO_FRAMES;
        n++;
    }
    return n;
}

void jes68k_amiga_key(jes68k_amiga_t *a, uint8_t rawkey, bool down) {
    if (!a || a->kbd_cnt >= JES68K_AMIGA_KBD_Q_SIZE) return;
    uint8_t code = (uint8_t)((rawkey & 0x7Fu) | (down ? 0x00u : 0x80u));
    a->kbd_q[a->kbd_tail] = code;
    a->kbd_tail = (uint8_t)((a->kbd_tail + 1u) % JES68K_AMIGA_KBD_Q_SIZE);
    a->kbd_cnt++;
    amiga_kbd_try_send(a);
}

void jes68k_amiga_mouse_delta(jes68k_amiga_t *a, int dx, int dy, int lbtn, int rbtn) {
    if (!a) return;
    a->mouse_x = (uint8_t)(a->mouse_x + (int8_t)dx);
    a->mouse_y = (uint8_t)(a->mouse_y + (int8_t)dy);
    if (lbtn >= 0) a->mouse_lbtn = (lbtn != 0);
    if (rbtn >= 0) a->mouse_rbtn = (rbtn != 0);
}

void jes68k_amiga_mouse_abs(jes68k_amiga_t *a, int x, int y, int lbtn, int rbtn) {
    if (!a) return;
    if (x < 0) x = 0; else if (x > 639) x = 639;
    if (y < 0) y = 0; else if (y > 479) y = 479;
    /* When SPR0 is active (Workbench / AROS / Intuition), jes68k_amiga_step_frame() runs a
     * closed-loop servo from measured SPR0 -> (mouse_abs_x, mouse_abs_y) with zero drift!
     * When SPR0 is inactive (games/boot), fall back to 1:1 clamped relative JOY0DAT deltas. */
    if (!a->spr0_valid && a->mouse_abs_valid) {
        int dx = x - a->mouse_abs_x;
        int dy = y - a->mouse_abs_y;
        if (dx > 56) dx = 56; else if (dx < -56) dx = -56;
        if (dy > 56) dy = 56; else if (dy < -56) dy = -56;
        a->mouse_x = (uint8_t)(a->mouse_x + dx);
        a->mouse_y = (uint8_t)(a->mouse_y + dy);
    }
    a->mouse_abs_x = x;
    a->mouse_abs_y = y;
    a->mouse_abs_valid = true;
    if (lbtn >= 0) a->mouse_lbtn = (lbtn != 0);
    if (rbtn >= 0) a->mouse_rbtn = (rbtn != 0);
}

void jes68k_amiga_set_joystick(jes68k_amiga_t *a, uint16_t pad_mask) {
    if (!a) return;
    a->joy1_mask = pad_mask & 0x0FFFu;
}
