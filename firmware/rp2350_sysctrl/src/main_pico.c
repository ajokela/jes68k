/*
 * JES-16 (jes68k) Rev 0.1 — RP2350B System Controller Pico SDK Hardware Main
 * Drives physical U_RP (RP2350B QFN-80) on hardware/jes16_rev01.kicad_pcb.
 * Every GPIO pin comes directly from jes16_hw.h (cross-audited 1:1 against PCB).
 *
 * Capabilities:
 *   - Unbrickable SPI0 microSD (CMD0/8/55/ACMD41/58/17) + zero-malloc FAT32 reader
 *   - 4 KB streaming W25Q128JVSIQ erase/program/readback-verify for multi-MB ECP5 bitstreams
 *   - Dual USB-C CDC on J_PWR:
 *       CDC 0 = NetBSD/virt68k Goldfish TTY console (115200 8N1 bridged to ECP5)
 *       CDC 1 = JES-16 System Controller CLI (status, mode switching, USB power)
 *   - USB HID Boot Keyboard -> VT100/ANSI forwarding into Goldfish TTY RX
 *   - Real-time AP2171 USB overcurrent fault latch & FE1.1s hub supervision
 */
#include "jes16_hw.h"
#include "jes16_cli.h"
#include "jes16_fat32.h"
#include "jes16_hid_kbd.h"
#include "jes16_menu.h"
#include "jes16_w25q.h"

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/util/queue.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "hardware/uart.h"
#include "pio_usb.h"
#include "tusb.h"

#include <stdio.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * 1. Hardware SPI0 SDHC Block Reader (active ONLY while FPGA_PROG_N == LOW)
 * ------------------------------------------------------------------------- */
typedef struct {
    bool is_sdhc;
} rp_sd_ctx_t;

static uint8_t sd_spi_xfer(uint8_t b) {
    uint8_t rx = 0xFFu;
    spi_write_read_blocking(spi0, &b, &rx, 1u);
    return rx;
}

static uint8_t sd_send_cmd(uint8_t cmd, uint32_t arg, uint8_t crc) {
    sd_spi_xfer(0xFFu);
    uint8_t pkt[6] = {
        (uint8_t)(0x40u | cmd),
        (uint8_t)(arg >> 24), (uint8_t)(arg >> 16),
        (uint8_t)(arg >> 8),  (uint8_t)(arg),
        crc
    };
    spi_write_blocking(spi0, pkt, 6u);
    for (int i = 0; i < 16; i++) {
        uint8_t r = sd_spi_xfer(0xFFu);
        if ((r & 0x80u) == 0u) return r;
    }
    return 0xFFu;
}

static int rp_sd_init(rp_sd_ctx_t *sd) {
    sd->is_sdhc = false;
    gpio_put(JES16_PIN_SD_CS_N, 1);
    for (int i = 0; i < 10; i++) sd_spi_xfer(0xFFu); /* >= 74 dummy clocks */

    gpio_put(JES16_PIN_SD_CS_N, 0);
    if (sd_send_cmd(0u, 0u, 0x95u) != 0x01u) {
        gpio_put(JES16_PIN_SD_CS_N, 1);
        return -1;
    }

    uint8_t r8 = sd_send_cmd(8u, 0x000001AAu, 0x87u);
    if (r8 == 0x01u) {
        for (int i = 0; i < 4; i++) (void)sd_spi_xfer(0xFFu);
    }

    bool ready = false;
    for (int tries = 0; tries < 500; tries++) {
        (void)sd_send_cmd(55u, 0u, 0x65u);
        if (sd_send_cmd(41u, 0x40000000u, 0x77u) == 0x00u) {
            ready = true;
            break;
        }
        sleep_ms(2);
    }
    if (!ready) {
        gpio_put(JES16_PIN_SD_CS_N, 1);
        return -2;
    }

    if (sd_send_cmd(58u, 0u, 0xFDu) == 0x00u) {
        uint8_t ocr0 = sd_spi_xfer(0xFFu);
        (void)sd_spi_xfer(0xFFu); (void)sd_spi_xfer(0xFFu); (void)sd_spi_xfer(0xFFu);
        sd->is_sdhc = (ocr0 & 0x40u) != 0u;
    }
    gpio_put(JES16_PIN_SD_CS_N, 1);
    sd_spi_xfer(0xFFu);

    /* Ramp SPI0 up to 12 MHz for fast multi-MB bitstream streaming */
    spi_set_baudrate(spi0, 12 * 1000 * 1000);
    return 0;
}

static int rp_sd_read_sector(void *ctx, uint32_t lba, uint8_t out_512[512]) {
    const rp_sd_ctx_t *sd = (const rp_sd_ctx_t *)ctx;
    uint32_t addr = sd->is_sdhc ? lba : (lba * 512u);

    gpio_put(JES16_PIN_SD_CS_N, 0);
    if (sd_send_cmd(17u, addr, 0x01u) != 0x00u) {
        gpio_put(JES16_PIN_SD_CS_N, 1);
        return -1;
    }

    /* Wait for 0xFE data token */
    bool got_tok = false;
    for (int i = 0; i < 50000; i++) {
        if (sd_spi_xfer(0xFFu) == 0xFEu) {
            got_tok = true;
            break;
        }
    }
    if (!got_tok) {
        gpio_put(JES16_PIN_SD_CS_N, 1);
        return -2;
    }

    uint8_t dummy = 0xFFu;
    for (int i = 0; i < 512; i++) {
        spi_write_read_blocking(spi0, &dummy, &out_512[i], 1u);
    }
    (void)sd_spi_xfer(0xFFu); /* CRC16 hi */
    (void)sd_spi_xfer(0xFFu); /* CRC16 lo */
    gpio_put(JES16_PIN_SD_CS_N, 1);
    sd_spi_xfer(0xFFu);
    return 0;
}

/* -------------------------------------------------------------------------
 * 2. Hardware SPI1 Winbond W25Q128JVSIQ Flash HAL
 * ------------------------------------------------------------------------- */
static void rp_w25q_cs(void *ctx, bool active) {
    (void)ctx;
    gpio_put(JES16_PIN_FPGA_FL_CS_N, active ? 0 : 1);
}

static void rp_w25q_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) {
    (void)ctx;
    if (tx && rx)      spi_write_read_blocking(spi1, tx, rx, len);
    else if (tx)       spi_write_blocking(spi1, tx, len);
    else if (rx)       spi_read_blocking(spi1, 0xFFu, rx, len);
}

typedef struct {
    const jes16_fat32_t *fs;
    jes16_fat32_file_t  *file;
} fat32_stream_ctx_t;

static int32_t fat32_stream_cb(void *ctx, uint8_t *buf, uint32_t max_len) {
    fat32_stream_ctx_t *sc = (fat32_stream_ctx_t *)ctx;
    return jes16_fat32_read(sc->fs, sc->file, buf, max_len);
}

static int hw_stream_sd_to_flash(jes16_mode_t mode, uint32_t *out_bytes, uint32_t *out_crc32) {
    rp_sd_ctx_t sd;
    if (rp_sd_init(&sd) != 0) return -11;

    jes16_fat32_t fs;
    if (jes16_fat32_mount(&fs, rp_sd_read_sector, &sd) != 0) return -12;

    jes16_fat32_file_t file;
    if (jes16_fat32_open(&fs, jes16_mode_sd_path(mode), &file) != 0) return -13;

    /* Claim SPI1 for W25Q128JVSIQ (ECP5 FPGA_PROG_N is guaranteed LOW here!) */
    spi_init(spi1, 16 * 1000 * 1000);
    gpio_set_function(JES16_PIN_FPGA_CCLK,    GPIO_FUNC_SPI);
    gpio_set_function(JES16_PIN_FPGA_FL_MOSI, GPIO_FUNC_SPI);
    gpio_set_function(JES16_PIN_FPGA_FL_MISO, GPIO_FUNC_SPI);
    gpio_init(JES16_PIN_FPGA_FL_CS_N);
    gpio_set_dir(JES16_PIN_FPGA_FL_CS_N, GPIO_OUT);
    gpio_put(JES16_PIN_FPGA_FL_CS_N, 1);

    const jes16_w25q_hal_t fhal = {
        .cs_set   = rp_w25q_cs,
        .spi_txrx = rp_w25q_txrx,
        .ctx      = NULL,
    };
    fat32_stream_ctx_t sctx = { .fs = &fs, .file = &file };
    int rc = jes16_w25q_stream_program_ecp5(&fhal, fat32_stream_cb, &sctx, out_bytes, out_crc32);

    /* Release SPI1 pins to Hi-Z so ECP5 Master SPI boots directly from W25Q128 */
    spi_deinit(spi1);
    gpio_init(JES16_PIN_FPGA_CCLK);    gpio_set_dir(JES16_PIN_FPGA_CCLK,    GPIO_IN);
    gpio_init(JES16_PIN_FPGA_FL_MOSI); gpio_set_dir(JES16_PIN_FPGA_FL_MOSI, GPIO_IN);
    gpio_init(JES16_PIN_FPGA_FL_MISO); gpio_set_dir(JES16_PIN_FPGA_FL_MISO, GPIO_IN);
    gpio_init(JES16_PIN_FPGA_FL_CS_N); gpio_set_dir(JES16_PIN_FPGA_FL_CS_N, GPIO_IN);
    return rc;
}

/* -------------------------------------------------------------------------
 * 3. Board GPIO HAL
 * ------------------------------------------------------------------------- */
static void hw_set_fpga_prog_n(bool high) { gpio_put(JES16_PIN_FPGA_PROG_N, high ? 1 : 0); }
static bool hw_get_fpga_init_n(void)      { return gpio_get(JES16_PIN_FPGA_INIT_N); }
static bool hw_get_fpga_done(void)        { return gpio_get(JES16_PIN_FPGA_DONE); }
static bool hw_sd_card_present(void)      { return !gpio_get(JES16_PIN_SD_CD_N); }
static void hw_set_usb_host_pwr(bool en)  { gpio_put(JES16_PIN_USB_PWR_EN, en ? 1 : 0); }
static bool hw_get_usb_fault_n(void)      { return gpio_get(JES16_PIN_USB_FLG_N); }
static void hw_set_hub_reset_n(bool high) { gpio_put(JES16_PIN_HUB_RST_N, high ? 1 : 0); }
static void hw_delay_ms(uint32_t ms)      { sleep_ms(ms); }

static void hw_sd_spi_claim(bool claim) {
    if (claim) {
        spi_init(spi0, 400 * 1000);
        gpio_set_function(JES16_PIN_SD_MISO, GPIO_FUNC_SPI);
        gpio_set_function(JES16_PIN_SD_CLK,  GPIO_FUNC_SPI);
        gpio_set_function(JES16_PIN_SD_MOSI, GPIO_FUNC_SPI);
        gpio_init(JES16_PIN_SD_CS_N);
        gpio_set_dir(JES16_PIN_SD_CS_N, GPIO_OUT);
        gpio_put(JES16_PIN_SD_CS_N, 1);
    } else {
        /* Strictly tri-state SPI0 so ECP5 Bank 3 owns full 4-bit SDIO cleanly! */
        spi_deinit(spi0);
        gpio_init(JES16_PIN_SD_MISO); gpio_set_dir(JES16_PIN_SD_MISO, GPIO_IN); gpio_disable_pulls(JES16_PIN_SD_MISO);
        gpio_init(JES16_PIN_SD_CS_N); gpio_set_dir(JES16_PIN_SD_CS_N, GPIO_IN); gpio_disable_pulls(JES16_PIN_SD_CS_N);
        gpio_init(JES16_PIN_SD_CLK);  gpio_set_dir(JES16_PIN_SD_CLK,  GPIO_IN); gpio_disable_pulls(JES16_PIN_SD_CLK);
        gpio_init(JES16_PIN_SD_MOSI); gpio_set_dir(JES16_PIN_SD_MOSI, GPIO_IN); gpio_disable_pulls(JES16_PIN_SD_MOSI);
    }
}

static const jes16_sys_hal_t g_hal = {
    .set_fpga_prog_n         = hw_set_fpga_prog_n,
    .get_fpga_init_n         = hw_get_fpga_init_n,
    .get_fpga_done           = hw_get_fpga_done,
    .sd_spi_claim            = hw_sd_spi_claim,
    .sd_card_present         = hw_sd_card_present,
    .sd_read_bitstream       = NULL,
    .flash_program_bitstream = NULL,
    .stream_sd_to_flash      = hw_stream_sd_to_flash,
    .set_usb_host_pwr        = hw_set_usb_host_pwr,
    .get_usb_fault_n         = hw_get_usb_fault_n,
    .set_hub_reset_n         = hw_set_hub_reset_n,
    .delay_ms                = hw_delay_ms,
};

static jes16_hid_kbd_t g_hid_kbd;

/* -------------------------------------------------------------------------
 * 4. Hardware GPIO SPI Mode-0 Master for RP2350B <-> ECP5 Bank 8 IPC Loader
 *    (GPIO0=IPC_CLK, GPIO1=IPC_CS_N, GPIO2=IPC_D0/MOSI, GPIO3=IPC_D1/MISO)
 * ------------------------------------------------------------------------- */
static void hw_ipc_cs(void *ctx, bool active) {
    (void)ctx;
    gpio_put(JES16_PIN_IPC_CS_N, active ? 0 : 1);
    busy_wait_us(1);
}

static void hw_ipc_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) {
    (void)ctx;
    for (uint32_t i = 0u; i < len; i++) {
        uint8_t ob = tx ? tx[i] : 0x00u;
        uint8_t ib = 0u;
        for (int b = 7; b >= 0; b--) {
            gpio_put(JES16_PIN_IPC_D0, (ob >> b) & 1u);
            busy_wait_us(1);
            gpio_put(JES16_PIN_IPC_CLK, 1);
            ib = (uint8_t)((ib << 1) | (gpio_get(JES16_PIN_IPC_D1) ? 1u : 0u));
            busy_wait_us(1);
            gpio_put(JES16_PIN_IPC_CLK, 0);
        }
        if (rx) rx[i] = ib;
    }
}

static const jes16_ipc_hal_t g_ipc_hal = {
    .cs_set   = hw_ipc_cs,
    .spi_txrx = hw_ipc_txrx,
    .ctx      = NULL,
};

static jes16_menu_t g_menu;
static bool         g_in_boot_menu = false;
static queue_t      g_kbd_queue;

typedef struct {
    uint8_t report[8];
} kbd_report_msg_t;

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
static void core1_usb_host_main(void) {
    sleep_ms(50);

    pio_usb_configuration_t pio_cfg = PIO_USB_DEFAULT_CONFIG;
    pio_cfg.pin_dp = JES16_PIN_PIO_USB_DP; /* GPIO30 = DP, GPIO31 = DM */
    pio_cfg.pinout = PIO_USB_PINOUT_DPDM;
    tuh_configure(1, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &pio_cfg);
    tuh_init(1);

    while (true) {
        tuh_task();
    }
}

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
    } else if (itf_protocol == HID_ITF_PROTOCOL_MOUSE) {
        (void)tuh_hid_receive_report(dev_addr, instance);
    }
}

void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t instance) {
    (void)dev_addr;
    (void)instance;
}

void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance,
                                uint8_t const *report, uint16_t len) {
    uint8_t const itf_protocol = tuh_hid_interface_protocol(dev_addr, instance);
    if (itf_protocol == HID_ITF_PROTOCOL_KEYBOARD && report && len >= 8u) {
        kbd_report_msg_t msg;
        memcpy(msg.report, report, 8u);
        (void)queue_try_add(&g_kbd_queue, &msg);
    }
    (void)tuh_hid_receive_report(dev_addr, instance);
}

static void enter_microsd_boot_menu(jes16_sys_state_t *st) {
    if (!hw_get_fpga_done() || !hw_sd_card_present()) return;
    jes16_ipc_set_cpu_hold(&g_ipc_hal, true);
    hw_sd_spi_claim(true);
    rp_sd_ctx_t sd;
    jes16_fat32_t fs;
    if (rp_sd_init(&sd) == 0 && jes16_fat32_mount(&fs, rp_sd_read_sector, &sd) == 0) {
        jes16_menu_load_from_fat32(&g_menu, &fs);
    } else {
        jes16_menu_init(&g_menu);
    }
    hw_sd_spi_claim(false);
    g_in_boot_menu = true;
    jes16_menu_render(&g_menu, &g_ipc_hal);
    (void)st;
}

static void handle_boot_menu_action(jes16_sys_state_t *st, jes16_menu_action_t act) {
    if (act == JES16_MENU_ACT_REDRAW) {
        jes16_menu_render(&g_menu, &g_ipc_hal);
    } else if (act == JES16_MENU_ACT_RESCAN) {
        enter_microsd_boot_menu(st);
    } else if (act == JES16_MENU_ACT_MONITOR) {
        jes16_ipc_set_overlay(&g_ipc_hal, true, false);
        jes16_ipc_set_cpu_hold(&g_ipc_hal, false);
        g_in_boot_menu = false;
    } else if (act == JES16_MENU_ACT_BOOT && g_menu.selected < g_menu.count) {
        hw_sd_spi_claim(true);
        rp_sd_ctx_t sd;
        jes16_fat32_t fs;
        if (rp_sd_init(&sd) == 0 && jes16_fat32_mount(&fs, rp_sd_read_sector, &sd) == 0) {
            hw_sd_spi_claim(false);
            uint32_t loaded = 0u;
            int rc = jes16_menu_boot_item(&g_menu.items[g_menu.selected], st, &g_hal, &g_ipc_hal, &fs, &loaded);
            if (rc == 0) {
                g_in_boot_menu = false;
            } else {
                snprintf(g_menu.status_msg, sizeof(g_menu.status_msg), "Boot error %d (check microSD file)", rc);
                jes16_menu_render(&g_menu, &g_ipc_hal);
            }
        } else {
            hw_sd_spi_claim(false);
        }
    }
}

/*
 * Forward decoded USB HID Keyboard bytes (from J_USBA via PIO-USB Host)
 * either to the On-Screen Boot Menu (while active) or directly into ECP5
 * Goldfish TTY RX (uart1 -> IPC_UART_RX -> gftty RX FIFO)!
 */
static void jes16_usb_kbd_on_report(jes16_sys_state_t *st, const uint8_t report[8]) {
    uint8_t seq[16];
    size_t n = jes16_hid_kbd_process_report(&g_hid_kbd, report, seq, sizeof(seq));
    for (size_t i = 0u; i < n; i++) {
        if (g_in_boot_menu) {
            jes16_menu_action_t act = jes16_menu_handle_byte(&g_menu, seq[i]);
            if (act != JES16_MENU_ACT_NONE) {
                handle_boot_menu_action(st, act);
            }
        } else if (uart_is_writable(uart1)) {
            uart_putc_raw(uart1, (char)seq[i]);
        }
    }
}

int main(void) {
    /* Pico-PIO-USB requires sys_clk to be a multiple of 12 MHz (120 MHz exact!) */
    set_sys_clock_khz(120000, true);

    /* Debug UART0 console header (J_UART: GPIO28=TX, GPIO29=RX, 115200 8N1) */
    uart_init(uart0, 115200);
    gpio_set_function(JES16_PIN_DBG_UART_TX, GPIO_FUNC_UART);
    gpio_set_function(JES16_PIN_DBG_UART_RX, GPIO_FUNC_UART);
    dbg_uart_puts("\r\n[JES-16] RP2350B SysCtrl Rev 0.1 (120 MHz, Dual-CDC + PIO-USB Host)\r\n");

    jes16_hid_kbd_init(&g_hid_kbd);
    queue_init(&g_kbd_queue, sizeof(kbd_report_msg_t), 16u);

    /* Native USB-C J_PWR Device stack (RhPort 0: Dual CDC) */
    tud_init(0);

    gpio_init(JES16_PIN_FPGA_PROG_N); gpio_set_dir(JES16_PIN_FPGA_PROG_N, GPIO_OUT); gpio_put(JES16_PIN_FPGA_PROG_N, 1);
    gpio_init(JES16_PIN_FPGA_INIT_N); gpio_set_dir(JES16_PIN_FPGA_INIT_N, GPIO_IN);
    gpio_init(JES16_PIN_FPGA_DONE);   gpio_set_dir(JES16_PIN_FPGA_DONE,   GPIO_IN);
    gpio_init(JES16_PIN_USB_PWR_EN);  gpio_set_dir(JES16_PIN_USB_PWR_EN,  GPIO_OUT); gpio_put(JES16_PIN_USB_PWR_EN, 0);
    gpio_init(JES16_PIN_USB_FLG_N);   gpio_set_dir(JES16_PIN_USB_FLG_N,   GPIO_IN);  gpio_pull_up(JES16_PIN_USB_FLG_N);
    gpio_init(JES16_PIN_HUB_RST_N);   gpio_set_dir(JES16_PIN_HUB_RST_N,   GPIO_OUT); gpio_put(JES16_PIN_HUB_RST_N, 0);
    gpio_init(JES16_PIN_BTN_RST_N);   gpio_set_dir(JES16_PIN_BTN_RST_N,   GPIO_IN);  gpio_pull_up(JES16_PIN_BTN_RST_N);
    gpio_init(JES16_PIN_BTN_MODE_N);  gpio_set_dir(JES16_PIN_BTN_MODE_N,  GPIO_IN);  gpio_pull_up(JES16_PIN_BTN_MODE_N);
    gpio_init(JES16_PIN_SD_CD_N);     gpio_set_dir(JES16_PIN_SD_CD_N,     GPIO_IN);

    /* Bank 8 IPC SPI Master pins to ECP5 jes16_ipc_sdram_loader */
    gpio_init(JES16_PIN_IPC_CLK);     gpio_set_dir(JES16_PIN_IPC_CLK,     GPIO_OUT); gpio_put(JES16_PIN_IPC_CLK, 0);
    gpio_init(JES16_PIN_IPC_CS_N);    gpio_set_dir(JES16_PIN_IPC_CS_N,    GPIO_OUT); gpio_put(JES16_PIN_IPC_CS_N, 1);
    gpio_init(JES16_PIN_IPC_D0);      gpio_set_dir(JES16_PIN_IPC_D0,      GPIO_OUT); gpio_put(JES16_PIN_IPC_D0, 0);
    gpio_init(JES16_PIN_IPC_D1);      gpio_set_dir(JES16_PIN_IPC_D1,      GPIO_IN);

    /* Bridge ECP5 Goldfish TTY (115200 8N1 on hardware UART1 GPIO8=TX/GPIO9=RX) <-> USB-C CDC0 Console */
    uart_init(uart1, 115200);
    gpio_set_function(JES16_PIN_IPC_UART_TX, GPIO_FUNC_UART);
    gpio_set_function(JES16_PIN_IPC_UART_RX, GPIO_FUNC_UART);

    jes16_sys_state_t state;
    jes16_sys_init(&state, &g_hal);

    /* Start Core 1 PIO-USB Host after USB host power & FE1.1s hub reset are enabled */
    multicore_reset_core1();
    multicore_launch_core1(core1_usb_host_main);

    /* Launch MicroSD On-Screen Boot Menu automatically on power-up if card is inserted */
    sleep_ms(120);
    if (hw_get_fpga_done() && hw_sd_card_present()) {
        enter_microsd_boot_menu(&state);
    }

    uint32_t last_tick_ms = to_ms_since_boot(get_absolute_time());
    bool prev_mode_btn = true;
    bool prev_rst_btn  = true;
    char cli_line[96];
    size_t cli_len = 0u;

    while (true) {
        tud_task();
        jes16_sys_poll_usb_safety(&state, &g_hal);

        /* Drain USB HID Boot Keyboard reports posted by Core 1 PIO-USB Host */
        kbd_report_msg_t kmsg;
        while (queue_try_remove(&g_kbd_queue, &kmsg)) {
            jes16_usb_kbd_on_report(&state, kmsg.report);
        }

        /* 1-second auto-boot countdown tick while Boot Menu is displayed */
        uint32_t now_ms = to_ms_since_boot(get_absolute_time());
        if (g_in_boot_menu && (now_ms - last_tick_ms) >= 1000u) {
            last_tick_ms = now_ms;
            jes16_menu_action_t act = jes16_menu_tick_1s(&g_menu);
            if (act != JES16_MENU_ACT_NONE) handle_boot_menu_action(&state, act);
        }

        /* Front SW_RST: clean hardware reboot of Lattice ECP5 + MC68030 */
        bool cur_rst_btn = gpio_get(JES16_PIN_BTN_RST_N);
        if (prev_rst_btn && !cur_rst_btn) {
            hw_set_fpga_prog_n(false);
            sleep_ms(10);
            hw_set_fpga_prog_n(true);
            sleep_ms(200);
            enter_microsd_boot_menu(&state);
        }
        prev_rst_btn = cur_rst_btn;

        /* CDC Port 0: Boot Menu key input (when active) OR NetBSD/virt68k Goldfish TTY Console bridge */
        while (uart_is_readable(uart1) && tud_cdc_n_connected(0)) {
            uint8_t ch = (uint8_t)uart_getc(uart1);
            tud_cdc_n_write_char(0, (char)ch);
            tud_cdc_n_write_flush(0);
        }
        while (tud_cdc_n_available(0)) {
            uint8_t ch = (uint8_t)tud_cdc_n_read_char(0);
            if (g_in_boot_menu) {
                jes16_menu_action_t act = jes16_menu_handle_byte(&g_menu, ch);
                if (act != JES16_MENU_ACT_NONE) handle_boot_menu_action(&state, act);
            } else if (uart_is_writable(uart1)) {
                uart_putc_raw(uart1, (char)ch);
            }
        }

        /* CDC Port 1: JES-16 System Controller CLI */
        while (tud_cdc_n_available(1)) {
            char c = (char)tud_cdc_n_read_char(1);
            if (c == '\r' || c == '\n') {
                if (cli_len > 0u) {
                    cli_line[cli_len] = '\0';
                    char resp[256];
                    jes16_cli_exec(&state, &g_hal, cli_line, resp, sizeof(resp));
                    tud_cdc_n_write_str(1, resp);
                    tud_cdc_n_write_flush(1);
                    cli_len = 0u;
                }
            } else if (cli_len + 1u < sizeof(cli_line)) {
                cli_line[cli_len++] = c;
            }
        }

        /* Cycle mode on front SW_MODE press */
        bool cur_mode_btn = gpio_get(JES16_PIN_BTN_MODE_N);
        if (prev_mode_btn && !cur_mode_btn) {
            jes16_mode_t next = (jes16_mode_t)((state.active_mode + 1) % JES16_MODE_COUNT);
            jes16_sys_load_mode_from_sd(&state, &g_hal, next);
            sleep_ms(200);
        }
        prev_mode_btn = cur_mode_btn;
    }
    return 0;
}
