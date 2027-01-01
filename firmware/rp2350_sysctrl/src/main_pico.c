/*
 * JES-68K Rev 0.1 — RP2350B System Controller Pico SDK Hardware Main
 * Drives physical U_RP (RP2350B QFN-80) on hardware/jes68k_rev01.kicad_pcb.
 * Every GPIO pin comes directly from jes68k_hw.h (cross-audited 1:1 against PCB).
 *
 * Capabilities:
 *   - Unbrickable SPI0 microSD (CMD0/8/55/ACMD41/58/17) + zero-malloc FAT32 reader
 *   - 4 KB streaming W25Q128JVSIQ erase/program/readback-verify for multi-MB ECP5 bitstreams
 *   - Dual USB-C CDC on J_PWR:
 *       CDC 0 = NetBSD/virt68k Goldfish TTY console (115200 8N1 bridged to ECP5)
 *       CDC 1 = JES-68K System Controller CLI (status, mode switching, USB power)
 *   - USB HID Boot Keyboard -> VT100/ANSI forwarding into Goldfish TTY RX
 *   - Boot menu from any running system: Ctrl+Alt+Home, gamepad Home, SW_MODE, CLI 'menu'
 *   - JES-DG64 cartridge dock on the USB host ports (CDC): cartridge -> SDRAM -> Genesis bitstream
 *   - Real-time AP2171 USB overcurrent fault latch & FE1.1s hub supervision
 */
#include "jes68k_hw.h"
#include "jes68k_bootmenu.h"
#include "jes68k_bt.h"
#include "jes68k_cli.h"
#include "jes68k_dock.h"
#include "jes68k_fat32.h"
#include "jes68k_hid_kbd.h"
#include "jes68k_hotkey.h"
#include "jes68k_sdspi.h"
#include "jes68k_menu.h"
#include "jes68k_rtc.h"
#include "jes68k_w25q.h"

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/rand.h"
#include "pico/util/queue.h"
#include "hardware/adc.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "hardware/spi.h"
#include "hardware/uart.h"
#include "pio_usb.h"
#include "tusb.h"

#include <stdio.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * 1. microSD card on hardware SPI0 (only while the FPGA leaves the card alone); the protocol is in jes68k_sdspi.c
 * ------------------------------------------------------------------------- */
static void service_inputs(void);

static uint8_t rp_sd_xfer(void *ctx, uint8_t b) {
    (void)ctx;
    uint8_t rx = 0xFFu;
    spi_write_read_blocking(spi0, &b, &rx, 1u);
    return rx;
}
static void     rp_sd_select(void *ctx, bool on) { (void)ctx; gpio_put(JES68K_PIN_SD_CS_N, on ? 0 : 1); }
static void     rp_sd_fast(void *ctx)            { (void)ctx; spi_set_baudrate(spi0, 12 * 1000 * 1000); }
static uint32_t rp_sd_ms(void *ctx)              { (void)ctx; return to_ms_since_boot(get_absolute_time()); }
static void     rp_sd_serve(void *ctx)           { (void)ctx; service_inputs(); }

/* serve: keyboard and gamepads stay alive while the card is slow, for the menu and for saves beside a running game */
static jes68k_sd_t rp_sd(bool serve) {
    return (jes68k_sd_t){
        .xfer = rp_sd_xfer, .select = rp_sd_select, .fast = rp_sd_fast, .now_ms = rp_sd_ms, .idle = serve ? rp_sd_serve : NULL
    };
}

/* -------------------------------------------------------------------------
 * 2. Hardware SPI1 Winbond W25Q128JVSIQ Flash HAL
 * ------------------------------------------------------------------------- */
static void rp_w25q_cs(void *ctx, bool active) {
    (void)ctx;
    gpio_put(JES68K_PIN_FPGA_FL_CS_N, active ? 0 : 1);
}

static void rp_w25q_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) {
    (void)ctx;
    if (tx && rx)      spi_write_read_blocking(spi1, tx, rx, len);
    else if (tx)       spi_write_blocking(spi1, tx, len);
    else if (rx)       spi_read_blocking(spi1, 0xFFu, rx, len);
}

typedef struct {
    const jes68k_fat32_t *fs;
    jes68k_fat32_file_t  *file;
} fat32_stream_ctx_t;

static int32_t fat32_stream_cb(void *ctx, uint8_t *buf, uint32_t max_len) {
    fat32_stream_ctx_t *sc = (fat32_stream_ctx_t *)ctx;
    return jes68k_fat32_read(sc->fs, sc->file, buf, max_len);
}

static int hw_stream_sd_to_flash(jes68k_mode_t mode, uint32_t *out_bytes, uint32_t *out_crc32) {
    jes68k_sd_t sd = rp_sd(false);
    if (jes68k_sd_start(&sd) != 0) return -11;

    jes68k_fat32_t fs;
    if (jes68k_fat32_mount(&fs, jes68k_sd_read, &sd) != 0) return -12;

    jes68k_fat32_file_t file;
    if (jes68k_fat32_open(&fs, jes68k_mode_sd_path(mode), &file) != 0) return -13;

    /* Claim SPI1 for W25Q128JVSIQ (ECP5 FPGA_PROG_N is guaranteed LOW here!) */
    spi_init(spi1, 16 * 1000 * 1000);
    gpio_set_function(JES68K_PIN_FPGA_CCLK,    GPIO_FUNC_SPI);
    gpio_set_function(JES68K_PIN_FPGA_FL_MOSI, GPIO_FUNC_SPI);
    gpio_set_function(JES68K_PIN_FPGA_FL_MISO, GPIO_FUNC_SPI);
    gpio_init(JES68K_PIN_FPGA_FL_CS_N);
    gpio_set_dir(JES68K_PIN_FPGA_FL_CS_N, GPIO_OUT);
    gpio_put(JES68K_PIN_FPGA_FL_CS_N, 1);

    const jes68k_w25q_hal_t fhal = {
        .cs_set   = rp_w25q_cs,
        .spi_txrx = rp_w25q_txrx,
        .ctx      = NULL,
    };
    fat32_stream_ctx_t sctx = { .fs = &fs, .file = &file };
    int rc = jes68k_w25q_stream_program_ecp5(&fhal, fat32_stream_cb, &sctx, out_bytes, out_crc32);

    /* Release SPI1 pins to Hi-Z (pulls off) so ECP5 Master SPI boots directly from W25Q128 */
    spi_deinit(spi1);
    gpio_init(JES68K_PIN_FPGA_CCLK);    gpio_set_dir(JES68K_PIN_FPGA_CCLK,    GPIO_IN); gpio_disable_pulls(JES68K_PIN_FPGA_CCLK);
    gpio_init(JES68K_PIN_FPGA_FL_MOSI); gpio_set_dir(JES68K_PIN_FPGA_FL_MOSI, GPIO_IN); gpio_disable_pulls(JES68K_PIN_FPGA_FL_MOSI);
    gpio_init(JES68K_PIN_FPGA_FL_MISO); gpio_set_dir(JES68K_PIN_FPGA_FL_MISO, GPIO_IN); gpio_disable_pulls(JES68K_PIN_FPGA_FL_MISO);
    gpio_init(JES68K_PIN_FPGA_FL_CS_N); gpio_set_dir(JES68K_PIN_FPGA_FL_CS_N, GPIO_IN); gpio_disable_pulls(JES68K_PIN_FPGA_FL_CS_N);
    return rc;
}

/* Shared SD context re-initialized by jes68k_menu_boot_item() after FPGA releases SD bus */
static jes68k_sd_t g_menu_sd;
static int hw_sd_reinit(void) {
    g_menu_sd = rp_sd(true);
    return jes68k_sd_start(&g_menu_sd);
}

/* CRIT-2 & V4-H7: Read USB-C J_PWR CC1/CC2 (GPIO42=ADC2, GPIO43=ADC3 on RP2350B) to verify >= 1.5A source.
 * Standard USB-C Rp + 5.1K Rd voltages: 500mA=~0.41V, 1.5A=0.66..1.23V (typ ~0.92V), 3.0A=~1.68V.
 * Threshold 790 / 4095 (~0.64 V @ 3.3V ref, accounting for 47 kOhm R_CC_ADC1/2 series drop and
 * 0.66 V USB-C vRd-1.5 lower bound) safely gates host ports OFF on 500mA PC debug ports! */
static bool hw_usb_source_allows_host_pwr(void) {
    adc_select_input(JES68K_PIN_PWR_CC1 - 40u);
    uint16_t cc1 = adc_read();
    adc_select_input(JES68K_PIN_PWR_CC2 - 40u);
    uint16_t cc2 = adc_read();
    uint16_t vmax = (cc1 > cc2) ? cc1 : cc2;
    return vmax >= 790u; /* >= ~0.64 V -> 1.5A or 3.0A USB-C power source */
}

/* H5: 15 ms continuous low debounce on USB_FLG_N so JES-DG64 hot-plug inrush never false-latches */
static uint32_t g_usb_flt_start_ms = 0u;
static bool hw_get_usb_fault_n_debounced(void) {
    if (gpio_get(JES68K_PIN_USB_FLG_N)) {
        g_usb_flt_start_ms = 0u;
        return true; /* No fault */
    }
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (g_usb_flt_start_ms == 0u) {
        g_usb_flt_start_ms = now ? now : 1u;
        return true; /* Debouncing transient inrush */
    }
    return (now - g_usb_flt_start_ms) < 15u;
}

/* -------------------------------------------------------------------------
 * 3. Board GPIO HAL
 * ------------------------------------------------------------------------- */
static void hw_set_fpga_prog_n(bool high) { gpio_put(JES68K_PIN_FPGA_PROG_N, high ? 1 : 0); }
static bool hw_get_fpga_init_n(void)      { return gpio_get(JES68K_PIN_FPGA_INIT_N); }
static bool hw_get_fpga_done(void)        { return gpio_get(JES68K_PIN_FPGA_DONE); }
static bool hw_sd_card_present(void)      { return !gpio_get(JES68K_PIN_SD_CD_N); }
static void hw_set_usb_host_pwr(bool en)  { gpio_put(JES68K_PIN_USB_PWR_EN, en ? 1 : 0); }
static void hw_set_hub_reset_n(bool high) { gpio_put(JES68K_PIN_HUB_RST_N, high ? 1 : 0); }
static void hw_delay_ms(uint32_t ms)      { sleep_ms(ms); }

static void hw_sd_spi_claim(bool claim) {
    if (claim) {
        spi_init(spi0, 400 * 1000);
        gpio_set_function(JES68K_PIN_SD_MISO, GPIO_FUNC_SPI);
        gpio_pull_up(JES68K_PIN_SD_MISO);
        gpio_set_function(JES68K_PIN_SD_CLK,  GPIO_FUNC_SPI);
        gpio_set_function(JES68K_PIN_SD_MOSI, GPIO_FUNC_SPI);
        gpio_init(JES68K_PIN_SD_CS_N);
        gpio_set_dir(JES68K_PIN_SD_CS_N, GPIO_OUT);
        gpio_put(JES68K_PIN_SD_CS_N, 1);
    } else {
        /* Strictly tri-state SPI0 outputs so ECP5 Bank 3 owns SD bus cleanly;
         * V4-H5: keep internal pull-up enabled on input-only SD_MISO (SD_D0)! */
        spi_deinit(spi0);
        gpio_init(JES68K_PIN_SD_MISO); gpio_set_dir(JES68K_PIN_SD_MISO, GPIO_IN); gpio_pull_up(JES68K_PIN_SD_MISO);
        gpio_init(JES68K_PIN_SD_CS_N); gpio_set_dir(JES68K_PIN_SD_CS_N, GPIO_IN); gpio_disable_pulls(JES68K_PIN_SD_CS_N);
        gpio_init(JES68K_PIN_SD_CLK);  gpio_set_dir(JES68K_PIN_SD_CLK,  GPIO_IN); gpio_disable_pulls(JES68K_PIN_SD_CLK);
        gpio_init(JES68K_PIN_SD_MOSI); gpio_set_dir(JES68K_PIN_SD_MOSI, GPIO_IN); gpio_disable_pulls(JES68K_PIN_SD_MOSI);
    }
}

/* U_RTC on I2C1. Its pull-ups go to its own slow supply, so the RP2350's stay off. 100 kHz: 10K pull-ups.
 * A transfer that fails resets the controller: after a time-out it would still be in the middle of it. */
#define RTC_ADDR 0x52u

static void rtc_bus_init(void) {
    i2c_init(i2c1, 100 * 1000);
    gpio_set_function(JES68K_PIN_RTC_SDA, GPIO_FUNC_I2C);
    gpio_set_function(JES68K_PIN_RTC_SCL, GPIO_FUNC_I2C);
    gpio_disable_pulls(JES68K_PIN_RTC_SDA);
    gpio_disable_pulls(JES68K_PIN_RTC_SCL);
}

static bool rtc_done(bool ok) {
    if (!ok) rtc_bus_init();
    return ok;
}

static bool hw_rtc_read(uint8_t reg, uint8_t *data, uint32_t n) {
    return rtc_done(i2c_write_timeout_us(i2c1, RTC_ADDR, &reg, 1u, true, 2000u) == 1 && i2c_read_timeout_us(i2c1, RTC_ADDR, data, n, false, 5000u) == (int)n);
}

static bool hw_rtc_write(uint8_t reg, const uint8_t *data, uint32_t n) {
    uint8_t b[16] = { reg };
    if (n >= sizeof(b)) return false;
    memcpy(b + 1, data, n);
    return rtc_done(i2c_write_timeout_us(i2c1, RTC_ADDR, b, n + 1u, false, 5000u) == (int)(n + 1u));
}

static int  hw_validate_sd_bitstream(jes68k_mode_t mode);
static void hw_start_usb_host_core(void);

static const jes68k_sys_hal_t g_hal = {
    .set_fpga_prog_n            = hw_set_fpga_prog_n,
    .get_fpga_init_n            = hw_get_fpga_init_n,
    .get_fpga_done              = hw_get_fpga_done,
    .sd_spi_claim               = hw_sd_spi_claim,
    .sd_card_present            = hw_sd_card_present,
    .sd_read_bitstream          = NULL,
    .flash_program_bitstream    = NULL,
    .stream_sd_to_flash         = hw_stream_sd_to_flash,
    .set_usb_host_pwr           = hw_set_usb_host_pwr,
    .get_usb_fault_n            = hw_get_usb_fault_n_debounced,
    .set_hub_reset_n            = hw_set_hub_reset_n,
    .delay_ms                   = hw_delay_ms,
    .sd_reinit                  = hw_sd_reinit,
    .random32                   = get_rand_32,
    .rtc_read                   = hw_rtc_read,
    .rtc_write                  = hw_rtc_write,
    .usb_source_allows_host_pwr = hw_usb_source_allows_host_pwr,
    .validate_sd_bitstream      = hw_validate_sd_bitstream,
    .start_usb_host_core        = hw_start_usb_host_core,
};

static jes68k_hid_kbd_t g_hid_kbd;

/* -------------------------------------------------------------------------
 * 4. Hardware GPIO SPI Mode-0 Master for RP2350B <-> ECP5 Bank 8 IPC Loader
 *    (GPIO0=IPC_CLK, GPIO1=IPC_CS_N, GPIO2=IPC_D0/MOSI, GPIO3=IPC_D1/MISO)
 * ------------------------------------------------------------------------- */
#define IPC_HALF_READ  24u /* 200 ns at 120 MHz: the FPGA's answer has to come back within it */
#define IPC_HALF_WRITE 10u /* 83 ns, four of the FPGA's 50 MHz clocks, as in the board simulation: loads a system faster */

static void hw_ipc_cs(void *ctx, bool active) {
    (void)ctx;
    gpio_put(JES68K_PIN_IPC_CS_N, active ? 0 : 1);
    busy_wait_at_least_cycles(IPC_HALF_READ);
}

static void hw_ipc_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) {
    (void)ctx;
    const uint32_t half = rx ? IPC_HALF_READ : IPC_HALF_WRITE;
    for (uint32_t i = 0u; i < len; i++) {
        uint8_t ob = tx ? tx[i] : 0x00u;
        uint8_t ib = 0u;
        for (int b = 7; b >= 0; b--) {
            gpio_put(JES68K_PIN_IPC_D0, (ob >> b) & 1u);
            busy_wait_at_least_cycles(half);
            gpio_put(JES68K_PIN_IPC_CLK, 1);
            ib = (uint8_t)((ib << 1) | (gpio_get(JES68K_PIN_IPC_D1) ? 1u : 0u));
            busy_wait_at_least_cycles(half);
            gpio_put(JES68K_PIN_IPC_CLK, 0);
        }
        if (rx) rx[i] = ib;
    }
}

static const jes68k_ipc_hal_t g_ipc_hal = {
    .cs_set   = hw_ipc_cs,
    .spi_txrx = hw_ipc_txrx,
    .ctx      = NULL,
};

static jes68k_menu_t      g_menu;
static jes68k_bootmenu_t  g_boot;        /* the menu session; g_boot.open = the menu is on the screen */
static jes68k_bt_t        g_bt;
static jes68k_hotkey_t    g_hotkey;
static jes68k_sys_state_t g_state;
static bool              g_cyw43_ok = false;
static bool              g_reset_pressed = false; /* SW_RST */
static bool              g_starting = false;    /* an entry is being loaded: keys typed now mean nothing */
static uint16_t          g_prev_menu_pad[2];
static queue_t           g_hid_queue;

/* What the keys and buttons in the menu asked for. The main loop does it, because loading an entry takes long and the
 * keys come in from callbacks of the Bluetooth stack. */
static jes68k_menu_action_t g_menu_act = JES68K_MENU_ACT_NONE;

static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

typedef enum {
    HID_MSG_KBD     = 0,
    HID_MSG_MOUSE   = 1,
    HID_MSG_GAMEPAD = 2,
    HID_MSG_PAD_GONE = 3
} hid_msg_kind_t;

typedef struct {
    uint8_t kind;
    uint8_t player_slot;
    uint8_t len;
    uint8_t data[16];
} hid_report_msg_t;

static void dbg_uart_puts(const char *s) {
    if (!s) return;
    while (*s) {
        uart_putc_raw(uart0, *s++);
    }
}

/* -------------------------------------------------------------------------
 * 5. Core 1 Dedicated PIO-USB Host (GPIO30=DP, GPIO31=DM -> FE1.1s 4-Port Hub)
 *    Runs USB SOF & HID polling exclusively on Core 1; forwards 8-byte boot
 *    keyboard reports safely to Core 0 via g_kbd_queue (zero SPI/UART races!).
 * ------------------------------------------------------------------------- */
static void core1_dock_pump(void);

static void core1_usb_host_main(void) {
    sleep_ms(50);

    pio_usb_configuration_t pio_cfg = PIO_USB_DEFAULT_CONFIG;
    pio_cfg.pin_dp     = JES68K_PIN_PIO_USB_DP; /* GPIO30 = DP, GPIO31 = DM */
    pio_cfg.pinout     = PIO_USB_PINOUT_DPDM;
    /* V4-CRIT-FW1 & CRIT-7: cyw43_arch_init() (RM2 on GPIO38/39) owns pio0 (GPIOBASE=16, SM0)
     * and DMA ch 0/1; dedicate pio1 (GPIOBASE=0, GPIO30/31) + DMA ch 4 to Pico-PIO-USB! */
    pio_cfg.pio_tx_num = 1;
    pio_cfg.pio_rx_num = 1;
    pio_cfg.tx_ch      = 4;
    tuh_configure(1, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &pio_cfg);
    tuh_init(1);

    while (true) {
        tuh_task();
        core1_dock_pump();
    }
}

/* JES-DG64 cartridge dock: a CDC device. Like the HID reports, its bytes go between the cores in queues; the client that
 * asks the questions (jes68k_dock.c) runs on Core 0, which owns the IPC bus to the SDRAM. */
typedef struct {
    uint8_t len;
    uint8_t data[64];
} dock_chunk_t;

static queue_t       g_dock_rx, g_dock_tx;
static volatile bool g_dock_connected = false;
static uint8_t       g_dock_itf = TUSB_INDEX_INVALID_8; /* only Core 1 uses it */

void tuh_cdc_mount_cb(uint8_t idx) {
    tuh_itf_info_t info;
    uint16_t vid = 0u, pid = 0u;
    if (g_dock_itf != TUSB_INDEX_INVALID_8) return; /* one dock at a time */
    if (!tuh_cdc_itf_get_info(idx, &info) || !tuh_vid_pid_get(info.daddr, &vid, &pid)) return;
    if (vid != JES68K_DOCK_USB_VID || pid != JES68K_DOCK_USB_PID) return;
    dock_chunk_t old; /* left over from the last time a dock was plugged in */
    while (queue_try_remove(&g_dock_tx, &old)) { }
    while (queue_try_remove(&g_dock_rx, &old)) { }
    g_dock_itf = idx;
    g_dock_connected = true;
}

void tuh_cdc_umount_cb(uint8_t idx) {
    if (idx != g_dock_itf) return;
    g_dock_itf = TUSB_INDEX_INVALID_8;
    g_dock_connected = false;
}

static void core1_dock_pump(void) {
    static dock_chunk_t out;
    static bool have_out = false;
    if (g_dock_itf == TUSB_INDEX_INVALID_8) {
        have_out = false;
        return;
    }
    /* Only as much as Core 0 has room for: the rest waits in the dock */
    dock_chunk_t in;
    while (!queue_is_full(&g_dock_rx)) {
        in.len = (uint8_t)tuh_cdc_read(g_dock_itf, in.data, sizeof(in.data));
        if (in.len == 0u) break;
        (void)queue_try_add(&g_dock_rx, &in);
    }
    if (!have_out) have_out = queue_try_remove(&g_dock_tx, &out);
    if (have_out && tuh_cdc_write_available(g_dock_itf) >= out.len) {
        (void)tuh_cdc_write(g_dock_itf, out.data, out.len);
        (void)tuh_cdc_write_flush(g_dock_itf);
        have_out = false;
    }
}

/* V4-H7: Guarded Core 1 PIO-USB Host launcher (runs at boot on >=1.5A USB-C or dynamically on CLI 'usb on') */
static bool core1_usb_started = false;
/* A stack of its own in the main RAM. The default one, right below the 4 KB of Core 0, stays unused: if FAT32 and a
 * Bluetooth interrupt together ever need more than 4 KB, they do not run into the stack of a running core. */
static uint32_t g_core1_stack[2048];

static void hw_start_usb_host_core(void) {
    if (!core1_usb_started) {
        core1_usb_started = true;
        multicore_reset_core1();
        multicore_launch_core1_with_stack(core1_usb_host_main, g_core1_stack, sizeof(g_core1_stack));
    }
}

static int hw_validate_sd_bitstream(jes68k_mode_t mode) { return jes68k_bootmenu_check_bitstream(&g_boot, mode); }

void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t instance,
                      uint8_t const *desc_report, uint16_t desc_len) {
    (void)desc_report;
    (void)desc_len;
    uint8_t const itf_protocol = tuh_hid_interface_protocol(dev_addr, instance);
    if (itf_protocol == HID_ITF_PROTOCOL_KEYBOARD) {
        if (tuh_hid_get_protocol(dev_addr, instance) == HID_PROTOCOL_REPORT) {
            (void)tuh_hid_set_protocol(dev_addr, instance, HID_PROTOCOL_BOOT);
        }
        (void)tuh_hid_receive_report(dev_addr, instance);
    } else {
        /* Receive reports for USB Mice AND USB Game Controllers (protocol == NONE) too! */
        (void)tuh_hid_receive_report(dev_addr, instance);
    }
}

/* Unplugged: nothing on it is pressed any more */
void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t instance) {
    uint8_t const itf_protocol = tuh_hid_interface_protocol(dev_addr, instance);
    hid_report_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.kind = (itf_protocol == HID_ITF_PROTOCOL_KEYBOARD) ? HID_MSG_KBD
             : (itf_protocol == HID_ITF_PROTOCOL_MOUSE)    ? HID_MSG_MOUSE : HID_MSG_PAD_GONE;
    msg.len = 8u;
    msg.player_slot = (dev_addr > 1u) ? 1u : 0u;
    (void)queue_try_add(&g_hid_queue, &msg);
}

void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance,
                                uint8_t const *report, uint16_t len) {
    uint8_t const itf_protocol = tuh_hid_interface_protocol(dev_addr, instance);
    if (report && len > 0u) {
        hid_report_msg_t msg;
        memset(&msg, 0, sizeof(msg));
        msg.len = (len > sizeof(msg.data)) ? (uint8_t)sizeof(msg.data) : (uint8_t)len;
        memcpy(msg.data, report, msg.len);
        if (itf_protocol == HID_ITF_PROTOCOL_KEYBOARD && len >= 8u) {
            msg.kind = HID_MSG_KBD;
            (void)queue_try_add(&g_hid_queue, &msg);
        } else if (itf_protocol == HID_ITF_PROTOCOL_MOUSE && len >= 3u) {
            msg.kind = HID_MSG_MOUSE;
            (void)queue_try_add(&g_hid_queue, &msg);
        } else if (len >= 4u) {
            msg.kind = HID_MSG_GAMEPAD;
            msg.player_slot = (dev_addr > 1u) ? 1u : 0u;
            (void)queue_try_add(&g_hid_queue, &msg);
        }
    }
    (void)tuh_hid_receive_report(dev_addr, instance);
}

/* -------------------------------------------------------------------------
 * 6. Inputs (USB HID from Core 1, Bluetooth) -> running system or boot menu
 * ------------------------------------------------------------------------- */
static void post_menu_action(jes68k_menu_action_t act) {
    if (act == JES68K_MENU_ACT_NONE || g_starting) return;
    if (g_menu_act == JES68K_MENU_ACT_NONE || g_menu_act == JES68K_MENU_ACT_REDRAW) g_menu_act = act;
}

static void bt_sink_on_tty(void *ctx, const uint8_t *data, size_t len) {
    (void)ctx;
    for (size_t i = 0u; i < len; i++) {
        if (g_boot.open) {
            if (!g_starting) post_menu_action(jes68k_menu_handle_byte(&g_menu, data[i]));
        } else if (uart_is_writable(uart1)) {
            uart_putc_raw(uart1, (char)data[i]);
        }
    }
}

static void bt_sink_on_mouse(void *ctx, int8_t dx, int8_t dy, int8_t wheel, uint8_t buttons) {
    static uint8_t prev_buttons;
    (void)ctx;
    if (!g_boot.open) {
        jes68k_ipc_send_hid_input(&g_ipc_hal, g_bt.pad_state[0], g_bt.pad_state[1], buttons, dx, dy);
        jes68k_ipc_send_mouse(&g_ipc_hal, dx, dy, wheel, buttons, prev_buttons);
    }
    prev_buttons = buttons;
}

static void bt_sink_on_key(void *ctx, uint8_t hid_code, uint8_t modifiers, bool pressed) {
    (void)ctx;
    if (g_boot.open) return;
    if (g_boot.ti.active) jes68k_ti_input_key(&g_boot.ti, &g_ipc_hal, hid_code, modifiers, pressed);
    else jes68k_ipc_send_key(&g_ipc_hal, hid_code, pressed);
}

static void bt_sink_on_gamepad(void *ctx, uint8_t player, uint16_t pad_mask) {
    (void)ctx;
    const uint8_t p = player & 1u;
    if (g_boot.open) {
        if (!g_starting) post_menu_action(jes68k_menu_handle_gamepad(&g_menu, pad_mask, g_prev_menu_pad[p]));
    } else if (g_boot.ti.active) {
        jes68k_ti_input_pads(&g_boot.ti, &g_ipc_hal, g_bt.pad_state[0], g_bt.pad_state[1]);
    } else {
        jes68k_ipc_send_hid_input(&g_ipc_hal, g_bt.pad_state[0], g_bt.pad_state[1], g_bt.mouse_buttons, 0, 0);
    }
    g_prev_menu_pad[p] = pad_mask;
}

static void bt_sink_on_gamepad_raw(void *ctx, uint8_t player, uint16_t raw_mask) {
    (void)ctx;
    jes68k_hotkey_pad(&g_hotkey, now_ms(), player, raw_mask);
}

static void bt_sink_filter_kbd(void *ctx, const uint8_t in[8], uint8_t out[8]) {
    (void)ctx;
    jes68k_hotkey_filter_kbd(&g_hotkey, now_ms(), in, out);
}

/* Everything that must go on while Core 0 waits for the dock */
static void service_inputs(void) {
    tud_task();
    if (g_cyw43_ok) jes68k_bt_cyw43_poll();
    jes68k_sys_poll_usb_safety(&g_state, &g_hal);

    /* Drain unified USB HID Keyboard, Mouse & Game Controller reports posted by Core 1 PIO-USB Host */
    hid_report_msg_t hmsg;
    while (queue_try_remove(&g_hid_queue, &hmsg)) {
        if (hmsg.kind == HID_MSG_KBD) {
            (void)jes68k_bt_ingest_kbd_report(&g_bt, hmsg.data);
        } else if (hmsg.kind == HID_MSG_MOUSE) {
            jes68k_bt_ingest_mouse_report(&g_bt, hmsg.data, hmsg.len);
        } else if (hmsg.kind == HID_MSG_GAMEPAD) {
            (void)jes68k_bt_ingest_gamepad_report(&g_bt, hmsg.player_slot,
                                                 JES68K_PAD_PROFILE_GENERIC, hmsg.data, hmsg.len);
        } else if (hmsg.kind == HID_MSG_PAD_GONE) {
            jes68k_bt_set_gamepad_mask(&g_bt, hmsg.player_slot, 0u);
        }
    }

    /* The ways out of a running system, here so that a press during a save counts as well; the main loop does the rest */
    if (jes68k_hotkey_poll(&g_hotkey, now_ms(), !gpio_get(JES68K_PIN_BTN_MODE_N))) {
        jes68k_bt_release_keys(&g_bt); /* while the system still runs, or Ctrl and Alt stay down in it */
        if (!g_starting) g_state.menu_requested = true; /* or the system would start and be gone at once */
    }
    static bool rst_up = true;
    const bool  up     = gpio_get(JES68K_PIN_BTN_RST_N);
    if (rst_up && !up) g_reset_pressed = true;
    rst_up = up;
}

/* -------------------------------------------------------------------------
 * 7. Boot menu: what jes68k_bootmenu.c needs from the board, and the ways to open it
 * ------------------------------------------------------------------------- */
static bool dock_io_send(void *ctx, const uint8_t *data, uint32_t len) {
    (void)ctx;
    const uint32_t t0 = now_ms();
    if (!g_dock_connected) return false;
    while (len > 0u) {
        dock_chunk_t c;
        c.len = (uint8_t)((len < sizeof(c.data)) ? len : sizeof(c.data));
        memcpy(c.data, data, c.len);
        while (!queue_try_add(&g_dock_tx, &c)) {
            if (!g_dock_connected) return false;
            if (now_ms() - t0 >= 100u) return true; /* the reply will not come, and the client tries again */
            service_inputs();
        }
        data += c.len;
        len  -= c.len;
    }
    return g_dock_connected;
}

static int dock_io_receive(void *ctx, uint8_t *buf, uint32_t max, uint32_t timeout_ms) {
    (void)ctx;
    const uint32_t t0 = now_ms();
    dock_chunk_t c;
    while (!queue_try_remove(&g_dock_rx, &c)) {
        if (!g_dock_connected) return -1;
        if (now_ms() - t0 >= timeout_ms) return 0;
        service_inputs();
    }
    const uint32_t n = (c.len < max) ? c.len : max;
    memcpy(buf, c.data, n);
    return (int)n;
}

static const jes68k_dock_io_t g_dock_io = { .send = dock_io_send, .receive = dock_io_receive, .ctx = NULL };

static int boot_mount(void *ctx, jes68k_fat32_t *fs) {
    (void)ctx;
    if (hw_sd_reinit() != 0) return -1;
    return jes68k_fat32_mount(fs, jes68k_sd_read, &g_menu_sd);
}

static void boot_idle(void *ctx) {
    (void)ctx;
    service_inputs();
}

static void on_leaving_system(void *ctx) {
    jes68k_bootmenu_leave_game((jes68k_bootmenu_t *)ctx, now_ms());
}

/* A cartridge takes over a minute to copy: SW_RST stops it, and the main loop then does the rest of SW_RST */
static bool boot_busy(void *ctx) {
    (void)ctx;
    return gpio_get(JES68K_PIN_BTN_RST_N);
}

static void forget_held_buttons(void) {
    g_prev_menu_pad[0] = 0xFFFFu; /* what is down now does nothing in the menu before it was let go */
    g_prev_menu_pad[1] = 0xFFFFu;
    g_menu_act = JES68K_MENU_ACT_NONE;
}

/* After power-on and SW_RST: menu with countdown. Without a card the Stage-1 monitor just goes on. */
static void enter_microsd_boot_menu(void) {
    if (!hw_get_fpga_done() || !hw_sd_card_present()) return;
    /* V4-CRIT-FW2: Wait >= 5 ms post-FPGA_DONE (clearing ECP5 1.34 ms por_cnt reset)
     * and confirm JES68K_IPC_STAT_HOLD_ACTIVE before claiming shared SPI0 microSD pins! */
    sleep_ms(5);
    forget_held_buttons();
    if (jes68k_bootmenu_open(&g_boot, now_ms(), false) != 0) dbg_uart_puts("[JES-68K] No boot menu: the FPGA does not answer\r\n");
}

/* The user wants the menu while a system runs: keyboard, gamepad, SW_MODE and CLI all end up here */
static void request_boot_menu(void) {
    if (g_boot.open) {
        g_menu.countdown_active = false;
        jes68k_bootmenu_action(&g_boot, now_ms(), JES68K_MENU_ACT_REDRAW);
        return;
    }
    forget_held_buttons();
    int rc = jes68k_bootmenu_open(&g_boot, now_ms(), true);
    if (rc != 0) {
        char msg[96];
        snprintf(msg, sizeof(msg), "ERR no boot menu (%d): the FPGA does not answer, and VIRT68K.BIT could not be loaded\r\n", rc);
        dbg_uart_puts(msg);
        tud_cdc_n_write_str(1, msg);
        tud_cdc_n_write_flush(1);
    }
}

static void handle_boot_menu_action(jes68k_menu_action_t act) {
    if (act == JES68K_MENU_ACT_BT_PAIR) {
        jes68k_bt_set_radio(&g_bt, true, true);
        jes68k_bt_set_scanning(&g_bt, true);
        jes68k_bt_set_discoverable(&g_bt, true);
        jes68k_bt_cyw43_start_pairing();
        snprintf(g_menu.status_msg, sizeof(g_menu.status_msg),
                 "BT 5.2 Pairing Active (Classic+BLE: '%s')", g_bt.local_name);
        act = JES68K_MENU_ACT_REDRAW;
    }
    g_starting = (act == JES68K_MENU_ACT_BOOT || act == JES68K_MENU_ACT_MONITOR);
    jes68k_bootmenu_action(&g_boot, now_ms(), act);
    g_starting = false;
}

int main(void) {
    /* Pico-PIO-USB requires sys_clk to be a multiple of 12 MHz (120 MHz exact!) */
    set_sys_clock_khz(120000, true);

    /* Debug UART0 console header (J_UART: GPIO28=TX, GPIO29=RX, 115200 8N1) */
    uart_init(uart0, 115200);
    gpio_set_function(JES68K_PIN_DBG_UART_TX, GPIO_FUNC_UART);
    gpio_set_function(JES68K_PIN_DBG_UART_RX, GPIO_FUNC_UART);
    dbg_uart_puts("\r\n[JES-68K] RP2350B SysCtrl Rev 0.1 (120 MHz, Dual-CDC + PIO-USB + RM2 BT 5.2)\r\n");

    jes68k_hid_kbd_init(&g_hid_kbd);
    const jes68k_bt_sink_t bt_sink = {
        .on_tty_bytes     = bt_sink_on_tty,
        .on_hid_key       = bt_sink_on_key,
        .on_mouse_event   = bt_sink_on_mouse,
        .on_gamepad_state = bt_sink_on_gamepad,
        .on_led_update    = NULL,
        .ctx              = NULL,
        .on_gamepad_raw   = bt_sink_on_gamepad_raw,
        .filter_kbd       = bt_sink_filter_kbd,
    };
    jes68k_hotkey_init(&g_hotkey);
    jes68k_bt_init(&g_bt, &bt_sink);
    queue_init(&g_hid_queue, sizeof(hid_report_msg_t), 24u);
    queue_init(&g_dock_rx, sizeof(dock_chunk_t), 32u); /* two whole replies */
    queue_init(&g_dock_tx, sizeof(dock_chunk_t), 4u);

    /* Native USB-C J_PWR Device stack (RhPort 0: Dual CDC) */
    tud_init(0);

    gpio_init(JES68K_PIN_FPGA_PROG_N); gpio_set_dir(JES68K_PIN_FPGA_PROG_N, GPIO_OUT); gpio_put(JES68K_PIN_FPGA_PROG_N, 1);
    gpio_init(JES68K_PIN_FPGA_INIT_N); gpio_set_dir(JES68K_PIN_FPGA_INIT_N, GPIO_IN);
    gpio_init(JES68K_PIN_FPGA_DONE);   gpio_set_dir(JES68K_PIN_FPGA_DONE,   GPIO_IN);
    gpio_init(JES68K_PIN_USB_PWR_EN);  gpio_set_dir(JES68K_PIN_USB_PWR_EN,  GPIO_OUT); gpio_put(JES68K_PIN_USB_PWR_EN, 0);
    gpio_init(JES68K_PIN_USB_FLG_N);   gpio_set_dir(JES68K_PIN_USB_FLG_N,   GPIO_IN);  gpio_pull_up(JES68K_PIN_USB_FLG_N);
    gpio_init(JES68K_PIN_HUB_RST_N);   gpio_set_dir(JES68K_PIN_HUB_RST_N,   GPIO_OUT); gpio_put(JES68K_PIN_HUB_RST_N, 0);
    gpio_init(JES68K_PIN_BTN_RST_N);   gpio_set_dir(JES68K_PIN_BTN_RST_N,   GPIO_IN);  gpio_pull_up(JES68K_PIN_BTN_RST_N);
    gpio_init(JES68K_PIN_BTN_MODE_N);  gpio_set_dir(JES68K_PIN_BTN_MODE_N,  GPIO_IN);  gpio_pull_up(JES68K_PIN_BTN_MODE_N);
    gpio_init(JES68K_PIN_SD_CD_N);     gpio_set_dir(JES68K_PIN_SD_CD_N,     GPIO_IN);  gpio_pull_up(JES68K_PIN_SD_CD_N);
    gpio_init(JES68K_PIN_SD_MISO);     gpio_set_dir(JES68K_PIN_SD_MISO,     GPIO_IN);  gpio_pull_up(JES68K_PIN_SD_MISO);
    gpio_init(JES68K_PIN_LED_BT);      gpio_set_dir(JES68K_PIN_LED_BT,      GPIO_OUT); gpio_put(JES68K_PIN_LED_BT, 0);

    /* CRIT-2: Initialize RP2350B ADC for J_PWR USB-C CC1/CC2 source-current sensing */
    adc_init();
    adc_gpio_init(JES68K_PIN_PWR_CC1);
    adc_gpio_init(JES68K_PIN_PWR_CC2);

    /* Bank 8 IPC SPI Master pins to ECP5 jes68k_ipc_sdram_loader */
    gpio_init(JES68K_PIN_IPC_CLK);     gpio_set_dir(JES68K_PIN_IPC_CLK,     GPIO_OUT); gpio_put(JES68K_PIN_IPC_CLK, 0);
    gpio_init(JES68K_PIN_IPC_CS_N);    gpio_set_dir(JES68K_PIN_IPC_CS_N,    GPIO_OUT); gpio_put(JES68K_PIN_IPC_CS_N, 1);
    gpio_init(JES68K_PIN_IPC_D0);      gpio_set_dir(JES68K_PIN_IPC_D0,      GPIO_OUT); gpio_put(JES68K_PIN_IPC_D0, 0);
    gpio_init(JES68K_PIN_IPC_D1);      gpio_set_dir(JES68K_PIN_IPC_D1,      GPIO_IN);

    /* Bridge ECP5 Goldfish TTY (115200 8N1 on hardware UART1 GPIO8=TX/GPIO9=RX) <-> USB-C CDC0 Console */
    uart_init(uart1, 115200);
    gpio_set_function(JES68K_PIN_IPC_UART_TX, GPIO_FUNC_UART);
    gpio_set_function(JES68K_PIN_IPC_UART_RX, GPIO_FUNC_UART);

    jes68k_sys_init(&g_state, &g_hal);
    g_state.mode_unknown = true; /* the flash keeps the bitstream that was started last */
    g_boot.menu             = &g_menu;
    g_boot.sys              = &g_state;
    g_boot.hal              = &g_hal;
    g_boot.ipc              = &g_ipc_hal;
    g_boot.dock             = &g_dock_io;
    g_boot.mount            = boot_mount;
    g_boot.busy             = boot_busy;
    g_boot.write_sector     = jes68k_sd_write;
    g_boot.idle             = boot_idle;
    g_state.leaving         = on_leaving_system;
    g_state.leaving_ctx     = &g_boot;

    /* Bring up Built-In Raspberry Pi RM2 (CYW43439 BT 5.2 Classic + BLE) via BTstack on GPIO37..40 */
    g_cyw43_ok = jes68k_bt_cyw43_init(&g_bt);

    /* Start Core 1 PIO-USB Host only when USB host power is enabled (>= 1.5A USB-C source) */
    if (g_state.usb_power_enabled) {
        hw_start_usb_host_core();
    } else {
        dbg_uart_puts("[JES-68K] 500mA USB-C debug source detected -> host ports kept OFF (use 'usb on' or >=1.5A brick)\r\n");
    }

    /* CRIT-9: Day-1 blank-flash auto-recovery + automatic MicroSD On-Screen Boot Menu */
    sleep_ms(120);
    if (!hw_get_fpga_done() && hw_sd_card_present()) {
        dbg_uart_puts("[JES-68K] Blank ECP5 flash detected -> auto-flashing /JES68K/BIT/VIRT68K.BIT...\r\n");
        (void)jes68k_sys_load_mode_from_sd(&g_state, &g_hal, JES68K_MODE_NETBSD_VIRT68K);
        sleep_ms(120);
    }
    /* The clock chip: its battery switch is off as delivered. It resets its own bus interface after 0.95 s, so a transfer that
     * was cut off by a reset of this controller is over by the time this gives up. */
    rtc_bus_init();
    const int rtc = jes68k_rtc_start(&g_hal);
    dbg_uart_puts(rtc == JES68K_RTC_OK ? "[JES-68K] Clock chip ready\r\n" :
                  rtc == JES68K_RTC_NO_CHIP ? "[JES-68K] Clock chip does not answer\r\n" : "[JES-68K] Clock chip: battery switch does not turn on\r\n");
    enter_microsd_boot_menu();

    char cli_line[96];
    size_t cli_len = 0u;

    while (true) {
        service_inputs();
        if (g_state.usb_power_enabled && !core1_usb_started) {
            hw_start_usb_host_core();
        }

        /* Drive front-panel Blue Bluetooth 5.2 LED (D_BT on GPIO41) */
        gpio_put(JES68K_PIN_LED_BT, jes68k_bt_led_state(&g_bt, now_ms()) ? 1 : 0);

        /* Boot menu from a running system: keyboard, gamepad and SW_MODE (service_inputs), the CLI below */
        if (g_state.menu_requested) {
            g_state.menu_requested = false;
            request_boot_menu();
        }

        /* The menu: what the keys asked for, then what it does by itself (countdown, card, cartridge in the dock) */
        if (g_menu_act != JES68K_MENU_ACT_NONE) {
            jes68k_menu_action_t act = g_menu_act;
            g_menu_act = JES68K_MENU_ACT_NONE;
            handle_boot_menu_action(act);
        }
        jes68k_bootmenu_poll(&g_boot, now_ms());
        jes68k_bootmenu_autosave(&g_boot, now_ms());

        /* Front SW_RST: clean hardware reboot of Lattice ECP5 + MC68030 */
        if (g_reset_pressed) {
            g_reset_pressed = false;
            jes68k_bootmenu_leave_game(&g_boot, now_ms());
            g_boot.open = false;
            hw_set_fpga_prog_n(false);
            sleep_ms(10);
            hw_set_fpga_prog_n(true);
            sleep_ms(200);
            g_state.fpga_used = false;
            enter_microsd_boot_menu();
        }

        /* CDC Port 0 & Bluetooth SPP Wireless Console <-> ECP5 Goldfish TTY Console bridge */
        while (uart_is_readable(uart1)) {
            uint8_t ch = (uint8_t)uart_getc(uart1);
            if (tud_cdc_n_connected(0)) {
                tud_cdc_n_write_char(0, (char)ch);
                tud_cdc_n_write_flush(0);
            }
            jes68k_bt_cyw43_spp_putc(ch);
        }
        while (tud_cdc_n_available(0)) {
            uint8_t ch = (uint8_t)tud_cdc_n_read_char(0);
            if (g_boot.open) {
                post_menu_action(jes68k_menu_handle_byte(&g_menu, ch));
            } else if (uart_is_writable(uart1)) {
                uart_putc_raw(uart1, (char)ch);
            }
        }

        /* CDC Port 1: JES-68K System Controller CLI (mode, usb, bt status/list/scan/pair/unpair) */
        while (tud_cdc_n_available(1)) {
            char c = (char)tud_cdc_n_read_char(1);
            if (c == '\r' || c == '\n') {
                if (cli_len > 0u) {
                    cli_line[cli_len] = '\0';
                    static char resp[640];
                    int cli_rc = jes68k_cli_exec_ext(&g_state, &g_hal, &g_bt, cli_line, resp, sizeof(resp));
                    const char *trimmed = cli_line;
                    while (*trimmed == ' ' || *trimmed == '\t') trimmed++;
                    if (cli_rc == 0 && strncmp(trimmed, "mode ", 5u) == 0) {
                        g_boot.open = false;
                        g_state.fpga_used = true; /* its CPU runs already */
                    }
                    tud_cdc_n_write_str(1, resp);
                    tud_cdc_n_write_flush(1);
                    cli_len = 0u;
                }
            } else if (cli_len + 1u < sizeof(cli_line)) {
                cli_line[cli_len++] = c;
            }
        }
    }
    return 0;
}
