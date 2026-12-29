#ifndef JES16_TI_KEYS_H
#define JES16_TI_KEYS_H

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
    JES16_TIK_BACKSPACE = 0x08, JES16_TIK_ENTER = 0x0D, JES16_TIK_ESC = 0x1B,
    JES16_TIK_UP = 0x80, JES16_TIK_DOWN, JES16_TIK_LEFT, JES16_TIK_RIGHT,
    JES16_TIK_F1, JES16_TIK_F2, JES16_TIK_F3, JES16_TIK_F4, JES16_TIK_F5, JES16_TIK_F6, JES16_TIK_F7, JES16_TIK_F8,
    JES16_TIK_HOME, JES16_TIK_APPS, JES16_TIK_MODE, JES16_TIK_CATALOG, JES16_TIK_CLEAR, JES16_TIK_STO, JES16_TIK_EE,
    JES16_TIK_NEG, JES16_TIK_ON, JES16_TIK_HAND, JES16_TIK_ALPHA, JES16_TIK_2ND, JES16_TIK_DIAMOND, JES16_TIK_SHIFT,
    JES16_TIK_SIN, JES16_TIK_COS, JES16_TIK_TAN, JES16_TIK_LN,
    JES16_TIK_LAST = JES16_TIK_LN
};
enum { JES16_TI_CTRL = 1, JES16_TI_ALT = 2, JES16_TI_SHIFT = 4 }; /* held on the computer keyboard */

typedef struct {
    uint8_t rows[10];   /* bit r of rows[c]: the key in column c (bit of $600018) and row r (bit of $60001B) is down */
    bool    on;         /* the ON key has a line of its own */
} jes16_ti_matrix_t;

typedef struct {
    bool    small;                          /* TI-89 and TI-89 Titanium; otherwise TI-92 Plus and Voyage 200 */
    uint8_t mods;
    uint8_t count;
    struct { uint8_t id, key; } held[6];    /* oldest first */
    uint8_t report[8];
} jes16_ti_keys_t;

void jes16_ti_keys_init(jes16_ti_keys_t *k, bool small);

/* One key goes down or up. id tells keys apart until they are released. */
void jes16_ti_keys_key(jes16_ti_keys_t *k, uint8_t id, uint8_t key, bool down);
/* The same from an 8-byte keyboard report (USB HID boot protocol, US layout). */
void jes16_ti_keys_report(jes16_ti_keys_t *k, const uint8_t report[8]);
/* The calculator's keys that are down now */
void jes16_ti_keys_matrix(const jes16_ti_keys_t *k, jes16_ti_matrix_t *out);

#endif /* JES16_TI_KEYS_H */
