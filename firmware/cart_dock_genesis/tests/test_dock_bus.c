/*
 * Pin-level tests for the JES-DG64 slot: dg64_bus.c runs unchanged against a model of the parts around the slot
 * (AP2171 supply switch, level shifters, two 74AHCT574 address latches) with a cartridge in it.
 *
 *   1. Supply on:  strobes high, /VRES low, level shifters on, and only then 5 V
 *   2. Supply off: the same backwards; the strobes stay driven until the slot has discharged
 *   3. An overloaded slot is switched off again
 *   4. Every address reaches the slot, and the mapper registers are written at $A130xx
 */
#include "dg64_bus.h"
#include "dg64_hw.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct {
    bool     level[48];
    bool     out[48];
    uint32_t now_ms;
    bool     overload;
    bool     slot_live;         /* 5 V on, or not discharged yet */
    uint32_t off_ms;
    uint8_t  mid, hi;           /* what the two latches hold */
    uint32_t power_ons;
    uint32_t bad_strobes;       /* moments with a live slot and a control line that was not safe */
    uint32_t reads, writes;
    uint32_t last_addr;
    uint8_t  last_value;
} m;

static const uint32_t STROBES[] = {
    DG64_PIN_CE0_N, DG64_PIN_CAS0_N, DG64_PIN_CAS2_N, DG64_PIN_AS_N,
    DG64_PIN_LWR_N, DG64_PIN_UWR_N, DG64_PIN_TIME_N, DG64_PIN_ASEL_N
};

static bool driven(uint32_t pin, bool level) {
    return m.out[pin] && m.level[pin] == level && !m.level[DG64_PIN_CART_OE_N];
}

static bool strobes_idle(void) {
    for (uint32_t i = 0; i < sizeof(STROBES) / sizeof(STROBES[0]); i++) {
        if (!driven(STROBES[i], true)) return false;
    }
    return true;
}

static uint8_t low_byte(void) {
    uint8_t v = 0;
    for (uint32_t i = 0; i < 8u; i++) v |= (uint8_t)((m.level[DG64_PIN_A_BASE + i] ? 1u : 0u) << i);
    return v;
}

static uint32_t slot_addr(void) {
    return ((uint32_t)(m.hi & 0x7Fu) << 17) | ((uint32_t)m.mid << 9) | ((uint32_t)low_byte() << 1);
}

static uint16_t cart_word(uint32_t addr) { return (uint16_t)((addr >> 1) * 40503u + (addr >> 13)); }

void dg64_pin_put(uint32_t pin, bool high) {
    bool was = m.level[pin];
    m.level[pin] = high;
    if (pin == DG64_PIN_LCLK_M && high && !was) m.mid = low_byte();
    if (pin == DG64_PIN_LCLK_H && high && !was) m.hi  = low_byte();

    if (pin == DG64_PIN_CART_PWR_EN && high != was) {
        if (high) {
            assert(strobes_idle() && "5 V before the strobes were driven high");
            assert(driven(DG64_PIN_VRES_N, false) && "5 V without reset");
            m.power_ons++;
            m.slot_live = true;
        } else {
            m.off_ms = m.now_ms;
        }
    }
    /* While the slot is live, letting go of the control lines or of reset during a supply change is what costs saves */
    if (m.slot_live && pin == DG64_PIN_CART_OE_N && high) m.bad_strobes++;
    if (m.slot_live && !m.level[DG64_PIN_CART_PWR_EN]) {
        if (!strobes_idle() || !driven(DG64_PIN_VRES_N, false)) m.bad_strobes++;
    }
    /* Falling /LWR or /UWR with a cartridge select = a write */
    if ((pin == DG64_PIN_LWR_N || pin == DG64_PIN_UWR_N) && was && !high) {
        assert(m.level[DG64_PIN_DATA_DIR] && m.out[DG64_PIN_D_BASE]);
        m.writes++;
        m.last_addr = slot_addr() | (pin == DG64_PIN_LWR_N ? 1u : 0u);
        m.last_value = 0u;
        for (uint32_t i = 0; i < 8u; i++) {
            m.last_value |= (uint8_t)((m.level[DG64_PIN_D_BASE + i] ? 1u : 0u) << i);
        }
    }
}

bool dg64_pin_get(uint32_t pin) {
    if (pin == DG64_PIN_CART_FAULT_N) return !(m.overload && m.level[DG64_PIN_CART_PWR_EN]);
    if (pin >= DG64_PIN_D_BASE) {
        assert(!m.level[DG64_PIN_DATA_DIR] && !m.out[pin] && !m.level[DG64_PIN_CE0_N] && !m.level[DG64_PIN_AS_N]);
        if (pin == DG64_PIN_D_BASE) m.reads++;
        return ((cart_word(slot_addr()) >> (pin - DG64_PIN_D_BASE)) & 1u) != 0u;
    }
    return m.level[pin];
}

void dg64_pin_out(uint32_t pin, bool out) { m.out[pin] = out; }

void dg64_wait_ms(uint32_t ms) {
    m.now_ms += ms;
    if (m.slot_live && !m.level[DG64_PIN_CART_PWR_EN] && m.now_ms - m.off_ms >= DG64_DISCHARGE_MS) m.slot_live = false;
}

void dg64_wait_cycles(uint32_t cycles) { (void)cycles; }

static const dg64_hal_t *start(void) {
    memset(&m, 0, sizeof(m));
    dg64_bus_init_pins();
    assert(!m.level[DG64_PIN_CART_PWR_EN] && m.level[DG64_PIN_CART_OE_N]);
    return dg64_bus_hal();
}

int main(void) {
    const dg64_hal_t *h = start();
    dg64_reader_t r;
    m.level[DG64_PIN_CART_N] = false; /* a cartridge is in the slot */
    dg64_init(&r, h);
    assert(m.now_ms == 0u && m.power_ons == 0u); /* nothing to discharge at power-on */

    assert(dg64_power_up(&r) == 0);
    assert(m.power_ons == 1u && m.bad_strobes == 0u && m.level[DG64_PIN_VRES_N]);
    printf("  [PASS] Slot supply on: strobes high, /VRES low and level shifters on before the 5 V\n");

    /* 2: also with a read just done, and twice */
    (void)dg64_read_word(&r, 0x123456u);
    dg64_power_down(&r);
    assert(!m.level[DG64_PIN_CART_PWR_EN] && m.level[DG64_PIN_CART_OE_N] && !m.slot_live);
    assert(m.bad_strobes == 0u && !h->is_powered());
    uint32_t t = m.now_ms;
    dg64_power_down(&r);
    assert(m.now_ms == t);
    printf("  [PASS] Slot supply off: reset, 5 V off, strobes held high until the slot is discharged, then isolated\n");

    /* 3 */
    m.overload = true;
    assert(dg64_power_up(&r) == -2);
    assert(!m.level[DG64_PIN_CART_PWR_EN] && m.level[DG64_PIN_CART_OE_N] && m.bad_strobes == 0u && !r.session_open);
    m.overload = false;
    printf("  [PASS] Overloaded slot switched off again\n");

    /* 4 */
    assert(dg64_power_up(&r) == 0);
    for (uint32_t a = 0u; a < 0x400000u; a += 0x1FFEu) assert(dg64_read_word(&r, a & ~1u) == cart_word(a & ~1u));
    assert(m.writes == 0u);
    h->time_write_byte(0x78u, 0x01u);
    assert(m.writes == 1u && m.last_addr == 0xA130F1u && m.last_value == 0x01u && (m.hi & 0x80u) != 0u);
    h->time_write_byte(0x7Fu, 0x09u);
    assert(m.writes == 2u && m.last_addr == 0xA130FFu && m.last_value == 0x09u);
    dg64_power_down(&r);
    assert(m.bad_strobes == 0u);
    printf("  [PASS] All address lines reach the slot; mapper registers are written at $A130F1 and $A130FF\n");
    printf("ALL JES-DG64 SLOT PIN TESTS PASSED!\n");
    return 0;
}
