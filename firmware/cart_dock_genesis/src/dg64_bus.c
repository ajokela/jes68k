#include "dg64_bus.h"

static bool g_powered = false;

static void set_addr_low(uint8_t va8_1) {
    for (uint32_t i = 0; i < 8u; i++) {
        dg64_pin_put(DG64_PIN_A_BASE + i, ((va8_1 >> i) & 1u) != 0u);
    }
}

static void set_data_dir(bool out_to_cart) {
    /* SN74LVCH16T245 U_LS_D: DATA_DIR=1 (A->B write to cart), DATA_DIR=0 (B->A read from cart) */
    if (!out_to_cart) {
        for (uint32_t i = 0; i < 16u; i++) dg64_pin_out(DG64_PIN_D_BASE + i, false);
        dg64_pin_put(DG64_PIN_DATA_DIR, false);
    } else {
        dg64_pin_put(DG64_PIN_DATA_DIR, true);
        for (uint32_t i = 0; i < 16u; i++) dg64_pin_out(DG64_PIN_D_BASE + i, true);
    }
}

static uint16_t read_data16(void) {
    uint16_t v = 0;
    for (uint32_t i = 0; i < 16u; i++) {
        if (dg64_pin_get(DG64_PIN_D_BASE + i)) v |= (uint16_t)(1u << i);
    }
    return v;
}

static void write_data16(uint16_t v) {
    for (uint32_t i = 0; i < 16u; i++) {
        dg64_pin_put(DG64_PIN_D_BASE + i, ((v >> i) & 1u) != 0u);
    }
}

/* V4-M5: 45 cycles = 300 ns @ 150 MHz (bumped from 30 cycles = 200 ns) so 200 ns vintage
 * Genesis Mask ROMs & CMOS SRAMs + dual SN74LVC16T245 propagation delays settle with full margin! */
static void bus_delay(void) { dg64_wait_cycles(45u); }

static void bus_latch(uint32_t clock_pin, uint8_t value) {
    set_addr_low(value);
    dg64_wait_cycles(4u);
    dg64_pin_put(clock_pin, true);
    dg64_wait_cycles(4u);
    dg64_pin_put(clock_pin, false);
}

static void bus_latch_mid(uint8_t va16_9)    { bus_latch(DG64_PIN_LCLK_M, va16_9); }
static void bus_latch_hi(uint8_t va23_17_m3) { bus_latch(DG64_PIN_LCLK_H, va23_17_m3); }

static void bus_set_reset_n(bool high) {
    dg64_pin_put(DG64_PIN_VRES_N, high);
    dg64_pin_put(DG64_PIN_MRES_N, high);
}

/* No access to the cartridge: every strobe high, data bus not driven, cartridge in reset */
static void bus_idle_in_reset(void) {
    static const uint8_t strobes[] = {
        DG64_PIN_LWR_N, DG64_PIN_UWR_N, DG64_PIN_TIME_N, DG64_PIN_AS_N,
        DG64_PIN_CAS0_N, DG64_PIN_CAS2_N, DG64_PIN_CE0_N, DG64_PIN_ASEL_N
    };
    for (uint32_t i = 0; i < sizeof(strobes); i++) dg64_pin_put(strobes[i], true);
    set_data_dir(false);
    bus_set_reset_n(false);
    dg64_pin_put(DG64_PIN_VCLK, false);
}

static bool bus_is_fault(void) { return !dg64_pin_get(DG64_PIN_CART_FAULT_N); }

/*
 * Battery RAM on a cartridge only needs one low pulse on its write line while the supply rises or falls to lose a save.
 * So the level shifters drive all strobes high and /VRES low before the 5 V come, and until they are gone again.
 * The shifters' cartridge side is powered from +5V_CART: without 5 V it is high impedance, and it follows the 5 V up and down.
 */
static bool bus_power_set(bool enable) {
    if (enable && g_powered) return !bus_is_fault();
    bus_idle_in_reset();
    if (enable) {
        dg64_pin_put(DG64_PIN_LATCH_OE_N_3V, true); /* the address latches show their power-up state until they are cleared */
        dg64_pin_put(DG64_PIN_CART_OE_N, false);
        dg64_wait_cycles(45u);
        dg64_pin_put(DG64_PIN_CART_PWR_EN, true);
        g_powered = true;
        dg64_wait_ms(DG64_SOFT_START_MS);
    }
    if (g_powered) {
        bus_latch_mid(0x00u);
        bus_latch_hi(0x00u);
        set_addr_low(0x00u);
        if (enable && !bus_is_fault()) return true;
        dg64_pin_put(DG64_PIN_CART_PWR_EN, false);
        dg64_wait_ms(DG64_DISCHARGE_MS);
        g_powered = false;
    }
    dg64_pin_put(DG64_PIN_CART_PWR_EN, false);
    dg64_pin_put(DG64_PIN_LATCH_OE_N_3V, true);
    dg64_pin_put(DG64_PIN_CART_OE_N, true);
    return !enable;
}

static bool bus_is_powered(void)       { return g_powered; }
static bool bus_is_cart_inserted(void) { return !dg64_pin_get(DG64_PIN_CART_N); }

static void bus_oe_set(bool enable) {
    dg64_pin_put(DG64_PIN_CART_OE_N,     !enable);
    dg64_pin_put(DG64_PIN_LATCH_OE_N_3V, !enable);
}

static uint16_t bus_rom_read_word(uint8_t va8_1) {
    set_data_dir(false);
    set_addr_low(va8_1);
    dg64_pin_put(DG64_PIN_ASEL_N, false); /* Active-LOW for $000000-$7FFFFF ROM/SRAM space! */
    dg64_pin_put(DG64_PIN_CE0_N,  false);
    dg64_pin_put(DG64_PIN_CAS0_N, false);
    dg64_pin_put(DG64_PIN_AS_N,   false);
    bus_delay();
    uint16_t w = read_data16();
    dg64_pin_put(DG64_PIN_AS_N,   true);
    dg64_pin_put(DG64_PIN_CAS0_N, true);
    dg64_pin_put(DG64_PIN_CE0_N,  true);
    dg64_pin_put(DG64_PIN_ASEL_N, true);
    return w;
}

static void bus_time_write_byte(uint8_t reg_offset_va7_1, uint8_t val) {
    /* Registers $A130F1..$A130FF of the cartridge: /TIME is low for $A130xx */
    bus_latch_hi(dg64_addr_hi(DG64_TIME_BASE));
    bus_latch_mid(dg64_addr_mid(DG64_TIME_BASE));
    set_data_dir(true);
    set_addr_low(reg_offset_va7_1);
    write_data16((uint16_t)val);
    dg64_pin_put(DG64_PIN_AS_N,   false);
    dg64_pin_put(DG64_PIN_TIME_N, false);
    dg64_pin_put(DG64_PIN_LWR_N,  false);
    bus_delay();
    dg64_pin_put(DG64_PIN_LWR_N,  true);
    dg64_pin_put(DG64_PIN_TIME_N, true);
    dg64_pin_put(DG64_PIN_AS_N,   true);
    set_data_dir(false);
}

static uint8_t bus_sram_read_byte(uint8_t va8_1, bool odd_byte) {
    uint16_t w = bus_rom_read_word(va8_1);
    return odd_byte ? (uint8_t)(w & 0xFFu) : (uint8_t)(w >> 8);
}

static void bus_sram_write_byte(uint8_t va8_1, uint8_t val, bool odd_byte) {
    const uint32_t wr = odd_byte ? DG64_PIN_LWR_N : DG64_PIN_UWR_N;
    set_data_dir(true);
    set_addr_low(va8_1);
    write_data16(odd_byte ? (uint16_t)val : (uint16_t)((uint16_t)val << 8));
    dg64_pin_put(DG64_PIN_ASEL_N, false);
    dg64_pin_put(DG64_PIN_CE0_N,  false);
    dg64_pin_put(DG64_PIN_AS_N,   false);
    dg64_pin_put(wr, false);
    bus_delay();
    dg64_pin_put(wr, true);
    dg64_pin_put(DG64_PIN_AS_N,   true);
    dg64_pin_put(DG64_PIN_CE0_N,  true);
    dg64_pin_put(DG64_PIN_ASEL_N, true);
    set_data_dir(false);
}

static void bus_set_leds(bool act, bool err) {
    dg64_pin_put(DG64_PIN_LED_ACT, act);
    dg64_pin_put(DG64_PIN_LED_ERR, err);
}

static const dg64_hal_t g_hal = {
    .power_set        = bus_power_set,
    .is_powered       = bus_is_powered,
    .is_fault         = bus_is_fault,
    .is_cart_inserted = bus_is_cart_inserted,
    .bus_oe_set       = bus_oe_set,
    .set_reset_n      = bus_set_reset_n,
    .latch_mid        = bus_latch_mid,
    .latch_hi         = bus_latch_hi,
    .rom_read_word    = bus_rom_read_word,
    .time_write_byte  = bus_time_write_byte,
    .sram_read_byte   = bus_sram_read_byte,
    .sram_write_byte  = bus_sram_write_byte,
    .set_leds         = bus_set_leds,
};

const dg64_hal_t *dg64_bus_hal(void) { return &g_hal; }

void dg64_bus_init_pins(void) {
    static const uint8_t outs[] = {
        DG64_PIN_CART_PWR_EN, DG64_PIN_CART_OE_N, DG64_PIN_LATCH_OE_N_3V,
        DG64_PIN_CE0_N, DG64_PIN_CAS0_N, DG64_PIN_CAS2_N, DG64_PIN_AS_N, DG64_PIN_LWR_N, DG64_PIN_UWR_N,
        DG64_PIN_TIME_N, DG64_PIN_ASEL_N, DG64_PIN_VRES_N, DG64_PIN_MRES_N, DG64_PIN_VCLK,
        DG64_PIN_LCLK_M, DG64_PIN_LCLK_H, DG64_PIN_DATA_DIR, DG64_PIN_LED_ACT, DG64_PIN_LED_ERR
    };
    /* Levels first, then the direction, so no pin is low for a moment that must be high */
    g_powered = false;
    dg64_pin_put(DG64_PIN_CART_PWR_EN, false);
    bus_oe_set(false);
    bus_idle_in_reset();
    dg64_pin_put(DG64_PIN_LCLK_M, false);
    dg64_pin_put(DG64_PIN_LCLK_H, false);
    set_addr_low(0x00u);
    bus_set_leds(false, false);
    for (uint32_t i = 0; i < sizeof(outs); i++) dg64_pin_out(outs[i], true);
    for (uint32_t i = 0; i < 8u; i++) dg64_pin_out(DG64_PIN_A_BASE + i, true);
}
