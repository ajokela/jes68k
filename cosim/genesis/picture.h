// The same buttons and the same measure for both sides of a comparison: the FPGA's Genesis and our emulator
#pragma once
#include <cstdint>
extern "C" {
#include "jes68k_bt.h"
}
static inline uint16_t genesis_buttons(int f) { int t = f % 240; return (t >= 60 && t < 70) ? JES68K_PAD_START : (t >= 120 && t < 160) ? JES68K_PAD_RIGHT : (t >= 180 && t < 186) ? JES68K_PAD_A : 0; }
static inline uint64_t genesis_picture(const uint32_t *p) { uint64_t h = 1469598103934665603ull; for (int i = 0; i < 640 * 480; i++) h = (h ^ (p[i] & 0xFFFFFF)) * 1099511628211ull; return h; }
