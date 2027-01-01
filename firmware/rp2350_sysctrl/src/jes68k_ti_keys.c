#include "jes68k_ti_keys.h"

#include <string.h>

/* Place in the matrix (column, row) and the calculator's own modifier keys that go with it */
#define K(c, r)  (uint16_t)((c) << 4 | (r))
#define SECOND   0x0100u
#define DIAMOND  0x0200u
#define SHIFT    0x0400u
#define ALPHA    0x0800u
#define ON_KEY   0x8000u
#define NONE     0xFFFFu

typedef struct { uint8_t key; uint16_t ti89, ti92; } map_t;

static const map_t k_map[] = {
    { '0', K(4, 0), K(9, 5) }, { '1', K(4, 1), K(1, 5) }, { '2', K(3, 1), K(1, 6) }, { '3', K(2, 1), K(1, 7) }, { '4', K(4, 2), K(2, 5) },
    { '5', K(3, 2), K(2, 6) }, { '6', K(2, 2), K(2, 7) }, { '7', K(4, 3), K(3, 5) }, { '8', K(3, 3), K(3, 6) }, { '9', K(2, 3), K(3, 7) },
    { '+', K(1, 1), K(8, 4) }, { '-', K(1, 2), K(9, 0) }, { '*', K(1, 3), K(7, 7) }, { '/', K(1, 4), K(5, 0) }, { '^', K(1, 5), K(6, 0) },
    { '(', K(4, 4), K(4, 5) }, { ')', K(3, 4), K(4, 6) }, { ',', K(2, 4), K(4, 7) }, { '.', K(3, 0), K(9, 6) }, { '=', K(5, 4), K(7, 0) },
    { '|', K(5, 3), SECOND | K(7, 2) }, { ' ', ALPHA | K(2, 0), K(4, 0) },
    { '[', SECOND | K(2, 4), SECOND | K(4, 7) }, { ']', SECOND | K(1, 4), SECOND | K(5, 0) },
    { '{', SECOND | K(4, 4), SECOND | K(4, 5) }, { '}', SECOND | K(3, 4), SECOND | K(4, 6) },
    { '<', SECOND | K(4, 0), SECOND | K(9, 5) }, { '>', SECOND | K(3, 0), SECOND | K(9, 6) },
    { ':', SECOND | K(4, 2), SECOND | K(8, 1) }, { ';', SECOND | K(2, 3), SECOND | K(7, 1) },
    { '"', SECOND | K(4, 1), SECOND | K(8, 2) }, { '\'', SECOND | K(5, 4), SECOND | K(5, 1) }, { '\\', SECOND | K(3, 1), SECOND | K(7, 0) },
    { '!', DIAMOND | K(1, 4), SECOND | K(1, 3) }, { '&', DIAMOND | K(1, 3), SECOND | K(5, 2) }, { '@', DIAMOND | K(5, 1), SECOND | K(3, 3) },
    { '_', DIAMOND | K(4, 6), SECOND | K(6, 7) }, { '#', NONE, SECOND | K(4, 3) }, { '?', NONE, SECOND | K(9, 3) },
    { '`', K(2, 0), K(9, 7) }, { '~', K(2, 0), K(9, 7) },              /* the (-) key, which is not the minus key */
    { JES68K_TIK_BACKSPACE, K(2, 6), K(8, 0) }, { JES68K_TIK_ENTER, K(1, 0), K(9, 1) }, { JES68K_TIK_ESC, K(6, 0), K(8, 6) },
    { JES68K_TIK_UP, K(0, 0), K(0, 5) }, { JES68K_TIK_DOWN, K(0, 2), K(0, 7) }, { JES68K_TIK_LEFT, K(0, 1), K(0, 4) }, { JES68K_TIK_RIGHT, K(0, 3), K(0, 6) },
    { JES68K_TIK_F1, K(5, 7), K(6, 4) }, { JES68K_TIK_F2, K(4, 7), K(4, 4) }, { JES68K_TIK_F3, K(3, 7), K(2, 4) }, { JES68K_TIK_F4, K(2, 7), K(9, 4) },
    { JES68K_TIK_F5, K(1, 7), K(7, 4) }, { JES68K_TIK_F6, SECOND | K(5, 7), K(5, 4) }, { JES68K_TIK_F7, SECOND | K(4, 7), K(3, 4) }, { JES68K_TIK_F8, SECOND | K(3, 7), K(1, 4) },
    { JES68K_TIK_HOME, K(5, 6), DIAMOND | K(9, 3) }, { JES68K_TIK_APPS, K(5, 0), K(7, 6) }, { JES68K_TIK_MODE, K(4, 6), K(8, 5) },
    { JES68K_TIK_CATALOG, K(3, 6), SECOND | K(1, 6) }, { JES68K_TIK_CLEAR, K(1, 6), K(7, 5) }, { JES68K_TIK_STO, K(5, 1), K(3, 0) },
    { JES68K_TIK_EE, K(5, 2), SECOND | K(1, 5) }, { JES68K_TIK_NEG, K(2, 0), K(9, 7) }, { JES68K_TIK_ON, ON_KEY, ON_KEY }, { JES68K_TIK_HAND, NONE, K(0, 3) },
    { JES68K_TIK_ALPHA, K(0, 7), NONE }, { JES68K_TIK_2ND, K(0, 4), K(0, 0) }, { JES68K_TIK_DIAMOND, K(0, 6), K(0, 1) }, { JES68K_TIK_SHIFT, K(0, 5), K(0, 2) },
    { JES68K_TIK_SIN, SECOND | K(4, 5), K(5, 5) }, { JES68K_TIK_COS, SECOND | K(3, 5), K(5, 6) }, { JES68K_TIK_TAN, SECOND | K(2, 5), K(5, 7) }, { JES68K_TIK_LN, SECOND | K(5, 5), K(6, 5) },
};

/* The keys a-z; on the TI-89 all but t, x, y and z need ALPHA */
static const uint8_t k_letters_89[26] = { K(5, 4), K(4, 4), K(3, 4), K(2, 4), K(1, 4), K(5, 3), K(4, 3), K(3, 3), K(2, 3), K(1, 3), K(5, 2), K(4, 2), K(3, 2),
                                          K(2, 2), K(1, 2), K(5, 1), K(4, 1), K(3, 1), K(2, 1), K(2, 5), K(1, 1), K(4, 0), K(3, 0), K(5, 5), K(4, 5), K(3, 5) };
static const uint8_t k_letters_92[26] = { K(9, 2), K(5, 1), K(3, 1), K(2, 2), K(2, 3), K(3, 2), K(4, 2), K(5, 2), K(7, 3), K(6, 2), K(7, 2), K(8, 2), K(7, 1),
                                          K(6, 1), K(8, 3), K(6, 7), K(9, 3), K(3, 3), K(1, 2), K(4, 3), K(6, 3), K(4, 1), K(1, 3), K(2, 1), K(5, 3), K(1, 1) };

static uint16_t lookup(bool small, uint8_t key) {
    if (key >= 'a' && key <= 'z') {
        if (!small) return k_letters_92[key - 'a'];
        return (uint16_t)(k_letters_89[key - 'a'] | ((key == 't' || key >= 'x') ? 0u : ALPHA));
    }
    if (key >= 'A' && key <= 'Z') return (uint16_t)(SHIFT | (small ? k_letters_89 : k_letters_92)[key - 'A']);
    for (unsigned i = 0u; i < sizeof(k_map) / sizeof(k_map[0]); i++) if (k_map[i].key == key) return small ? k_map[i].ti89 : k_map[i].ti92;
    return NONE;
}

void jes68k_ti_keys_init(jes68k_ti_keys_t *k, bool small) { memset(k, 0, sizeof(*k)); k->small = small; }

void jes68k_ti_keys_key(jes68k_ti_keys_t *k, uint8_t id, uint8_t key, bool down) {
    unsigned n = 0u;
    for (unsigned i = 0u; i < k->count; i++) if (k->held[i].id != id) k->held[n++] = k->held[i];
    if (down && lookup(k->small, key) != NONE) {
        if (n == 6u) { memmove(&k->held[0], &k->held[1], 5u * sizeof(k->held[0])); n = 5u; }
        k->held[n].id = id; k->held[n].key = key; n++;
    }
    k->count = (uint8_t)n;
}

static void press(jes68k_ti_matrix_t *m, uint16_t e) {
    if (e & ON_KEY) { m->on = true; return; }
    m->rows[(e >> 4) & 15u] |= (uint8_t)(1u << (e & 7u));
}

void jes68k_ti_keys_matrix(const jes68k_ti_keys_t *k, jes68k_ti_matrix_t *m) {
    memset(m, 0, sizeof(*m));
    if (k->mods & JES68K_TI_CTRL) press(m, lookup(k->small, JES68K_TIK_2ND));
    if (k->mods & JES68K_TI_ALT)  press(m, lookup(k->small, JES68K_TIK_DIAMOND));
    if (k->count == 0u) return;
    const uint8_t newest = k->held[k->count - 1u].key;
    const uint16_t e = lookup(k->small, newest);
    const bool character = newest >= ' ' && newest < 0x7Fu;
    if ((k->mods & JES68K_TI_SHIFT) && !character) press(m, lookup(k->small, JES68K_TIK_SHIFT));
    if (e & SECOND)  press(m, lookup(k->small, JES68K_TIK_2ND));
    if (e & DIAMOND) press(m, lookup(k->small, JES68K_TIK_DIAMOND));
    if (e & SHIFT)   press(m, lookup(k->small, JES68K_TIK_SHIFT));
    if (e & ALPHA)   press(m, lookup(k->small, JES68K_TIK_ALPHA));
    press(m, e);
    if (e & (SECOND | DIAMOND | SHIFT | ALPHA)) return; /* its modifier would change the meaning of the others */
    for (unsigned i = 0u; i + 1u < k->count; i++) {
        const uint16_t o = lookup(k->small, k->held[i].key);
        if (!(o & (SECOND | DIAMOND | SHIFT | ALPHA))) press(m, o);
    }
}

static uint8_t from_usage(uint8_t u, bool shift) {
    static const char plain[] = "1234567890", shifted[] = "!@#$%^&*()";
    static const char p2[] = "-=[]\\#;'`,./", s2[] = "_+{}|~:\"~<>?";
    static const uint8_t f[12] = { JES68K_TIK_F1, JES68K_TIK_F2, JES68K_TIK_F3, JES68K_TIK_F4, JES68K_TIK_F5, JES68K_TIK_F6, JES68K_TIK_F7, JES68K_TIK_F8,
                                   JES68K_TIK_APPS, JES68K_TIK_MODE, JES68K_TIK_CATALOG, JES68K_TIK_ON };
    static const char pad[] = "/*-+\r1234567890.";
    if (u >= 0x04u && u <= 0x1Du) return (uint8_t)((shift ? 'A' : 'a') + (u - 0x04u));
    if (u >= 0x1Eu && u <= 0x27u) return (uint8_t)(shift ? shifted : plain)[u - 0x1Eu];
    if (u >= 0x2Du && u <= 0x38u) return (uint8_t)(shift ? s2 : p2)[u - 0x2Du];
    if (u >= 0x3Au && u <= 0x45u) return f[u - 0x3Au];
    if (u >= 0x54u && u <= 0x63u) return (uint8_t)pad[u - 0x54u];
    switch (u) {
        case 0x28u: return JES68K_TIK_ENTER;
        case 0x29u: return JES68K_TIK_ESC;
        case 0x2Au: return JES68K_TIK_BACKSPACE;
        case 0x2Bu: return JES68K_TIK_STO;       /* Tab */
        case 0x2Cu: return ' ';
        case 0x49u: return JES68K_TIK_EE;        /* Insert */
        case 0x4Au: return JES68K_TIK_HOME;
        case 0x4Bu: return JES68K_TIK_HAND;      /* Page Up */
        case 0x4Cu: return JES68K_TIK_CLEAR;     /* Delete */
        case 0x4Du: return JES68K_TIK_NEG;       /* End */
        case 0x4Fu: return JES68K_TIK_RIGHT;
        case 0x50u: return JES68K_TIK_LEFT;
        case 0x51u: return JES68K_TIK_DOWN;
        case 0x52u: return JES68K_TIK_UP;
        case 0x67u: return '=';
        default:    return 0u;
    }
}

void jes68k_ti_keys_report(jes68k_ti_keys_t *k, const uint8_t report[8]) {
    const uint8_t m = report[0];
    if (report[2] == 1u) return;                /* too many keys at once: the keyboard cannot tell which */
    k->mods = (uint8_t)(((m & 0x11u) ? JES68K_TI_CTRL : 0u) | ((m & 0x44u) ? JES68K_TI_ALT : 0u) | ((m & 0x22u) ? JES68K_TI_SHIFT : 0u));
    for (unsigned i = 2u; i < 8u; i++)
        if (k->report[i] && !memchr(report + 2, k->report[i], 6u)) jes68k_ti_keys_key(k, k->report[i], 0u, false);
    for (unsigned i = 2u; i < 8u; i++)
        if (report[i] && !memchr(k->report + 2, report[i], 6u)) jes68k_ti_keys_key(k, report[i], from_usage(report[i], (m & 0x22u) != 0u), true);
    memcpy(k->report, report, 8u);
}
