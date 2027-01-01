/*
 * Unit Tests for JES-68K RP2350B System Controller:
 *  - Unbrickable microSD SPI0 -> ECP5 QSPI Flash bitstream loader sequencing
 *  - Bus-contention proof: RP2350B NEVER claims SD SPI0 while FPGA_PROGRAM_N is HIGH
 *  - ECP5 sync-word validation (0xBD 0xB3) & CRC-32 tracking
 *  - USB-A / J_ACC AP2171 overcurrent fault latch & immediate shutdown
 */

#include "jes68k_hw.h"
#include "jes68k_bt.h"
#include "jes68k_cli.h"
#include "jes68k_fat32.h"
#include "jes68k_hid_kbd.h"
#include "jes68k_menu.h"
#include "jes68k_w25q.h"
#include "virtual_board.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    bool     fpga_prog_n;
    bool     fpga_init_n;
    bool     fpga_done;
    bool     sd_claimed;
    bool     sd_present;
    bool     usb_pwr;
    bool     usb_fault_n;
    bool     hub_rst_n;
    bool     ipc_cpu_hold;
    bool     contention_detected;
    bool     corrupt_bitstream;
    bool     missing_mode_file;
    bool     core1_started;
    uint32_t prog_n_low_pulses;
    uint32_t delay_ms_total;
    uint32_t flash_writes;
    uint8_t  flashed[4096];
    uint32_t flashed_len;
} mock_sys_t;

static mock_sys_t g_m;

static void m_prog_n(bool hi) {
    if (hi && g_m.sd_claimed) {
        /* FATAL HARDWARE CONTENTION: released FPGA before RP2350B tri-stated SD SPI0! */
        g_m.contention_detected = true;
    }
    if (!hi && g_m.fpga_prog_n) {
        g_m.prog_n_low_pulses++;
    }
    g_m.fpga_prog_n = hi;
}
static bool m_init_n(void) { return g_m.fpga_init_n; }
static bool m_done(void)   { return g_m.fpga_done; }
static void m_sd_claim(bool c) {
    if (c && g_m.fpga_prog_n && !g_m.ipc_cpu_hold) {
        /* FATAL HARDWARE CONTENTION: RP2350B claimed SD bus while FPGA was active & not holding CPU/SD! */
        g_m.contention_detected = true;
    }
    g_m.sd_claimed = c;
}
static bool m_sd_present(void) { return g_m.sd_present; }
static int m_sd_read(jes68k_mode_t mode, uint8_t *buf, uint32_t max_len, uint32_t *out_len) {
    assert(g_m.sd_claimed && !g_m.fpga_prog_n);
    uint32_t len = 128u;
    if (len > max_len) return -1;
    memset(buf, 0xFF, len);
    if (!g_m.corrupt_bitstream) {
        buf[8] = 0xBDu;
        buf[9] = 0xB3u;
    }
    buf[16] = (uint8_t)mode;
    *out_len = len;
    return 0;
}
static int m_flash_prog(const uint8_t *buf, uint32_t len) {
    assert(!g_m.fpga_prog_n); /* FPGA MUST stay in reset during SPI Flash programming! */
    memcpy(g_m.flashed, buf, len);
    g_m.flashed_len = len;
    g_m.flash_writes++;
    return 0;
}
static void m_usb_pwr(bool en)  { g_m.usb_pwr = en; }
static bool m_usb_flt_n(void)   { return g_m.usb_fault_n; }
static void m_hub_rst(bool hi)  { g_m.hub_rst_n = hi; }
static void m_delay_ms(uint32_t ms) { g_m.delay_ms_total += ms; }
static int  m_validate_sd(jes68k_mode_t mode) { (void)mode; return g_m.missing_mode_file ? -13 : 0; }
static void m_start_core1(void) { g_m.core1_started = true; }

static uint32_t mock_random32(void) { static uint32_t x = 0x2545F491u; x ^= x << 13; x ^= x >> 17; return x ^= x << 5; }

static const jes68k_sys_hal_t MOCK_HAL = {
    .random32                   = mock_random32,
    .set_fpga_prog_n         = m_prog_n,
    .get_fpga_init_n         = m_init_n,
    .get_fpga_done           = m_done,
    .sd_spi_claim            = m_sd_claim,
    .sd_card_present         = m_sd_present,
    .sd_read_bitstream       = m_sd_read,
    .flash_program_bitstream = m_flash_prog,
    .set_usb_host_pwr        = m_usb_pwr,
    .get_usb_fault_n         = m_usb_flt_n,
    .set_hub_reset_n         = m_hub_rst,
    .delay_ms                = m_delay_ms,
    .validate_sd_bitstream   = m_validate_sd,
    .start_usb_host_core     = m_start_core1,
};

static void reset_mock(void) {
    memset(&g_m, 0, sizeof(g_m));
    g_m.fpga_prog_n = true;
    g_m.fpga_init_n = true;
    g_m.fpga_done   = true;
    g_m.sd_present  = true;
    g_m.usb_fault_n = true;
}

/* -------------------------------------------------------------------------
 * Virtual MBR + FAT32 SD Card & Virtual Winbond W25Q128JVSIQ Flash Models
 * ------------------------------------------------------------------------- */
typedef struct {
    uint8_t *img;
    uint32_t sectors;
} vdisk_t;

static int vdisk_read_sector(void *ctx, uint32_t lba, uint8_t out[512]) {
    const vdisk_t *d = (const vdisk_t *)ctx;
    if (lba >= d->sectors) return -1;
    memcpy(out, d->img + (size_t)lba * 512u, 512u);
    return 0;
}

static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void build_virtual_fat32(vdisk_t *d, const char *name83_11, const uint8_t *payload, uint32_t plen) {
    const uint32_t part_lba = 32u, rsv = 32u, nfats = 2u, fatsz = 16u, spc = 4u;
    const uint32_t fat0 = part_lba + rsv, data_lba = fat0 + nfats * fatsz;
    memset(d->img, 0, (size_t)d->sectors * 512u);

    /* MBR @ LBA 0 */
    d->img[446 + 4] = 0x0Cu;
    put_le32(&d->img[446 + 8], part_lba);
    put_le32(&d->img[446 + 12], d->sectors - part_lba);
    d->img[510] = 0x55u; d->img[511] = 0xAAu;

    /* FAT32 VBR @ part_lba */
    uint8_t *v = &d->img[part_lba * 512u];
    put_le16(&v[11], 512u);
    v[13] = (uint8_t)spc;
    put_le16(&v[14], (uint16_t)rsv);
    v[16] = (uint8_t)nfats;
    put_le32(&v[36], fatsz);
    put_le32(&v[44], 2u); /* root cluster = 2 */
    v[510] = 0x55u; v[511] = 0xAAu;

    /* FAT entries: cl 2=/, cl 3=/JES68K, cl 4=/JES68K/BIT, cl 5..=file */
    uint8_t *f = &d->img[fat0 * 512u];
    put_le32(&f[0], 0x0FFFFFF8u); put_le32(&f[4], 0x0FFFFFFFu);
    put_le32(&f[8], 0x0FFFFFFFu); put_le32(&f[12], 0x0FFFFFFFu); put_le32(&f[16], 0x0FFFFFFFu);

    uint8_t *cl2 = &d->img[(data_lba + 0u * spc) * 512u];
    memcpy(cl2, "JES68K     ", 11u); cl2[11] = 0x10u; put_le16(&cl2[26], 3u);

    uint8_t *cl3 = &d->img[(data_lba + 1u * spc) * 512u];
    memcpy(cl3, "BIT        ", 11u); cl3[11] = 0x10u; put_le16(&cl3[26], 4u);

    uint8_t *cl4 = &d->img[(data_lba + 2u * spc) * 512u];
    memcpy(cl4, name83_11, 11u); cl4[11] = 0x20u; put_le16(&cl4[26], 5u); put_le32(&cl4[28], plen);

    uint32_t cl_bytes = spc * 512u;
    uint32_t n_cl = (plen + cl_bytes - 1u) / cl_bytes;
    for (uint32_t c = 0u; c < n_cl; c++) {
        uint32_t cur = 5u + c;
        put_le32(&f[cur * 4u], (c + 1u < n_cl) ? (cur + 1u) : 0x0FFFFFFFu);
        uint32_t chunk = (plen - c * cl_bytes > cl_bytes) ? cl_bytes : (plen - c * cl_bytes);
        memcpy(&d->img[(data_lba + (cur - 2u) * spc) * 512u], payload + c * cl_bytes, chunk);
    }
}

typedef struct {
    uint8_t  mem[65536];
    bool     cs;
    bool     wel;
    uint8_t  cmd;
    uint32_t addr;
    uint32_t phase;
    uint32_t erases;
    uint32_t page_progs;
} vw25q_t;

static void vw25q_cs(void *ctx, bool act) {
    vw25q_t *fl = (vw25q_t *)ctx;
    if (!act && fl->cs) {
        if (fl->cmd == 0x20u || fl->cmd == 0x02u) fl->wel = false;
        fl->cmd = 0u; fl->phase = 0u;
    }
    fl->cs = act;
}

static void vw25q_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) {
    vw25q_t *fl = (vw25q_t *)ctx;
    for (uint32_t i = 0u; i < len; i++) {
        uint8_t b = tx ? tx[i] : 0xFFu;
        uint8_t r = 0xFFu;
        if (fl->phase == 0u) {
            fl->cmd = b; fl->addr = 0u;
            if (b == 0x06u) fl->wel = true;
        } else if (fl->cmd == 0x9Fu) {
            if (fl->phase == 1u) r = JES68K_W25Q128_JEDEC_MFR;
            else if (fl->phase == 2u) r = JES68K_W25Q128_JEDEC_TYPE;
            else if (fl->phase == 3u) r = JES68K_W25Q128_JEDEC_CAP;
        } else if (fl->cmd == 0x05u) {
            r = 0x00u; /* Ready */
        } else if (fl->cmd == 0x20u || fl->cmd == 0x02u || fl->cmd == 0x03u) {
            if (fl->phase <= 3u) {
                fl->addr = (fl->addr << 8) | b;
                if (fl->cmd == 0x20u && fl->phase == 3u && fl->wel) {
                    uint32_t base = fl->addr & ~0xFFFu;
                    if (base + 4096u <= sizeof(fl->mem)) {
                        memset(fl->mem + base, 0xFF, 4096u);
                        fl->erases++;
                    }
                }
            } else if (fl->cmd == 0x02u && fl->wel) {
                uint32_t off = fl->phase - 4u;
                uint32_t paddr = (fl->addr & ~0xFFu) | ((fl->addr + off) & 0xFFu);
                if (paddr < sizeof(fl->mem)) fl->mem[paddr] &= b; /* Real NOR flash AND behavior! */
                if (off == 0u) fl->page_progs++;
            } else if (fl->cmd == 0x03u) {
                uint32_t raddr = fl->addr + (fl->phase - 4u);
                if (raddr < sizeof(fl->mem)) r = fl->mem[raddr];
            }
        }
        if (rx) rx[i] = r;
        fl->phase++;
    }
}

typedef struct {
    const jes68k_fat32_t *fs;
    jes68k_fat32_file_t  *file;
} test_stream_t;

static int32_t test_fat_stream(void *ctx, uint8_t *buf, uint32_t max_len) {
    test_stream_t *ts = (test_stream_t *)ctx;
    return jes68k_fat32_read(ts->fs, ts->file, buf, max_len);
}

/* Virtual ECP5 Bank 8 jes68k_ipc_sdram_loader SPI slave matching RTL byte-for-byte */
typedef struct {
    uint8_t  sdram[16384];
    char     tty_out[4096];
    uint32_t tty_len;
    uint32_t cur_addr;
    uint8_t  cmd;
    uint32_t phase;
    uint32_t w_acc;
    uint32_t r_word;
    bool     cpu_hold;
    bool     overlay_en;
    bool     bootrom_unmap;
    bool     cs;
    uint16_t hid_pad1;
    uint16_t hid_pad2;
    uint8_t  hid_mouse_btn;
    int8_t   hid_mouse_dx;
    int8_t   hid_mouse_dy;
    uint32_t hid_packets;
    uint32_t evt[32];
    uint32_t evt_n;
    uint32_t area_first, disk_start, disk_secs;
} vipc_t;

static void vipc_cs(void *ctx, bool act) {
    vipc_t *s = (vipc_t *)ctx;
    if (!act) { s->cmd = 0u; s->phase = 0u; }
    s->cs = act;
}

static void vipc_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) {
    vipc_t *s = (vipc_t *)ctx;
    for (uint32_t i = 0u; i < len; i++) {
        uint8_t b = tx ? tx[i] : 0x00u;
        uint8_t r = 0xFFu;
        if (s->phase == 0u) {
            s->cmd = b;
            /* Byte 0 MISO returns live status_byte cleanly (V4-M5 Byte-0 MISO parity!) */
            r = (uint8_t)(0xAEu | (s->cpu_hold ? 1u : 0u));
        } else if (s->cmd == JES68K_IPC_CMD_STATUS) {
            r = (uint8_t)(0xAEu | (s->cpu_hold ? 1u : 0u));
        } else if (s->cmd == JES68K_IPC_CMD_CPU_HOLD) {
            bool nh = (b & 1u) != 0u;
            if (!nh && g_m.sd_claimed) g_m.contention_detected = true;
            s->cpu_hold = nh;
            g_m.ipc_cpu_hold = nh;
        } else if (s->cmd == JES68K_IPC_CMD_SET_ADDR) {
            s->w_acc = (s->w_acc << 8) | b;
            if (s->phase == 4u) s->cur_addr = s->w_acc & 0x07FFFFFCu;
        } else if (s->cmd == JES68K_IPC_CMD_WRITE_STREAM) {
            if (s->cur_addr < sizeof(s->sdram)) s->sdram[s->cur_addr] = b;
            s->cur_addr++;
        } else if (s->cmd == JES68K_IPC_CMD_READ_WORD) {
            if (s->phase == 1u) {
                uint32_t a = s->cur_addr & ~3u;
                s->r_word = ((uint32_t)s->sdram[a] << 24) | ((uint32_t)s->sdram[a + 1u] << 16) |
                            ((uint32_t)s->sdram[a + 2u] << 8) | (uint32_t)s->sdram[a + 3u];
                s->cur_addr += 4u;
            } else if (s->phase >= 2u && s->phase <= 5u) {
                r = (uint8_t)(s->r_word >> (24u - 8u * (s->phase - 2u)));
            }
        } else if (s->cmd == JES68K_IPC_CMD_SET_OVERLAY) {
            if (b & 0x80u) {
                s->overlay_en    = (b & 1u) != 0u;
                s->bootrom_unmap = (b & 2u) != 0u;
            }
        } else if (s->cmd == JES68K_IPC_CMD_TTY_WRITE) {
            if (s->tty_len + 1u < sizeof(s->tty_out)) {
                s->tty_out[s->tty_len++] = (char)b;
                s->tty_out[s->tty_len]   = '\0';
            }
        } else if (s->cmd == JES68K_IPC_CMD_HID_INPUT) {
            if (s->phase == 1u) s->hid_pad1 = (uint16_t)((b & 0x0Fu) << 8);
            else if (s->phase == 2u) s->hid_pad1 |= b;
            else if (s->phase == 3u) s->hid_pad2 = (uint16_t)((b & 0x0Fu) << 8);
            else if (s->phase == 4u) s->hid_pad2 |= b;
            else if (s->phase == 5u) s->hid_mouse_btn = b & 0x07u;
            else if (s->phase == 6u) s->hid_mouse_dx = (int8_t)b;
            else if (s->phase == 7u) { s->hid_mouse_dy = (int8_t)b; s->hid_packets++; }
        }
        else if (s->cmd == JES68K_IPC_CMD_DISK_AREA) {
            s->w_acc = (s->w_acc << 8) | b;
            if (s->phase == 4u) s->area_first = s->w_acc;
            if (s->phase == 8u) { s->disk_start = s->area_first; s->disk_secs = s->w_acc; if (!s->cpu_hold) g_m.contention_detected = true; }
        }
        else if (s->cmd == JES68K_IPC_CMD_HID_EVENT) {
            s->w_acc = (s->w_acc << 8) | b;
            if ((s->phase & 3u) == 0u && s->evt_n < 32u) s->evt[s->evt_n++] = s->w_acc;
        }
        if (rx) rx[i] = r;
        s->phase++;
    }
}

typedef struct {
    char     tty[128];
    uint32_t tty_len;
    uint8_t  last_hid_code;
    bool     last_hid_pressed;
    uint32_t hid_events;
    int8_t   mouse_dx, mouse_dy, mouse_wheel;
    uint8_t  mouse_btn;
    uint32_t mouse_events;
    uint16_t pads[2];
} test_bt_cap_t;

static void test_bt_on_tty(void *ctx, const uint8_t *data, size_t len) {
    test_bt_cap_t *c = (test_bt_cap_t *)ctx;
    for (size_t i = 0u; i < len && c->tty_len + 1u < sizeof(c->tty); i++) {
        c->tty[c->tty_len++] = (char)data[i];
    }
    c->tty[c->tty_len] = '\0';
}
static void test_bt_on_hid_key(void *ctx, uint8_t code, uint8_t mods, bool pressed) {
    (void)mods;
    test_bt_cap_t *c = (test_bt_cap_t *)ctx;
    c->last_hid_code = code;
    c->last_hid_pressed = pressed;
    c->hid_events++;
}
static void test_bt_on_mouse(void *ctx, int8_t dx, int8_t dy, int8_t wheel, uint8_t buttons) {
    test_bt_cap_t *c = (test_bt_cap_t *)ctx;
    c->mouse_dx = dx; c->mouse_dy = dy; c->mouse_wheel = wheel; c->mouse_btn = buttons;
    c->mouse_events++;
}
static void test_bt_on_pad(void *ctx, uint8_t player, uint16_t mask) {
    test_bt_cap_t *c = (test_bt_cap_t *)ctx;
    if (player < 2u) c->pads[player] = mask;
}

int main(void) {
    jes68k_sys_state_t st;

    /* Test 1: Clean boot + load every mode from microSD with ZERO bus contention */
    reset_mock();
    jes68k_sys_init(&st, &MOCK_HAL);
    assert(st.usb_power_enabled && g_m.hub_rst_n && !st.usb_fault_latched);

    for (int m = 0; m < JES68K_MODE_COUNT; m++) {
        int rc = jes68k_sys_load_mode_from_sd(&st, &MOCK_HAL, (jes68k_mode_t)m);
        assert(rc == 0);
        assert(st.fpga_configured);
        assert(st.active_mode == (jes68k_mode_t)m);
        assert(!g_m.sd_claimed);
        assert(g_m.fpga_prog_n);
        assert(!g_m.contention_detected);
        assert(st.last_bitstream_crc32 != 0u);
    }
    assert(g_m.flash_writes == (uint32_t)JES68K_MODE_COUNT);
    assert(g_m.delay_ms_total >= 20u); /* >= 5 ms post-FPGA_DONE por_cnt wait per load! */
    printf("  [PASS] All 4 modes (virt68k, Mac System 7, Genesis, TI-68k) loaded with >=5ms por_cnt wait & 0 contention\n");

    /* Test 2: Corrupt bitstream rejected BEFORE erasing/programming flash */
    reset_mock();
    g_m.corrupt_bitstream = true;
    jes68k_sys_init(&st, &MOCK_HAL);
    assert(jes68k_sys_load_mode_from_sd(&st, &MOCK_HAL, JES68K_MODE_MAC_SYSTEM7) == -4);
    assert(g_m.flash_writes == 0u);
    assert(!g_m.sd_claimed && !g_m.contention_detected);
    printf("  [PASS] Corrupt bitstream missing ECP5 0xBDB3 sync rejected prior to flash write\n");

    /* OpenBSD has a design of its own. With the wrong mode it would be started on Linux's. */
    {
        static jes68k_menu_t mm;
        static const char cfg[] = "[OpenBSD]\nmode=mvme147\nbitstream=/JES68K/BIT/MVME147.BIT\nkernel=/OPENBSD/OPENBSD.BIN\n"
                                  "bootinfo=/OPENBSD/MVMEROM.BIN\nbootinfo_addr=0x02000000\ndisk=/OPENBSD/ROOT.IMG\noverlay=false\n";
        assert(jes68k_menu_parse_cfg(&mm, cfg, sizeof(cfg) - 1u) == 0 && mm.count == 1);
        assert(mm.items[0].mode == JES68K_MODE_MVME147 && mm.items[0].bootinfo_addr == 0x02000000u);
        assert(strcmp(jes68k_mode_sd_path(mm.items[0].mode), mm.items[0].bitstream) == 0);
        assert(strcmp(jes68k_mode_name(JES68K_MODE_MVME147), "OpenBSD/mvme68k (MVME147)") == 0);
        printf("  [PASS] OpenBSD's menu entry loads MVME147.BIT, not VIRT68K.BIT\n");
    }

    /* Test 3: Missing microSD or missing .BIT file handled safely WITHOUT pulling FPGA_PROG_N=0! */
    reset_mock();
    g_m.sd_present = false;
    jes68k_sys_init(&st, &MOCK_HAL);
    assert(st.fpga_configured);
    assert(jes68k_sys_load_mode_from_sd(&st, &MOCK_HAL, JES68K_MODE_NETBSD_VIRT68K) == -2);
    assert(g_m.prog_n_low_pulses == 0u && st.fpga_configured); /* Running FPGA NOT wiped! */
    assert(!g_m.sd_claimed && !g_m.contention_detected);

    reset_mock();
    g_m.missing_mode_file = true;
    jes68k_sys_init(&st, &MOCK_HAL);
    assert(jes68k_sys_load_mode_from_sd(&st, &MOCK_HAL, JES68K_MODE_MAC_SYSTEM7) == -13);
    assert(g_m.prog_n_low_pulses == 0u && st.fpga_configured); /* Running FPGA NOT wiped! */
    printf("  [PASS] Missing microSD or missing .BIT file aborted BEFORE pulling FPGA_PROG_N=0\n");

    /* Test 4: AP2171 USB overcurrent fault immediately cuts host power & resets FE1.1s hub */
    reset_mock();
    jes68k_sys_init(&st, &MOCK_HAL);
    assert(st.usb_power_enabled);
    g_m.usb_fault_n = false;
    jes68k_sys_poll_usb_safety(&st, &MOCK_HAL);
    assert(!st.usb_power_enabled && st.usb_fault_latched && !g_m.usb_pwr && !g_m.hub_rst_n);
    printf("  [PASS] USB-A / J_ACC overcurrent fault triggers immediate power shutdown\n");

    /* Test 5: USB HID Boot Keyboard -> VT100/ANSI stream translator for HDMI console */
    jes68k_hid_kbd_t kbd;
    jes68k_hid_kbd_init(&kbd);
    uint8_t out[16];
    uint8_t rpt_r[8]      = { 0x00, 0x00, 0x15, 0, 0, 0, 0, 0 }; /* 'r' */
    uint8_t rpt_hold[8]   = { 0x00, 0x00, 0x15, 0, 0, 0, 0, 0 }; /* still held -> 0 bytes */
    uint8_t rpt_up[8]     = { 0x00, 0x00, 0x52, 0, 0, 0, 0, 0 }; /* Arrow Up -> ESC[A */
    uint8_t rpt_ctrlc[8]  = { 0x01, 0x00, 0x06, 0, 0, 0, 0, 0 }; /* Ctrl-C -> 0x03 */
    uint8_t rpt_sh_a[8]   = { 0x02, 0x00, 0x04, 0, 0, 0, 0, 0 }; /* Shift+A -> 'A' */
    uint8_t rpt_rel[8]    = { 0 };
    assert(jes68k_hid_kbd_process_report(&kbd, rpt_r, out, sizeof(out)) == 1u && out[0] == 'r');
    assert(jes68k_hid_kbd_process_report(&kbd, rpt_hold, out, sizeof(out)) == 0u);
    assert(jes68k_hid_kbd_process_report(&kbd, rpt_rel, out, sizeof(out)) == 0u);
    assert(jes68k_hid_kbd_process_report(&kbd, rpt_up, out, sizeof(out)) == 3u && memcmp(out, "\x1B[A", 3) == 0);
    assert(jes68k_hid_kbd_process_report(&kbd, rpt_ctrlc, out, sizeof(out)) == 1u && out[0] == 0x03u);
    assert(jes68k_hid_kbd_process_report(&kbd, rpt_sh_a, out, sizeof(out)) == 1u && out[0] == 'A');
    printf("  [PASS] USB HID keyboard -> VT100/ANSI stream translator (ASCII/Ctrl-C/Arrows) verified\n");

    /* Test 6: Zero-malloc MBR+FAT32 SD Card -> 4 KB Streaming W25Q128 Flash (24 KB multi-cluster ECP5 bitstream!) */
    uint8_t *sd_raw = (uint8_t *)calloc(512u, 512u);
    assert(sd_raw != NULL);
    vdisk_t vdisk = { .img = sd_raw, .sectors = 512u };
    uint8_t big_bit[24576];
    for (uint32_t i = 0u; i < sizeof(big_bit); i++) big_bit[i] = (uint8_t)((i * 37u) ^ 0xA5u);
    big_bit[16] = 0xBDu; big_bit[17] = 0xB3u; /* Valid Lattice ECP5 sync preamble */
    build_virtual_fat32(&vdisk, "VIRT68K BIT", big_bit, (uint32_t)sizeof(big_bit));

    jes68k_fat32_t fs;
    jes68k_fat32_file_t f;
    assert(jes68k_fat32_mount(&fs, vdisk_read_sector, &vdisk) == 0);
    assert(jes68k_fat32_open(&fs, "/JES68K/BIT/VIRT68K.BIT", &f) == 0);
    assert(f.size_bytes == sizeof(big_bit));

    vw25q_t vfl;
    memset(&vfl, 0, sizeof(vfl));
    memset(vfl.mem, 0xFF, sizeof(vfl.mem));
    const jes68k_w25q_hal_t fhal = { .cs_set = vw25q_cs, .spi_txrx = vw25q_txrx, .ctx = &vfl };
    test_stream_t ts = { .fs = &fs, .file = &f };
    uint32_t prog_bytes = 0u, prog_crc = 0u;
    assert(jes68k_w25q_stream_program_ecp5(&fhal, test_fat_stream, &ts, &prog_bytes, &prog_crc) == 0);
    assert(prog_bytes == sizeof(big_bit));
    assert(prog_crc == jes68k_crc32(big_bit, (uint32_t)sizeof(big_bit)));
    assert(vfl.erases == 6u && vfl.page_progs == 96u);
    assert(memcmp(vfl.mem, big_bit, sizeof(big_bit)) == 0);
    printf("  [PASS] MBR+FAT32 -> 4KB streaming W25Q128 erase/program/verify (24KB, 6 sectors, CRC-32 match) verified\n");

    /* The same bitstream once more wears nothing out; one changed byte costs one sector */
    const uint32_t first_crc = prog_crc;
    for (uint32_t changed = 0u; changed < 2u; changed++) {
        if (changed) vfl.mem[9000] ^= 0x40u;
        assert(jes68k_fat32_open(&fs, "/JES68K/BIT/VIRT68K.BIT", &f) == 0);
        assert(jes68k_w25q_stream_program_ecp5(&fhal, test_fat_stream, &ts, &prog_bytes, &prog_crc) == 0);
        assert(vfl.erases == 6u + changed && vfl.page_progs == 96u + 16u * changed && prog_crc == first_crc);
    }
    printf("  [PASS] Flash sectors that are right already are left alone\n");

    /* Test 7: Corrupt bitstream in FAT32 rejected BEFORE erasing a single flash sector! */
    big_bit[16] = 0x00u; big_bit[17] = 0x00u;
    build_virtual_fat32(&vdisk, "BADBIT  BIT", big_bit, 4096u);
    assert(jes68k_fat32_open(&fs, "/JES68K/BIT/BADBIT.BIT", &f) == 0);
    uint32_t prev_erases = vfl.erases;
    assert(jes68k_w25q_stream_program_ecp5(&fhal, test_fat_stream, &ts, &prog_bytes, &prog_crc) == -3);
    assert(vfl.erases == prev_erases); /* ZERO sectors erased! */
    free(sd_raw);
    printf("  [PASS] Corrupt FAT32 bitstream rejected prior to W25Q128 sector erase (unbrickable proof)\n");

    /* Test 8: USB-CDC Port 1 System Controller CLI commands */
    reset_mock();
    jes68k_sys_init(&st, &MOCK_HAL);
    char resp[256];
    assert(jes68k_cli_exec(&st, &MOCK_HAL, "help", resp, sizeof(resp)) == 0 && strstr(resp, "mode netbsd") != NULL);
    assert(jes68k_cli_exec(&st, &MOCK_HAL, "mode genesis", resp, sizeof(resp)) == 0 && st.active_mode == JES68K_MODE_SEGA_GENESIS);
    assert(jes68k_cli_exec(&st, &MOCK_HAL, "status", resp, sizeof(resp)) == 0 && strstr(resp, "Sega Genesis") != NULL);
    assert(jes68k_cli_exec(&st, &MOCK_HAL, "usb off", resp, sizeof(resp)) == 0 && !st.usb_power_enabled);
    assert(!g_m.core1_started);
    assert(jes68k_cli_exec(&st, &MOCK_HAL, "usb on", resp, sizeof(resp)) == 0 && st.usb_power_enabled && g_m.core1_started);
    printf("  [PASS] USB-CDC1 System Controller CLI (help/status/mode/usb + Core 1 launch) verified\n");

    /* Test 9: MicroSD On-Screen Boot Menu + FAT32 listdir + Virtual ECP5 SPI IPC SDRAM Loader */
    {
        reset_mock();
        jes68k_sys_init(&st, &MOCK_HAL);
        static vipc_t vipc;
        memset(&vipc, 0, sizeof(vipc));
        vipc.overlay_en = true;
        const jes68k_ipc_hal_t ipc_hal = { .cs_set = vipc_cs, .spi_txrx = vipc_txrx, .ctx = &vipc };

        /* 9a. Parse MENU.CFG + test interactive Arrow / j / k / 1-9 / Countdown FSM + VT100 render */
        const char *cfg =
            "default=0\n"
            "timeout=3\n"
            "[NetBSD/virt68k 11.1]\n"
            "mode=virt68k\n"
            "kernel=/JES68K/BIT/BRINGUP.BIN\n"
            "load_addr=0x00000100\n"
            "overlay=false\n"
            "unmap_bootrom=true\n"
            "[Classic Mac System 7]\n"
            "mode=mac\n"
            "rom=/MAC/MACROM.BIN\n"
            "load_addr=0x00001000\n"
            "overlay=false\n"
            "unmap_bootrom=false\n";
        jes68k_menu_t menu;
        assert(jes68k_menu_parse_cfg(&menu, cfg, strlen(cfg)) == 0);
        assert(menu.count == 2u && menu.selected == 0u && menu.timeout_sec == 3u);
        assert(menu.items[0].load_addr == 0x100u && !menu.items[0].overlay_en && menu.items[0].unmap_bootrom);
        assert(menu.items[1].mode == JES68K_MODE_MAC_SYSTEM7 && menu.items[1].load_addr == 0x1000u);

        /* Countdown tick 3 -> 2 -> 1 -> BOOT */
        assert(jes68k_menu_tick_1s(&menu) == JES68K_MENU_ACT_REDRAW && menu.timeout_sec == 2u);
        assert(jes68k_menu_tick_1s(&menu) == JES68K_MENU_ACT_REDRAW && menu.timeout_sec == 1u);
        assert(jes68k_menu_tick_1s(&menu) == JES68K_MENU_ACT_BOOT && !menu.countdown_active);

        /* Arrow Down (ESC[B) selects item 1, Arrow Up (ESC[A) returns to 0, '2' selects+boots item 1 */
        assert(jes68k_menu_handle_byte(&menu, 0x1Bu) == JES68K_MENU_ACT_NONE);
        assert(jes68k_menu_handle_byte(&menu, '[')   == JES68K_MENU_ACT_NONE);
        assert(jes68k_menu_handle_byte(&menu, 'B')   == JES68K_MENU_ACT_REDRAW && menu.selected == 1u);
        assert(jes68k_menu_handle_byte(&menu, 0x1Bu) == JES68K_MENU_ACT_NONE);
        assert(jes68k_menu_handle_byte(&menu, '[')   == JES68K_MENU_ACT_NONE);
        assert(jes68k_menu_handle_byte(&menu, 'A')   == JES68K_MENU_ACT_REDRAW && menu.selected == 0u);

        /* Render ANSI/VT100 menu over IPC_CMD_TTY_WRITE -> verify HDMI VT100 stream! */
        jes68k_menu_render(&menu, &ipc_hal);
        assert(strstr(vipc.tty_out, "MicroSD Boot Menu") != NULL);
        assert(strstr(vipc.tty_out, "NetBSD/virt68k 11.1") != NULL);
        assert(strstr(vipc.tty_out, "Classic Mac System 7") != NULL);

        /* 9b. FAT32 listdir + full end-to-end jes68k_menu_boot_item() -> SPI IPC SDRAM load & readback verify! */
        uint8_t *sd2 = (uint8_t *)calloc(512u, 512u);
        assert(sd2 != NULL);
        vdisk_t vd2 = { .img = sd2, .sectors = 512u };
        uint8_t kernel[520];
        for (uint32_t i = 0u; i < sizeof(kernel); i++) kernel[i] = (uint8_t)(0xA0u + (i & 0x3Fu));
        kernel[0] = 0x03u; kernel[1] = 0xFFu; kernel[2] = 0xFFu; kernel[3] = 0xF0u; /* MC68030 SSP */
        build_virtual_fat32(&vd2, "BRINGUP BIN", kernel, (uint32_t)sizeof(kernel));

        jes68k_fat32_t fs2;
        assert(jes68k_fat32_mount(&fs2, vdisk_read_sector, &vd2) == 0);
        jes68k_fat32_dirent_t ents[8];
        uint32_t ecnt = 0u;
        assert(jes68k_fat32_listdir(&fs2, "/JES68K/BIT", ents, 8u, &ecnt) == 0);
        assert(ecnt == 1u && strcmp(ents[0].name, "BRINGUP.BIN") == 0 && ents[0].size_bytes == sizeof(kernel));

        assert(jes68k_ipc_get_status(&ipc_hal) == 0xAEu);
        uint32_t loaded_bytes = 0u;
        assert(jes68k_menu_boot_item(&menu.items[0], &st, &MOCK_HAL, &ipc_hal, &fs2, &loaded_bytes) == 0);
        assert(loaded_bytes == sizeof(kernel));
        assert(memcmp(&vipc.sdram[0x100], kernel, sizeof(kernel)) == 0);
        assert(!vipc.overlay_en && vipc.bootrom_unmap);
        assert(!vipc.cpu_hold && !g_m.sd_claimed && !g_m.contention_detected);
        assert(vipc.disk_start == 0u && vipc.disk_secs == JES68K_DISK_WHOLE_CARD);

        /* 9c. disk=FILE: the system gets the sectors of that file as its disk, and is not started without it */
        const uint32_t data_lba = 32u + 32u + 2u * 16u;
        const char *with_disk = "[NetBSD]\nmode=virt68k\nkernel=/JES68K/BIT/BRINGUP.BIN\ndisk=/NETBSD/ROOT.IMG\noverlay=false\nunmap_bootrom=true\n";
        assert(jes68k_menu_parse_cfg(&menu, with_disk, strlen(with_disk)) == 0 && strcmp(menu.items[0].disk, "/NETBSD/ROOT.IMG") == 0);
        assert(jes68k_menu_boot_item(&menu.items[0], &st, &MOCK_HAL, &ipc_hal, &fs2, &loaded_bytes) == -29);
        assert(vipc.cpu_hold && !g_m.sd_claimed);
        strcpy(menu.items[0].disk, "/JES68K/BIT/BRINGUP.BIN");
        assert(jes68k_menu_boot_item(&menu.items[0], &st, &MOCK_HAL, &ipc_hal, &fs2, &loaded_bytes) == 0);
        assert(vipc.disk_start == data_lba + 3u * 4u && vipc.disk_secs == 1u); /* 520 bytes: one whole sector */
        assert(!vipc.cpu_hold && !g_m.contention_detected);
        menu.items[0].disk[0] = '\0';                                          /* the whole card again */
        assert(jes68k_menu_boot_item(&menu.items[0], &st, &MOCK_HAL, &ipc_hal, &fs2, &loaded_bytes) == 0);
        assert(vipc.disk_start == 0u && vipc.disk_secs == JES68K_DISK_WHOLE_CARD);

        /* seed_addr: 32 new random bytes for the kernel at every start, in the 8 longs at that address and nowhere else */
        const char *with_seed = "[Linux]\nmode=virt68k\nkernel=/JES68K/BIT/BRINGUP.BIN\nseed_addr=0x00000400\noverlay=false\n";
        assert(jes68k_menu_parse_cfg(&menu, with_seed, strlen(with_seed)) == 0 && menu.items[0].seed_addr == 0x400u);
        uint8_t seed[2][32];
        for (int k = 0; k < 2; k++) {
            memset(vipc.sdram, 0xDE, sizeof(vipc.sdram));
            assert(jes68k_menu_boot_item(&menu.items[0], &st, &MOCK_HAL, &ipc_hal, &fs2, &loaded_bytes) == 0);
            memcpy(seed[k], &vipc.sdram[0x400], 32u);
            assert(vipc.sdram[0x3FF] == 0xDEu && vipc.sdram[0x420] == 0xDEu);
            for (int i = 0; i < 32; i += 4) assert(memcmp(&seed[k][i], "\xDE\xDE\xDE\xDE", 4u) != 0);
        }
        assert(memcmp(seed[0], seed[1], 32u) != 0);
        printf("  [PASS] seed_addr in MENU.CFG: the kernel gets new random bytes at every start\n");

        /* A file of 150 clusters, whose table entries lie in two sectors of the FAT: in one piece, then not */
        static uint8_t big[150u * 2048u];
        uint8_t *sd3 = (uint8_t *)calloc(1024u, 512u);
        assert(sd3 != NULL);
        vdisk_t vd3 = { .img = sd3, .sectors = 1024u };
        build_virtual_fat32(&vd3, "ROOT    IMG", big, (uint32_t)sizeof(big));
        jes68k_fat32_t fs3;
        jes68k_fat32_file_t f3;
        uint32_t at = 0u, n = 0u;
        assert(jes68k_fat32_mount(&fs3, vdisk_read_sector, &vd3) == 0 && jes68k_fat32_open(&fs3, "/JES68K/BIT/ROOT.IMG", &f3) == 0);
        assert(jes68k_fat32_in_one_piece(&fs3, &f3, &at, &n) == 0 && at == data_lba + 3u * 4u && n == 600u);
        uint8_t *fat3 = &sd3[(32u + 32u) * 512u];
        for (uint32_t cl = 5u; cl < 155u; cl += 7u) {                          /* any link that leads elsewhere, also the last */
            uint8_t keep[4];
            memcpy(keep, &fat3[cl * 4u], 4u);
            put_le32(&fat3[cl * 4u], cl == 5u ? 0x0FFFFFFFu : 5u);
            assert(jes68k_fat32_in_one_piece(&fs3, &f3, &at, &n) == -2);
            memcpy(&fat3[cl * 4u], keep, 4u);
        }
        assert(jes68k_fat32_in_one_piece(&fs3, &f3, &at, &n) == 0);
        put_le32(&fat3[153u * 4u], 160u);                                       /* its last cluster is somewhere else */
        assert(jes68k_fat32_in_one_piece(&fs3, &f3, &at, &n) == -2);
        strcpy(menu.items[0].payload, "/JES68K/BIT/ROOT.IMG");
        strcpy(menu.items[0].disk, "/JES68K/BIT/ROOT.IMG");
        assert(jes68k_menu_boot_item(&menu.items[0], &st, &MOCK_HAL, &ipc_hal, &fs3, &loaded_bytes) == -30);
        assert(vipc.cpu_hold && !g_m.sd_claimed);

        /* A menu with all the 16 entries that fit is longer than 2 KB, and the last one has to be there too */
        static char list[4096];
        size_t len = 0u;
        for (int k = 1; k <= 16; k++)
            len += (size_t)snprintf(list + len, sizeof(list) - len, "[System number %d of the sixteen in this menu]\nmode=virt68k\nbitstream=/JES68K/BIT/VIRT68K.BIT\n"
                                    "kernel=/SYSTEM%02d/KERNEL.BIN\ndisk=/SYSTEM%02d/ROOT.IMG\nseed_addr=0x00369500\noverlay=false\nunmap_bootrom=true\n\n", k, k, k);
        assert(len > 2048u && len < sizeof(list));
        memset(sd3, 0, 1024u * 512u);
        build_virtual_fat32(&vd3, "UNUSED  BIN", (const uint8_t *)list, (uint32_t)len);
        uint8_t *menu_cfg = &sd3[(data_lba + 1u * 4u) * 512u + 32u];            /* the same file as /JES68K/MENU.CFG */
        memcpy(menu_cfg, &sd3[(data_lba + 2u * 4u) * 512u], 32u);
        memcpy(menu_cfg, "MENU    CFG", 11u);
        assert(jes68k_fat32_mount(&fs3, vdisk_read_sector, &vd3) == 0);
        jes68k_menu_t long_menu;
        assert(jes68k_menu_load_from_fat32(&long_menu, &fs3) == 0);
        assert(long_menu.count == 16u && strcmp(long_menu.items[15].disk, "/SYSTEM16/ROOT.IMG") == 0 && long_menu.items[15].unmap_bootrom);
        free(sd3);
        free(sd2);
        printf("  [PASS] disk=FILE in MENU.CFG: the system sees only that file of the card, in one piece, or it is not started\n");
        printf("  [PASS] MicroSD Boot Menu (MENU.CFG, FAT32 listdir, ANSI VT100, SPI IPC SDRAM load & verify) verified\n");
    }

    /* Test 10: First-Class Built-In Bluetooth 5.2 (Classic BR/EDR + BLE) + Unified HID/Gamepad/Mouse/SPP */
    {
        test_bt_cap_t cap;
        memset(&cap, 0, sizeof(cap));
        const jes68k_bt_sink_t bt_sink = {
            .on_tty_bytes     = test_bt_on_tty,
            .on_hid_key       = test_bt_on_hid_key,
            .on_mouse_event   = test_bt_on_mouse,
            .on_gamepad_state = test_bt_on_pad,
            .on_led_update    = NULL,
            .ctx              = &cap,
        };

        jes68k_bt_t bt;
        jes68k_bt_init(&bt, &bt_sink);
        assert(bt.radio_enabled && bt.classic_enabled && bt.ble_enabled);
        assert(jes68k_bt_connected_count(&bt) == 0u);

        const uint8_t mac_kbd[6] = { 0xD4, 0x11, 0x22, 0x33, 0x44, 0x01 };
        const uint8_t mac_mse[6] = { 0xE5, 0x11, 0x22, 0x33, 0x44, 0x02 };
        const uint8_t mac_ds4[6] = { 0xA0, 0x5A, 0x5A, 0x16, 0x00, 0x01 };
        const uint8_t mac_xbx[6] = { 0xB8, 0x27, 0xEB, 0x16, 0x00, 0x02 };
        const uint8_t mac_nus[6] = { 0xC0, 0xDE, 0x4A, 0x16, 0x00, 0x05 };

        assert(jes68k_bt_pair_device(&bt, mac_kbd, JES68K_BT_TRANS_CLASSIC, JES68K_BT_DEV_KEYBOARD, JES68K_PAD_PROFILE_GENERIC, "Apple Wireless Keyboard", -44) == 0);
        assert(jes68k_bt_pair_device(&bt, mac_mse, JES68K_BT_TRANS_BLE, JES68K_BT_DEV_MOUSE, JES68K_PAD_PROFILE_GENERIC, "Logitech MX BLE Mouse", -48) == 1);
        assert(jes68k_bt_pair_device(&bt, mac_ds4, JES68K_BT_TRANS_CLASSIC, JES68K_BT_DEV_GAMEPAD, JES68K_PAD_PROFILE_DS4, "DualShock 4 Wireless", -42) == 2);
        assert(jes68k_bt_pair_device(&bt, mac_xbx, JES68K_BT_TRANS_BLE, JES68K_BT_DEV_GAMEPAD, JES68K_PAD_PROFILE_XBOX, "Xbox Wireless BLE", -46) == 3);
        assert(jes68k_bt_pair_device(&bt, mac_nus, JES68K_BT_TRANS_BLE, JES68K_BT_DEV_CONSOLE, JES68K_PAD_PROFILE_GENERIC, "BLE NUS Console", -50) == 4);
        assert(jes68k_bt_connected_count(&bt) == 5u);
        assert(jes68k_bt_connected_gamepads(&bt) == 2u);
        assert(bt.devices[2].player_slot == 0u && bt.devices[3].player_slot == 1u);

        /* Verify all 3 Game Controller Decoders (Generic/8BitDo, Xbox BLE, DualShock 4) -> Canonical 12-bit Mask */
        const uint8_t gen_rep[5] = { 0xFF, 0x00, 0x0F, 0x07, 0x02 }; /* Right+Up + A|B|C + Start */
        uint16_t gm = jes68k_bt_decode_gamepad_report(JES68K_PAD_PROFILE_GENERIC, gen_rep, sizeof(gen_rep));
        assert((gm & (JES68K_PAD_RIGHT | JES68K_PAD_UP | JES68K_PAD_A | JES68K_PAD_B | JES68K_PAD_C | JES68K_PAD_START)) ==
                     (JES68K_PAD_RIGHT | JES68K_PAD_UP | JES68K_PAD_A | JES68K_PAD_B | JES68K_PAD_C | JES68K_PAD_START));

        const uint8_t ds4_rep[8] = { 0x80, 0x80, 0x80, 0x80, 0x82, 0x20, 0x00, 0x00 }; /* Hat=2(Right), Triangle(0x80=X), Options(0x20=Start) */
        uint16_t dm = jes68k_bt_ingest_gamepad_report(&bt, 0u, JES68K_PAD_PROFILE_DS4, ds4_rep, sizeof(ds4_rep));
        assert((dm & (JES68K_PAD_RIGHT | JES68K_PAD_X | JES68K_PAD_START)) == (JES68K_PAD_RIGHT | JES68K_PAD_X | JES68K_PAD_START));
        assert(bt.pad_state[0] == dm);

        uint8_t xbx_rep[16];
        memset(xbx_rep, 0, sizeof(xbx_rep));
        xbx_rep[1] = 0x80; xbx_rep[3] = 0x80; /* Centered stick */
        xbx_rep[12] = 5u;    /* Hat=5 (Down) */
        xbx_rep[13] = 0x01u; /* A -> JES68K_PAD_B */
        xbx_rep[14] = 0x08u; /* Menu -> JES68K_PAD_START */
        uint16_t xm = jes68k_bt_ingest_gamepad_report(&bt, 1u, JES68K_PAD_PROFILE_XBOX, xbx_rep, sizeof(xbx_rep));
        assert((xm & (JES68K_PAD_DOWN | JES68K_PAD_B | JES68K_PAD_START)) == (JES68K_PAD_DOWN | JES68K_PAD_B | JES68K_PAD_START));
        assert(bt.pad_state[1] == xm);

        /* Verify BT Keyboard, Mouse & Console RX ingestion + LED patterns */
        const uint8_t bt_kbd_a[8] = { 0x02, 0x00, 0x04, 0, 0, 0, 0, 0 }; /* Shift+A -> 'A' */
        assert(jes68k_bt_ingest_kbd_report(&bt, bt_kbd_a) == 1u && bt.rx_kbd_reports == 1u);
        assert(cap.hid_events == 2u && cap.last_hid_code == 0x04u && cap.last_hid_pressed); /* Shift first, then A */
        const uint8_t bt_kbd_ctrl[8] = { 0x01, 0x00, 0, 0, 0, 0, 0, 0 }; /* A and Shift up, Ctrl alone down */
        assert(jes68k_bt_ingest_kbd_report(&bt, bt_kbd_ctrl) == 0u);
        assert(cap.hid_events == 5u && cap.last_hid_code == 0xE1u && !cap.last_hid_pressed); /* A up, Ctrl down, Shift up */
        const uint8_t bt_kbd_none[8] = { 0 };
        assert(jes68k_bt_ingest_kbd_report(&bt, bt_kbd_none) == 0u);
        assert(cap.hid_events == 6u && cap.last_hid_code == 0xE0u && !cap.last_hid_pressed);
        const uint8_t bt_mse[4] = { JES68K_MOUSE_BTN_LEFT, (uint8_t)(int8_t)-14, (uint8_t)(int8_t)22, 0 };
        jes68k_bt_ingest_mouse_report(&bt, bt_mse, sizeof(bt_mse));
        assert(bt.rx_mouse_reports == 1u && cap.mouse_events == 1u && cap.mouse_btn == JES68K_MOUSE_BTN_LEFT && cap.mouse_dx == -14 && cap.mouse_dy == 22);
        jes68k_bt_ingest_console_rx(&bt, (const uint8_t *)"ls\r", 3u);
        assert(bt.rx_console_bytes == 3u && strcmp(cap.tty, "Als\r") == 0);
        assert(cap.pads[0] == dm && cap.pads[1] == xm);

        assert(jes68k_bt_led_state(&bt, 100u) == true);  /* Connected -> solid ON */
        jes68k_bt_unpair_all(&bt);
        assert(jes68k_bt_connected_count(&bt) == 0u);
        jes68k_bt_set_scanning(&bt, true);
        assert(jes68k_bt_led_state(&bt, 0u) == true && jes68k_bt_led_state(&bt, 250u) == false); /* 2 Hz scan blink */
        jes68k_bt_set_radio(&bt, false, false);
        assert(jes68k_bt_led_state(&bt, 0u) == false);

        /* Verify Boot Menu BT Gamepad navigation + [B] BT Pairing + IPC 0x08 CMD_HID_INPUT! */
        jes68k_menu_t bmenu;
        const char *mcfg = "default=0\ntimeout=0\n[NetBSD 11]\nmode=virt68k\n[Genesis]\nmode=genesis\n";
        assert(jes68k_menu_parse_cfg(&bmenu, mcfg, strlen(mcfg)) == 0);
        assert(jes68k_menu_handle_gamepad(&bmenu, JES68K_PAD_DOWN, 0u) == JES68K_MENU_ACT_REDRAW && bmenu.selected == 1u);
        assert(jes68k_menu_handle_gamepad(&bmenu, JES68K_PAD_DOWN, JES68K_PAD_DOWN) == JES68K_MENU_ACT_NONE); /* Edge-triggered! */
        assert(jes68k_menu_handle_gamepad(&bmenu, 0u, JES68K_PAD_DOWN) == JES68K_MENU_ACT_NONE);
        assert(jes68k_menu_handle_gamepad(&bmenu, JES68K_PAD_START, 0u) == JES68K_MENU_ACT_BOOT);
        assert(jes68k_menu_handle_byte(&bmenu, 'b') == JES68K_MENU_ACT_BT_PAIR);

        static vipc_t vipc_bt;
        memset(&vipc_bt, 0, sizeof(vipc_bt));
        const jes68k_ipc_hal_t ipc_bt = { .cs_set = vipc_cs, .spi_txrx = vipc_txrx, .ctx = &vipc_bt };
        jes68k_ipc_send_hid_input(&ipc_bt, dm, xm, JES68K_MOUSE_BTN_LEFT, -14, 22);
        assert(vipc_bt.hid_packets == 1u && vipc_bt.hid_pad1 == dm && vipc_bt.hid_pad2 == xm);
        assert(vipc_bt.hid_mouse_btn == JES68K_MOUSE_BTN_LEFT && vipc_bt.hid_mouse_dx == -14 && vipc_bt.hid_mouse_dy == 22);

        /* Keyboard and mouse for graphical systems: one word per event, numbered as Linux does it */
        assert(jes68k_hid_to_evdev(0x04u) == 30u && jes68k_hid_to_evdev(0x1Du) == 44u);   /* A, Z */
        assert(jes68k_hid_to_evdev(0x1Eu) == 2u  && jes68k_hid_to_evdev(0x27u) == 11u);   /* 1, 0 */
        assert(jes68k_hid_to_evdev(0x28u) == 28u && jes68k_hid_to_evdev(0x29u) == 1u);    /* Return, Escape */
        assert(jes68k_hid_to_evdev(0x3Au) == 59u && jes68k_hid_to_evdev(0x45u) == 88u);   /* F1, F12 */
        assert(jes68k_hid_to_evdev(0x4Fu) == 106u && jes68k_hid_to_evdev(0x52u) == 103u); /* Right, Up */
        assert(jes68k_hid_to_evdev(0xE1u) == 42u && jes68k_hid_to_evdev(0xE6u) == 100u);  /* left Shift, right Alt */
        assert(jes68k_hid_to_evdev(0x00u) == 0u && jes68k_hid_to_evdev(0xFFu) == 0u);
        jes68k_ipc_send_key(&ipc_bt, 0x04u, true);
        jes68k_ipc_send_key(&ipc_bt, 0xFFu, true);                                        /* unknown: nothing */
        assert(vipc_bt.evt_n == 2u && vipc_bt.evt[0] == 0x101E0001u && vipc_bt.evt[1] == 0u);
        vipc_bt.evt_n = 0u;
        jes68k_ipc_send_mouse(&ipc_bt, -5, 7, 0, JES68K_MOUSE_BTN_LEFT, 0u);               /* moved and pressed */
        assert(vipc_bt.evt_n == 4u && vipc_bt.evt[0] == 0x2000FFFBu && vipc_bt.evt[1] == 0x20010007u);
        assert(vipc_bt.evt[2] == 0x11100001u && vipc_bt.evt[3] == 0u);
        vipc_bt.evt_n = 0u;
        jes68k_ipc_send_mouse(&ipc_bt, 0, 0, -1, JES68K_MOUSE_BTN_RIGHT, JES68K_MOUSE_BTN_LEFT); /* wheel, left up, right down */
        assert(vipc_bt.evt_n == 4u && vipc_bt.evt[0] == 0x2008FFFFu && vipc_bt.evt[1] == 0x11100000u);
        assert(vipc_bt.evt[2] == 0x11110001u && vipc_bt.evt[3] == 0u);
        vipc_bt.evt_n = 0u;
        jes68k_ipc_send_mouse(&ipc_bt, 0, 0, 0, 0u, 0u);                                  /* nothing changed */
        assert(vipc_bt.evt_n == 0u);
        jes68k_ipc_set_addr(&ipc_bt, 0x07FFFFFCu);
        assert(vipc_bt.cur_addr == 0x07FFFFFCu);

        /* Verify CLI Bluetooth commands (jes68k_cli_exec_ext) */
        reset_mock();
        jes68k_sys_init(&st, &MOCK_HAL);
        char bt_resp[384];
        jes68k_bt_set_radio(&bt, true, true);
        assert(jes68k_cli_exec_ext(&st, &MOCK_HAL, &bt, "bt status", bt_resp, sizeof(bt_resp)) == 0 && strstr(bt_resp, "bt_radio=ON") != NULL);
        assert(jes68k_cli_exec_ext(&st, &MOCK_HAL, &bt, "bt pair", bt_resp, sizeof(bt_resp)) == 0 && bt.scanning && bt.discoverable);
        assert(jes68k_cli_exec_ext(&st, &MOCK_HAL, &bt, "bt scan", bt_resp, sizeof(bt_resp)) == 0 && bt.scanning);
        assert(jes68k_cli_exec_ext(&st, &MOCK_HAL, &bt, "bt clear", bt_resp, sizeof(bt_resp)) == 0 && jes68k_bt_connected_count(&bt) == 0u);
        assert(jes68k_cli_exec_ext(&st, &MOCK_HAL, &bt, "bt list", bt_resp, sizeof(bt_resp)) == 0 && strstr(bt_resp, "no paired") != NULL);
        assert(jes68k_cli_exec_ext(&st, &MOCK_HAL, &bt, "bt off", bt_resp, sizeof(bt_resp)) == 0 && !bt.radio_enabled);
        assert(jes68k_cli_exec_ext(&st, &MOCK_HAL, &bt, "bt on", bt_resp, sizeof(bt_resp)) == 0 && bt.radio_enabled);
        printf("  [PASS] Built-in Bluetooth 5.2 (Classic+BLE HID/Gamepad/Mouse/NUS, IPC 0x08, Menu & CLI) verified\n");
    }

    printf("ALL JES-68K RP2350B SYSTEM CONTROLLER UNIT TESTS PASSED!\n");
#ifdef WITH_DOCK_TESTS /* the one image for the Cortex-M33 (test-cosim) also runs the dock's own tests */
    extern int test_dock_bus_main(void);
    extern int test_dock_commands_main(void);
    if (test_dock_bus_main() != 0 || test_dock_commands_main() != 0) return 1;
#endif
    if (test_dock_client_main() != 0) return 1;
    if (test_boot_menu_main() != 0) return 1;
    return test_clock_menu_main();
}
