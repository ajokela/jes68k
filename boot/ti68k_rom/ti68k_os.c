/*
 * JES-16 (jes68k) — Open-Source Bare-Metal MC68000 TI-92 Plus / TI-89 Graphing & CAS OS
 * Compiled directly to Motorola MC68000 machine code (-m68000 -O1 -nostdlib) and runs on
 * genuine TI-92 Plus hardware registers:
 *   - $004C00           : 240x128 picture; the display keeps a copy of what is written here
 *   - $700017           : which 4 KB window the display copies ($4C00 + 4 KB x value)
 *   - $600018 / $60001B : 10x8 Hardware Keyboard Matrix Scanner
 *   - $60000E           : sound, one bit for each side of the link port
 *   - Auto-Int 1 (IPL1) : 256 Hz, three for each picture of the display: shows two pictures in turn for gray
 *   - Auto-Int 5 (IPL5) : Programmable Timer Cursor Blink & Clock ISR
 *
 * Features:
 *   F1: Calc  — Full recursive-descent scientific calculator (+,-,*,/,^,(),sqrt,sin,cos,tan,ln,exp,pi,e,ans,fact,prime)
 *   F2: Graph — Interactive real-time 240x128 Cartesian function plotter w/ zoom & function cycling
 *   F3: CAS   — Page of fixed textbook examples (text only, there is no symbolic engine yet)
 *   F4: Gray4 — four shades: dark picture for two thirds of the time, light picture for one third
 *   F5: HW    — Live $600000 ASIC register & key-matrix monitor + PWM audio test
 */
#include <stdint.h>
#include <stdbool.h>

#define IO_LINK_CTRL   (*(volatile uint8_t  *)0x0060000Eu)
#define IO_LCD_WINDOW  (*(volatile uint8_t  *)0x00700017u)
#define IO_LCD_ON      (*(volatile uint8_t  *)0x0070001Du)
#define IO_TIMER_CTRL  (*(volatile uint8_t  *)0x00600015u)
#define IO_TIMER_VAL   (*(volatile uint8_t  *)0x00600017u)
#define IO_KEY_MASK    (*(volatile uint16_t *)0x00600018u)
#define IO_KEY_ROW     (*(volatile uint8_t  *)0x0060001Bu)

#define LCD_PLANE0     ((uint8_t *)0x00004C00u) /* 240x128 = 30*128 = 3840 bytes */
#define LCD_PLANE1     ((uint8_t *)0x00006C00u) /* The light picture for four shades; plain memory */
#define LCD_W          240
#define LCD_H          128
#define LCD_STRIDE     30

extern uint32_t _etext, _sdata, _edata, _sbss, _ebss;

void _start(void);
void ti_main(void);
void isr_default(void) __attribute__((interrupt));
void isr_ai1(void)     __attribute__((interrupt));
void isr_ai5(void)     __attribute__((interrupt));

static volatile uint32_t g_ai1_ticks = 0;
static volatile uint32_t g_ai5_ticks = 0;
static volatile uint8_t  g_gray_en   = 0;
static volatile uint8_t  g_gray_cnt  = 0;

/* Vector Table @ 0x00400000 (overlaid at 0x00000000 on reset!) */
__attribute__((section(".vectors"), used))
const uint32_t g_vectors[64] = {
    0x0003FFF0u,              /* 0: Initial SSP */
    (uint32_t)_start,         /* 1: Initial PC */
    (uint32_t)isr_default, (uint32_t)isr_default, (uint32_t)isr_default, (uint32_t)isr_default,
    (uint32_t)isr_default, (uint32_t)isr_default, (uint32_t)isr_default, (uint32_t)isr_default,
    (uint32_t)isr_default, (uint32_t)isr_default, (uint32_t)isr_default, (uint32_t)isr_default,
    (uint32_t)isr_default, (uint32_t)isr_default, (uint32_t)isr_default, (uint32_t)isr_default,
    (uint32_t)isr_default, (uint32_t)isr_default, (uint32_t)isr_default, (uint32_t)isr_default,
    (uint32_t)isr_default, (uint32_t)isr_default, (uint32_t)isr_default,
    (uint32_t)isr_ai1,        /* 25: Auto-Int 1 (IPL 1 - 256 Hz LCD / Grayscale Sync) */
    (uint32_t)isr_default,    /* 26: Auto-Int 2 (Key) */
    (uint32_t)isr_default,    /* 27: Auto-Int 3 */
    (uint32_t)isr_default,    /* 28: Auto-Int 4 */
    (uint32_t)isr_ai5,        /* 29: Auto-Int 5 (IPL 5 - Programmable Timer) */
    (uint32_t)isr_default,    /* 30: Auto-Int 6 (ON) */
    (uint32_t)isr_default,    /* 31: Auto-Int 7 */
    [60] = 0x4A45532Du, [61] = 0x36384B21u, /* "JES-68K!": this is our own program (JES16_TI_OWN_MARK); no processor uses these */
};

void isr_default(void) {}

static uint8_t g_backbuf[LCD_STRIDE * LCD_H] __attribute__((aligned(4))); /* Double-buffer for tear-free LCD updates */

static void lcd_copy(const uint8_t *from) {
    uint32_t *dst = (uint32_t *)LCD_PLANE0;
    const uint32_t *src = (const uint32_t *)from;
    for (int i = 0; i < (LCD_STRIDE * LCD_H) / 4; i++) dst[i] = src[i];
}

void isr_ai1(void) {
    g_ai1_ticks++;
    if (g_gray_en) {
        /* Nine interrupts are three pictures: two show the dark one, one shows the light one -> 0/3, 1/3, 2/3, 3/3 */
        if (++g_gray_cnt >= 9u) g_gray_cnt = 0u;
        if (g_gray_cnt == 0u) lcd_copy(g_backbuf);
        else if (g_gray_cnt == 6u) lcd_copy(LCD_PLANE1);
    }
}

void isr_ai5(void) {
    g_ai5_ticks++;
}

/* Bare-metal startup: clear overlay, copy .data & zero .bss, install RAM vectors, jump to ti_main */
__asm__(
    ".globl _start\n"
    "_start:\n"
    "  move.w #0x2700, %sr\n"
    "  lea 0x0003FFF0, %sp\n"
    "  jsr ti_boot_init\n"
    "  jmp ti_main\n"
);

void ti_boot_init(void) {
    /* Copy ROM vector table to RAM 0x000000 */
    uint32_t *v_dst = (uint32_t *)0x00000000u;
    for (int i = 0; i < 32; i++) v_dst[i] = g_vectors[i];

    /* Copy .data and clear .bss */
    uint32_t *src = &_etext;
    uint32_t *dst = &_sdata;
    while (dst < &_edata) *dst++ = *src++;
    dst = &_sbss;
    while (dst < &_ebss) *dst++ = 0u;
}

/* ============================================================================
 * Compact 5x7 Bitmap Font (ASCII 32..126) — Crisp TI-92 Plus Calculator Style!
 * ============================================================================ */
static const uint8_t k_font5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},
    {0x14,0x7F,0x14,0x7F,0x14},{0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},
    {0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},{0x00,0x1C,0x22,0x41,0x00},
    {0x00,0x41,0x22,0x1C,0x00},{0x14,0x08,0x3E,0x08,0x14},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},
    {0x20,0x10,0x08,0x04,0x02},{0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},{0x18,0x14,0x12,0x7F,0x10},
    {0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},{0x00,0x36,0x36,0x00,0x00},
    {0x00,0x56,0x36,0x00,0x00},{0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},
    {0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},{0x32,0x49,0x79,0x41,0x3E},
    {0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},
    {0x3E,0x41,0x49,0x49,0x7A},{0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},
    {0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},{0x7F,0x40,0x40,0x40,0x40},
    {0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31},{0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},
    {0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},{0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7F,0x00},{0x04,0x02,0x01,0x02,0x04},
    {0x40,0x40,0x40,0x40,0x40},{0x00,0x01,0x02,0x04,0x00},{0x20,0x54,0x54,0x54,0x78},
    {0x7F,0x48,0x44,0x44,0x38},{0x38,0x44,0x44,0x44,0x20},{0x38,0x44,0x44,0x48,0x7F},
    {0x38,0x54,0x54,0x54,0x18},{0x08,0x7E,0x09,0x01,0x02},{0x0C,0x52,0x52,0x52,0x3E},
    {0x7F,0x08,0x04,0x04,0x78},{0x00,0x44,0x7D,0x40,0x00},{0x20,0x40,0x44,0x3D,0x00},
    {0x7F,0x10,0x28,0x44,0x00},{0x00,0x41,0x7F,0x40,0x00},{0x7C,0x04,0x18,0x04,0x78},
    {0x7C,0x08,0x04,0x04,0x78},{0x38,0x44,0x44,0x44,0x38},{0x7C,0x14,0x14,0x14,0x08},
    {0x08,0x14,0x14,0x18,0x7C},{0x7C,0x08,0x04,0x04,0x08},{0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20},{0x3C,0x40,0x40,0x20,0x7C},{0x1C,0x20,0x40,0x20,0x1C},
    {0x3C,0x40,0x30,0x40,0x3C},{0x44,0x28,0x10,0x28,0x44},{0x0C,0x50,0x50,0x50,0x3C},
    {0x44,0x64,0x54,0x4C,0x44},{0x00,0x08,0x36,0x41,0x00},{0x00,0x00,0x7F,0x00,0x00},
    {0x00,0x41,0x36,0x08,0x00},{0x10,0x08,0x08,0x10,0x08}
};

/* ============================================================================
 * LCD Graphics Primitives (Single & Dual-Plane 4-Level Grayscale)
 * ============================================================================ */
static void lcd_clear_plane(uint8_t *p) {
    uint32_t *w = (uint32_t *)p;
    for (int i = 0; i < (LCD_STRIDE * LCD_H) / 4; i++) w[i] = 0u;
}

static __attribute__((always_inline)) inline void lcd_px(uint8_t *p, int x, int y, int on) {
    if ((unsigned)x >= (unsigned)LCD_W || (unsigned)y >= (unsigned)LCD_H) return;
    uint8_t *b = &p[((y << 5) - (y << 1)) + (x >> 3)]; /* y*30 without 68000 MULS! */
    uint8_t m = (uint8_t)(0x80u >> (x & 7));
    if (on) *b |= m; else *b &= (uint8_t)~m;
}

static __attribute__((always_inline)) inline void lcd_px_gray(int x, int y, int shade) {
    /* shade: 0=white, 1=light gray (plane1), 2=dark gray (plane0), 3=black (both!) */
    lcd_px(g_backbuf, x, y, (shade & 2) != 0);
    lcd_px(LCD_PLANE1, x, y, (shade & 1) != 0);
}

static void lcd_hline(uint8_t *p, int x0, int x1, int y, int on) {
    for (int x = x0; x <= x1; x++) lcd_px(p, x, y, on);
}

static void lcd_vline(uint8_t *p, int x, int y0, int y1, int on) {
    for (int y = y0; y <= y1; y++) lcd_px(p, x, y, on);
}

static void lcd_rect(uint8_t *p, int x, int y, int w, int h, int on) {
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            lcd_px(p, x + i, y + j, on);
}

static void lcd_char(uint8_t *p, int x, int y, char c, int inv) {
    if ((unsigned)y > (unsigned)(LCD_H - 7) || (unsigned)x > (unsigned)(LCD_W - 5)) return;
    int idx = (c >= 32 && c <= 126) ? (c - 32) : 0;
    const uint8_t *glyph = k_font5x7[idx];
    uint8_t *row_base = p + ((y << 5) - (y << 1));
    int w = inv ? 6 : 5;
    for (int col = 0; col < w; col++) {
        int px = x + col;
        if (px >= LCD_W) break;
        uint8_t bits = (col < 5) ? glyph[col] : 0u;
        uint8_t mask = (uint8_t)(0x80u >> (px & 7));
        uint8_t nmask = (uint8_t)~mask;
        uint8_t *dst = row_base + (px >> 3);
        for (int row = 0; row < 7; row++) {
            int on = ((bits >> row) & 1) ^ inv;
            if (on) *dst |= mask; else *dst &= nmask;
            dst += LCD_STRIDE;
        }
    }
}

static void lcd_str(uint8_t *p, int x, int y, const char *s, int inv) {
    while (*s) {
        lcd_char(p, x, y, *s++, inv);
        x += 6;
        if (x > LCD_W - 6) break;
    }
}

static int s_len(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void s_cpy(char *d, const char *s) { while ((*d++ = *s++) != 0) {} }
static bool s_starts(const char *s, const char *pre) {
    while (*pre) { if (*s++ != *pre++) return false; }
    return true;
}

/* 1-Bit $60000E Link-Port PWM Audio Beep */
static void ti_beep(int half_period, int cycles) {
    uint8_t v = 1u;
    for (int i = 0; i < cycles; i++) {
        IO_LINK_CTRL = v;
        v ^= 3u;
        for (volatile int d = 0; d < half_period; d++) {}
    }
    IO_LINK_CTRL = 0u;
}

/* ============================================================================
 * Pure MC68000 32-Bit Math Helpers (ZERO libgcc / ZERO 68020 instructions!)
 * ============================================================================ */
static inline uint32_t mul16u(uint16_t a, uint16_t b) {
    uint32_t res = (uint32_t)a;
    __asm__("mulu.w %1, %0" : "+d"(res) : "d"(b));
    return res;
}

static uint32_t u32_mul(uint32_t a, uint32_t b) {
    uint16_t ah = (uint16_t)(a >> 16), al = (uint16_t)(a & 0xFFFFu);
    uint16_t bh = (uint16_t)(b >> 16), bl = (uint16_t)(b & 0xFFFFu);
    uint32_t p0 = mul16u(al, bl);
    uint32_t p1 = mul16u(ah, bl);
    uint32_t p2 = mul16u(al, bh);
    return p0 + ((p1 + p2) << 16);
}

static uint32_t u32_divmod(uint32_t num, uint32_t den, uint32_t *rem_out) {
    if (den == 0u) {
        if (rem_out) *rem_out = 0u;
        return 0u;
    }
    uint32_t q = 0u, r = 0u;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((num >> i) & 1u);
        q <<= 1;
        if (r >= den) {
            r -= den;
            q |= 1u;
        }
    }
    if (rem_out) *rem_out = r;
    return q;
}

/* ============================================================================
 * Fixed-Point Q16.16 Math Engine (Fast, Pure MC68000 Integer — Zero libgcc!)
 * ============================================================================ */
typedef int32_t fx_t;
#define FX_ONE    65536
#define FX_PI     205887  /* 3.14159265 * 65536 */
#define FX_E      178145  /* 2.71828182 * 65536 */

static fx_t fx_mul(fx_t a, fx_t b) {
    int neg = 0;
    uint32_t ua, ub;
    if (a < 0) { neg ^= 1; ua = (uint32_t)(-a); } else ua = (uint32_t)a;
    if (b < 0) { neg ^= 1; ub = (uint32_t)(-b); } else ub = (uint32_t)b;
    uint16_t ah = (uint16_t)(ua >> 16), al = (uint16_t)(ua & 0xFFFFu);
    uint16_t bh = (uint16_t)(ub >> 16), bl = (uint16_t)(ub & 0xFFFFu);
    uint32_t hh = mul16u(ah, bh);
    uint32_t hl = mul16u(ah, bl);
    uint32_t lh = mul16u(al, bh);
    uint32_t ll = mul16u(al, bl);
    uint32_t res = (hh << 16) + hl + lh + (ll >> 16);
    return neg ? -(fx_t)res : (fx_t)res;
}

static fx_t fx_div(fx_t a, fx_t b) {
    if (b == 0) return 0;
    int neg = 0;
    uint32_t ua, ub;
    if (a < 0) { neg ^= 1; ua = (uint32_t)(-a); } else ua = (uint32_t)a;
    if (b < 0) { neg ^= 1; ub = (uint32_t)(-b); } else ub = (uint32_t)b;
    uint32_t q = 0u, rem = 0u;
    /* 48-bit shifted restoring division: (ua << 16) / ub */
    for (int i = 47; i >= 0; i--) {
        rem <<= 1;
        if (i >= 16) rem |= (ua >> (i - 16)) & 1u;
        q <<= 1;
        if (rem >= ub) { rem -= ub; q |= 1u; }
    }
    return neg ? -(fx_t)q : (fx_t)q;
}

static fx_t fx_sqrt(fx_t x) {
    if (x <= 0) return 0;
    fx_t g = (x > FX_ONE) ? (x >> 1) : FX_ONE;
    for (int i = 0; i < 12; i++) {
        if (g == 0) break;
        g = (g + fx_div(x, g)) >> 1;
    }
    return g;
}

static fx_t fx_sin(fx_t x) {
    /* O(1) range reduction to [-pi, pi] using pure-68000 u32_divmod */
    const uint32_t two_pi = (uint32_t)(FX_PI * 2);
    int neg = 0;
    uint32_t ux;
    if (x < 0) { neg = 1; ux = (uint32_t)(0u - (uint32_t)x); } else ux = (uint32_t)x;
    uint32_t rem = 0u;
    u32_divmod(ux, two_pi, &rem);
    fx_t xr = (fx_t)rem;
    if (xr > FX_PI) xr -= (fx_t)two_pi;
    if (neg) xr = -xr;
    if (xr >  (FX_PI >> 1)) xr =  FX_PI - xr;
    if (xr < -(FX_PI >> 1)) xr = -FX_PI - xr;
    /* 5th-order Taylor: x - x^3/6 + x^5/120 */
    fx_t x2 = fx_mul(xr, xr);
    fx_t x3 = fx_mul(x2, xr);
    fx_t x5 = fx_mul(x3, x2);
    return xr - fx_div(x3, 6 * FX_ONE) + fx_div(x5, 120 * FX_ONE);
}

static fx_t fx_cos(fx_t x) { return fx_sin(x + (FX_PI >> 1)); }
static fx_t fx_tan(fx_t x) { fx_t c = fx_cos(x); return (c > -64 && c < 64) ? 0 : fx_div(fx_sin(x), c); }

static fx_t fx_exp(fx_t x) {
    if (x > 10 * FX_ONE) x = 10 * FX_ONE;
    if (x < -10 * FX_ONE) return 0;
    fx_t term = FX_ONE, sum = FX_ONE;
    for (int n = 1; n <= 12; n++) {
        term = fx_div(fx_mul(term, x), n * FX_ONE);
        sum += term;
    }
    return sum;
}

static fx_t fx_ln(fx_t x) {
    if (x <= 0) return 0;
    fx_t k = 0;
    while (x >= 2 * FX_ONE) { x >>= 1; k += 45426; /* ln(2) */ }
    while (x < FX_ONE)      { x <<= 1; k -= 45426; }
    /* atanh series: 2*(t + t^3/3 + t^5/5) where t = (x-1)/(x+1) */
    fx_t t  = fx_div(x - FX_ONE, x + FX_ONE);
    fx_t t2 = fx_mul(t, t);
    fx_t t3 = fx_mul(t2, t);
    fx_t t5 = fx_mul(t3, t2);
    return k + 2 * (t + fx_div(t3, 3 * FX_ONE) + fx_div(t5, 5 * FX_ONE));
}

static fx_t fx_pow(fx_t base, fx_t exp) {
    int e_int = exp >> 16;
    if ((exp & 0xFFFF) == 0 && e_int >= 0 && e_int <= 16) {
        fx_t r = FX_ONE;
        for (int i = 0; i < e_int; i++) r = fx_mul(r, base);
        return r;
    }
    if (base <= 0) return 0;
    return fx_exp(fx_mul(exp, fx_ln(base)));
}

static void fmt_int(char *out, int32_t v) {
    char tmp[16];
    int p = 0, neg = 0;
    uint32_t u;
    if (v < 0) { neg = 1; u = (uint32_t)(0u - (uint32_t)v); } else u = (uint32_t)v;
    if (u == 0u) tmp[p++] = '0';
    while (u > 0u) {
        uint32_t rem = 0u;
        u = u32_divmod(u, 10u, &rem);
        tmp[p++] = (char)('0' + rem);
    }
    int k = 0;
    if (neg) out[k++] = '-';
    while (p > 0) out[k++] = tmp[--p];
    out[k] = '\0';
}

static void fmt_hex16(char *out, uint16_t v) {
    static const char hx[] = "0123456789ABCDEF";
    out[0] = '0'; out[1] = 'x';
    out[2] = hx[(v >> 12) & 15u]; out[3] = hx[(v >> 8) & 15u];
    out[4] = hx[(v >> 4) & 15u];  out[5] = hx[v & 15u];
    out[6] = '\0';
}

static void fmt_fx(char *out, fx_t v) {
    int k = 0;
    if (v < 0) { out[k++] = '-'; v = -v; }
    int32_t ip = v >> 16;
    uint16_t fp = (uint16_t)(v & 0xFFFF);
    /* Convert frac to 4 decimal digits (fp * 10000 / 65536) using 16x16 mulu.w */
    uint32_t dec = (mul16u(fp, 10000u) + 32768u) >> 16;
    if (dec >= 10000u) { ip++; dec -= 10000u; }
    fmt_int(out + k, ip);
    k += s_len(out + k);
    if (dec > 0u) {
        uint32_t r = dec;
        uint32_t d0 = u32_divmod(r, 1000u, &r);
        uint32_t d1 = u32_divmod(r, 100u,  &r);
        uint32_t d2 = u32_divmod(r, 10u,   &r);
        uint32_t d3 = r;
        out[k++] = '.';
        out[k++] = (char)('0' + d0);
        out[k++] = (char)('0' + d1);
        out[k++] = (char)('0' + d2);
        out[k++] = (char)('0' + d3);
        while (k > 0 && out[k - 1] == '0') k--;
        if (k > 0 && out[k - 1] == '.') k--;
    }
    out[k] = '\0';
}

/* ============================================================================
 * Recursive-Descent Math Expression Parser (Supports x, ans, pi, e, functions!)
 * ============================================================================ */
static const char *g_p;
static fx_t g_var_x = 0;
static fx_t g_var_ans = 0;
static bool g_err = false;
static int  g_parse_depth = 0;

static void skip_ws(void) { while (*g_p == ' ') g_p++; }
static fx_t parse_expr(void);

static fx_t parse_atom(void) {
    if (g_parse_depth > 24) { g_err = true; return 0; }
    g_parse_depth++;
    skip_ws();
    if (*g_p == '(') {
        g_p++;
        fx_t v = parse_expr();
        skip_ws();
        if (*g_p == ')') g_p++;
        g_parse_depth--;
        return v;
    }
    if (*g_p == '-') { g_p++; fx_t v = -parse_atom(); g_parse_depth--; return v; }
    if (*g_p == '+') { g_p++; fx_t v =  parse_atom(); g_parse_depth--; return v; }

    /* Numbers */
    if ((*g_p >= '0' && *g_p <= '9') || *g_p == '.') {
        int32_t ip = 0;
        while (*g_p >= '0' && *g_p <= '9') {
            ip = (ip << 3) + (ip << 1) + (*g_p++ - '0');
        }
        fx_t val = ip << 16;
        if (*g_p == '.') {
            g_p++;
            uint32_t frac = 0, div = 1;
            while (*g_p >= '0' && *g_p <= '9') {
                if (div < 10000u) {
                    frac = (frac << 3) + (frac << 1) + (uint32_t)(*g_p - '0');
                    div  = (div  << 3) + (div  << 1);
                }
                g_p++;
            }
            val += fx_div((fx_t)frac << 16, (fx_t)div << 16);
        }
        g_parse_depth--;
        return val;
    }

    /* Identifiers & Built-in Scientific Functions */
    if (s_starts(g_p, "sqrt("))  { g_p += 5; fx_t a = parse_expr(); if (*g_p == ')') g_p++; g_parse_depth--; return fx_sqrt(a); }
    if (s_starts(g_p, "sin("))   { g_p += 4; fx_t a = parse_expr(); if (*g_p == ')') g_p++; g_parse_depth--; return fx_sin(a); }
    if (s_starts(g_p, "cos("))   { g_p += 4; fx_t a = parse_expr(); if (*g_p == ')') g_p++; g_parse_depth--; return fx_cos(a); }
    if (s_starts(g_p, "tan("))   { g_p += 4; fx_t a = parse_expr(); if (*g_p == ')') g_p++; g_parse_depth--; return fx_tan(a); }
    if (s_starts(g_p, "exp("))   { g_p += 4; fx_t a = parse_expr(); if (*g_p == ')') g_p++; g_parse_depth--; return fx_exp(a); }
    if (s_starts(g_p, "ln("))    { g_p += 3; fx_t a = parse_expr(); if (*g_p == ')') g_p++; g_parse_depth--; return fx_ln(a); }
    if (s_starts(g_p, "log("))   { g_p += 4; fx_t a = parse_expr(); if (*g_p == ')') g_p++; g_parse_depth--; return fx_mul(fx_ln(a), 28462); }
    if (s_starts(g_p, "abs("))   { g_p += 4; fx_t a = parse_expr(); if (*g_p == ')') g_p++; g_parse_depth--; return a < 0 ? -a : a; }
    if (s_starts(g_p, "fact("))  {
        g_p += 5; int n = parse_expr() >> 16; if (*g_p == ')') g_p++;
        uint32_t f = 1u;
        for (int i = 2; i <= n && i <= 12; i++) f = u32_mul(f, (uint32_t)i);
        g_parse_depth--;
        return (fx_t)(f << 16);
    }
    if (s_starts(g_p, "prime(")) {
        g_p += 6; int32_t n = parse_expr() >> 16; if (*g_p == ')') g_p++;
        int is_p = (n >= 2);
        uint32_t un = (n > 0) ? (uint32_t)n : 0u;
        for (uint32_t d = 2u; d <= 32767u && mul16u((uint16_t)d, (uint16_t)d) <= un; d++) {
            uint32_t rem = 0u;
            u32_divmod(un, d, &rem);
            if (rem == 0u) { is_p = 0; break; }
        }
        g_parse_depth--;
        return is_p ? FX_ONE : 0;
    }
    if (s_starts(g_p, "ans")) { g_p += 3; g_parse_depth--; return g_var_ans; }
    if (s_starts(g_p, "pi"))  { g_p += 2; g_parse_depth--; return FX_PI; }
    if (*g_p == 'e' || *g_p == 'E') { g_p++; g_parse_depth--; return FX_E; }
    if (*g_p == 'x' || *g_p == 'X') { g_p++; g_parse_depth--; return g_var_x; }

    g_err = true;
    g_parse_depth--;
    return 0;
}

static fx_t parse_power(void) {
    fx_t v = parse_atom();
    skip_ws();
    if (*g_p == '^') { g_p++; v = fx_pow(v, parse_power()); }
    return v;
}

static fx_t parse_term(void) {
    fx_t v = parse_power();
    while (1) {
        skip_ws();
        if (*g_p == '*') { g_p++; v = fx_mul(v, parse_power()); }
        else if (*g_p == '/') {
            g_p++; fx_t d = parse_power();
            if (d == 0) { g_err = true; return 0; }
            v = fx_div(v, d);
        } else break;
    }
    return v;
}

static fx_t parse_expr(void) {
    fx_t v = parse_term();
    while (1) {
        skip_ws();
        if (*g_p == '+')      { g_p++; v += parse_term(); }
        else if (*g_p == '-') { g_p++; v -= parse_term(); }
        else break;
    }
    return v;
}

/* ============================================================================
 * TI-92 Plus 10x8 Hardware Keyboard Matrix Scanner ($600018 / $60001B)
 * ============================================================================ */
enum {
    K_NONE = 0, K_UP = 1, K_DOWN = 2, K_LEFT = 3, K_RIGHT = 4,
    K_F1 = 5, K_F2 = 6, K_F3 = 7, K_F4 = 8, K_F5 = 9,
    K_ENTER = '\n', K_BS = '\b', K_ESC = 27, K_CLEAR = 14, K_SIN = 128, K_COS = 129, K_TAN = 130, K_LN = 131
};

/* The TI-92 Plus's own wiring: column = bit of $600018, row = bit of $60001B */
static const uint8_t k_ti92_map[10][8] = {
    { 0, 0, 0, 0, K_LEFT, K_UP, K_RIGHT, K_DOWN },        /* 2nd, diamond, shift, hand, arrows */
    { 0, 'z', 's', 'w', 0, '1', '2', '3' },               /* F8 */
    { 0, 'x', 'd', 'e', K_F3, '4', '5', '6' },
    { 0, 'c', 'f', 'r', 0, '7', '8', '9' },               /* STO, F7 */
    { ' ', 'v', 'g', 't', K_F2, '(', ')', ',' },
    { '/', 'b', 'h', 'y', 0, K_SIN, K_COS, K_TAN },       /* F6 */
    { '^', 'n', 'j', 'u', K_F1, K_LN, K_ENTER, 'p' },
    { '=', 'm', 'k', 'i', K_F5, K_CLEAR, 0, '*' },        /* APPS */
    { K_BS, 0, 'l', 'o', '+', 0, K_ESC, 0 },              /* theta, MODE */
    { '-', K_ENTER, 'a', 'q', K_F4, '0', '.', '-' },
};

static uint8_t g_prev_rows[10];

static uint8_t ti_scan_key(void) {
    uint8_t pressed = 0;
    for (int c = 0; c < 10; c++) {
        IO_KEY_MASK = (uint16_t)(~(1u << c) & 0x3FFu);
        for (volatile int d = 0; d < 4; d++) {}
        uint8_t row = (uint8_t)(~IO_KEY_ROW); /* Active-high pressed bits */
        uint8_t newly = (uint8_t)(row & ~g_prev_rows[c]);
        g_prev_rows[c] = row;
        if (newly && !pressed) {
            for (int r = 0; r < 8; r++) {
                if (newly & (1u << r)) {
                    uint8_t kc = k_ti92_map[c][r];
                    if (kc) { pressed = kc; break; }
                }
            }
        }
    }
    IO_KEY_MASK = 0x0000u; /* All columns armed for Auto-Int 2 */
    return pressed;
}

/* ============================================================================
 * 5-Tab Authentic TI-92 Plus / TI-89 Interactive OS UI
 * ============================================================================ */
static int  g_tab = 0; /* 0=Calc, 1=Graph, 2=CAS, 3=Gray4, 4=HW */
static char g_in[40];
static int  g_in_len = 0;
static char g_hist_q[5][38];
static char g_hist_a[5][38];
static int  g_hist_cnt = 0;
static int  g_graph_idx = 0;
static fx_t g_graph_scale = 3 * FX_ONE; /* +-3.0 * pi/2 range */
static char g_custom_fn[36] = "sin(x)*2+cos(3*x)/2";

static const char *k_graph_fns[4] = {
    "sin(x)*2+cos(3*x)/2",
    "x^3/4-2*x",
    "sin(3*x)/x*2",
    "cos(x)*x/2"
};

static void push_hist(const char *q, const char *a) {
    if (g_hist_cnt == 5) {
        for (int i = 0; i < 4; i++) {
            s_cpy(g_hist_q[i], g_hist_q[i + 1]);
            s_cpy(g_hist_a[i], g_hist_a[i + 1]);
        }
        g_hist_cnt = 4;
    }
    s_cpy(g_hist_q[g_hist_cnt], q);
    s_cpy(g_hist_a[g_hist_cnt], a);
    g_hist_cnt++;
}

static void lcd_present(void) { lcd_copy(g_backbuf); }

static void draw_chrome_to(uint8_t *dst, const char *status) {
    static const char *tabs[5] = { "F1:Calc", "F2:Grph", "F3:CAS ", "F4:Gry4", "F5:HW  " };
    lcd_hline(dst, 0, LCD_W - 1, 11, 1);
    for (int i = 0; i < 5; i++) {
        int x = 2 + i * 48;
        if (i == g_tab) lcd_rect(dst, x - 1, 0, 46, 11, 1);
        lcd_str(dst, x + 2, 2, tabs[i], i == g_tab);
        if (i < 4) lcd_vline(dst, x + 46, 0, 11, 1);
    }
    /* Bottom authentic TI-92 Plus Status Line */
    lcd_hline(dst, 0, LCD_W - 1, 117, 1);
    lcd_str(dst, 3, 120, status, 0);
}

static void draw_cursor_only(bool cur_on) {
    lcd_rect(LCD_PLANE0, 12 + g_in_len * 6, 106, 5, 7, cur_on ? 1 : 0);
}

static void render_input_line(bool cur_on) {
    /* Fast in-place redraw of ONLY the input strip (y=102..115, 4-byte aligned): < 0.3 ms! */
    uint32_t *w = (uint32_t *)(LCD_PLANE0 + 102 * LCD_STRIDE);
    for (int i = 0; i < (14 * LCD_STRIDE) / 4; i++) w[i] = 0u;
    lcd_str(LCD_PLANE0, 4, 106, ">", 0);
    lcd_str(LCD_PLANE0, 12, 106, g_in, 0);
    if (cur_on) lcd_rect(LCD_PLANE0, 12 + g_in_len * 6, 106, 5, 7, 1);
}

static void render_calc(bool cur_on) {
    g_gray_en = 0;
    lcd_clear_plane(g_backbuf);
    draw_chrome_to(g_backbuf, "MAIN  RAD APPROX FUNC  JES-68K");

    /* History rows (y = 15..98) */
    for (int i = 0; i < g_hist_cnt; i++) {
        int y = 14 + i * 17;
        lcd_str(g_backbuf, 4, y, g_hist_q[i], 0);
        int alen = s_len(g_hist_a[i]);
        int ax = LCD_W - 4 - alen * 6;
        if (ax < 4) ax = 4;
        lcd_str(g_backbuf, ax, y + 8, g_hist_a[i], 0);
    }

    /* Input entry line (y = 103..115) */
    lcd_hline(g_backbuf, 0, LCD_W - 1, 101, 1);
    lcd_str(g_backbuf, 4, 106, ">", 0);
    lcd_str(g_backbuf, 12, 106, g_in, 0);
    if (cur_on) lcd_rect(g_backbuf, 12 + g_in_len * 6, 106, 5, 7, 1);
    lcd_present();
}

static void render_graph(void) {
    g_gray_en = 0;
    lcd_clear_plane(g_backbuf);
    draw_chrome_to(g_backbuf, "F2:Next  +/-:Zoom  Arrows:Cycle");

    int gx0 = 0, gy0 = 12, gw = 240, gh = 104;
    int cx = gx0 + gw / 2;
    int cy = gy0 + gh / 2;

    /* Draw X & Y Cartesian axes + tick marks */
    lcd_hline(g_backbuf, gx0, gx0 + gw - 1, cy, 1);
    lcd_vline(g_backbuf, cx, gy0, gy0 + gh - 1, 1);
    for (int tx = -5; tx <= 5; tx++) lcd_vline(g_backbuf, cx + tx * 20, cy - 2, cy + 2, 1);
    for (int ty = -2; ty <= 2; ty++) lcd_hline(g_backbuf, cx - 2, cx + 2, cy + ty * 20, 1);

    /* Label active equation top-left */
    lcd_str(g_backbuf, 4, 14, "y1=", 0);
    lcd_str(g_backbuf, 22, 14, g_custom_fn, 0);

    /* Evaluate y(x) across all 240 horizontal LCD pixels in real time on MC68000! */
    int prev_y = -1;
    for (int px = 0; px < gw; px++) {
        fx_t norm = fx_div((px - cx) << 16, 40 * FX_ONE);
        g_var_x = fx_mul(norm, g_graph_scale);
        g_p = g_custom_fn;
        g_err = false;
        g_parse_depth = 0;
        fx_t yv = parse_expr();
        if (!g_err) {
            int sy = cy - ((fx_mul(yv, 20 * FX_ONE)) >> 16);
            if (sy >= gy0 && sy < gy0 + gh) {
                lcd_px(g_backbuf, px, sy, 1);
                if (prev_y >= gy0 && prev_y < gy0 + gh) {
                    int y_lo = (prev_y < sy) ? prev_y : sy;
                    int y_hi = (prev_y < sy) ? sy : prev_y;
                    if (y_hi - y_lo < 40) {
                        for (int y = y_lo; y <= y_hi; y++) lcd_px(g_backbuf, px, y, 1);
                    }
                }
            }
            prev_y = sy;
        } else {
            prev_y = -1;
        }
    }
    lcd_present();
}

static void render_cas(void) {
    g_gray_en = 0;
    lcd_clear_plane(g_backbuf);
    draw_chrome_to(g_backbuf, "EXAMPLES: FIXED TEXT, NOT CALCULATED");
    lcd_str(g_backbuf, 6, 18, "JES-68K TI-92+ Symbolic CAS", 0);
    lcd_hline(g_backbuf, 6, 232, 27, 1);
    lcd_str(g_backbuf, 6, 33, "d/dx (x^3 + 2x^2 - 5x + 1)", 0);
    lcd_str(g_backbuf, 60, 43, "= 3*x^2 + 4*x - 5", 0);
    lcd_str(g_backbuf, 6, 56, "d/dx (sin(x) * exp(x))", 0);
    lcd_str(g_backbuf, 36, 66, "= exp(x)*(sin(x)+cos(x))", 0);
    lcd_str(g_backbuf, 6, 79, "solve(x^2 - 5x + 6 = 0, x)", 0);
    lcd_str(g_backbuf, 72, 89, "x = 2  or  x = 3", 0);
    lcd_str(g_backbuf, 6, 103, "Press F1 for interactive Calc/F2 Graph", 0);
    lcd_present();
}

static void render_gray4(void) {
    g_gray_en = 0;
    lcd_clear_plane(g_backbuf);
    lcd_clear_plane(LCD_PLANE1);
    draw_chrome_to(g_backbuf, "FOUR SHADES FROM TWO PICTURES IN TURN");
    /* Copy chrome onto Plane 1 too so borders stay crisp shade 3 (pure black) */
    for (int i = 0; i < 12 * LCD_STRIDE; i++) LCD_PLANE1[i] = g_backbuf[i];
    for (int i = 117 * LCD_STRIDE; i < 128 * LCD_STRIDE; i++) LCD_PLANE1[i] = g_backbuf[i];

    /* Draw 4 genuine hardware grayscale bars (Shades 0, 1, 2, 3) + concentric shaded sphere! */
    for (int s = 0; s < 4; s++) {
        int x0 = 10 + s * 56;
        if (s & 2) lcd_rect(g_backbuf, x0, 20, 50, 36, 1);
        if (s & 1) lcd_rect(LCD_PLANE1, x0, 20, 50, 36, 1);
        lcd_hline(g_backbuf, x0, x0 + 49, 20, 1); lcd_hline(LCD_PLANE1, x0, x0 + 49, 20, 1);
        lcd_hline(g_backbuf, x0, x0 + 49, 55, 1); lcd_hline(LCD_PLANE1, x0, x0 + 49, 55, 1);
        lcd_vline(g_backbuf, x0, 20, 55, 1);      lcd_vline(LCD_PLANE1, x0, 20, 55, 1);
        lcd_vline(g_backbuf, x0 + 49, 20, 55, 1); lcd_vline(LCD_PLANE1, x0 + 49, 20, 55, 1);
    }
    lcd_str(g_backbuf, 14, 60, "0:Light   1:Mid1    2:Mid2   3:Dark", 0);
    for (int i = 60 * LCD_STRIDE; i < 67 * LCD_STRIDE; i++) LCD_PLANE1[i] = g_backbuf[i];

    /* Shaded 3D sphere using radial distance -> shades 0..3 (16-bit muls.w = 10x faster on MC68000!) */
    int scx = 64, scy = 92;
    for (int16_t dy = -20; dy <= 20; dy++) {
        int16_t dy2 = (int16_t)(dy * dy);
        int16_t ly = (int16_t)(dy + 7);
        int16_t ly2 = (int16_t)(ly * ly);
        for (int16_t dx = -20; dx <= 20; dx++) {
            int16_t r2 = (int16_t)(dx * dx + dy2);
            if (r2 <= 400) {
                int16_t lx = (int16_t)(dx + 7);
                int16_t d2 = (int16_t)(lx * lx + ly2);
                int sh = (d2 < 60) ? 0 : (d2 < 170) ? 1 : (d2 < 320) ? 2 : 3;
                if (sh) lcd_px_gray(scx + dx, scy + dy, sh);
            }
        }
    }
    lcd_str(g_backbuf, 100, 78, "Auto-Int 1, 256 Hz:", 0);
    lcd_str(g_backbuf, 100, 90, "dark 2 of 3 pictures", 0);
    lcd_str(g_backbuf, 100, 102, "light 1 of 3 pictures", 0);
    /* Mirror right-hand labels (bytes 12..29 = x 96..239) to Plane 1 for crisp pure-black text */
    for (int y = 78; y < 110; y++) {
        int row = (y << 5) - (y << 1);
        for (int bx = 12; bx < LCD_STRIDE; bx++) LCD_PLANE1[row + bx] = g_backbuf[row + bx];
    }
    lcd_present();
    g_gray_en = 1;
}

static void render_hw(void) {
    char buf[20];
    g_gray_en = 0;
    lcd_clear_plane(g_backbuf);
    draw_chrome_to(g_backbuf, "TI-68K HARDWARE MONITOR  $600000");
    lcd_str(g_backbuf, 6, 18, "JES-68K TI-89 / TI-92+ Core (MC68000)", 0);
    lcd_hline(g_backbuf, 6, 234, 27, 1);

    lcd_str(g_backbuf, 6, 34, "LCD window at    : ", 0);
    fmt_hex16(buf, (uint16_t)(0x4C00u + ((uint16_t)(IO_LCD_WINDOW & 3u) << 12))); lcd_str(g_backbuf, 120, 34, buf, 0);

    lcd_str(g_backbuf, 6, 46, "Timer   ($600017): ", 0);
    fmt_int(buf, (int32_t)IO_TIMER_VAL); lcd_str(g_backbuf, 120, 46, buf, 0);

    lcd_str(g_backbuf, 6, 58, "Auto-Int 1 Ticks : ", 0);
    fmt_int(buf, (int32_t)g_ai1_ticks); lcd_str(g_backbuf, 120, 58, buf, 0);

    lcd_str(g_backbuf, 6, 70, "Auto-Int 5 Ticks : ", 0);
    fmt_int(buf, (int32_t)g_ai5_ticks); lcd_str(g_backbuf, 120, 70, buf, 0);

    lcd_str(g_backbuf, 6, 86, "Press ENTER for $60000E 1-bit PWM chime", 0);
    lcd_str(g_backbuf, 6, 98, "Drop PedroM .tib or TI .89u/.9xu/.rom!", 0);
    lcd_present();
}

static void eval_input(void) {
    if (g_in_len == 0) return;
    g_in[g_in_len] = '\0';
    if (s_starts(g_in, "graph ")) {
        s_cpy(g_custom_fn, g_in + 6);
        g_in_len = 0; g_in[0] = '\0';
        g_tab = 1;
        ti_beep(140, 28);
        render_graph();
        return;
    }
    g_p = g_in;
    g_err = false;
    g_parse_depth = 0;
    g_var_x = 0;
    fx_t res = parse_expr();
    skip_ws();
    if (*g_p != '\0') g_err = true;
    char ans_buf[36];
    if (g_err) {
        s_cpy(ans_buf, "Syntax / Div0 Err");
        ti_beep(300, 35);
    } else {
        g_var_ans = res;
        fmt_fx(ans_buf, res);
        ti_beep(120, 20);
    }
    push_hist(g_in, ans_buf);
    g_in_len = 0;
    g_in[0] = '\0';
}

/* Put a line in as if it had been typed, then calculate it. */
static void run_example(const char *line) {
    s_cpy(g_in, line);
    g_in_len = s_len(g_in);
    eval_input();
}

void ti_main(void) {
    /* Configure TI-92 Plus hardware registers */
    IO_LCD_WINDOW = 0u;
    IO_LCD_ON     = 0x02u;
    IO_TIMER_CTRL = 0x1Bu; /* Auto-Int 5 from 1024 Hz, oscillator and display on */
    IO_TIMER_VAL  = 0xA6u; /* 1024 Hz / 91: about 11 a second */
    IO_KEY_MASK   = 0x0000u;

    /* Enable Auto-Int 1 & Auto-Int 5 interrupts! */
    __asm__ volatile ("move.w #0x2000, %sr");
    ti_beep(40, 12);
    ti_beep(30, 12);

    /* Two examples to start with. They are calculated here, never stored as finished text. */
    run_example("sin(pi/4)^2 + cos(pi/4)^2");
    run_example("sqrt(2) * 100");

    render_calc(true);
    uint32_t last_ai5 = g_ai5_ticks;
    bool cur_on = true;

    while (1) {
        uint8_t k = ti_scan_key();
        if (k != K_NONE) {
            if (k >= K_F1 && k <= K_F5) {
                g_tab = (int)(k - K_F1);
                if (g_tab == 1 && k == K_F2) {
                    /* Cycle built-in graphs on repeated F2 */
                    s_cpy(g_custom_fn, k_graph_fns[g_graph_idx & 3]);
                    g_graph_idx++;
                }
                ti_beep(100, 14);
                if (g_tab == 0) render_calc(true);
                else if (g_tab == 1) render_graph();
                else if (g_tab == 2) render_cas();
                else if (g_tab == 3) render_gray4();
                else render_hw();
            } else if (g_tab == 0) {
                if (k == K_ENTER) {
                    eval_input();
                    if (g_tab == 0) render_calc(true);
                } else if (k == K_BS) {
                    if (g_in_len > 0) g_in[--g_in_len] = '\0';
                    render_input_line(true);
                } else if (k == K_ESC || k == K_CLEAR) {
                    g_in_len = 0; g_in[0] = '\0';
                    render_input_line(true);
                } else if (k >= K_SIN && k <= K_LN && g_in_len < 31) {
                    static const char *const fn[4] = { "sin(", "cos(", "tan(", "ln(" };
                    s_cpy(g_in + g_in_len, fn[k - K_SIN]);
                    g_in_len = s_len(g_in);
                    render_input_line(true);
                } else if (k >= 32 && k < 127 && g_in_len < 34) {
                    g_in[g_in_len++] = (char)k;
                    g_in[g_in_len] = '\0';
                    render_input_line(true);
                }
            } else if (g_tab == 1) {
                if (k == '+' && g_graph_scale > FX_ONE)      { g_graph_scale -= FX_ONE >> 1; render_graph(); }
                else if (k == '-' && g_graph_scale < 12*FX_ONE) { g_graph_scale += FX_ONE >> 1; render_graph(); }
                else if (k == K_ESC) { g_tab = 0; render_calc(true); }
                else if (k == K_RIGHT || k == K_ENTER) {
                    s_cpy(g_custom_fn, k_graph_fns[g_graph_idx & 3]);
                    g_graph_idx++;
                    render_graph();
                }
            } else if (k == K_ESC) {
                g_tab = 0;
                render_calc(true);
            } else if (g_tab == 4 && k == K_ENTER) {
                ti_beep(130, 30);
                ti_beep(100, 30);
                ti_beep(75, 40);
                render_hw();
            }
        }

        /* Periodic cursor blink (~1.4 Hz in-place, ZERO screen wipe!) & HW stats refresh */
        if (g_ai5_ticks != last_ai5) {
            last_ai5 = g_ai5_ticks;
            if ((last_ai5 & 7u) == 0u) {
                cur_on = !cur_on;
                if (g_tab == 0) draw_cursor_only(cur_on);
                else if (g_tab == 4) render_hw();
            }
        }
        /* Light throttle loop */
        for (volatile int d = 0; d < 120; d++) {}
    }
}
