#include "jes68k_hid_kbd.h"

#include <string.h>

/* USB HID Modifier bits (HID Usage Tables 1.12) */
#define HID_MOD_LCTRL   (1u << 0)
#define HID_MOD_LSHIFT  (1u << 1)
#define HID_MOD_RCTRL   (1u << 4)
#define HID_MOD_RSHIFT  (1u << 5)

/* Standard US-ANSI HID usage -> ASCII lookup (usage 0x04..0x38) */
static const char HID_UNSHIFTED[0x39] = {
    [0x04] = 'a', [0x05] = 'b', [0x06] = 'c', [0x07] = 'd',
    [0x08] = 'e', [0x09] = 'f', [0x0A] = 'g', [0x0B] = 'h',
    [0x0C] = 'i', [0x0D] = 'j', [0x0E] = 'k', [0x0F] = 'l',
    [0x10] = 'm', [0x11] = 'n', [0x12] = 'o', [0x13] = 'p',
    [0x14] = 'q', [0x15] = 'r', [0x16] = 's', [0x17] = 't',
    [0x18] = 'u', [0x19] = 'v', [0x1A] = 'w', [0x1B] = 'x',
    [0x1C] = 'y', [0x1D] = 'z',
    [0x1E] = '1', [0x1F] = '2', [0x20] = '3', [0x21] = '4',
    [0x22] = '5', [0x23] = '6', [0x24] = '7', [0x25] = '8',
    [0x26] = '9', [0x27] = '0',
    [0x28] = '\r',[0x29] = 0x1B,[0x2A] = 0x7F,[0x2B] = '\t',
    [0x2C] = ' ', [0x2D] = '-', [0x2E] = '=', [0x2F] = '[',
    [0x30] = ']', [0x31] = '\\',[0x32] = '#', [0x33] = ';',
    [0x34] = '\'',[0x35] = '`', [0x36] = ',', [0x37] = '.',
    [0x38] = '/',
};

static const char HID_SHIFTED[0x39] = {
    [0x04] = 'A', [0x05] = 'B', [0x06] = 'C', [0x07] = 'D',
    [0x08] = 'E', [0x09] = 'F', [0x0A] = 'G', [0x0B] = 'H',
    [0x0C] = 'I', [0x0D] = 'J', [0x0E] = 'K', [0x0F] = 'L',
    [0x10] = 'M', [0x11] = 'N', [0x12] = 'O', [0x13] = 'P',
    [0x14] = 'Q', [0x15] = 'R', [0x16] = 'S', [0x17] = 'T',
    [0x18] = 'U', [0x19] = 'V', [0x1A] = 'W', [0x1B] = 'X',
    [0x1C] = 'Y', [0x1D] = 'Z',
    [0x1E] = '!', [0x1F] = '@', [0x20] = '#', [0x21] = '$',
    [0x22] = '%', [0x23] = '^', [0x24] = '&', [0x25] = '*',
    [0x26] = '(', [0x27] = ')',
    [0x28] = '\r',[0x29] = 0x1B,[0x2A] = 0x7F,[0x2B] = '\t',
    [0x2C] = ' ', [0x2D] = '_', [0x2E] = '+', [0x2F] = '{',
    [0x30] = '}', [0x31] = '|', [0x32] = '~', [0x33] = ':',
    [0x34] = '"', [0x35] = '~', [0x36] = '<', [0x37] = '>',
    [0x38] = '?',
};

void jes68k_hid_kbd_init(jes68k_hid_kbd_t *kbd) {
    if (!kbd) return;
    memset(kbd, 0, sizeof(*kbd));
}

static bool key_in_prev(const jes68k_hid_kbd_t *kbd, uint8_t usage) {
    for (int i = 0; i < 6; i++) {
        if (kbd->prev_keys[i] == usage) return true;
    }
    return false;
}

static void emit_bytes(uint8_t *out, size_t cap, size_t *n, const char *s) {
    while (*s && *n < cap) {
        out[(*n)++] = (uint8_t)(*s++);
    }
}

size_t jes68k_hid_kbd_process_report(
    jes68k_hid_kbd_t *kbd,
    const uint8_t    report[8],
    uint8_t         *out,
    size_t           out_cap
) {
    if (!kbd || !report || !out || out_cap == 0u) return 0u;

    /* Ignore rollover error report (all 0x01) */
    if (report[2] == 0x01u) return 0u;

    const uint8_t mod   = report[0];
    const bool    shift = (mod & (HID_MOD_LSHIFT | HID_MOD_RSHIFT)) != 0u;
    const bool    ctrl  = (mod & (HID_MOD_LCTRL  | HID_MOD_RCTRL))  != 0u;
    size_t        n     = 0u;

    for (int i = 0; i < 6; i++) {
        uint8_t k = report[2 + i];
        if (k == 0u || key_in_prev(kbd, k)) continue;

        if (k == 0x39u) {
            /* Caps Lock toggle */
            kbd->caps_lock = !kbd->caps_lock;
            continue;
        }

        /* VT100 navigation & arrow keys */
        switch (k) {
            case 0x4Au: emit_bytes(out, out_cap, &n, "\x1B[H");  continue; /* Home */
            case 0x4Bu: emit_bytes(out, out_cap, &n, "\x1B[5~"); continue; /* PgUp */
            case 0x4Cu: emit_bytes(out, out_cap, &n, "\x1B[3~"); continue; /* Delete */
            case 0x4Du: emit_bytes(out, out_cap, &n, "\x1B[F");  continue; /* End */
            case 0x4Eu: emit_bytes(out, out_cap, &n, "\x1B[6~"); continue; /* PgDn */
            case 0x4Fu: emit_bytes(out, out_cap, &n, "\x1B[C");  continue; /* Right */
            case 0x50u: emit_bytes(out, out_cap, &n, "\x1B[D");  continue; /* Left */
            case 0x51u: emit_bytes(out, out_cap, &n, "\x1B[B");  continue; /* Down */
            case 0x52u: emit_bytes(out, out_cap, &n, "\x1B[A");  continue; /* Up */
            default: break;
        }

        if (k >= 0x04u && k <= 0x38u) {
            bool is_alpha = (k <= 0x1Du);
            char ch;
            if (ctrl && is_alpha) {
                /* Ctrl+A..Z -> 0x01..0x1A (e.g. Ctrl-C = 0x03, Ctrl-D = 0x04) */
                ch = (char)(k - 0x03u);
            } else {
                bool upper = is_alpha ? (shift ^ kbd->caps_lock) : shift;
                ch = upper ? HID_SHIFTED[k] : HID_UNSHIFTED[k];
            }
            if (ch != 0 && n < out_cap) {
                out[n++] = (uint8_t)ch;
            }
        }
    }

    memcpy(kbd->prev_keys, &report[2], 6u);
    return n;
}

uint16_t jes68k_hid_to_evdev(uint8_t hid_usage) {
    static const uint8_t keys[0x68] = {
        /* 00 */   0,   0,   0,   0,  30,  48,  46,  32,  18,  33,  34,  35,  23,  36,  37,  38, /* A..L */
        /* 10 */  50,  49,  24,  25,  16,  19,  31,  20,  22,  47,  17,  45,  21,  44,   2,   3, /* M..Z 1 2 */
        /* 20 */   4,   5,   6,   7,   8,   9,  10,  11,  28,   1,  14,  15,  57,  12,  13,  26, /* 3..0 Enter Esc BkSp Tab Space - = [ */
        /* 30 */  27,  43,  43,  39,  40,  41,  51,  52,  53,  58,  59,  60,  61,  62,  63,  64, /* ] backslash # ; ' ` , . / Caps F1..F6 */
        /* 40 */  65,  66,  67,  68,  87,  88,  99,  70, 119, 110, 102, 104, 111, 107, 109, 106, /* F7..F12 Print Scroll Pause Ins Home PgUp Del End PgDn Right */
        /* 50 */ 105, 108, 103,  69,  98,  55,  74,  78,  96,  79,  80,  81,  75,  76,  77,  71, /* Left Down Up, keypad */
        /* 60 */  72,  73,  82,  83,  86,   0,   0, 117                                          /* keypad, key next to left Shift, keypad = */
    };
    static const uint8_t mods[8] = { 29, 42, 56, 125, 97, 54, 100, 126 }; /* left, then right: Ctrl Shift Alt GUI */
    if (hid_usage >= 0xE0u && hid_usage <= 0xE7u) return mods[hid_usage - 0xE0u];
    return (hid_usage < sizeof(keys)) ? keys[hid_usage] : 0u;
}
