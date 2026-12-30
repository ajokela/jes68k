// Somebody at the other end of the network cable: 10.16.0.254, which answers ARP and ping. Bit by bit on the RMII wires between
// the FPGA and its network chip, two bits per clock of 50 MHz, with preamble and checksum.
#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

struct NetworkPeer {
    std::array<uint8_t, 6> mac{ 0x02, 0x4A, 0x45, 0x53, 0x16, 0xFE };
    std::array<uint8_t, 4> ip{ 10, 16, 0, 254 };
    uint32_t frames = 0, bad = 0, arps = 0, pings = 0;
    uint8_t  dv = 0, d = 0;                                     // to the board

    void step(bool txen, uint8_t txd) {                         // one clock
        if (txen) bits.push_back(txd & 3);
        else if (!bits.empty()) { frame(); bits.clear(); }
        if (!out.empty()) { dv = 1; d = out.front(); out.pop_front(); pause = 60; }
        else { dv = 0; d = 0; if (pause) pause--; else if (!waiting.empty()) { out = std::move(waiting.front()); waiting.pop_front(); } }
    }

private:
    std::vector<uint8_t> bits;
    std::deque<uint8_t>  out;
    std::deque<std::deque<uint8_t>> waiting;
    int pause = 0;

    static uint32_t crc(const uint8_t *p, size_t n) {
        uint32_t c = ~0u;
        for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int b = 0; b < 8; b++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0u); }
        return ~c;
    }
    static void checksum(uint8_t *p, size_t n, size_t at) {     // of IP and ICMP
        p[at] = p[at + 1] = 0;
        uint32_t s = 0;
        for (size_t i = 0; i < n; i++) s += i & 1 ? p[i] : p[i] << 8;
        while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
        p[at] = ~s >> 8; p[at + 1] = ~s;
    }
    void send(std::vector<uint8_t> f) {
        if (f.size() < 60) f.resize(60);
        const uint32_t c = crc(f.data(), f.size());
        for (int i = 0; i < 4; i++) f.push_back(c >> 8 * i);
        f.insert(f.begin(), { 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0xD5 });
        std::deque<uint8_t> q;
        for (uint8_t b : f) for (int i = 0; i < 8; i += 2) q.push_back(b >> i & 3);
        waiting.push_back(std::move(q));
    }
    void frame() {
        size_t at = 0;
        while (at < bits.size() && bits[at] != 3) at++;         // the preamble ends with 11
        std::vector<uint8_t> f;
        for (at++; at + 4 <= bits.size(); at += 4) f.push_back(bits[at] | bits[at + 1] << 2 | bits[at + 2] << 4 | bits[at + 3] << 6);
        if (f.size() < 64) { bad++; return; }
        uint32_t c; std::memcpy(&c, &f[f.size() - 4], 4);
        f.resize(f.size() - 4);
        if (c != crc(f.data(), f.size())) { bad++; return; }
        frames++;
        const bool broadcast = f[0] == 0xFF;
        if (!broadcast && std::memcmp(&f[0], mac.data(), 6)) return;
        std::memcpy(&f[0], &f[6], 6); std::memcpy(&f[6], mac.data(), 6);
        if (f[12] == 0x08 && f[13] == 0x06 && f[21] == 1 && !std::memcmp(&f[38], ip.data(), 4)) {     // who has my address?
            f[21] = 2; std::memcpy(&f[32], &f[22], 10); std::memcpy(&f[22], mac.data(), 6); std::memcpy(&f[28], ip.data(), 4);
            arps++; send(f);
        } else if (f[12] == 0x08 && f[13] == 0x00 && f[14] == 0x45 && f[23] == 1 && f[34] == 8 && !std::memcmp(&f[30], ip.data(), 4)) {
            const size_t len = f[16] << 8 | f[17];
            if (14 + len > f.size() || len < 28) { bad++; return; }
            std::memcpy(&f[30], &f[26], 4); std::memcpy(&f[26], ip.data(), 4);
            f[34] = 0; checksum(&f[14], 20, 10); checksum(&f[34], len - 20, 2);
            pings++; send(f);
        }
    }
};
