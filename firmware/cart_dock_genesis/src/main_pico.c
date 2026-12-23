/*
 * JES-DG64 Rev 0.1 — Sega Genesis 64-Pin USB-C Cartridge Dock Pico SDK Main
 * Drives physical U4 (RP2350B QFN-80) on jes_dg64_cart_dock.kicad_pcb.
 * Every GPIO pin comes directly from dg64_hw.h (47/47 cross-audited against PCB).
 */
#include "dg64_hw.h"
#include "jecd_protocol.h"

#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "tusb.h"

#include <string.h>

static bool g_powered = false;

static void set_addr_low(uint8_t va8_1) {
    for (uint32_t i = 0; i < 8u; i++) {
        gpio_put(DG64_PIN_A_BASE + i, (va8_1 >> i) & 1u);
    }
}

static void set_data_dir(bool out_to_cart) {
    /* SN74LVCH16T245 U_LS_D: DATA_DIR=1 (A->B write to cart), DATA_DIR=0 (B->A read from cart) */
    if (!out_to_cart) {
        for (uint32_t i = 0; i < 16u; i++) {
            gpio_set_dir(DG64_PIN_D_BASE + i, GPIO_IN);
        }
        gpio_put(DG64_PIN_DATA_DIR, 0);
    } else {
        gpio_put(DG64_PIN_DATA_DIR, 1);
        for (uint32_t i = 0; i < 16u; i++) {
            gpio_set_dir(DG64_PIN_D_BASE + i, GPIO_OUT);
        }
    }
}

static uint16_t read_data16(void) {
    uint16_t v = 0;
    for (uint32_t i = 0; i < 16u; i++) {
        if (gpio_get(DG64_PIN_D_BASE + i)) v |= (uint16_t)(1u << i);
    }
    return v;
}

static void write_data16(uint16_t v) {
    for (uint32_t i = 0; i < 16u; i++) {
        gpio_put(DG64_PIN_D_BASE + i, (v >> i) & 1u);
    }
}

/* V4-M5: 45 cycles = 300 ns @ 150 MHz (bumped from 30 cycles = 200 ns) so 200 ns vintage
 * Genesis Mask ROMs & CMOS SRAMs + dual SN74LVC16T245 propagation delays settle with full margin! */
static inline void hw_delay_ns_250(void) {
    busy_wait_at_least_cycles(45);
}

static void hw_latch_mid(uint8_t va16_9) {
    set_addr_low(va16_9);
    busy_wait_at_least_cycles(4);
    gpio_put(DG64_PIN_LCLK_M, 1);
    busy_wait_at_least_cycles(4);
    gpio_put(DG64_PIN_LCLK_M, 0);
}

static void hw_latch_hi(uint8_t va23_17_m3) {
    set_addr_low(va23_17_m3);
    busy_wait_at_least_cycles(4);
    gpio_put(DG64_PIN_LCLK_H, 1);
    busy_wait_at_least_cycles(4);
    gpio_put(DG64_PIN_LCLK_H, 0);
}

static bool hw_power_set(bool enable) {
    if (!enable) {
        /* V4-H8: Isolate level shifters & latch /OE first, park all strobes & float D[15:0],
         * then actively CLOCK 0x00 into U_LATCH_M and U_LATCH_H while +5V_CART is still live
         * BEFORE cutting +5V_CART — ensuring zero residual Q=1 states or back-power glitches
         * during capacitor supply decay across battery-backed SRAM cartridges! */
        gpio_put(DG64_PIN_CART_OE_N, 1);
        gpio_put(DG64_PIN_LATCH_OE_N_3V, 1);
        set_data_dir(false);
        gpio_put(DG64_PIN_AS_N,   1);
        gpio_put(DG64_PIN_CAS0_N, 1);
        gpio_put(DG64_PIN_CAS2_N, 1);
        gpio_put(DG64_PIN_CE0_N,  1);
        gpio_put(DG64_PIN_LWR_N,  1);
        gpio_put(DG64_PIN_UWR_N,  1);
        gpio_put(DG64_PIN_TIME_N, 1);
        gpio_put(DG64_PIN_ASEL_N, 1);
        gpio_put(DG64_PIN_VRES_N, 0);
        gpio_put(DG64_PIN_MRES_N, 0);
        gpio_put(DG64_PIN_VCLK,   0);
        hw_latch_mid(0x00u);
        hw_latch_hi(0x00u);
        set_addr_low(0x00u);
        gpio_put(DG64_PIN_LCLK_M, 0);
        gpio_put(DG64_PIN_LCLK_H, 0);
        gpio_put(DG64_PIN_CART_PWR_EN, 0);
        g_powered = false;
        return true;
    }
    gpio_put(DG64_PIN_CART_PWR_EN, 1);
    sleep_ms(15); /* Soft-start AP2171 + bulk cap stabilization */
    if (!gpio_get(DG64_PIN_CART_FAULT_N)) {
        hw_latch_mid(0x00u);
        hw_latch_hi(0x00u);
        set_addr_low(0x00u);
        gpio_put(DG64_PIN_CART_PWR_EN, 0);
        g_powered = false;
        return false;
    }
    g_powered = true;
    return true;
}

static bool hw_is_powered(void)       { return g_powered; }
static bool hw_is_fault(void)         { return !gpio_get(DG64_PIN_CART_FAULT_N); }
static bool hw_is_cart_inserted(void) { return !gpio_get(DG64_PIN_CART_N); }

static void hw_bus_oe_set(bool enable) {
    gpio_put(DG64_PIN_CART_OE_N,     enable ? 0 : 1);
    gpio_put(DG64_PIN_LATCH_OE_N_3V, enable ? 0 : 1);
}

static void hw_set_reset_n(bool high) {
    gpio_put(DG64_PIN_VRES_N, high ? 1 : 0);
    gpio_put(DG64_PIN_MRES_N, high ? 1 : 0);
}

static uint16_t hw_rom_read_word(uint8_t va8_1) {
    set_data_dir(false);
    set_addr_low(va8_1);
    gpio_put(DG64_PIN_ASEL_N, 0); /* Active-LOW for $000000-$7FFFFF ROM/SRAM space! */
    gpio_put(DG64_PIN_CE0_N,  0);
    gpio_put(DG64_PIN_CAS0_N, 0);
    gpio_put(DG64_PIN_AS_N,   0);
    hw_delay_ns_250(); /* 45 cycles = 300 ns @ 150 MHz for 200ns vintage Mask ROMs + level shifters */
    uint16_t w = read_data16();
    gpio_put(DG64_PIN_AS_N,   1);
    gpio_put(DG64_PIN_CAS0_N, 1);
    gpio_put(DG64_PIN_CE0_N,  1);
    gpio_put(DG64_PIN_ASEL_N, 1);
    return w;
}

static void hw_time_write_byte(uint8_t reg_offset_va7_1, uint8_t val) {
    /* Latch $A130xx upper address (VA[23:17]=0x50 + /M3=1 -> 0xD0; VA[16:9]=0x18) */
    hw_latch_hi(0xD0u);
    hw_latch_mid(0x18u);
    set_data_dir(true);
    set_addr_low(reg_offset_va7_1);
    write_data16((uint16_t)val);
    gpio_put(DG64_PIN_AS_N,   0);
    gpio_put(DG64_PIN_TIME_N, 0);
    gpio_put(DG64_PIN_LWR_N,  0);
    hw_delay_ns_250();
    gpio_put(DG64_PIN_LWR_N,  1);
    gpio_put(DG64_PIN_TIME_N, 1);
    gpio_put(DG64_PIN_AS_N,   1);
    set_data_dir(false);
}

static uint8_t hw_sram_read_byte(uint8_t va8_1, bool odd_byte) {
    uint16_t w = hw_rom_read_word(va8_1);
    return odd_byte ? (uint8_t)(w & 0xFFu) : (uint8_t)(w >> 8);
}

static void hw_sram_write_byte(uint8_t va8_1, uint8_t val, bool odd_byte) {
    set_data_dir(true);
    set_addr_low(va8_1);
    write_data16(odd_byte ? (uint16_t)val : (uint16_t)((uint16_t)val << 8));
    gpio_put(DG64_PIN_ASEL_N, 0);
    gpio_put(DG64_PIN_CE0_N,  0);
    gpio_put(DG64_PIN_AS_N,   0);
    gpio_put(odd_byte ? DG64_PIN_LWR_N : DG64_PIN_UWR_N, 0);
    hw_delay_ns_250();
    gpio_put(odd_byte ? DG64_PIN_LWR_N : DG64_PIN_UWR_N, 1);
    gpio_put(DG64_PIN_AS_N,   1);
    gpio_put(DG64_PIN_CE0_N,  1);
    gpio_put(DG64_PIN_ASEL_N, 1);
    set_data_dir(false);
}

static void hw_set_leds(bool act, bool err) {
    gpio_put(DG64_PIN_LED_ACT, act ? 1 : 0);
    gpio_put(DG64_PIN_LED_ERR, err ? 1 : 0);
}

static const dg64_hal_t g_hal = {
    .power_set        = hw_power_set,
    .is_powered       = hw_is_powered,
    .is_fault         = hw_is_fault,
    .is_cart_inserted = hw_is_cart_inserted,
    .bus_oe_set       = hw_bus_oe_set,
    .set_reset_n      = hw_set_reset_n,
    .latch_mid        = hw_latch_mid,
    .latch_hi         = hw_latch_hi,
    .rom_read_word    = hw_rom_read_word,
    .time_write_byte  = hw_time_write_byte,
    .sram_read_byte   = hw_sram_read_byte,
    .sram_write_byte  = hw_sram_write_byte,
    .set_leds         = hw_set_leds,
};

static void send_jecd_resp(uint8_t cmd, uint8_t status, const uint8_t *payload, uint16_t plen) {
    uint8_t frame[JECD_HEADER_LEN + JECD_MAX_PAYLOAD + 2u];
    if (plen > JECD_MAX_PAYLOAD) return;
    int flen = jecd_encode_frame(cmd, status, payload, plen, frame, (uint32_t)sizeof(frame));
    if (flen > 0 && tud_cdc_connected()) {
        tud_cdc_write(frame, (uint32_t)flen);
        tud_cdc_write_flush();
    }
}

int main(void) {
    tud_init(0);

    /* Battery-safe default pin state: power OFF, bus Hi-Z, all active-low strobes HIGH */
    for (uint32_t i = 0; i < 8u; i++) {
        gpio_init(DG64_PIN_A_BASE + i); gpio_set_dir(DG64_PIN_A_BASE + i, GPIO_OUT); gpio_put(DG64_PIN_A_BASE + i, 0);
    }
    for (uint32_t i = 0; i < 16u; i++) {
        gpio_init(DG64_PIN_D_BASE + i); gpio_set_dir(DG64_PIN_D_BASE + i, GPIO_IN);
    }
    const uint32_t hi_outs[] = {
        DG64_PIN_CE0_N, DG64_PIN_CAS0_N, DG64_PIN_AS_N, DG64_PIN_LWR_N, DG64_PIN_UWR_N,
        DG64_PIN_TIME_N, DG64_PIN_VRES_N, DG64_PIN_ASEL_N, DG64_PIN_MRES_N, DG64_PIN_CAS2_N,
        DG64_PIN_LATCH_OE_N_3V, DG64_PIN_CART_OE_N
    };
    for (size_t i = 0; i < sizeof(hi_outs) / sizeof(hi_outs[0]); i++) {
        gpio_init(hi_outs[i]); gpio_set_dir(hi_outs[i], GPIO_OUT); gpio_put(hi_outs[i], 1);
    }
    const uint32_t lo_outs[] = {
        DG64_PIN_VCLK, DG64_PIN_LCLK_M, DG64_PIN_LCLK_H, DG64_PIN_DATA_DIR,
        DG64_PIN_CART_PWR_EN, DG64_PIN_LED_ACT, DG64_PIN_LED_ERR
    };
    for (size_t i = 0; i < sizeof(lo_outs) / sizeof(lo_outs[0]); i++) {
        gpio_init(lo_outs[i]); gpio_set_dir(lo_outs[i], GPIO_OUT); gpio_put(lo_outs[i], 0);
    }
    gpio_init(DG64_PIN_CART_N);       gpio_set_dir(DG64_PIN_CART_N,       GPIO_IN); gpio_pull_up(DG64_PIN_CART_N);
    gpio_init(DG64_PIN_DTACK_N);      gpio_set_dir(DG64_PIN_DTACK_N,      GPIO_IN); gpio_pull_up(DG64_PIN_DTACK_N);
    gpio_init(DG64_PIN_CART_FAULT_N); gpio_set_dir(DG64_PIN_CART_FAULT_N, GPIO_IN); gpio_pull_up(DG64_PIN_CART_FAULT_N);
    gpio_init(DG64_PIN_BTN_ACTION_N); gpio_set_dir(DG64_PIN_BTN_ACTION_N, GPIO_IN); gpio_pull_up(DG64_PIN_BTN_ACTION_N);

    dg64_reader_t    reader;
    dg64_cart_info_t active_cart;
    bool             have_cart_info = false;
    dg64_init(&reader, &g_hal);
    memset(&active_cart, 0, sizeof(active_cart));

    uint8_t  rx_buf[JECD_HEADER_LEN + JECD_MAX_PAYLOAD + 2u];
    uint32_t rx_len = 0u;
    while (true) {
        tud_task();
        while (tud_cdc_available() && rx_len < sizeof(rx_buf)) {
            rx_buf[rx_len++] = (uint8_t)tud_cdc_read_char();

            /* Resync leading noise bytes until we align on "JECD" magic */
            while (rx_len >= 1u && rx_buf[0] != JECD_MAGIC_0) {
                memmove(rx_buf, rx_buf + 1, --rx_len);
            }
            if (rx_len >= 4u &&
                (rx_buf[1] != JECD_MAGIC_1 || rx_buf[2] != JECD_MAGIC_2 || rx_buf[3] != JECD_MAGIC_3)) {
                memmove(rx_buf, rx_buf + 1, --rx_len);
                continue;
            }
            if (rx_len < (JECD_HEADER_LEN + 2u)) continue;

            uint16_t exp_plen = (uint16_t)((uint16_t)rx_buf[6] | ((uint16_t)rx_buf[7] << 8));
            if (exp_plen > JECD_MAX_PAYLOAD) {
                rx_len = 0u;
                continue;
            }
            uint32_t exp_total = JECD_HEADER_LEN + (uint32_t)exp_plen + 2u;
            if (rx_len < exp_total) continue;

            uint8_t cmd = 0u, status = 0u;
            const uint8_t *payload = NULL;
            uint16_t plen = 0u;
            /* jecd_decode_frame returns total frame length (> 0) on valid CRC, < 0 on error */
            int flen = jecd_decode_frame(rx_buf, exp_total, &cmd, &status, &payload, &plen);
            if (flen > 0) {
                (void)status;
                if (cmd == JECD_CMD_PING) {
                    const uint8_t pong[5] = { JECD_DOCK_GENESIS_64, 'D', 'G', '6', '4' };
                    send_jecd_resp(JECD_CMD_PING, 0u, pong, 5u);
                } else if (cmd == JECD_CMD_POWER_OFF) {
                    dg64_power_down(&reader);
                    have_cart_info = false;
                    send_jecd_resp(JECD_CMD_POWER_OFF, 0u, NULL, 0u);
                } else if (cmd == JECD_CMD_PROBE_CART) {
                    if (dg64_power_up(&reader) == 0 && dg64_probe_header(&reader, &active_cart) == 0) {
                        have_cart_info = true;
                        uint8_t out[64];
                        memset(out, 0, sizeof(out));
                        memcpy(out, active_cart.domestic_name, 48u);
                        out[48] = (uint8_t)(active_cart.rom_size >> 24);
                        out[49] = (uint8_t)(active_cart.rom_size >> 16);
                        out[50] = (uint8_t)(active_cart.rom_size >> 8);
                        out[51] = (uint8_t)(active_cart.rom_size);
                        send_jecd_resp(JECD_CMD_PROBE_CART, 0u, out, 52u);
                    } else {
                        have_cart_info = false;
                        send_jecd_resp(JECD_CMD_PROBE_CART, 1u, NULL, 0u);
                    }
                } else if (cmd == JECD_CMD_READ_ROM && plen == 6u) {
                    /* Payload: LE32 byte_addr + LE16 chunk_len (<= 1024, even); handles SSF2 >4MB banking */
                    uint32_t addr = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) |
                                    ((uint32_t)payload[2] << 16) | ((uint32_t)payload[3] << 24);
                    uint16_t clen = (uint16_t)((uint16_t)payload[4] | ((uint16_t)payload[5] << 8));
                    if (clen <= JECD_MAX_PAYLOAD && (clen & 1u) == 0u && reader.session_open) {
                        uint8_t chunk[JECD_MAX_PAYLOAD];
                        int cur_ssf2_bank = -1;
                        for (uint16_t i = 0; i < clen; i += 2u) {
                            uint32_t a = addr + i;
                            if (have_cart_info && active_cart.is_ssf2_mapper && a >= 0x380000u) {
                                int bank = (int)(a >> 19); /* 512 KB SSF2 bank into slot 7 ($380000-$3FFFFF) */
                                if (bank != cur_ssf2_bank) {
                                    g_hal.time_write_byte(0x7Fu, (uint8_t)bank);
                                    reader.latches_valid = false;
                                    cur_ssf2_bank = bank;
                                }
                                a = 0x380000u | (a & 0x7FFFFu);
                            }
                            uint16_t w = dg64_read_word(&reader, a);
                            chunk[i]     = (uint8_t)(w >> 8);
                            chunk[i + 1] = (uint8_t)(w & 0xFFu);
                        }
                        send_jecd_resp(JECD_CMD_READ_ROM, 0u, chunk, clen);
                    } else {
                        send_jecd_resp(JECD_CMD_READ_ROM, 2u, NULL, 0u);
                    }
                } else if (cmd == JECD_CMD_READ_SRAM && (plen == 0u || plen == 6u)) {
                    /* Supports chunked (LE32 off, LE16 clen) for 8KB/32KB SRAM, or plen==0 for <=1KB */
                    uint32_t off  = 0u;
                    uint16_t clen = (uint16_t)active_cart.sram_size;
                    if (plen == 6u) {
                        off  = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) |
                               ((uint32_t)payload[2] << 16) | ((uint32_t)payload[3] << 24);
                        clen = (uint16_t)((uint16_t)payload[4] | ((uint16_t)payload[5] << 8));
                    }
                    if (reader.session_open && have_cart_info && active_cart.has_sram &&
                        clen <= JECD_MAX_PAYLOAD && off + clen <= active_cart.sram_size) {
                        uint8_t sbuf[JECD_MAX_PAYLOAD];
                        g_hal.time_write_byte(0x78u, 0x01u); /* Enable SRAM via $A130F1 */
                        reader.latches_valid = false;
                        uint32_t stride = (active_cart.sram_is_odd_bytes || active_cart.sram_is_even_bytes) ? 2u : 1u;
                        for (uint16_t i = 0; i < clen; i++) {
                            uint32_t a = active_cart.sram_start + (off + i) * stride;
                            uint8_t mid = (uint8_t)((a >> 9) & 0xFFu);
                            uint8_t hi  = (uint8_t)(((a >> 17) & 0x7Fu) | 0x80u);
                            if (!reader.latches_valid || reader.cached_mid != mid) { g_hal.latch_mid(mid); reader.cached_mid = mid; }
                            if (!reader.latches_valid || reader.cached_hi  != hi)  { g_hal.latch_hi(hi);   reader.cached_hi  = hi;  }
                            reader.latches_valid = true;
                            bool odd = active_cart.sram_is_odd_bytes || ((a & 1u) != 0u);
                            sbuf[i] = g_hal.sram_read_byte((uint8_t)((a >> 1) & 0xFFu), odd);
                        }
                        g_hal.time_write_byte(0x78u, 0x00u); /* Re-lock SRAM */
                        reader.latches_valid = false;
                        send_jecd_resp(JECD_CMD_READ_SRAM, 0u, sbuf, clen);
                    } else {
                        send_jecd_resp(JECD_CMD_READ_SRAM, 2u, NULL, 0u);
                    }
                } else if (cmd == JECD_CMD_WRITE_SRAM && plen > 4u) {
                    /* Payload: LE32 off + data bytes (supports 8KB/32KB chunked SRAM writes) */
                    uint32_t off  = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) |
                                    ((uint32_t)payload[2] << 16) | ((uint32_t)payload[3] << 24);
                    uint16_t clen = (uint16_t)(plen - 4u);
                    if (reader.session_open && have_cart_info && active_cart.has_sram &&
                        off + clen <= active_cart.sram_size) {
                        g_hal.time_write_byte(0x78u, 0x01u); /* Unlock SRAM write */
                        reader.latches_valid = false;
                        uint32_t stride = (active_cart.sram_is_odd_bytes || active_cart.sram_is_even_bytes) ? 2u : 1u;
                        for (uint16_t i = 0; i < clen; i++) {
                            uint32_t a = active_cart.sram_start + (off + i) * stride;
                            uint8_t mid = (uint8_t)((a >> 9) & 0xFFu);
                            uint8_t hi  = (uint8_t)(((a >> 17) & 0x7Fu) | 0x80u);
                            if (!reader.latches_valid || reader.cached_mid != mid) { g_hal.latch_mid(mid); reader.cached_mid = mid; }
                            if (!reader.latches_valid || reader.cached_hi  != hi)  { g_hal.latch_hi(hi);   reader.cached_hi  = hi;  }
                            reader.latches_valid = true;
                            bool odd = active_cart.sram_is_odd_bytes || ((a & 1u) != 0u);
                            g_hal.sram_write_byte((uint8_t)((a >> 1) & 0xFFu), payload[4u + i], odd);
                        }
                        g_hal.time_write_byte(0x78u, 0x00u); /* Re-lock SRAM */
                        reader.latches_valid = false;
                        send_jecd_resp(JECD_CMD_WRITE_SRAM, 0u, NULL, 0u);
                    } else {
                        send_jecd_resp(JECD_CMD_WRITE_SRAM, 2u, NULL, 0u);
                    }
                }
            }
            if (rx_len > exp_total) {
                memmove(rx_buf, rx_buf + exp_total, rx_len - exp_total);
                rx_len -= exp_total;
            } else {
                rx_len = 0u;
            }
        }
    }
    return 0;
}
