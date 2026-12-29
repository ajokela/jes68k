// When is a picture of the calculator the emulator's? Everything counts except the processor's name at the upper right,
// which really is another one here, and with our own program the hints below the screen, which are for the web page.
#pragma once
#include <cstdint>
static bool ti_counts(int x, int y, bool own) { return !(y < 110 && x >= 440 && x < 560) && !(own && y >= 368); }
static uint64_t ti_picture(const uint32_t *p, bool own) {
    uint64_t h = 1469598103934665603ull;
    for (int y = 0; y < 480; y++) for (int x = 0; x < 640; x++) {
        if (ti_counts(x, y, own)) h = (h ^ (p[y * 640 + x] & 0xFFFFFFu)) * 1099511628211ull;
    }
    return h;
}
