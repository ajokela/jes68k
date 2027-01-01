#ifndef JES68K_HW_H
#define JES68K_HW_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Canonical RP2350B (U_RP) GPIO Pin Map for JES-68K Motherboard Rev 0.1.
 * Every #define below is cross-audited 1:1 against hardware/jes68k_rev01.kicad_pcb
 * by hardware/verify_all_ics.py.
 */

/* Fast QSPI IPC Bus to Lattice ECP5 Bank 8 + Hardware UART1 Console Bridge */
#define JES68K_PIN_IPC_CLK       0u
#define JES68K_PIN_IPC_CS_N      1u
#define JES68K_PIN_IPC_D0        2u
#define JES68K_PIN_IPC_D1        3u
#define JES68K_PIN_IPC_D2        4u
#define JES68K_PIN_IPC_D3        5u
#define JES68K_PIN_IPC_IRQ_N     6u
#define JES68K_PIN_FPGA_PROG_N   7u
#define JES68K_PIN_IPC_UART_TX   8u   /* RP2350B UART1_TX -> D_UART_OR (BAT54A) -> ECP5 IPC_UART_RX */
#define JES68K_PIN_IPC_UART_RX   9u   /* RP2350B UART1_RX <- ECP5 IPC_UART_TX */

/* Lattice ECP5 Dynamic Configuration & Hardware SPI1 Flash Bridge (GPIO12..15) */
#define JES68K_PIN_FPGA_INIT_N   10u
#define JES68K_PIN_FPGA_DONE     11u
#define JES68K_PIN_FPGA_FL_MISO  12u  /* RP2350B SPI1_RX  */
#define JES68K_PIN_FPGA_FL_CS_N  13u  /* RP2350B SPI1_CSn */
#define JES68K_PIN_FPGA_CCLK     14u  /* RP2350B SPI1_SCK */
#define JES68K_PIN_FPGA_FL_MOSI  15u  /* RP2350B SPI1_TX  */

/* Hardware I2C0 HDMI EDID / DDC / CEC / HPD (4.7K/10K scaled) */
#define JES68K_PIN_HDMI_SDA      16u
#define JES68K_PIN_HDMI_SCL      17u
#define JES68K_PIN_HDMI_CEC      18u
#define JES68K_PIN_HDMI_HPD      19u

/* USB Host Power Switch Control & Front Panel Buttons */
#define JES68K_PIN_USB_PWR_EN    20u
#define JES68K_PIN_USB_FLG_N     21u
#define JES68K_PIN_BTN_RST_N     22u
#define JES68K_PIN_BTN_MODE_N    23u

/* FE1.1s USB Hub Reset & Hardware UART0 Console Debug Header (J_UART) */
#define JES68K_PIN_HUB_RST_N     26u
#define JES68K_PIN_DBG_UART_TX   28u  /* RP2350B UART0_TX */
#define JES68K_PIN_DBG_UART_RX   29u  /* RP2350B UART0_RX */

/* PIO-USB Host Differential Pair to FE1.1s 4-Port Hub */
#define JES68K_PIN_PIO_USB_DP    30u
#define JES68K_PIN_PIO_USB_DM    31u

/* Unbrickable microSD Hardware SPI0 Fallback (active only while FPGA_PROG_N=0) */
#define JES68K_PIN_SD_MISO       32u
#define JES68K_PIN_SD_CS_N       33u
#define JES68K_PIN_SD_CLK        34u
#define JES68K_PIN_SD_MOSI       35u
#define JES68K_PIN_SD_CD_N       36u

/* Built-In Bluetooth 5.2 (Classic BR/EDR + BLE) + Wi-Fi 4: Raspberry Pi RM2 (CYW43439) */
#define JES68K_PIN_BT_WL_ON      37u  /* RM2 Pins 12+13 (WL_ON + BT_ON, 10K PD) */
#define JES68K_PIN_BT_WL_DIO     38u  /* RM2 Pin 5 DI direct, Pin 6 DO via 270R, Pin 10 nIRQ via 10K */
#define JES68K_PIN_BT_WL_CLK     39u  /* RM2 Pin 3 gSPI SCLK (PIO GPIOBASE=16) */
#define JES68K_PIN_BT_WL_CS_N    40u  /* RM2 Pin 9 gSPI CS */
#define JES68K_PIN_LED_BT        41u  /* Front-Panel Blue Bluetooth 5.2 Activity LED (Q_LED_BT -> +5V) */

/* USB-C J_PWR CC1/CC2 Source-Current Sensing (RP2350B ADC2/ADC3, 5.1K Rd to GND) */
#define JES68K_PIN_PWR_CC1       42u  /* ADC2: <0.7V=500mA PC debug, 0.7..1.3V=1.5A, >1.3V=3.0A */
#define JES68K_PIN_PWR_CC2       43u  /* ADC3: paired USB-C CC sense */

/* Battery-backed clock U_RTC (Micro Crystal RV-3028-C7) on I2C1. Not on I2C0: that bus leaves the board in the HDMI cable. */
#define JES68K_PIN_RTC_SDA       46u  /* I2C1 SDA, 10K to RTC_VDD */
#define JES68K_PIN_RTC_SCL       47u  /* I2C1 SCL, 10K to RTC_VDD */

typedef enum {
    JES68K_MODE_NETBSD_VIRT68K = 0,
    JES68K_MODE_MAC_SYSTEM7    = 1,
    JES68K_MODE_SEGA_GENESIS   = 2,
    JES68K_MODE_TI68K_CAS      = 3,
    JES68K_MODE_MVME147        = 4,
    JES68K_MODE_COUNT          = 5
} jes68k_mode_t;

typedef struct {
    void (*set_fpga_prog_n)(bool high);
    bool (*get_fpga_init_n)(void);
    bool (*get_fpga_done)(void);
    void (*sd_spi_claim)(bool claim);
    bool (*sd_card_present)(void);
    int  (*sd_read_bitstream)(jes68k_mode_t mode, uint8_t *buf, uint32_t max_len, uint32_t *out_len);
    int  (*flash_program_bitstream)(const uint8_t *buf, uint32_t len);
    /* Optional streaming loader for multi-MB ECP5-85F bitstreams (FAT32 -> W25Q128 in 4 KB chunks) */
    int  (*stream_sd_to_flash)(jes68k_mode_t mode, uint32_t *out_bytes, uint32_t *out_crc32);
    void (*set_usb_host_pwr)(bool en);
    bool (*get_usb_fault_n)(void);
    void (*set_hub_reset_n)(bool high);
    /* Optional millisecond sleep used while polling ECP5 INIT_N & DONE (~20-50 ms boot) */
    void (*delay_ms)(uint32_t ms);
    /* Optional SD SPI re-init callback invoked after claiming SPI0 (restores 12 MHz & clean card state) */
    int  (*sd_reinit)(void);
    uint32_t (*random32)(void);     /* from the RP2350's random number generator */
    /* Optional: registers of the clock chip U_RTC, one I2C transfer each. false = it does not answer. Used by jes68k_rtc.c */
    bool (*rtc_read)(uint8_t reg, uint8_t *data, uint32_t n);
    bool (*rtc_write)(uint8_t reg, const uint8_t *data, uint32_t n);
    /* Optional USB-C source-current check (returns true if >= 1.5A wall brick, false on 500mA PC port) */
    bool (*usb_source_allows_host_pwr)(void);
    /* Optional pre-flight SD mount & target bitstream file validator BEFORE pulling FPGA_PROG_N=0 */
    int  (*validate_sd_bitstream)(jes68k_mode_t mode);
    /* Optional Core 1 PIO-USB Host launcher invoked when USB host power is dynamically enabled */
    void (*start_usb_host_core)(void);
} jes68k_sys_hal_t;

typedef struct {
    jes68k_mode_t active_mode;
    bool         fpga_configured;
    bool         usb_power_enabled;
    bool         usb_fault_latched;
    bool         sd_bus_owned_by_rp;
    uint32_t     last_bitstream_crc32;
    bool         mode_unknown;      /* after power-on: the FPGA runs what its flash holds, and nobody has looked what that is */
    bool         fpga_used;         /* a system has run since the FPGA was configured, so its logic is not fresh any more */
    bool         menu_requested;    /* CLI command 'menu' */
    /* Optional: called right before the FPGA is taken down for another bitstream, when nothing can stop that any more */
    void       (*leaving)(void *ctx);
    void        *leaving_ctx;
} jes68k_sys_state_t;

uint32_t jes68k_crc32(const uint8_t *data, uint32_t len);
const char *jes68k_mode_name(jes68k_mode_t mode);
const char *jes68k_mode_sd_path(jes68k_mode_t mode);
void jes68k_sys_init(jes68k_sys_state_t *st, const jes68k_sys_hal_t *hal);
int  jes68k_sys_load_mode_from_sd(jes68k_sys_state_t *st, const jes68k_sys_hal_t *hal, jes68k_mode_t mode);
/* Configures the FPGA again from its flash: the clean start for the same system. 0 = OK, -6 = DONE stays low */
int  jes68k_sys_restart_fpga(jes68k_sys_state_t *st, const jes68k_sys_hal_t *hal);
/* True for the bitstreams that leave the microSD card alone while their CPU runs (Genesis, TI). There the CPU need not be held
 * to use the card, and must not be: holding it restarts the console. */
bool jes68k_sys_card_is_ours(const jes68k_sys_state_t *st);
void jes68k_sys_poll_usb_safety(jes68k_sys_state_t *st, const jes68k_sys_hal_t *hal);

#endif /* JES68K_HW_H */
