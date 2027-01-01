#pragma once
#include <cstdint>
static uint64_t mac_picture(const uint32_t *p) {
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < 640 * 480; i++) h = (h ^ (p[i] & 0xFFFFFFu)) * 1099511628211ull;
    return h;
}
