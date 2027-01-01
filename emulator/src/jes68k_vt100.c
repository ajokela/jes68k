/*
 * JES-68K — Pixel-Exact 80x30 Hardware ANSI/VT100 HDMI Console Renderer
 * Mirrors rtl/jes68k_hdmi_vt100.v 1:1 (same 80x30 grid, same ring-buffer scroll,
 * same CSI parser, same 96-glyph 8x8->8x16 font ROM, same 16-color ANSI palette).
 */
#include "jes68k_emu.h"
#include "jes68k_font8x8.h"

#include <string.h>

/* Exact 16-color palette from rtl/jes68k_hdmi_vt100.v (stored as 0xAABBGGRR for Canvas ImageData) */
#define RGBA_LE(r, g, b) (0xFF000000u | ((uint32_t)(b) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(r))

static const uint32_t ANSI_PALETTE[16] = {
    RGBA_LE(0x0C, 0x10, 0x17), /* 0: Deep Slate Black (crisp NetBSD terminal bg) */
    RGBA_LE(0xCC, 0x33, 0x33), /* 1: Red */
    RGBA_LE(0x33, 0xBB, 0x55), /* 2: Green */
    RGBA_LE(0xCC, 0x99, 0x22), /* 3: Yellow / Amber */
    RGBA_LE(0x33, 0x66, 0xCC), /* 4: Blue */
    RGBA_LE(0xAA, 0x44, 0xAA), /* 5: Magenta */
    RGBA_LE(0x22, 0xAA, 0xBB), /* 6: Cyan */
    RGBA_LE(0xD8, 0xDC, 0xE2), /* 7: Light Gray / White (default fg) */
    RGBA_LE(0x55, 0x5D, 0x68), /* 8: Bright Black (Dark Gray) */
    RGBA_LE(0xFF, 0x55, 0x55), /* 9: Bright Red */
    RGBA_LE(0x55, 0xFF, 0x77), /* 10: Bright Green */
    RGBA_LE(0xFF, 0xDD, 0x55), /* 11: Bright Yellow */
    RGBA_LE(0x55, 0x99, 0xFF), /* 12: Bright Blue */
    RGBA_LE(0xFF, 0x66, 0xFF), /* 13: Bright Magenta */
    RGBA_LE(0x55, 0xEE, 0xFF), /* 14: Bright Cyan */
    RGBA_LE(0xFF, 0xFF, 0xFF), /* 15: Pure White */
};

static inline uint8_t wrap_row(uint8_t sum) {
    return (sum >= JES68K_EMU_VT_ROWS) ? (uint8_t)(sum - JES68K_EMU_VT_ROWS) : sum;
}

static inline uint8_t eff_attr(const jes68k_vt100_t *vt) {
    uint8_t fg = vt->cur_bold ? (uint8_t)(vt->cur_fg | 0x08u) : vt->cur_fg;
    uint8_t bg = vt->cur_bg;
    return vt->cur_rev ? (uint8_t)((fg << 4) | bg) : (uint8_t)((bg << 4) | fg);
}

static void vt_clear_range(jes68k_vt100_t *vt, uint8_t r0, uint8_t c0, uint8_t r1, uint8_t c1, uint8_t attr) {
    uint16_t blank = (uint16_t)(((uint16_t)attr << 8) | 0x20u);
    uint8_t r = r0, c = c0;
    while (true) {
        uint8_t pr = wrap_row((uint8_t)(vt->row_base + r));
        vt->vram[pr * JES68K_EMU_VT_COLS + c] = blank;
        if (r == r1 && c == c1) break;
        if (c == JES68K_EMU_VT_COLS - 1u) {
            c = 0u;
            r++;
            if (r >= JES68K_EMU_VT_ROWS) break;
        } else {
            c++;
        }
    }
}

static void vt_apply_sgr(jes68k_vt100_t *vt, uint8_t p) {
    if (p == 0u) {
        vt->cur_fg = 7u; vt->cur_bg = 0u; vt->cur_bold = false; vt->cur_rev = false;
    } else if (p == 1u)  { vt->cur_bold = true; }
    else if (p == 7u)    { vt->cur_rev  = true; }
    else if (p == 22u)   { vt->cur_bold = false; }
    else if (p == 27u)   { vt->cur_rev  = false; }
    else if (p >= 30u && p <= 37u) { vt->cur_fg = (uint8_t)(p - 30u); }
    else if (p == 39u)   { vt->cur_fg = 7u; }
    else if (p >= 40u && p <= 47u) { vt->cur_bg = (uint8_t)(p - 40u); }
    else if (p == 49u)   { vt->cur_bg = 0u; }
    else if (p >= 90u && p <= 97u) { vt->cur_fg = (uint8_t)((p - 90u) | 0x08u); }
}

void jes68k_vt100_reset(jes68k_vt100_t *vt) {
    memset(vt, 0, sizeof(*vt));
    vt->cur_fg = 7u;
    vt->cur_bg = 0u;
    vt_clear_range(vt, 0u, 0u, JES68K_EMU_VT_ROWS - 1u, JES68K_EMU_VT_COLS - 1u, 0x07u);
    jes68k_vt100_render_rgba(vt, true);
}

static void vt_newline(jes68k_vt100_t *vt) {
    if (vt->cur_r == JES68K_EMU_VT_ROWS - 1u) {
        vt->row_base = wrap_row((uint8_t)(vt->row_base + 1u));
        vt_clear_range(vt, JES68K_EMU_VT_ROWS - 1u, 0u, JES68K_EMU_VT_ROWS - 1u, JES68K_EMU_VT_COLS - 1u, eff_attr(vt));
    } else {
        vt->cur_r++;
    }
}

void jes68k_vt100_putc(jes68k_vt100_t *vt, uint8_t ch) {
    if (vt->esc_st == 0u) {
        if (ch == 0x1Bu) {
            vt->esc_st = 1u;
            vt->csi_p0 = 0u; vt->csi_p1 = 0u;
            vt->csi_p0_set = false; vt->csi_p1_set = false;
            vt->csi_param_idx = false;
        } else if (ch == '\r') {
            vt->cur_c = 0u;
        } else if (ch == '\n' || ch == '\v') {
            vt_newline(vt);
        } else if (ch == '\b') {
            if (vt->cur_c > 0u) vt->cur_c--;
        } else if (ch == '\t') {
            uint8_t nc = (uint8_t)((vt->cur_c & 0xF8u) + 8u);
            vt->cur_c = (nc >= JES68K_EMU_VT_COLS) ? (JES68K_EMU_VT_COLS - 1u) : nc;
        } else if (ch == '\f') {
            vt->cur_c = 0u; vt->cur_r = 0u;
            vt_clear_range(vt, 0u, 0u, JES68K_EMU_VT_ROWS - 1u, JES68K_EMU_VT_COLS - 1u, eff_attr(vt));
        } else if (ch >= 0x20u && ch <= 0x7Eu) {
            uint8_t glyph_ch = ch;
            if (vt->dec_gfx) {
                switch (ch) {
                    case 'l': glyph_ch = 0x80u; break; /* top-left corner */
                    case 'k': glyph_ch = 0x81u; break; /* top-right corner */
                    case 'm': glyph_ch = 0x82u; break; /* bottom-left corner */
                    case 'j': glyph_ch = 0x83u; break; /* bottom-right corner */
                    case 'q': glyph_ch = 0x84u; break; /* horizontal bar */
                    case 'x': glyph_ch = 0x85u; break; /* vertical bar */
                    case 't': glyph_ch = 0x86u; break; /* left tee */
                    case 'u': glyph_ch = 0x87u; break; /* right tee */
                    case 'v': glyph_ch = 0x88u; break; /* bottom tee */
                    case 'w': glyph_ch = 0x89u; break; /* top tee */
                    case 'n': glyph_ch = 0x8Au; break; /* cross */
                    default:  break;
                }
            }
            uint8_t pr = wrap_row((uint8_t)(vt->row_base + vt->cur_r));
            vt->vram[pr * JES68K_EMU_VT_COLS + vt->cur_c] = (uint16_t)(((uint16_t)eff_attr(vt) << 8) | glyph_ch);
            if (vt->cur_c == JES68K_EMU_VT_COLS - 1u) {
                vt->cur_c = 0u;
                vt_newline(vt);
            } else {
                vt->cur_c++;
            }
        }
    } else if (vt->esc_st == 1u) {
        if (ch == '[') {
            vt->esc_st = 2u;
        } else if (ch == '(' || ch == ')' || ch == '*' || ch == '+') {
            vt->esc_st = 3u; /* Consume 1-byte G0/G1 charset designator (e.g. ESC ( 0 / ESC ( B) */
        } else if (ch == 'c') {
            jes68k_vt100_reset(vt);
        } else {
            vt->esc_st = 0u;
        }
    } else if (vt->esc_st == 3u) {
        if (ch == '0') vt->dec_gfx = true;
        else if (ch == 'B' || ch == 'A') vt->dec_gfx = false;
        vt->esc_st = 0u;
    } else if (vt->esc_st == 2u) {
        if (ch >= '0' && ch <= '9') {
            if (!vt->csi_param_idx) {
                vt->csi_p0 = (uint8_t)(vt->csi_p0 * 10u + (ch - '0'));
                vt->csi_p0_set = true;
            } else {
                vt->csi_p1 = (uint8_t)(vt->csi_p1 * 10u + (ch - '0'));
                vt->csi_p1_set = true;
            }
        } else if (ch == ';') {
            vt->csi_param_idx = true;
        } else if (ch == '?') {
            /* Ignore DEC private mode prefix */
        } else {
            vt->esc_st = 0u;
            uint8_t p0_nz = (!vt->csi_p0_set || vt->csi_p0 == 0u) ? 1u : vt->csi_p0;
            uint8_t p1_nz = (!vt->csi_p1_set || vt->csi_p1 == 0u) ? 1u : vt->csi_p1;
            switch (ch) {
                case 'H':
                case 'f':
                    vt->cur_r = (p0_nz > JES68K_EMU_VT_ROWS) ? (JES68K_EMU_VT_ROWS - 1u) : (uint8_t)(p0_nz - 1u);
                    vt->cur_c = (p1_nz > JES68K_EMU_VT_COLS) ? (JES68K_EMU_VT_COLS - 1u) : (uint8_t)(p1_nz - 1u);
                    break;
                case 'A':
                    vt->cur_r = (vt->cur_r > p0_nz) ? (uint8_t)(vt->cur_r - p0_nz) : 0u;
                    break;
                case 'B': {
                    uint32_t nr = (uint32_t)vt->cur_r + p0_nz;
                    vt->cur_r = (nr >= JES68K_EMU_VT_ROWS) ? (JES68K_EMU_VT_ROWS - 1u) : (uint8_t)nr;
                    break;
                }
                case 'C': {
                    uint32_t nc = (uint32_t)vt->cur_c + p0_nz;
                    vt->cur_c = (nc >= JES68K_EMU_VT_COLS) ? (JES68K_EMU_VT_COLS - 1u) : (uint8_t)nc;
                    break;
                }
                case 'D':
                    vt->cur_c = (vt->cur_c > p0_nz) ? (uint8_t)(vt->cur_c - p0_nz) : 0u;
                    break;
                case 'J':
                    if (vt->csi_p0 == 2u) {
                        vt_clear_range(vt, 0u, 0u, JES68K_EMU_VT_ROWS - 1u, JES68K_EMU_VT_COLS - 1u, eff_attr(vt));
                    } else if (vt->csi_p0 == 1u) {
                        vt_clear_range(vt, 0u, 0u, vt->cur_r, vt->cur_c, eff_attr(vt));
                    } else {
                        vt_clear_range(vt, vt->cur_r, vt->cur_c, JES68K_EMU_VT_ROWS - 1u, JES68K_EMU_VT_COLS - 1u, eff_attr(vt));
                    }
                    break;
                case 'K':
                    if (vt->csi_p0 == 2u) {
                        vt_clear_range(vt, vt->cur_r, 0u, vt->cur_r, JES68K_EMU_VT_COLS - 1u, eff_attr(vt));
                    } else if (vt->csi_p0 == 1u) {
                        vt_clear_range(vt, vt->cur_r, 0u, vt->cur_r, vt->cur_c, eff_attr(vt));
                    } else {
                        vt_clear_range(vt, vt->cur_r, vt->cur_c, vt->cur_r, JES68K_EMU_VT_COLS - 1u, eff_attr(vt));
                    }
                    break;
                case 'm':
                    if (!vt->csi_p0_set) {
                        vt_apply_sgr(vt, 0u);
                    } else {
                        vt_apply_sgr(vt, vt->csi_p0);
                        if (vt->csi_p1_set) vt_apply_sgr(vt, vt->csi_p1);
                    }
                    break;
                default:
                    break;
            }
        }
    }
}

void jes68k_vt100_puts(jes68k_vt100_t *vt, const char *s) {
    if (!s) return;
    while (*s) jes68k_vt100_putc(vt, (uint8_t)*s++);
}

/* Crisp 8x8 DEC Special Graphics box-drawing glyphs (0x80..0x8A) for NetBSD sysinst/curses */
static const uint8_t DEC_BOX_GLYPHS[11][8] = {
    { 0x00, 0x00, 0x00, 0x1F, 0x10, 0x10, 0x10, 0x10 }, /* 0x80 'l': ┌ */
    { 0x00, 0x00, 0x00, 0xF0, 0x10, 0x10, 0x10, 0x10 }, /* 0x81 'k': ┐ */
    { 0x10, 0x10, 0x10, 0x1F, 0x00, 0x00, 0x00, 0x00 }, /* 0x82 'm': └ */
    { 0x10, 0x10, 0x10, 0xF0, 0x00, 0x00, 0x00, 0x00 }, /* 0x83 'j': ┘ */
    { 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00 }, /* 0x84 'q': ─ */
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10 }, /* 0x85 'x': │ */
    { 0x10, 0x10, 0x10, 0x1F, 0x10, 0x10, 0x10, 0x10 }, /* 0x86 't': ├ */
    { 0x10, 0x10, 0x10, 0xF0, 0x10, 0x10, 0x10, 0x10 }, /* 0x87 'u': ┤ */
    { 0x10, 0x10, 0x10, 0xFF, 0x00, 0x00, 0x00, 0x00 }, /* 0x88 'v': ┴ */
    { 0x00, 0x00, 0x00, 0xFF, 0x10, 0x10, 0x10, 0x10 }, /* 0x89 'w': ┬ */
    { 0x10, 0x10, 0x10, 0xFF, 0x10, 0x10, 0x10, 0x10 }, /* 0x8A 'n': ┼ */
};

void jes68k_vt100_render_rgba(jes68k_vt100_t *vt, bool cursor_visible) {
    for (uint32_t row = 0u; row < JES68K_EMU_VT_ROWS; row++) {
        uint8_t pr = wrap_row((uint8_t)(vt->row_base + row));
        const uint16_t *vrow = &vt->vram[pr * JES68K_EMU_VT_COLS];
        for (uint32_t col = 0u; col < JES68K_EMU_VT_COLS; col++) {
            uint16_t cell = vrow[col];
            uint8_t ascii = (uint8_t)(cell & 0xFFu);
            uint8_t attr  = (uint8_t)(cell >> 8);
            uint32_t fg   = ANSI_PALETTE[attr & 0x0Fu];
            uint32_t bg   = ANSI_PALETTE[(attr >> 4) & 0x0Fu];
            const uint8_t *glyph;
            if (ascii >= 0x80u && ascii <= 0x8Au) {
                glyph = DEC_BOX_GLYPHS[ascii - 0x80u];
            } else {
                uint8_t gidx = (ascii >= 0x20u && ascii <= 0x7Fu) ? (uint8_t)(ascii - 0x20u) : 0u;
                glyph = JES68K_FONT8X8[gidx];
            }
            bool is_cur   = cursor_visible && (row == vt->cur_r) && (col == vt->cur_c);

            for (uint32_t gy = 0u; gy < 8u; gy++) {
                uint8_t bits = glyph[gy];
                uint32_t y0 = row * 16u + gy * 2u;
                uint32_t *dst0 = &vt->fb_rgba[y0 * JES68K_EMU_FB_W + col * 8u];
                uint32_t *dst1 = &vt->fb_rgba[(y0 + 1u) * JES68K_EMU_FB_W + col * 8u];
                for (uint32_t gx = 0u; gx < 8u; gx++) {
                    bool px = ((bits >> (7u - gx)) & 1u) != 0u;
                    uint32_t c = (is_cur ? !px : px) ? fg : bg;
                    dst0[gx] = c;
                    dst1[gx] = c;
                }
            }
        }
    }
}
