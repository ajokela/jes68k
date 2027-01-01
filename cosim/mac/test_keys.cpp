// The way of a key from a USB or Bluetooth keyboard to the Mac: the firmware's own number for it (jes68k_hid_to_evdev), then
// rtl/mac/jes68k_mac_keys.v, and it has to be the key that Apple's keyboard would send. Then mouse, buttons and Caps Lock.
#include "Vjes68k_mac_keys.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
extern "C" {
#include "jes68k_hid_kbd.h"
}
static Vjes68k_mac_keys d;
[[noreturn]] static void fail(const std::string &what, int is, int want) { std::fprintf(stderr, "[FAIL] Mac, input: %s: %X instead of %X\n", what.c_str(), is, want); std::exit(1); }
struct Out { int keys = 0, key = 0, moves = 0, x = 0, y = 0, buttons = 0, button = 0; };
static Out event(uint32_t type, uint32_t code, int value) {
    Out o; d.evt_valid = 1; d.evt_data = type << 28 | code << 16 | (value & 0xFFFF);
    for (int i = 0; i < 4; i++) {
        d.clk = 0; d.eval(); d.clk = 1; d.eval(); d.evt_valid = 0; d.evt_data = std::rand(); d.eval();
        if (d.key_valid) { o.keys++; o.key = d.key; } if (d.move_valid) { o.moves++; o.x = (int16_t)d.move_x; o.y = (int16_t)d.move_y; } if (d.button_valid) { o.buttons++; o.button = d.button; }
    }
    return o;
}
int main() {
    d.rst_n = 0; d.eval(); d.rst_n = 1;
    // USB's number of each key, and Apple's
    const std::map<std::string, std::pair<int, int>> keys = {
        { "A", { 4, 0x00 } }, { "B", { 5, 0x0B } }, { "C", { 6, 0x08 } }, { "D", { 7, 0x02 } }, { "E", { 8, 0x0E } }, { "F", { 9, 0x03 } }, { "G", { 10, 0x05 } }, { "H", { 11, 0x04 } }, { "I", { 12, 0x22 } },
        { "J", { 13, 0x26 } }, { "K", { 14, 0x28 } }, { "L", { 15, 0x25 } }, { "M", { 16, 0x2E } }, { "N", { 17, 0x2D } }, { "O", { 18, 0x1F } }, { "P", { 19, 0x23 } }, { "Q", { 20, 0x0C } }, { "R", { 21, 0x0F } },
        { "S", { 22, 0x01 } }, { "T", { 23, 0x11 } }, { "U", { 24, 0x20 } }, { "V", { 25, 0x09 } }, { "W", { 26, 0x0D } }, { "X", { 27, 0x07 } }, { "Y", { 28, 0x10 } }, { "Z", { 29, 0x06 } },
        { "1", { 30, 0x12 } }, { "2", { 31, 0x13 } }, { "3", { 32, 0x14 } }, { "4", { 33, 0x15 } }, { "5", { 34, 0x17 } }, { "6", { 35, 0x16 } }, { "7", { 36, 0x1A } }, { "8", { 37, 0x1C } }, { "9", { 38, 0x19 } }, { "0", { 39, 0x1D } },
        { "Return", { 40, 0x24 } }, { "Escape", { 41, 0x35 } }, { "Backspace", { 42, 0x33 } }, { "Tab", { 43, 0x30 } }, { "Space", { 44, 0x31 } }, { "-", { 45, 0x1B } }, { "=", { 46, 0x18 } }, { "[", { 47, 0x21 } }, { "]", { 48, 0x1E } },
        { "\\", { 49, 0x2A } }, { ";", { 51, 0x29 } }, { "'", { 52, 0x27 } }, { "`", { 53, 0x32 } }, { ",", { 54, 0x2B } }, { ".", { 55, 0x2F } }, { "/", { 56, 0x2C } },
        { "F1", { 58, 0x7A } }, { "F2", { 59, 0x78 } }, { "F3", { 60, 0x63 } }, { "F4", { 61, 0x76 } }, { "F5", { 62, 0x60 } }, { "F6", { 63, 0x61 } }, { "F7", { 64, 0x62 } }, { "F8", { 65, 0x64 } }, { "F9", { 66, 0x65 } },
        { "F10", { 67, 0x6D } }, { "F11", { 68, 0x67 } }, { "F12", { 69, 0x6F } }, { "Print Screen", { 70, 0x69 } }, { "Scroll Lock", { 71, 0x6B } }, { "Pause", { 72, 0x71 } }, { "Insert", { 73, 0x72 } }, { "Home", { 74, 0x73 } },
        { "Page Up", { 75, 0x74 } }, { "Delete", { 76, 0x75 } }, { "End", { 77, 0x77 } }, { "Page Down", { 78, 0x79 } }, { "Right", { 79, 0x3C } }, { "Left", { 80, 0x3B } }, { "Down", { 81, 0x3D } }, { "Up", { 82, 0x3E } },
        { "Num Lock", { 83, 0x47 } }, { "keypad /", { 84, 0x4B } }, { "keypad *", { 85, 0x43 } }, { "keypad -", { 86, 0x4E } }, { "keypad +", { 87, 0x45 } }, { "keypad Enter", { 88, 0x4C } }, { "keypad 1", { 89, 0x53 } },
        { "keypad 2", { 90, 0x54 } }, { "keypad 3", { 91, 0x55 } }, { "keypad 4", { 92, 0x56 } }, { "keypad 5", { 93, 0x57 } }, { "keypad 6", { 94, 0x58 } }, { "keypad 7", { 95, 0x59 } }, { "keypad 8", { 96, 0x5B } },
        { "keypad 9", { 97, 0x5C } }, { "keypad 0", { 98, 0x52 } }, { "keypad .", { 99, 0x41 } }, { "the key next to the left Shift", { 100, 0x0A } }, { "keypad =", { 103, 0x51 } },
        { "left Control", { 224, 0x36 } }, { "left Shift", { 225, 0x38 } }, { "left Alt", { 226, 0x3A } }, { "left Windows", { 227, 0x37 } }, { "right Control", { 228, 0x36 } }, { "right Shift", { 229, 0x38 } },
        { "right Alt", { 230, 0x3A } }, { "right Windows", { 231, 0x37 } } };
    bool known[1024] = {}; int silent = 0;
    for (auto &k : keys) {
        const int code = jes68k_hid_to_evdev(k.second.first); if (!code) { std::printf("  (the firmware has no number for %s)\n", k.first.c_str()); silent++; continue; }
        known[code] = true; Out o = event(1, code, 1); if (o.keys != 1 || o.key != k.second.second) fail(k.first + ", pressed", o.keys << 8 | o.key, 0x100 | k.second.second);
        o = event(1, code, 2); if (o.keys) fail(k.first + ", repeated by the keyboard: the Mac does that itself", o.keys, 0);
        o = event(1, code, 0); if (o.keys != 1 || o.key != (0x80 | k.second.second)) fail(k.first + ", released", o.keys << 8 | o.key, 0x180 | k.second.second);
    }
    known[58] = true; for (int c = 0; c < 1024; c++) if (!known[c] && c != 272) { const Out o = event(1, c, 1); if (o.keys || o.moves || o.buttons) { char n[40]; std::snprintf(n, 40, "key %d, unknown to Apple", c); fail(n, o.key, 0); } }
    // Caps Lock locks in Apple's keyboard: down stays down until it is pressed again
    for (int i = 0; i < 3; i++) for (int want : { 0x39, 0xB9 }) { Out o = event(1, 58, 1); if (o.keys != 1 || o.key != want) fail("Caps Lock", o.key, want); o = event(1, 58, 2); if (o.keys) fail("Caps Lock, held", o.keys, 0); o = event(1, 58, 0); if (o.keys) fail("Caps Lock, released", o.keys, 0); }
    event(1, 58, 1); d.rst_n = 0; d.eval(); d.rst_n = 1; if (const Out o = event(1, 58, 1); o.key != 0x39) fail("Caps Lock after a new start", o.key, 0x39);
    for (int v : { 1, -1, 127, -128, 300 }) { Out o = event(2, 0, v); if (o.moves != 1 || o.x != v || o.y) fail("mouse to the side", o.x, v); o = event(2, 1, v); if (o.moves != 1 || o.y != v || o.x) fail("mouse up and down", o.y, v); }
    if (event(2, 8, 1).moves) fail("the wheel moves the pointer", 1, 0);
    for (int v : { 1, 0 }) { Out o = event(1, 272, v); if (o.buttons != 1 || o.button != v || o.keys) fail("mouse button", o.button, v); }
    if (const Out o = event(0, 0, 0); o.keys + o.moves + o.buttons) fail("the end of a report", 1, 0);
    d.evt_valid = 0; d.evt_data = 1u << 28 | 30 << 16 | 1; d.clk = 0; d.eval(); d.clk = 1; d.eval(); d.clk = 0; d.eval(); d.clk = 1; d.eval(); if (d.key_valid) fail("a key from nowhere", 1, 0);
    std::printf("  [PASS] Mac, input: %zu keys, Caps Lock, mouse and its button\n", keys.size() - silent); return 0;
}
