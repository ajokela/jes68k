#ifndef JES68K_TI_KEYS_H
#define JES68K_TI_KEYS_H

#include <stdbool.h>
#include <stdint.h>

/*
 * JES-68K — a computer keyboard for the TI-89 (Titanium), TI-92 Plus and Voyage 200.
 *
 * Shared by the controller's firmware (USB and Bluetooth keyboards) and the browser emulator. What is typed is turned
 * into the calculator's own keys: "a" on a TI-89 is ALPHA and "=", "[" is 2nd and ",". Ctrl is the 2nd key and Alt the
 * diamond key, so Ctrl+F1 is F6 on a TI-89. Shift belongs to the character that is typed; with the arrows and other
 * keys without a character it is the calculator's shift key.
 */

/* Keys: printable ASCII, or one of these */
enum {
    JES68K_TIK_BACKSPACE = 0x08, JES68K_TIK_ENTER = 0x0D, JES68K_TIK_ESC = 0x1B,
    JES68K_TIK_UP = 0x80, JES68K_TIK_DOWN, JES68K_TIK_LEFT, JES68K_TIK_RIGHT,
    JES68K_TIK_F1, JES68K_TIK_F2, JES68K_TIK_F3, JES68K_TIK_F4, JES68K_TIK_F5, JES68K_TIK_F6, JES68K_TIK_F7, JES68K_TIK_F8,
    JES68K_TIK_HOME, JES68K_TIK_APPS, JES68K_TIK_MODE, JES68K_TIK_CATALOG, JES68K_TIK_CLEAR, JES68K_TIK_STO, JES68K_TIK_EE,
    JES68K_TIK_NEG, JES68K_TIK_ON, JES68K_TIK_HAND, JES68K_TIK_ALPHA, JES68K_TIK_2ND, JES68K_TIK_DIAMOND, JES68K_TIK_SHIFT,
    JES68K_TIK_SIN, JES68K_TIK_COS, JES68K_TIK_TAN, JES68K_TIK_LN,
    JES68K_TIK_LAST = JES68K_TIK_LN
};
enum { JES68K_TI_CTRL = 1, JES68K_TI_ALT = 2, JES68K_TI_SHIFT = 4 }; /* held on the computer keyboard */

typedef struct {
    uint8_t rows[10];   /* bit r of rows[c]: the key in column c (bit of $600018) and row r (bit of $60001B) is down */
    bool    on;         /* the ON key has a line of its own */
} jes68k_ti_matrix_t;

typedef struct {
    bool    small;                          /* TI-89 and TI-89 Titanium; otherwise TI-92 Plus and Voyage 200 */
    uint8_t mods;
    uint8_t count;
    struct { uint8_t id, key; } held[6];    /* oldest first */
    uint8_t report[8];
} jes68k_ti_keys_t;

void jes68k_ti_keys_init(jes68k_ti_keys_t *k, bool small);

/* One key goes down or up. id tells keys apart until they are released. */
void jes68k_ti_keys_key(jes68k_ti_keys_t *k, uint8_t id, uint8_t key, bool down);
/* The same from an 8-byte keyboard report (USB HID boot protocol, US layout). */
void jes68k_ti_keys_report(jes68k_ti_keys_t *k, const uint8_t report[8]);
/* The calculator's keys that are down now */
void jes68k_ti_keys_matrix(const jes68k_ti_keys_t *k, jes68k_ti_matrix_t *out);

#endif /* JES68K_TI_KEYS_H */
