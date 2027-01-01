/* Computer keyboard -> calculator keys. The places are those of the calculators' own keypads. */
#include "jes68k_ti_keys.h"

#include <stdio.h>
#include <string.h>

static int checks, failed;
static void check(bool ok, const char *what) { checks++; if (!ok) { failed++; printf("  FAIL %s\n", what); } }

static jes68k_ti_keys_t K;
static jes68k_ti_matrix_t M;

/* exactly these keys are down; each is column * 10 + row, the list ends with -1 */
static bool down(const int *want) {
    uint8_t rows[10] = { 0 };
    for (; *want >= 0; want++) rows[*want / 10] |= (uint8_t)(1u << (*want % 10));
    jes68k_ti_keys_matrix(&K, &M);
    return !M.on && memcmp(rows, M.rows, sizeof(rows)) == 0;
}
#define DOWN(...) down((const int[]){ __VA_ARGS__, -1 })

static void report(uint8_t mods, uint8_t a, uint8_t b) {
    const uint8_t r[8] = { mods, 0, a, b, 0, 0, 0, 0 };
    jes68k_ti_keys_report(&K, r);
}
static bool tap(uint8_t key, const int *want) {
    jes68k_ti_keys_key(&K, 1u, key, true);
    const bool ok = down(want);
    jes68k_ti_keys_key(&K, 1u, key, false);
    return ok && DOWN(-1);
}
#define TAP(key, ...) tap((uint8_t)(key), (const int[]){ __VA_ARGS__, -1 })

int main(void) {
    /* TI-89: 2nd = column 0 row 4, diamond 0/6, shift 0/5, alpha 0/7 */
    jes68k_ti_keys_init(&K, true);
    check(DOWN(-1), "nothing is down at first");
    check(TAP('2', 31) && TAP('+', 11) && TAP('3', 21) && TAP(JES68K_TIK_ENTER, 10), "TI-89: 2 + 3 ENTER");
    check(TAP('x', 55) && TAP('y', 45) && TAP('z', 35) && TAP('t', 25), "TI-89: x y z t have keys of their own");
    check(TAP('a', 7, 54) && TAP('s', 7, 21) && TAP(' ', 7, 20), "TI-89: the other letters and the space need ALPHA");
    check(TAP('A', 5, 54) && TAP('X', 5, 55), "TI-89: capital letters");
    check(TAP('[', 4, 24) && TAP('"', 4, 41) && TAP('!', 6, 14), "TI-89: characters with 2nd and diamond");
    check(TAP('#', -1) && TAP('?', -1), "TI-89: characters without a key do nothing");
    check(TAP(JES68K_TIK_F1, 57) && TAP(JES68K_TIK_F5, 17) && TAP(JES68K_TIK_F6, 4, 57), "TI-89: F1, F5 and F6");
    check(TAP('-', 12) && TAP('`', 20), "TI-89: minus and the sign (-) are two keys");

    /* TI-92 Plus: 2nd = 0/0, diamond 0/1, shift 0/2 */
    jes68k_ti_keys_init(&K, false);
    check(TAP('2', 16) && TAP('+', 84) && TAP('3', 17) && TAP(JES68K_TIK_ENTER, 91), "TI-92 Plus: 2 + 3 ENTER");
    check(TAP('q', 93) && TAP('a', 92) && TAP('z', 11) && TAP('p', 67) && TAP('m', 71), "TI-92 Plus: letters have keys of their own");
    check(TAP('A', 2, 92) && TAP('|', 0, 72) && TAP('#', 0, 43), "TI-92 Plus: shift and 2nd");
    check(TAP(JES68K_TIK_F1, 64) && TAP(JES68K_TIK_F4, 94) && TAP(JES68K_TIK_F8, 14), "TI-92 Plus: function keys");
    check(TAP(JES68K_TIK_SIN, 55) && TAP(JES68K_TIK_HAND, 3) && TAP(JES68K_TIK_ALPHA, -1), "TI-92 Plus: SIN, hand, no ALPHA key");

    /* Every character of a US keyboard except those two reaches the TI-89, all of them the TI-92 Plus */
    for (int small = 0; small < 2; small++) {
        int missing = 0;
        for (int c = ' '; c < 127; c++) {
            if (small && (c == '#' || c == '?' || c == '$' || c == '%')) continue;
            if (c == '$' || c == '%') continue; /* only in the calculators' CHAR menu */
            jes68k_ti_keys_init(&K, small != 0);
            jes68k_ti_keys_key(&K, 1u, (uint8_t)c, true);
            if (DOWN(-1)) { missing++; printf("  no key for '%c' (%s)\n", c, small ? "TI-89" : "TI-92 Plus"); }
        }
        check(missing == 0, "every other character has a key");
    }

    /* Keyboard reports */
    jes68k_ti_keys_init(&K, true);
    report(0x00, 0x04, 0);        check(DOWN(7, 54), "report: a");
    report(0x02, 0x04, 0);        check(DOWN(7, 54), "a key keeps its meaning when Shift follows");
    report(0x00, 0, 0);           check(DOWN(-1), "report: all released");
    report(0x02, 0x2E, 0);        check(DOWN(11), "Shift and = is +, without the calculator's shift key");
    report(0x00, 0, 0);
    report(0x02, 0x50, 0);        check(DOWN(5, 1), "Shift and left arrow selects text");
    report(0x00, 0, 0);
    report(0x01, 0, 0);           check(DOWN(4), "Ctrl is 2nd");
    report(0x04, 0x52, 0);        check(DOWN(6, 0), "Alt and up arrow is diamond and up");
    report(0x00, 0, 0);
    report(0x00, 0x52, 0x4F);     check(DOWN(0, 3), "two arrows at once, for games");
    report(0x00, 0x4F, 0);        check(DOWN(3), "one of them released");
    report(0x00, 0x4F, 0x04);     check(DOWN(7, 54), "a letter does not mix with a held arrow");
    { const uint8_t too_many[8] = { 0, 0, 1, 1, 1, 1, 1, 1 }; jes68k_ti_keys_report(&K, too_many); }
    check(DOWN(7, 54), "a report with too many keys changes nothing");
    report(0x00, 0, 0);
    report(0x00, 0x45, 0); jes68k_ti_keys_matrix(&K, &M); check(M.on, "F12 is the ON key");
    report(0x00, 0, 0);    jes68k_ti_keys_matrix(&K, &M); check(!M.on, "ON released");
    for (uint8_t i = 0u; i < 9u; i++) jes68k_ti_keys_key(&K, (uint8_t)(100u + i), (uint8_t)('1' + i), true);
    check(K.count == 6u, "no more than six keys are kept");
    for (uint8_t i = 0u; i < 9u; i++) jes68k_ti_keys_key(&K, (uint8_t)(100u + i), 0u, false);
    check(DOWN(-1), "nothing stays down");

    printf("%s: calculator keyboard, %d checks, %d failed\n", failed ? "FAIL" : "PASS", checks, failed);
    return failed ? 1 : 0;
}
