#ifndef DG64_HW_H
#define DG64_HW_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Canonical RP2350B (U4) GPIO Pin Map for JES-DG64 Sega Genesis 64-Pin USB-C Dock.
 * Every #define below is cross-audited 1:1 against
 * hardware/cart_dock_genesis/jes_dg64_cart_dock.kicad_pcb by hardware/verify_all_ics.py.
 */

/* Low Address Bus / Shared 8-Bit Latch Data Bus (MCU_A1..MCU_A8) */
#define DG64_PIN_A_BASE         0u   /* GPIO0..GPIO7 -> MCU_A1..MCU_A8 */

/* Primary Genesis Control Outputs (via U_LS_A Group 2) */
#define DG64_PIN_CE0_N          8u
#define DG64_PIN_CAS0_N         9u
#define DG64_PIN_AS_N           10u
#define DG64_PIN_LWR_N          11u
#define DG64_PIN_UWR_N          12u
#define DG64_PIN_TIME_N         13u
#define DG64_PIN_VRES_N         14u
#define DG64_PIN_ASEL_N         15u

/* Aux Controls + Upper Address Latch Clocks */
#define DG64_PIN_VCLK           16u
#define DG64_PIN_MRES_N         17u
#define DG64_PIN_CAS2_N         18u
#define DG64_PIN_LATCH_OE_N_3V  19u
#define DG64_PIN_CART_N         20u
#define DG64_PIN_DTACK_N        21u
#define DG64_PIN_LCLK_M         22u
#define DG64_PIN_LCLK_H         23u

/* Battery-Save Safe Bus & Power Controls */
#define DG64_PIN_DATA_DIR       24u
#define DG64_PIN_CART_OE_N      25u
#define DG64_PIN_CART_PWR_EN    26u
#define DG64_PIN_CART_FAULT_N   27u

/* UI Button & Status LEDs */
#define DG64_PIN_BTN_ACTION_N   28u
#define DG64_PIN_LED_ACT        29u
#define DG64_PIN_LED_ERR        30u

/* Full 16-Bit Bidirectional Genesis Data Bus (MCU_D0..MCU_D15) */
#define DG64_PIN_D_BASE         32u  /* GPIO32..GPIO47 -> MCU_D0..MCU_D15 */

/* A byte address goes to the slot in three parts: latch H (VA23..17 and /M3), latch M (VA16..9), GPIO0..7 (VA8..1) */
#define DG64_TIME_BASE          0xA13000u  /* mapper registers of the cartridge, $A130F1..$A130FF */

static inline uint8_t dg64_addr_low(uint32_t byte_addr) { return (uint8_t)((byte_addr >> 1) & 0xFFu); }
static inline uint8_t dg64_addr_mid(uint32_t byte_addr) { return (uint8_t)((byte_addr >> 9) & 0xFFu); }
static inline uint8_t dg64_addr_hi(uint32_t byte_addr) {
    return (uint8_t)(((byte_addr >> 17) & 0x7Fu) | 0x80u); /* /M3 = 1: Genesis mode */
}

typedef struct {
    bool     (*power_set)(bool enable); /* false when the slot could not be switched on (overload) */
    bool     (*is_powered)(void);
    bool     (*is_fault)(void);
    bool     (*is_cart_inserted)(void); /* True when /CART (B32) is pulled LOW */
    void     (*bus_oe_set)(bool enable);
    void     (*set_reset_n)(bool high);
    void     (*latch_mid)(uint8_t va16_9);
    void     (*latch_hi)(uint8_t va23_17_m3); /* bits 6:0 = VA23..17, bit 7 = /M3 */
    uint16_t (*rom_read_word)(uint8_t va8_1);
    void     (*time_write_byte)(uint8_t reg_offset_va7_1, uint8_t val);
    uint8_t  (*sram_read_byte)(uint8_t va8_1, bool odd_byte);
    void     (*sram_write_byte)(uint8_t va8_1, uint8_t val, bool odd_byte);
    void     (*set_leds)(bool act, bool err);
} dg64_hal_t;

typedef struct {
    char     console_id[17];   /* e.g. "SEGA GENESIS    " or "SEGA MEGA DRIVE " */
    char     domestic_name[49];
    uint32_t rom_start;
    uint32_t rom_end;
    uint32_t rom_size;
    uint16_t header_checksum;
    bool     has_sram;
    bool     sram_is_odd_bytes;
    bool     sram_is_even_bytes;
    uint32_t sram_start;
    uint32_t sram_end;
    uint32_t sram_size;
    bool     is_ssf2_mapper;   /* > 4 MB /TIME 512KB bankswitcher */
} dg64_cart_info_t;

typedef struct {
    const dg64_hal_t *hal;
    uint8_t           cached_mid;
    uint8_t           cached_hi;
    bool              latches_valid;
    bool              session_open;
} dg64_reader_t;

void     dg64_init(dg64_reader_t *r, const dg64_hal_t *hal);
int      dg64_power_up(dg64_reader_t *r);
void     dg64_power_down(dg64_reader_t *r);
uint16_t dg64_read_word(dg64_reader_t *r, uint32_t byte_addr);
int      dg64_probe_header(dg64_reader_t *r, dg64_cart_info_t *info);
int      dg64_read_rom_range(dg64_reader_t *r, const dg64_cart_info_t *info, uint32_t off, uint8_t *out, uint32_t len);
int      dg64_read_rom(dg64_reader_t *r, const dg64_cart_info_t *info, uint8_t *out, uint32_t max_len);
uint16_t dg64_compute_md_checksum(const uint8_t *rom, uint32_t rom_size);
/* Offsets and lengths of battery RAM count its bytes: on an odd-byte RAM offset 1 is cartridge address first + 2 */
int      dg64_read_sram_range(dg64_reader_t *r, const dg64_cart_info_t *info, uint32_t off, uint8_t *out, uint32_t len);
int      dg64_write_sram_range(dg64_reader_t *r, const dg64_cart_info_t *info, uint32_t off, const uint8_t *in, uint32_t len);
int      dg64_read_sram(dg64_reader_t *r, const dg64_cart_info_t *info, uint8_t *out, uint32_t max_len);
int      dg64_write_sram(dg64_reader_t *r, const dg64_cart_info_t *info, const uint8_t *in, uint32_t len);

#endif /* DG64_HW_H */
