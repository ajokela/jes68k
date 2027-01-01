#include "jes68k_mac_boot.h"
#include "jes68k_menu.h"
#include "jes68k_genesis_boot.h"
#include "jes68k_rtc.h"
#include "jes68k_ti.h"
#include "jes68k_hid_kbd.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * 1. RP2350B <-> ECP5 SPI IPC SDRAM Loader & Console Bridge
 * ========================================================================= */

uint8_t jes68k_ipc_get_status(const jes68k_ipc_hal_t *ipc) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx) return 0u;
    uint8_t tx[2] = { JES68K_IPC_CMD_STATUS, 0x00u };
    uint8_t rx[2] = { 0u, 0u };
    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, tx, rx, 2u);
    ipc->cs_set(ipc->ctx, false);
    return rx[1];
}

void jes68k_ipc_set_cpu_hold(const jes68k_ipc_hal_t *ipc, bool hold) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx) return;
    uint8_t tx[2] = { JES68K_IPC_CMD_CPU_HOLD, hold ? 0x01u : 0x00u };
    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, tx, NULL, 2u);
    ipc->cs_set(ipc->ctx, false);
}

bool jes68k_ipc_acquire_cpu_hold(
    const jes68k_ipc_hal_t *ipc,
    void                 (*delay_ms)(uint32_t ms),
    uint32_t               timeout_ms
) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx) return false;
    uint32_t tries = (delay_ms && timeout_ms > 0u) ? (timeout_ms + 1u) : 4u;
    for (uint32_t t = 0u; t < tries; t++) {
        jes68k_ipc_set_cpu_hold(ipc, true);
        uint8_t st = jes68k_ipc_get_status(ipc);
        if ((st & (JES68K_IPC_STAT_MAGIC_MASK | JES68K_IPC_STAT_HOLD_ACTIVE)) ==
            (JES68K_IPC_STAT_MAGIC | JES68K_IPC_STAT_HOLD_ACTIVE)) {
            return true;
        }
        if (delay_ms && (t + 1u) < tries) {
            delay_ms(1u);
        }
    }
    return false;
}

void jes68k_ipc_set_addr(const jes68k_ipc_hal_t *ipc, uint32_t sdram_addr) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx) return;
    uint8_t tx[5] = {
        JES68K_IPC_CMD_SET_ADDR,
        (uint8_t)((sdram_addr >> 24) & 0xFFu),
        (uint8_t)((sdram_addr >> 16) & 0xFFu),
        (uint8_t)((sdram_addr >> 8)  & 0xFFu),
        (uint8_t)(sdram_addr & 0xFFu),
    };
    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, tx, NULL, 5u);
    ipc->cs_set(ipc->ctx, false);
}

void jes68k_ipc_write_stream(const jes68k_ipc_hal_t *ipc, const uint8_t *data, uint32_t len) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx || !data || len == 0u) return;
    uint8_t cmd = JES68K_IPC_CMD_WRITE_STREAM;
    uint32_t rem = len & 3u;
    uint8_t pad[3] = { 0u, 0u, 0u };

    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, &cmd, NULL, 1u);
    ipc->spi_txrx(ipc->ctx, data, NULL, len);
    if (rem != 0u) {
        ipc->spi_txrx(ipc->ctx, pad, NULL, 4u - rem);
    }
    ipc->cs_set(ipc->ctx, false);
}

int jes68k_ipc_read_word(const jes68k_ipc_hal_t *ipc, uint32_t sdram_addr, uint32_t *out_word) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx || !out_word) return -1;
    jes68k_ipc_set_addr(ipc, sdram_addr);
    uint8_t tx[6] = { JES68K_IPC_CMD_READ_WORD, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
    uint8_t rx[6] = { 0u };
    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, tx, rx, 6u);
    ipc->cs_set(ipc->ctx, false);
    *out_word = ((uint32_t)rx[2] << 24) | ((uint32_t)rx[3] << 16) |
                ((uint32_t)rx[4] << 8)  | (uint32_t)rx[5];
    return 0;
}

void jes68k_ipc_read_stream(const jes68k_ipc_hal_t *ipc, uint32_t sdram_addr, uint8_t *dst, uint32_t len) {
    static const uint8_t cmd[2] = { JES68K_IPC_CMD_READ_WORD, 0x00u };
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx || !dst || len == 0u) return;
    jes68k_ipc_set_addr(ipc, sdram_addr);
    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, cmd, NULL, 2u);
    ipc->spi_txrx(ipc->ctx, NULL, dst, len);
    ipc->cs_set(ipc->ctx, false);
}

void jes68k_ipc_set_overlay(const jes68k_ipc_hal_t *ipc, bool overlay_en, bool bootrom_unmap) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx) return;
    uint8_t flags = 0x80u | (overlay_en ? 0x01u : 0x00u) | (bootrom_unmap ? 0x02u : 0x00u);
    uint8_t tx[2] = { JES68K_IPC_CMD_SET_OVERLAY, flags };
    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, tx, NULL, 2u);
    ipc->cs_set(ipc->ctx, false);
}

void jes68k_ipc_set_disk_area(const jes68k_ipc_hal_t *ipc, uint32_t first_sector, uint32_t sectors) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx) return;
    const uint8_t tx[9] = {
        JES68K_IPC_CMD_DISK_AREA,
        (uint8_t)(first_sector >> 24), (uint8_t)(first_sector >> 16), (uint8_t)(first_sector >> 8), (uint8_t)first_sector,
        (uint8_t)(sectors >> 24), (uint8_t)(sectors >> 16), (uint8_t)(sectors >> 8), (uint8_t)sectors
    };
    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, tx, NULL, sizeof(tx));
    ipc->cs_set(ipc->ctx, false);
}

void jes68k_ipc_set_clock(const jes68k_ipc_hal_t *ipc, uint64_t ns) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx) return;
    uint8_t tx[9] = { JES68K_IPC_CMD_SET_CLOCK };
    for (uint32_t i = 0u; i < 8u; i++) tx[1u + i] = (uint8_t)(ns >> (56u - 8u * i));
    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, tx, NULL, sizeof(tx));
    ipc->cs_set(ipc->ctx, false);
}

void jes68k_ipc_tty_write(const jes68k_ipc_hal_t *ipc, const char *data, uint32_t len) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx || !data || len == 0u) return;
    uint8_t cmd = JES68K_IPC_CMD_TTY_WRITE;
    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, &cmd, NULL, 1u);
    ipc->spi_txrx(ipc->ctx, (const uint8_t *)data, NULL, len);
    ipc->cs_set(ipc->ctx, false);
}

void jes68k_ipc_tty_puts(const jes68k_ipc_hal_t *ipc, const char *str) {
    if (!str) return;
    jes68k_ipc_tty_write(ipc, str, (uint32_t)strlen(str));
}

void jes68k_ipc_send_hid_input(
    const jes68k_ipc_hal_t *ipc,
    uint16_t               pad1_mask,
    uint16_t               pad2_mask,
    uint8_t                mouse_btn,
    int8_t                 mouse_dx,
    int8_t                 mouse_dy
) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx) return;
    uint8_t pkt[8] = {
        JES68K_IPC_CMD_HID_INPUT,
        (uint8_t)((pad1_mask >> 8) & 0x0Fu),
        (uint8_t)(pad1_mask & 0xFFu),
        (uint8_t)((pad2_mask >> 8) & 0x0Fu),
        (uint8_t)(pad2_mask & 0xFFu),
        (uint8_t)(mouse_btn & 0x07u),
        (uint8_t)mouse_dx,
        (uint8_t)mouse_dy
    };
    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, pkt, NULL, (uint32_t)sizeof(pkt));
    ipc->cs_set(ipc->ctx, false);
}

/* One event: {type[31:28], code[27:16], value[15:0]}; type 1 = key/button, 2 = relative movement, 0 = end of report */
#define EVT(type, code, value) (((uint32_t)(type) << 28) | ((uint32_t)(code) << 16) | (uint16_t)(value))
#define EVT_SYN   EVT(0u, 0u, 0u)
#define REL_WHEEL 8u
#define BTN_LEFT  0x110u /* right and middle follow */

void jes68k_ipc_send_events(const jes68k_ipc_hal_t *ipc, const uint32_t *ev, uint32_t n) {
    uint8_t pkt[1u + 4u * 8u];
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx || n > 8u) return;
    pkt[0] = JES68K_IPC_CMD_HID_EVENT;
    for (uint32_t i = 0u; i < n; i++) {
        for (uint32_t b = 0u; b < 4u; b++) pkt[1u + 4u * i + b] = (uint8_t)(ev[i] >> (24u - 8u * b));
    }
    ipc->cs_set(ipc->ctx, true);
    ipc->spi_txrx(ipc->ctx, pkt, NULL, 1u + 4u * n);
    ipc->cs_set(ipc->ctx, false);
}

void jes68k_ipc_send_key(const jes68k_ipc_hal_t *ipc, uint8_t hid_usage, bool pressed) {
    uint16_t code = jes68k_hid_to_evdev(hid_usage);
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx || code == 0u) return;
    const uint32_t ev[2] = { EVT(1u, code, pressed ? 1u : 0u), EVT_SYN };
    jes68k_ipc_send_events(ipc, ev, 2u);
}

void jes68k_ipc_send_mouse(
    const jes68k_ipc_hal_t *ipc,
    int8_t                 dx,
    int8_t                 dy,
    int8_t                 wheel,
    uint8_t                buttons,
    uint8_t                prev_buttons
) {
    if (!ipc || !ipc->cs_set || !ipc->spi_txrx) return;
    uint32_t ev[8];
    uint32_t n = 0u;
    if (dx)    ev[n++] = EVT(2u, 0u, dx);
    if (dy)    ev[n++] = EVT(2u, 1u, dy);
    if (wheel) ev[n++] = EVT(2u, REL_WHEEL, wheel);
    for (uint32_t b = 0u; b < 3u; b++) {
        if (((buttons ^ prev_buttons) >> b) & 1u) ev[n++] = EVT(1u, BTN_LEFT + b, (buttons >> b) & 1u);
    }
    if (n == 0u) return;
    ev[n++] = EVT_SYN;
    jes68k_ipc_send_events(ipc, ev, n);
}

/* =========================================================================
 * 2. MENU.CFG Parser & FAT32 Directory Auto-Discovery
 * ========================================================================= */

static void copy_str(char *dst, size_t cap, const char *src) {
    if (cap == 0u) return;
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void join_str(char *dst, size_t cap, const char *a, const char *sep, const char *b) {
    if (cap == 0u) return;
    size_t pos = 0u;
    const char *parts[3] = { a, sep, b };
    for (int p = 0; p < 3; p++) {
        const char *s = parts[p];
        while (s && *s && pos + 1u < cap) {
            dst[pos++] = *s++;
        }
    }
    dst[pos] = '\0';
}

static bool ci_eq(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool has_ext(const char *name, const char *ext) {
    const char *dot = strrchr(name, '.');
    return dot && ci_eq(dot, ext);
}

static uint32_t parse_u32(const char *s) {
    unsigned long v = strtoul(s, NULL, 0);
    return (uint32_t)v;
}

static bool parse_bool(const char *s) {
    return ci_eq(s, "1") || ci_eq(s, "true") || ci_eq(s, "yes") || ci_eq(s, "on");
}

static jes68k_mode_t parse_mode(const char *s) {
    if (ci_eq(s, "mac") || ci_eq(s, "mac68k"))       return JES68K_MODE_MAC_SYSTEM7;
    if (ci_eq(s, "genesis") || ci_eq(s, "md"))       return JES68K_MODE_SEGA_GENESIS;
    if (ci_eq(s, "ti") || ci_eq(s, "ti68k"))         return JES68K_MODE_TI68K_CAS;
    if (ci_eq(s, "mvme147") || ci_eq(s, "openbsd"))  return JES68K_MODE_MVME147;
    return JES68K_MODE_NETBSD_VIRT68K;
}

void jes68k_menu_init(jes68k_menu_t *menu) {
    memset(menu, 0, sizeof(*menu));
    menu->timeout_sec      = 5u;
    menu->countdown_active = true;
    copy_str(menu->status_msg, sizeof(menu->status_msg), "Up/Down or 1-9 to choose, Enter to boot");
}

int jes68k_menu_parse_cfg(jes68k_menu_t *menu, const char *cfg_text, size_t len) {
    if (!menu || !cfg_text) return -1;
    jes68k_menu_init(menu);

    jes68k_menu_item_t *cur = NULL;
    size_t pos = 0u;

    while (pos < len) {
        size_t line_start = pos;
        while (pos < len && cfg_text[pos] != '\n' && cfg_text[pos] != '\r') pos++;
        size_t line_end = pos;
        while (pos < len && (cfg_text[pos] == '\n' || cfg_text[pos] == '\r')) pos++;

        while (line_start < line_end && isspace((unsigned char)cfg_text[line_start])) line_start++;
        while (line_end > line_start && isspace((unsigned char)cfg_text[line_end - 1u])) line_end--;
        if (line_start >= line_end) continue;

        char line[160];
        size_t llen = line_end - line_start;
        if (llen >= sizeof(line)) llen = sizeof(line) - 1u;
        memcpy(line, cfg_text + line_start, llen);
        line[llen] = '\0';

        if (line[0] == '#' || line[0] == ';') continue;

        if (line[0] == '[' && line[llen - 1u] == ']') {
            if (menu->count < JES68K_MENU_MAX_ITEMS) {
                cur = &menu->items[menu->count++];
                memset(cur, 0, sizeof(*cur));
                cur->mode          = JES68K_MODE_NETBSD_VIRT68K;
                cur->overlay_en    = false;
                cur->unmap_bootrom = true;
                /* Default title from section name */
                line[llen - 1u] = '\0';
                copy_str(cur->title, sizeof(cur->title), line + 1);
            } else {
                cur = NULL;
            }
            continue;
        }

        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line;
        char *val = eq + 1;
        /* Trim key trailing spaces and val leading spaces */
        size_t klen = strlen(key);
        while (klen > 0u && isspace((unsigned char)key[klen - 1u])) key[--klen] = '\0';
        while (*val && isspace((unsigned char)*val)) val++;

        if (!cur) {
            if (ci_eq(key, "default")) {
                menu->default_idx = parse_u32(val);
            } else if (ci_eq(key, "timeout")) {
                menu->timeout_sec = parse_u32(val);
                menu->countdown_active = (menu->timeout_sec > 0u);
            }
        } else {
            if (ci_eq(key, "title")) {
                copy_str(cur->title, sizeof(cur->title), val);
            } else if (ci_eq(key, "mode")) {
                cur->mode = parse_mode(val);
            } else if (ci_eq(key, "bitstream")) {
                copy_str(cur->bitstream, sizeof(cur->bitstream), val);
            } else if (ci_eq(key, "kernel") || ci_eq(key, "rom") || ci_eq(key, "payload")) {
                copy_str(cur->payload, sizeof(cur->payload), val);
            } else if (ci_eq(key, "bootinfo")) {
                copy_str(cur->bootinfo, sizeof(cur->bootinfo), val);
            } else if (ci_eq(key, "args") || ci_eq(key, "cmdline")) {
                copy_str(cur->args, sizeof(cur->args), val);
            } else if (ci_eq(key, "load_addr")) {
                cur->load_addr = parse_u32(val);
            } else if (ci_eq(key, "bootinfo_addr")) {
                cur->bootinfo_addr = parse_u32(val);
            } else if (ci_eq(key, "seed_addr")) {
                cur->seed_addr = parse_u32(val);
            } else if (ci_eq(key, "date_addr")) {
                cur->date_addr = parse_u32(val);
            } else if (ci_eq(key, "clock")) {
                cur->clock_local = ci_eq(val, "local");
            } else if (ci_eq(key, "disk")) {
                copy_str(cur->disk, sizeof(cur->disk), val);
            } else if (ci_eq(key, "overlay")) {
                cur->overlay_en = parse_bool(val);
            } else if (ci_eq(key, "unmap_bootrom")) {
                cur->unmap_bootrom = parse_bool(val);
            }
        }
    }

    if (menu->count > 0u) {
        if (menu->default_idx >= menu->count) menu->default_idx = 0u;
        menu->selected = menu->default_idx;
    }
    return 0;
}

static bool menu_has_payload(const jes68k_menu_t *menu, const char *path) {
    for (uint32_t i = 0u; i < menu->count; i++) {
        if (ci_eq(menu->items[i].payload, path)) return true;
    }
    return false;
}

static void scan_dir_for_roms(
    jes68k_menu_t        *menu,
    const jes68k_fat32_t *fs,
    const char          *dir,
    const char          *bitstream,
    jes68k_mode_t         mode,
    const char          *prefix,
    uint32_t             load_addr
) {
    jes68k_fat32_dirent_t ents[12];
    uint32_t n = 0u;
    if (jes68k_fat32_listdir(fs, dir, ents, 12u, &n) != 0) return;

    for (uint32_t i = 0u; i < n && menu->count < JES68K_MENU_MAX_ITEMS; i++) {
        if (ents[i].is_dir) continue;
        if (!has_ext(ents[i].name, ".BIN") && !has_ext(ents[i].name, ".ROM") &&
            !has_ext(ents[i].name, ".MD")  && !has_ext(ents[i].name, ".ELF") &&
            !has_ext(ents[i].name, ".GEN") && !has_ext(ents[i].name, ".SMD") &&
            !has_ext(ents[i].name, ".89U") && !has_ext(ents[i].name, ".9XU") &&
            !has_ext(ents[i].name, ".V2U") && !has_ext(ents[i].name, ".TIB")) {
            continue;
        }
        if (ci_eq(ents[i].name, "BOOTINFO.BIN")) continue;

        char full[JES68K_MENU_PATH_MAX];
        join_str(full, sizeof(full), dir, "/", ents[i].name);
        if (menu_has_payload(menu, full)) continue;

        jes68k_menu_item_t *it = &menu->items[menu->count++];
        memset(it, 0, sizeof(*it));
        join_str(it->title, sizeof(it->title), prefix, ": ", ents[i].name);
        copy_str(it->bitstream, sizeof(it->bitstream), bitstream);
        copy_str(it->payload, sizeof(it->payload), full);
        it->load_addr       = load_addr;
        it->mode            = mode;
        it->overlay_en      = false;
        it->unmap_bootrom   = (mode == JES68K_MODE_NETBSD_VIRT68K);
        it->auto_discovered = true;
    }
}

int jes68k_menu_load_from_fat32(jes68k_menu_t *menu, const jes68k_fat32_t *fs) {
    if (!menu || !fs || !fs->mounted) return -1;
    jes68k_menu_init(menu);

    jes68k_fat32_file_t cfg_file;
    if (jes68k_fat32_open(fs, "/JES68K/MENU.CFG", &cfg_file) == 0 && cfg_file.size_bytes > 0u) {
        static char buf[JES68K_MENU_CFG_MAX]; /* too large for the stack of the RP2350 */
        uint32_t want = (cfg_file.size_bytes < sizeof(buf) - 1u) ? cfg_file.size_bytes : (uint32_t)(sizeof(buf) - 1u);
        int32_t rd = jes68k_fat32_read(fs, &cfg_file, (uint8_t *)buf, want);
        if (rd > 0) {
            buf[rd] = '\0';
            (void)jes68k_menu_parse_cfg(menu, buf, (size_t)rd);
        }
    }

    /* Auto-discover any additional user ROMs / kernels across canonical microSD folders */
    scan_dir_for_roms(menu, fs, "/NETBSD",  "/JES68K/BIT/VIRT68K.BIT", JES68K_MODE_NETBSD_VIRT68K, "NetBSD",  0x00000000u);
    scan_dir_for_roms(menu, fs, "/MAC",     "/JES68K/BIT/MAC68K.BIT",  JES68K_MODE_MAC_SYSTEM7,    "Mac IIci", 0x00000000u);
    scan_dir_for_roms(menu, fs, "/GENESIS", "/JES68K/BIT/GENESIS.BIT", JES68K_MODE_SEGA_GENESIS,   "Genesis", 0x00000000u);
    scan_dir_for_roms(menu, fs, "/TI68K",   "/JES68K/BIT/TI68K.BIT",   JES68K_MODE_TI68K_CAS,      "TI-68k",  0x00000000u);

    /* Always provide built-in Stage-1 MC68030 Interactive Monitor fallback if list has room */
    if (menu->count == 0u) {
        jes68k_menu_item_t *it = &menu->items[menu->count++];
        memset(it, 0, sizeof(*it));
        copy_str(it->title, sizeof(it->title), "JES-68K Stage-1 MC68030 Boot Monitor");
        it->mode       = JES68K_MODE_NETBSD_VIRT68K;
        it->overlay_en = true;
    }
    return 0;
}

void jes68k_menu_set_dock_cart(jes68k_menu_t *menu, const char *title) {
    bool have = menu->count > 0u && menu->items[menu->count - 1u].from_dock;
    if (title && !have) {
        menu->count++;
    } else if (!title && have) {
        menu->count--;
        if (menu->selected >= menu->count) menu->selected = (menu->default_idx < menu->count) ? menu->default_idx : 0u;
    }
    if (!title) return;
    jes68k_menu_item_t *it = &menu->items[menu->count - 1u];
    memset(it, 0, sizeof(*it));
    copy_str(it->title, sizeof(it->title), "Cartridge in dock");
    copy_str(it->args, sizeof(it->args), title);
    it->mode      = JES68K_MODE_SEGA_GENESIS;
    it->from_dock = true;
}

/* =========================================================================
 * 3. ANSI/VT100 On-Screen Boot Menu Renderer & Interactive Key FSM
 * ========================================================================= */

#define CLOCK_ROW 4

void jes68k_menu_render_clock(const jes68k_menu_t *menu, const jes68k_ipc_hal_t *ipc) {
    char line[128];
    if (!menu || !ipc) return;
    snprintf(line, sizeof(line), "\x1B[%d;1H   %s\x1B[K\x1B[30;1H", CLOCK_ROW, menu->clock);
    jes68k_ipc_tty_puts(ipc, line);
}

void jes68k_menu_render(const jes68k_menu_t *menu, const jes68k_ipc_hal_t *ipc) {
    if (!menu || !ipc) return;
    char line[160];

    /* Keep every line <= 79 printable chars so 80-col VT100 never auto-wraps before CRLF */
    jes68k_ipc_tty_puts(ipc, "\x1B[0m\x1B[2J\x1B[H");
    jes68k_ipc_tty_puts(ipc, "\x1B[1;36m =============================================================================\r\n");
    jes68k_ipc_tty_puts(ipc, "   MODEL JES-68K    |  MC68030RC + MC68882 + ECP5-85F  |  MicroSD Boot Menu\r\n");
    jes68k_ipc_tty_puts(ipc, " =============================================================================\x1B[0m\r\n");
    if (menu->edit.open) {
        const char *s;
        jes68k_ipc_tty_puts(ipc, "\r\n");
        for (uint32_t n = 0u; (s = jes68k_clock_edit_line(&menu->edit, n, line, sizeof(line))) != NULL; n++) jes68k_ipc_tty_puts(ipc, s);
        return;
    }
    if (menu->clock[0]) { /* CLOCK_ROW */
        snprintf(line, sizeof(line), "   %s\r\n", menu->clock);
        jes68k_ipc_tty_puts(ipc, line);
    }
    jes68k_ipc_tty_puts(ipc, "\r\n");

    for (uint32_t i = 0u; i < menu->count; i++) {
        const jes68k_menu_item_t *it = &menu->items[i];
        bool sel = (i == menu->selected);
        snprintf(line, sizeof(line), " %s [%u] %-40s  %-27.27s\x1B[0m\r\n",
                 sel ? "\x1B[7m>" : " ",
                 (unsigned)(i + 1u),
                 it->title,
                 it->from_dock ? it->args : it->payload[0] ? it->payload : "(Stage-1 Boot ROM)");
        jes68k_ipc_tty_puts(ipc, line);
    }

    jes68k_ipc_tty_puts(ipc, "\r\n\x1B[33m -----------------------------------------------------------------------------\x1B[0m\r\n");
    if (menu->countdown_active && menu->timeout_sec > 0u && menu->count > 0u) {
        snprintf(line, sizeof(line), "  \x1B[1;32mAuto-booting [%u] in %u s...\x1B[0m (any key to cancel)   [R]=Rescan [M]=Monitor\r\n",
                 (unsigned)(menu->selected + 1u), (unsigned)menu->timeout_sec);
    } else {
        snprintf(line, sizeof(line), "  \x1B[1;32m%s\x1B[0m\r\n", menu->status_msg);
    }
    jes68k_ipc_tty_puts(ipc, line);
    jes68k_ipc_tty_puts(ipc, "\r\n\x1B[37m  Controls : Up/Down = Select | Enter/A = Boot | B = BT Pair");
    jes68k_ipc_tty_puts(ipc, menu->clock[0] ? " | T/X = Clock\r\n" : "\r\n");
    jes68k_ipc_tty_puts(ipc, "  Hardware : MC68030RC 25MHz | MC68882 FPU | 128MB SDRAM | Dual 100M | BT 5.2\r\n");
    jes68k_ipc_tty_puts(ipc, "  Wireless : Built-In RM2 BT Classic+BLE (Keyboards, Mice & Game Controllers)\x1B[0m\r\n");
}

/* ANSI sequences ESC [ A to D are the arrows. -1 = nothing yet, or nothing known */
static int decode_key(jes68k_menu_t *menu, uint8_t ch) {
    if (menu->esc_state == 1u) {
        menu->esc_state = (ch == '[') ? 2u : 0u;
        return -1;
    }
    if (menu->esc_state == 2u) {
        menu->esc_state = 0u;
        return ch == 'A' ? JES68K_KEY_UP : ch == 'B' ? JES68K_KEY_DOWN : ch == 'C' ? JES68K_KEY_RIGHT : ch == 'D' ? JES68K_KEY_LEFT : -1;
    }
    if (ch == 0x1Bu) {
        menu->esc_state = 1u;
        return -1;
    }
    return ch;
}

static jes68k_menu_action_t edit_key(jes68k_menu_t *menu, int key) {
    switch (jes68k_clock_edit_key(&menu->edit, key)) {
    case JES68K_EDIT_SAVE:   return JES68K_MENU_ACT_CLOCK_SET;
    case JES68K_EDIT_BACK:   menu->edit.open = false; return JES68K_MENU_ACT_REDRAW;
    case JES68K_EDIT_REDRAW: return JES68K_MENU_ACT_REDRAW;
    default:                return JES68K_MENU_ACT_NONE;
    }
}

jes68k_menu_action_t jes68k_menu_handle_byte(jes68k_menu_t *menu, uint8_t ch) {
    if (!menu) return JES68K_MENU_ACT_NONE;
    menu->countdown_active = false;
    const int key = decode_key(menu, ch);
    if (key < 0) return JES68K_MENU_ACT_NONE;
    if (menu->edit.open) return edit_key(menu, key);

    /* These work without an entry too: no card in the slot */
    if (key == 'r' || key == 'R') return JES68K_MENU_ACT_RESCAN;
    if (key == 'm' || key == 'M') return JES68K_MENU_ACT_MONITOR;
    if (key == 'b' || key == 'B') return JES68K_MENU_ACT_BT_PAIR;
    if (key == 't' || key == 'T') return JES68K_MENU_ACT_CLOCK;
    if (menu->count == 0u) return JES68K_MENU_ACT_NONE;

    if (key == '\r' || key == '\n') return JES68K_MENU_ACT_BOOT;
    if (key == JES68K_KEY_UP || key == 'k' || key == 'K') {
        menu->selected = (menu->selected == 0u) ? (menu->count - 1u) : (menu->selected - 1u);
        return JES68K_MENU_ACT_REDRAW;
    }
    if (key == JES68K_KEY_DOWN || key == 'j' || key == 'J') {
        menu->selected = (menu->selected + 1u) % menu->count;
        return JES68K_MENU_ACT_REDRAW;
    }
    if (key >= '1' && key <= '9' && (uint32_t)(key - '1') < menu->count) {
        menu->selected = (uint32_t)(key - '1');
        return JES68K_MENU_ACT_BOOT;
    }
    return JES68K_MENU_ACT_NONE;
}

jes68k_menu_action_t jes68k_menu_handle_gamepad(jes68k_menu_t *menu, uint16_t pad_mask, uint16_t prev_mask) {
    if (!menu) return JES68K_MENU_ACT_NONE;
    uint16_t newly = (uint16_t)(pad_mask & (uint16_t)~prev_mask);
    if (newly == 0u) return JES68K_MENU_ACT_NONE;
    if (menu->edit.open) {
        return edit_key(menu, (newly & (1u << 0)) ? JES68K_KEY_UP : (newly & (1u << 1)) ? JES68K_KEY_DOWN : (newly & (1u << 2)) ? JES68K_KEY_LEFT :
                              (newly & (1u << 3)) ? JES68K_KEY_RIGHT : (newly & ((1u << 4) | (1u << 5) | (1u << 7))) ? '\r' :
                              (newly & ((1u << 6) | (1u << 10))) ? 'T' : 0);
    }
    if (newly & (1u << 10)) { /* X */
        menu->countdown_active = false;
        return JES68K_MENU_ACT_CLOCK;
    }
    if (menu->count == 0u) return JES68K_MENU_ACT_NONE;
    menu->countdown_active = false;
    if (newly & (1u << 0)) { /* Up */
        menu->selected = (menu->selected == 0u) ? (menu->count - 1u) : (menu->selected - 1u);
        return JES68K_MENU_ACT_REDRAW;
    }
    if (newly & (1u << 1)) { /* Down */
        menu->selected = (menu->selected + 1u) % menu->count;
        return JES68K_MENU_ACT_REDRAW;
    }
    if (newly & ((1u << 4) | (1u << 5) | (1u << 7))) { /* A, B, or Start */
        return JES68K_MENU_ACT_BOOT;
    }
    if (newly & (1u << 11)) { /* Mode / Select */
        return JES68K_MENU_ACT_BT_PAIR;
    }
    return JES68K_MENU_ACT_NONE;
}

jes68k_menu_action_t jes68k_menu_tick_1s(jes68k_menu_t *menu) {
    if (!menu || !menu->countdown_active || menu->count == 0u) return JES68K_MENU_ACT_NONE;
    if (menu->timeout_sec <= 1u) {
        menu->timeout_sec = 0u;
        menu->countdown_active = false;
        return JES68K_MENU_ACT_BOOT;
    }
    menu->timeout_sec--;
    return JES68K_MENU_ACT_REDRAW;
}

/* =========================================================================
 * 4. End-to-End Hardware Boot Executor (Bitstream + SDRAM DMA + Verify!)
 * ========================================================================= */

static int stream_fat_file_to_sdram(
    const jes68k_fat32_t   *fs,
    const jes68k_ipc_hal_t *ipc,
    const char            *path,
    uint32_t               dst_addr,
    uint32_t              *out_bytes,
    uint32_t              *out_first_word
) {
    jes68k_fat32_file_t f;
    if (jes68k_fat32_open(fs, path, &f) != 0) return -1;

    jes68k_ipc_set_addr(ipc, dst_addr);
    uint8_t  chunk[1024];
    uint32_t total = 0u;
    uint32_t first_word = 0u;
    bool     have_first = false;

    while (f.pos_bytes < f.size_bytes) {
        int32_t rd = jes68k_fat32_read(fs, &f, chunk, (uint32_t)sizeof(chunk));
        if (rd < 0) return -2;
        if (rd == 0) break;
        if (!have_first) {
            uint8_t w[4] = { 0u, 0u, 0u, 0u };
            for (int k = 0; k < 4 && k < rd; k++) w[k] = chunk[k];
            first_word = ((uint32_t)w[0] << 24) | ((uint32_t)w[1] << 16) |
                         ((uint32_t)w[2] << 8)  | (uint32_t)w[3];
            have_first = true;
        }
        jes68k_ipc_write_stream(ipc, chunk, (uint32_t)rd);
        total += (uint32_t)rd;
    }

    if (have_first && total >= 4u) {
        uint32_t readback = 0u;
        if (jes68k_ipc_read_word(ipc, dst_addr, &readback) != 0 || readback != first_word) {
            return -3; /* SDRAM readback integrity mismatch! */
        }
    }

    if (out_bytes)      *out_bytes      = total;
    if (out_first_word) *out_first_word = first_word;
    return 0;
}

/* ---- Sega Genesis ---- */

bool jes68k_genesis_ram_usable(const genesis_header_t *h) {
    return h && h->has_ram && h->ram_first >= JES68K_GEN_RAM_CART_BASE &&
           h->ram_last < JES68K_GEN_RAM_CART_BASE + JES68K_GEN_RAM_SIZE;
}

void jes68k_genesis_begin(const jes68k_ipc_hal_t *ipc) {
    uint8_t block[256];
    memset(block, 0x00, sizeof(block));
    jes68k_ipc_set_addr(ipc, JES68K_GEN_PARAM_ADDR);
    jes68k_ipc_write_stream(ipc, block, 4u * JES68K_GEN_PARAM_WORDS);
    memset(block, 0xFF, sizeof(block));
    jes68k_ipc_set_addr(ipc, JES68K_GEN_RAM_ADDR);
    for (uint32_t off = 0u; off < JES68K_GEN_RAM_SIZE; off += (uint32_t)sizeof(block)) {
        jes68k_ipc_write_stream(ipc, block, (uint32_t)sizeof(block));
    }
}

static int  (*g_ready)(void *ctx);
static void  *g_ready_ctx;

void jes68k_menu_on_ready(int (*ready)(void *ctx), void *ctx) {
    g_ready     = ready;
    g_ready_ctx = ctx;
}

int jes68k_genesis_finish(const jes68k_ipc_hal_t *ipc, const genesis_header_t *h, uint32_t rom_size) {
    const bool ram = jes68k_genesis_ram_usable(h);
    uint32_t flags = ram ? JES68K_GEN_FLAG_RAM : 0u;
    if (h && h->regions == GENESIS_REGION_EUROPE) flags |= JES68K_GEN_FLAG_PAL;
    if (h && h->regions == GENESIS_REGION_JAPAN)  flags |= JES68K_GEN_FLAG_JAPAN;
    const uint32_t word[JES68K_GEN_PARAM_WORDS] = {
        JES68K_GEN_PARAM_MAGIC, JES68K_GEN_PARAM_VERSION, rom_size,
        ram ? h->ram_first : 0u, ram ? h->ram_last : 0u, flags, 0u, 0u
    };
    uint8_t block[4u * JES68K_GEN_PARAM_WORDS];
    for (uint32_t i = 0u; i < sizeof(block); i++) block[i] = (uint8_t)(word[i / 4u] >> (24u - 8u * (i % 4u)));
    jes68k_ipc_set_addr(ipc, JES68K_GEN_PARAM_ADDR);
    jes68k_ipc_write_stream(ipc, block, (uint32_t)sizeof(block));
    for (uint32_t i = 0u; i < JES68K_GEN_PARAM_WORDS; i++) {
        uint32_t back = 0u;
        if (jes68k_ipc_read_word(ipc, JES68K_GEN_PARAM_ADDR + 4u * i, &back) != 0 || back != word[i]) return -3;
    }
    return g_ready ? g_ready(g_ready_ctx) : 0;
}

/* .BIN .GEN .MD: the ROM as it is. .SMD (Super Magic Drive copier): 512 bytes in front, then blocks of 16 KB with all odd
 * bytes first and all even bytes after them. */
#define SMD_BLOCK 16384u

static int load_genesis_file(
    const jes68k_fat32_t   *fs,
    const jes68k_ipc_hal_t *ipc,
    const char            *path,
    uint32_t              *out_bytes
) {
    static uint8_t in[SMD_BLOCK], out[1024]; /* too large for the stack of the RP2350 */
    genesis_header_t   hdr;
    jes68k_fat32_file_t f;
    bool     have_hdr = false;
    uint32_t first_word = 0u, total = 0u;

    if (jes68k_fat32_open(fs, path, &f) != 0) return -1;
    bool smd = false;
    if (f.size_bytes % SMD_BLOCK == 512u) {
        if (jes68k_fat32_read(fs, &f, in, 512u) != 512) return -2;
        smd = has_ext(path, ".SMD") || (in[8] == 0xAAu && in[9] == 0xBBu);
        if (!smd && jes68k_fat32_open(fs, path, &f) != 0) return -1;
    }
    const uint32_t size = f.size_bytes - (smd ? 512u : 0u);
    if (size < GENESIS_HEADER_ADDR + GENESIS_HEADER_LEN || size > JES68K_GEN_ROM_MAX) return -4;

    jes68k_genesis_begin(ipc);
    jes68k_ipc_set_addr(ipc, JES68K_GEN_ROM_ADDR);
    while (total < size) {
        uint32_t want = (size - total < SMD_BLOCK) ? (size - total) : SMD_BLOCK;
        if (jes68k_fat32_read(fs, &f, in, want) != (int32_t)want) return -2;
        for (uint32_t off = 0u; off < want; off += (uint32_t)sizeof(out)) {
            uint32_t n = (want - off < sizeof(out)) ? (want - off) : (uint32_t)sizeof(out);
            for (uint32_t i = 0u; i < n; i++) {
                uint32_t k = off + i;
                out[i] = smd ? in[(k & 1u) ? k / 2u : SMD_BLOCK / 2u + k / 2u] : in[k];
            }
            if (total + off == 0u) {
                first_word = genesis_be32(out);
                have_hdr   = genesis_parse_header(out + GENESIS_HEADER_ADDR, &hdr);
            }
            jes68k_ipc_write_stream(ipc, out, n);
        }
        total += want;
    }

    uint32_t back = 0u;
    if (jes68k_ipc_read_word(ipc, JES68K_GEN_ROM_ADDR, &back) != 0 || back != first_word) return -3;
    if (out_bytes) *out_bytes = total;
    return jes68k_genesis_finish(ipc, have_hdr ? &hdr : NULL, total);
}

static int prepare_system(
    jes68k_sys_state_t     *sys,
    const jes68k_sys_hal_t *sys_hal,
    const jes68k_ipc_hal_t *ipc,
    jes68k_mode_t           mode,
    bool                   take_unknown
) {
    if (!sys->fpga_configured || sys->active_mode != mode || (sys->mode_unknown && !take_unknown)) {
        int brc = jes68k_sys_load_mode_from_sd(sys, sys_hal, mode);
        if (brc != 0) return -100 + brc;
    } else if (sys->fpga_used) {
        /* CPU_HOLD alone does not reset every block of a design (a network card would go on writing into SDRAM),
         * so the same system also begins with a freshly configured FPGA */
        int rrc = jes68k_sys_restart_fpga(sys, sys_hal);
        if (rrc != 0) return -100 + rrc;
    } else if (sys_hal->delay_ms &&
               (jes68k_ipc_get_status(ipc) & JES68K_IPC_STAT_MAGIC_MASK) != JES68K_IPC_STAT_MAGIC) {
        /* V4-CRIT-FW2: Ensure >= 5 ms post-FPGA_DONE por_cnt settle if FPGA just came out of config */
        sys_hal->delay_ms(5u);
    }

    /* Hold MC68030 in /RESET+/HALT AND confirm JES68K_IPC_STAT_HOLD_ACTIVE (ECP5 SD_* Hi-Z)
     * BEFORE claiming RP2350B SPI0 on shared microSD pins (zero push-pull bus contention)!
     * Every bitstream has the IPC slave, so no answer is always an error. */
    return jes68k_ipc_acquire_cpu_hold(ipc, sys_hal->delay_ms, 25u) ? 0 : -18;
}

int jes68k_menu_prepare_system(
    jes68k_sys_state_t     *sys,
    const jes68k_sys_hal_t *sys_hal,
    const jes68k_ipc_hal_t *ipc,
    jes68k_mode_t           mode
) {
    return prepare_system(sys, sys_hal, ipc, mode, false);
}

/* The date from U_RTC. If it is not set, the system starts with whatever it takes for the date without a clock. */
static void hand_over_date(const jes68k_menu_item_t *item, const jes68k_sys_hal_t *sys_hal, const jes68k_ipc_hal_t *ipc) {
    jes68k_time_t t;
    const int rc = jes68k_rtc_get(sys_hal, &t);
    if (rc != JES68K_RTC_OK && rc != JES68K_RTC_NO_BATTERY) return;
    const uint32_t s = item->clock_local ? jes68k_time_local(&t) : t.utc;
    if (item->mode == JES68K_MODE_NETBSD_VIRT68K) jes68k_ipc_set_clock(ipc, (uint64_t)s * 1000000000u);
    if (item->mode == JES68K_MODE_MAC_SYSTEM7) jes68k_ipc_set_clock(ipc, (uint32_t)(jes68k_time_local(&t) + 2082844800u)); /* seconds since 1904 */
    if (item->date_addr != 0u) {
        jes68k_date_t d;
        jes68k_date_from_unix(s, &d);
        uint8_t b[8] = { d.second, d.minute, d.hour, (uint8_t)(d.weekday + 1u), d.day, d.month, (uint8_t)(d.year % 100u), 0u };
        for (uint32_t i = 0u; i < sizeof(b); i++) b[i] = (uint8_t)((b[i] / 10u) << 4 | b[i] % 10u);
        jes68k_ipc_set_addr(ipc, item->date_addr);
        jes68k_ipc_write_stream(ipc, b, sizeof(b));
    }
}

int jes68k_menu_boot_item(
    const jes68k_menu_item_t *item,
    jes68k_sys_state_t       *sys,
    const jes68k_sys_hal_t   *sys_hal,
    const jes68k_ipc_hal_t   *ipc,
    const jes68k_fat32_t     *fs,
    uint32_t                *out_loaded_bytes
) {
    if (!item || !sys || !sys_hal || !ipc) return -1;
    const bool has_file = item->payload[0] != '\0';
    if (has_file && !fs) return -1;
    if (out_loaded_bytes) *out_loaded_bytes = 0u;
    if (item->mode == JES68K_MODE_SEGA_GENESIS && !has_file) return -25; /* a console without a game shows nothing */
    if (item->mode == JES68K_MODE_TI68K_CAS && !has_file) return -28;
    const bool mac = item->mode == JES68K_MODE_MAC_SYSTEM7;
    if (mac && !has_file) return -43;

    /* Steps 1 and 2: the right bitstream, then hold the CPU. The Stage-1 monitor alone needs no card: then the design in
     * the flash is taken as it is. */
    int prc = prepare_system(sys, sys_hal, ipc, item->mode, !has_file && !sys_hal->sd_card_present());
    if (prc != 0) return prc;
    jes68k_ipc_tty_puts(ipc, "\r\n\x1B[1;32m[JES-68K] Loading: ");
    jes68k_ipc_tty_puts(ipc, item->title);
    jes68k_ipc_tty_puts(ipc, "...\x1B[0m\r\n");

    uint32_t total_loaded = 0u, disk_start = 0u, disk_secs = JES68K_DISK_WHOLE_CARD;
    if (has_file) {
        /* Step 3: Claim RP2350B SPI0 safely (ECP5 SD pins are Hi-Z while cpu_hold=1!) */
        sys_hal->sd_spi_claim(true);
        sys->sd_bus_owned_by_rp = true;

        /* CRIT-9: Re-initialize SD card in SPI mode & ramp SPI0 to 12 MHz after ECP5 release */
        int rc = (sys_hal->sd_reinit && sys_hal->sd_reinit() != 0) ? -19 : 0;
        uint32_t bytes = 0u;
        if (rc == 0 && mac) {
            rc = jes68k_mac_find_disk(fs, item->disk, &disk_start, &disk_secs); /* never the whole card: it might format it */
        } else if (rc == 0 && item->disk[0] != '\0') {
            jes68k_fat32_file_t d;
            rc = jes68k_fat32_open(fs, item->disk, &d) != 0 ? -29 : jes68k_fat32_in_one_piece(fs, &d, &disk_start, &disk_secs) - 28;
            if (rc == -28) rc = 0;
        }
        if (rc == 0) {
            rc = (item->mode == JES68K_MODE_SEGA_GENESIS)
                ? load_genesis_file(fs, ipc, item->payload, &bytes)
                : (item->mode == JES68K_MODE_TI68K_CAS)
                ? jes68k_ti_load_file(fs, ipc, item->payload, &bytes)
                : mac ? jes68k_mac_load(fs, ipc, item->payload, &bytes)
                : stream_fat_file_to_sdram(fs, ipc, item->payload, item->load_addr, &bytes, NULL);
            if (rc == 0 && (item->mode == JES68K_MODE_TI68K_CAS || mac) && g_ready) rc = g_ready(g_ready_ctx);
            if (rc != 0) rc -= 20;
        }
        total_loaded += bytes;
        if (rc == 0 && item->bootinfo[0] != '\0') {
            uint32_t bi_addr = item->bootinfo_addr;
            if (bi_addr == 0u) {
                bi_addr = (item->load_addr + bytes + 0xFFFu) & ~0xFFFu;
            }
            uint32_t bi_bytes = 0u;
            rc = stream_fat_file_to_sdram(fs, ipc, item->bootinfo, bi_addr, &bi_bytes, NULL);
            if (rc != 0) rc -= 30;
            total_loaded += bi_bytes;
        }

        if (rc == 0 && item->seed_addr != 0u && sys_hal->random32) {
            uint8_t seed[32];
            for (uint32_t i = 0u; i < sizeof(seed); i += 4u) {
                const uint32_t r = sys_hal->random32();
                seed[i] = (uint8_t)(r >> 24); seed[i + 1u] = (uint8_t)(r >> 16); seed[i + 2u] = (uint8_t)(r >> 8); seed[i + 3u] = (uint8_t)r;
            }
            jes68k_ipc_set_addr(ipc, item->seed_addr);
            jes68k_ipc_write_stream(ipc, seed, sizeof(seed));
        }

        /* ALWAYS release SPI0 back to Hi-Z BEFORE releasing CPU_HOLD! */
        sys_hal->sd_spi_claim(false);
        sys->sd_bus_owned_by_rp = false;
        if (rc != 0) return rc;
    }

    jes68k_ipc_set_disk_area(ipc, disk_start, disk_secs);
    hand_over_date(item, sys_hal, ipc);

    /* Step 4: Configure reset overlay & Boot ROM mapping before waking MC68030! */
    jes68k_ipc_set_overlay(ipc, item->overlay_en, item->unmap_bootrom);

    /* Step 5: Let the CPU go */
    jes68k_ipc_tty_puts(ipc, "\x1B[1;32m[JES-68K] SDRAM verified. Releasing MC68030 /RESET!\x1B[0m\r\n");
    jes68k_ipc_set_cpu_hold(ipc, false);
    sys->fpga_used = true;

    if (out_loaded_bytes) *out_loaded_bytes = total_loaded;
    return 0;
}
