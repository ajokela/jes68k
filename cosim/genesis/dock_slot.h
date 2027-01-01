// The JES-DG64 dock with a cartridge in it, for board_genesis.h. The dock's own firmware runs unchanged: slot pins
// (dg64_bus.c), cartridge reader (genesis_reader.c), commands (dg64_dock.c). Modelled here are only the parts around the
// slot: supply switch, level shifters, the two address latches, a cartridge with battery RAM, and the USB cable.
extern "C" {
#include "../../firmware/cart_dock_genesis/include/dg64_bus.h"
#include "../../firmware/cart_dock_genesis/include/dg64_dock.h"
#include "jes68k_dock.h"
}

static struct DockSlot {
    std::vector<uint8_t> rom;
    uint8_t  ram[0x400];
    bool     level[48], out[48];
    uint8_t  mid, hi;
    bool     ram_on;
    uint32_t power_ons, rom_reads, ram_writes, bad;     // bad: accesses that could not work on the real slot
    uint32_t now_ms;
    std::vector<uint8_t> to_console;
    size_t   taken;
    dg64_dock_t dock;

    uint8_t  low() const { uint8_t v = 0; for (int i = 0; i < 8; i++) v |= (uint8_t)(level[DG64_PIN_A_BASE + i] << i); return v; }
    uint32_t addr() const { return (uint32_t)(hi & 0x7Fu) << 17 | (uint32_t)mid << 9 | (uint32_t)low() << 1; }
    bool     connected() const { return level[DG64_PIN_CART_PWR_EN] && !level[DG64_PIN_CART_OE_N] && !level[DG64_PIN_LATCH_OE_N_3V] && level[DG64_PIN_VRES_N]; }
    uint16_t word() const {
        uint32_t a = addr();
        if (ram_on && a >= 0x200000u && a < 0x200400u) return (uint16_t)(0xFF00u | ram[(a & 0x3FFu) | 1u]);
        return a + 1u < rom.size() ? (uint16_t)(rom[a] << 8 | rom[a + 1u]) : 0xFFFFu;
    }
    void insert(const std::vector<uint8_t> &game) { rom = game; ram_on = false; level[DG64_PIN_CART_N] = false; }
    void pull()                                   { rom.clear(); level[DG64_PIN_CART_N] = true; }
} g_slot;

extern "C" {
void dg64_pin_out(uint32_t pin, bool out) { g_slot.out[pin] = out; }
void dg64_wait_ms(uint32_t ms) { g_slot.now_ms += ms; }
void dg64_wait_cycles(uint32_t) {}
void dg64_pin_put(uint32_t pin, bool high) {
    const bool was = g_slot.level[pin];
    g_slot.level[pin] = high;
    if (high && !was) {
        if (pin == DG64_PIN_LCLK_M) g_slot.mid = g_slot.low();
        if (pin == DG64_PIN_LCLK_H) g_slot.hi  = g_slot.low();
        if (pin == DG64_PIN_CART_PWR_EN) g_slot.power_ons++;
    }
    if (pin == DG64_PIN_CART_PWR_EN && !high) g_slot.ram_on = false;
    if (!high && was && (pin == DG64_PIN_LWR_N || pin == DG64_PIN_UWR_N) && g_slot.level[DG64_PIN_CART_PWR_EN]) {
        if (!g_slot.connected() || !g_slot.level[DG64_PIN_DATA_DIR]) g_slot.bad++;
        else if (!g_slot.level[DG64_PIN_TIME_N]) { if ((g_slot.addr() & 0xFFFFFEu) == 0xA130F0u) g_slot.ram_on = g_slot.level[DG64_PIN_D_BASE]; }
        else g_slot.ram_writes++;
    }
}
bool dg64_pin_get(uint32_t pin) {
    if (pin == DG64_PIN_CART_FAULT_N) return true;
    if (pin < DG64_PIN_D_BASE) return g_slot.level[pin];
    if (pin == DG64_PIN_D_BASE) g_slot.rom_reads++;
    if (!g_slot.connected() || g_slot.level[DG64_PIN_DATA_DIR] || g_slot.out[pin] || g_slot.level[DG64_PIN_CE0_N] || g_slot.level[DG64_PIN_AS_N]) { g_slot.bad++; return true; }
    return g_slot.word() >> (pin - DG64_PIN_D_BASE) & 1u;
}
}

static void dock_plug_in() {
    dg64_bus_init_pins();
    g_slot.level[DG64_PIN_CART_N] = true;
    dg64_dock_init(&g_slot.dock, dg64_bus_hal(), [](void *, const uint8_t *f, uint32_t n) { g_slot.to_console.insert(g_slot.to_console.end(), f, f + n); }, nullptr);
}
static const jes68k_dock_io_t DOCK_CABLE = {
    [](void *, const uint8_t *d, uint32_t n) { dg64_dock_receive(&g_slot.dock, d, n, g_slot.now_ms); dg64_dock_poll(&g_slot.dock, g_slot.now_ms, false, true); return true; },
    [](void *, uint8_t *buf, uint32_t max, uint32_t timeout_ms) {
        uint32_t n = std::min<uint32_t>(max, (uint32_t)(g_slot.to_console.size() - g_slot.taken));
        if (n == 0u) { g_slot.now_ms += timeout_ms; dg64_dock_poll(&g_slot.dock, g_slot.now_ms, false, true); return 0; }
        std::memcpy(buf, &g_slot.to_console[g_slot.taken], n); g_slot.taken += n;
        if (g_slot.taken == g_slot.to_console.size()) { g_slot.to_console.clear(); g_slot.taken = 0; }
        return (int)n;
    },
    nullptr
};
