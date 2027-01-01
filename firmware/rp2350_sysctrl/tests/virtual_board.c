#include "virtual_board.h"
#include "jes68k_mac_boot.h"
#include <assert.h>
#include <string.h>

vboard_t vb;
uint8_t  vb_whole[VB_WHOLE_BYTES];
uint8_t  vb_mac[VB_MAC_BYTES];

/* ------------------------------------------------------------------ microSD: FAT32, one sector per cluster */
#ifdef VB_LARGE
#define CARD_MAX     49152u
#else
#define CARD_MAX     1024u
#endif
#define CARD_FAT     32u
#define CARD_SECTORS g_sectors
#define CARD_FATSZ   (g_sectors / 128u)
#define CARD_DATA    (CARD_FAT + CARD_FATSZ)

static uint32_t g_sectors = 1024u;
static uint8_t  g_card[CARD_MAX][512];
static uint32_t g_next_cluster;

static void put_le(uint8_t *p, uint32_t v, uint32_t n) { for (uint32_t i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8u * i)); }
static uint8_t *cluster(uint32_t c) { assert(CARD_DATA + c - 2u < CARD_SECTORS); return g_card[CARD_DATA + c - 2u]; }
static void set_fat(uint32_t c, uint32_t next) { put_le(&g_card[CARD_FAT + c / 128u][(c % 128u) * 4u], next, 4u); }

static uint32_t alloc_chain(uint32_t bytes) {
    uint32_t n = (bytes + 511u) / 512u;
    /* behind everything that is in use, also by the console itself */
    for (uint32_t c = g_next_cluster; c < CARD_FATSZ * 128u; c++) {
        const uint8_t *e = &g_card[CARD_FAT + c / 128u][(c % 128u) * 4u];
        if (e[0] | e[1] | e[2] | e[3]) g_next_cluster = c + 1u;
    }
    uint32_t first = g_next_cluster;
    if (n == 0u) n = 1u;
    for (uint32_t i = 0; i < n; i++) {
        set_fat(first + i, i + 1u < n ? first + i + 1u : 0x0FFFFFFFu);
        memset(cluster(first + i), 0, 512u);
    }
    g_next_cluster += n;
    return first;
}

static uint8_t *dir_entry(uint32_t dir, const char *name83, bool create) {
    for (uint32_t off = 0; off < 512u; off += 32u) {
        uint8_t *e = cluster(dir) + off;
        if (memcmp(e, name83, 11u) == 0) return e;
        if (e[0] == 0u) {
            if (!create) return NULL;
            memcpy(e, name83, 11u);
            return e;
        }
    }
    assert(!"directory full");
    return NULL;
}

void vb_card_clear(void) {
    memset(g_card, 0, (size_t)CARD_SECTORS * 512u);
    uint8_t *v = g_card[0];
    put_le(v + 11, 512u, 2u);
    v[13] = 1u;
    put_le(v + 14, CARD_FAT, 2u);
    v[16] = 1u;
    put_le(v + 32, CARD_SECTORS, 4u);
    put_le(v + 36, CARD_FATSZ, 4u);
    put_le(v + 44, 2u, 4u);
    v[510] = 0x55u; v[511] = 0xAAu;
    g_next_cluster = 2u;
    (void)alloc_chain(512u);
}

/* dir = 11 characters as on the card, e.g. "GENESIS    "; NULL = root */
void vb_card_add(const char *dir, const char *name83, const uint8_t *data, uint32_t len) {
    uint32_t d = 2u;
    if (dir) {
        uint8_t *e = dir_entry(2u, dir, true);
        if (e[11] == 0u) {
            e[11] = 0x10u;
            put_le(e + 26, alloc_chain(512u), 2u);
        }
        d = (uint32_t)e[26] | ((uint32_t)e[27] << 8);
    }
    uint8_t *f = dir_entry(d, name83, true);
    uint32_t c = alloc_chain(len);
    f[11] = 0x20u;
    put_le(f + 26, c, 2u);
    put_le(f + 28, len, 4u);
    for (uint32_t off = 0; off < len; off += 512u, c++) memcpy(cluster(c), data + off, len - off < 512u ? len - off : 512u);
}

static int card_read(void *ctx, uint32_t lba, uint8_t out[512]) {
    (void)ctx;
    if (!vb.sd_claimed) vb.violations++;
    vb.card_reads++;
    if (vb.fail_read && --vb.fail_read == 0u) return -1;
    if (!vb.card_in || vb.card_unreadable || lba >= CARD_SECTORS || (vb.bad_lba && lba == vb.bad_lba)) return -1;
    memcpy(out, g_card[lba], 512u);
    return 0;
}

int vb_mount(void *ctx, jes68k_fat32_t *fs) {
    (void)ctx;
    return jes68k_fat32_mount(fs, card_read, NULL);
}

int vb_card_write(void *ctx, uint32_t lba, const uint8_t in[512]) {
    (void)ctx;
    if (!vb.sd_claimed) vb.violations++;
    if (!vb.card_in || vb.card_locked || lba == 0u || lba >= CARD_SECTORS) return -1;
    memcpy(g_card[lba], in, 512u);
    vb.card_writes++;
    if (vb.pull_after && --vb.pull_after == 0u) vb.card_in = false;
    return 0;
}

void vb_card_fill(uint32_t clusters) { (void)alloc_chain(clusters * 512u); }

static int card_peek(void *ctx, uint32_t lba, uint8_t out[512]) { (void)ctx; memcpy(out, g_card[lba], 512u); return 0; }

int32_t vb_card_get(const char *path, uint8_t *out, uint32_t max) {
    jes68k_fat32_t fs;
    jes68k_fat32_file_t f;
    if (jes68k_fat32_mount(&fs, card_peek, NULL) != 0 || jes68k_fat32_open(&fs, path, &f) != 0) return -1;
    return jes68k_fat32_read(&fs, &f, out, max);
}

uint32_t vb_card_where(const char *path) {
    jes68k_fat32_t fs;
    jes68k_fat32_file_t f;
    if (jes68k_fat32_mount(&fs, card_peek, NULL) != 0 || jes68k_fat32_open(&fs, path, &f) != 0) return 0u;
    return CARD_DATA + f.first_cluster - 2u;
}

/* ------------------------------------------------------------------ FPGA */
static bool answers(void) { return vb.prog_n && !vb.foreign[vb.running_mode]; }

static void h_prog(bool high) {
    if (high && !vb.prog_n) {
        if (vb.sd_claimed) vb.violations++;
        vb.running_mode = vb.flash_mode;
        vb.cpu_hold = false;
        vb.configs++;
        if (!vb.keeps_sdram) {
            memset(vb.low, 0xA5, sizeof(vb.low));
            memset(vb.high, 0xA5, sizeof(vb.high));
            if (vb.whole) { memset(vb_whole, 0xA5, sizeof(vb_whole)); memset(vb_mac, 0xA5, sizeof(vb_mac)); }
        }
        memset(vb.kb_ok, 0, sizeof(vb.kb_ok));
    }
    vb.prog_n = high;
}
static bool h_yes(void)        { return true; }
static bool h_card(void)       { return vb.card_in; }
static void h_ignore(bool on)  { (void)on; }
static void h_delay(uint32_t ms) { vb.now_ms += ms; vrtc_pass(ms); if (vb.on_delay) vb.on_delay(); }
static void h_claim(bool claim) {
    if (claim && vb.prog_n && !(answers() && (vb.cpu_hold || vb.running_mode == JES68K_MODE_SEGA_GENESIS || vb.running_mode == JES68K_MODE_TI68K_CAS))) vb.violations++;
    vb.sd_claimed = claim;
}
static int h_reinit(void) { return (vb.card_in && !vb.card_unreadable) ? 0 : -1; }
static int h_validate(jes68k_mode_t mode) { return vb.no_bitstream[mode] ? -13 : 0; }
static int h_stream(jes68k_mode_t mode, uint32_t *bytes, uint32_t *crc) {
    if (vb.prog_n || !vb.sd_claimed) vb.violations++;
    vb.flash_mode = mode;
    vb.flash_loads++;
    *bytes = 1000u;
    *crc = 1u;
    return 0;
}

const jes68k_sys_hal_t vb_hal = {
    .set_fpga_prog_n = h_prog, .get_fpga_init_n = h_yes, .get_fpga_done = h_yes, .sd_spi_claim = h_claim,
    .sd_card_present = h_card, .stream_sd_to_flash = h_stream, .set_usb_host_pwr = h_ignore, .get_usb_fault_n = h_yes,
    .set_hub_reset_n = h_ignore, .delay_ms = h_delay, .sd_reinit = h_reinit, .validate_sd_bitstream = h_validate,
    .rtc_read = vrtc_read, .rtc_write = vrtc_write,
};

static uint8_t *cell(uint32_t a) {
    a &= ~vb.stuck_low;
    if (vb.whole && a - JES68K_MAC_ROM_ADDR < VB_MAC_BYTES) return &vb_mac[a - JES68K_MAC_ROM_ADDR];
    if (vb.whole) return (a < VB_WHOLE_BYTES) ? &vb_whole[a] : NULL;
    if (a < VB_LOW_BYTES) return &vb.low[a];
    if (a >= JES68K_GEN_RAM_ADDR && a < JES68K_GEN_RAM_ADDR + VB_HIGH_BYTES) return &vb.high[a - JES68K_GEN_RAM_ADDR];
    return NULL;
}

static void sdram_write(uint32_t a, uint8_t b) {
    if (!vb.cpu_hold) vb.violations++;
    uint8_t *p = cell(a);
    if (p) *p = b;
    else if (vb.rom_byte && a < JES68K_GEN_ROM_MAX && vb.rom_byte(a) == b) vb.kb_ok[a >> 10]++;
    else vb.wrong++;
}

uint8_t vb_byte(uint32_t a) {
    const uint8_t *p = cell(a);
    if (p) return *p;
    return (vb.rom_byte && a < JES68K_GEN_ROM_MAX && vb.kb_ok[a >> 10] != 0u) ? vb.rom_byte(a) : 0xDEu;
}

uint32_t vb_word(uint32_t a) {
    return ((uint32_t)vb_byte(a) << 24) | ((uint32_t)vb_byte(a + 1u) << 16) | ((uint32_t)vb_byte(a + 2u) << 8) | vb_byte(a + 3u);
}

static void i_cs(void *ctx, bool active) {
    (void)ctx;
    (void)active;
    vb.phase = 0u;
}

static void i_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) {
    (void)ctx;
    vb.link_bytes += len;
    for (uint32_t i = 0; i < len; i++, vb.phase++) {
        uint8_t b = tx ? tx[i] : 0u, r = 0xFFu;
        if (!answers()) {
            if (rx) rx[i] = 0xFFu;
            continue;
        }
        if (vb.phase == 0u) {
            vb.cmd = b;
            vb.acc = 0u;
        } else if (vb.cmd == JES68K_IPC_CMD_STATUS) {
            r = (uint8_t)(0xAEu | (vb.cpu_hold ? 1u : 0u));
        } else if (vb.cmd == JES68K_IPC_CMD_CPU_HOLD) {
            bool hold = (b & 1u) != 0u;
            if (!hold && vb.sd_claimed) vb.violations++;
            if (!hold && vb.cpu_hold) vb.releases++;
            if (hold && !vb.cpu_hold) vb.holds++;
            vb.cpu_hold = hold;
        } else if (vb.cmd == JES68K_IPC_CMD_SET_ADDR) {
            vb.acc = (vb.acc << 8) | b;
            if (vb.phase == 4u) vb.addr = vb.acc & 0x07FFFFFCu;
        } else if (vb.cmd == JES68K_IPC_CMD_WRITE_STREAM) {
            sdram_write(vb.addr++, b);
        } else if (vb.cmd == JES68K_IPC_CMD_READ_WORD) {
            if (vb.phase == 1u) {
                vb.acc = vb_word(vb.addr);
                vb.addr += 4u;
            } else {
                const uint32_t n = (vb.phase - 2u) & 3u;
                if (n == 0u && vb.phase > 2u) { vb.acc = vb_word(vb.addr); vb.addr += 4u; } /* it goes on with the next word */
                r = (uint8_t)(vb.acc >> (24u - 8u * n));
            }
        } else if (vb.cmd == JES68K_IPC_CMD_SET_OVERLAY) {
            vb.overlay_en    = (b & 1u) != 0u;
            vb.bootrom_unmap = (b & 2u) != 0u;
        } else if (vb.cmd == JES68K_IPC_CMD_TTY_WRITE) {
            if (vb.screen_len + 1u < sizeof(vb.screen)) vb.screen[vb.screen_len++] = (char)b;
        } else if (vb.cmd == JES68K_IPC_CMD_HID_EVENT) {
            vb.acc = (vb.acc << 8) | b;
            if ((vb.phase & 3u) == 0u && vb.events < 64u) vb.event[vb.events++] = vb.acc;
        } else if (vb.cmd == JES68K_IPC_CMD_DISK_AREA) {
            if (!vb.cpu_hold) vb.violations++;
            vb.acc = (vb.acc << 8) | b;
            if (vb.phase == 4u) vb.disk_start = vb.acc;
            if (vb.phase == 8u) { vb.disk_secs = vb.acc; vb.disk_sets++; }
        } else if (vb.cmd == JES68K_IPC_CMD_SET_CLOCK) {
            if (!vb.cpu_hold) vb.violations++;
            vb.clock_ns = vb.phase == 1u ? b : (vb.clock_ns << 8) | b;
            if (vb.phase == 8u) { vb.clocks++; vb.clock_ms = vb.now_ms; }
        } else if (vb.cmd == JES68K_IPC_CMD_HID_INPUT) {
            if (vb.phase == 1u) vb.pads[0] = (uint16_t)(b << 8);
            if (vb.phase == 2u) vb.pads[0] |= b;
            if (vb.phase == 3u) vb.pads[1] = (uint16_t)(b << 8);
            if (vb.phase == 4u) vb.pads[1] |= b;
        }
        if (rx) rx[i] = r;
    }
}

const jes68k_ipc_hal_t vb_ipc = { .cs_set = i_cs, .spi_txrx = i_txrx, .ctx = NULL };

void vb_clear_screen(void) {
    memset(vb.screen, 0, sizeof(vb.screen));
    vb.screen_len = 0u;
}

bool vb_on_screen(const char *text) { return strstr(vb.screen, text) != NULL; }

void vb_reset(jes68k_mode_t running) {
    memset(&vb, 0, sizeof(vb));
    vb.prog_n        = true;
    vb.flash_mode    = running;
    vb.running_mode  = running;
    vb.card_in       = true;
    vrtc_reset();
    g_sectors        = 1024u;
    vb_card_clear();
}

void vb_large(void) {
    vb.whole  = true;
    g_sectors = CARD_MAX;
    vb_card_clear();
}
