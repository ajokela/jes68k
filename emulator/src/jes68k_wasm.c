/*
 * JES-68K — Emscripten WebAssembly (WASM) Export Bridge
 * Exposes the full-speed C11 MC68030 + ECP5 SoC, 640x480 HDMI VT100 RGBA
 * framebuffer, RP2350B HID->VT100 keyboard translator, ELF32/disk loaders,
 * and live 68030 register + disassembler telemetry to JavaScript.
 */
#include "jes68k_ti_keys.h"
#include "jes68k_emu.h"
#include "jes68k_bootinfo.h"
#include "jes68k_hid_kbd.h"
#include "jes68k_menu.h"
#include "m68k.h"

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#define WASM_EXPORT EMSCRIPTEN_KEEPALIVE
EM_JS(int, browser_utc_offset_min, (void), { return -new Date().getTimezoneOffset(); });
#else
#define WASM_EXPORT
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static jes68k_emu_t     g_wasm_emu;
static jes68k_hid_kbd_t g_wasm_kbd;
static jes68k_menu_t    g_wasm_menu;
static bool            g_wasm_menu_active = false;
static bool            g_wasm_ready = false;
static char            g_telem_buf[2048];
static char            g_bt_json_buf[2048];

/* Emulated RP2350B <-> ECP5 SPI IPC TTY sink: routes real jes68k_menu_render() ANSI stream straight to HDMI VT100! */
typedef struct {
    bool    cs_active;
    uint8_t cmd;
    bool    has_cmd;
} wasm_ipc_ctx_t;

static wasm_ipc_ctx_t g_wasm_ipc_ctx;

#ifdef __EMSCRIPTEN__
/* The visitor's date, for every system that reads a clock when it starts */
static uint64_t browser_clock(int32_t *utc_offset_sec) {
    *utc_offset_sec = browser_utc_offset_min() * 60;
    return (uint64_t)(emscripten_date_now() / 1000.0);
}
#endif

static void wasm_ipc_cs(void *ctx, bool active) {
    wasm_ipc_ctx_t *ic = (wasm_ipc_ctx_t *)ctx;
    ic->cs_active = active;
    if (!active) {
        ic->cmd = 0u;
        ic->has_cmd = false;
    }
}

static void wasm_ipc_txrx(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len) {
    wasm_ipc_ctx_t *ic = (wasm_ipc_ctx_t *)ctx;
    if (!ic->cs_active || !tx || len == 0u) return;
    if (rx) memset(rx, 0, len);
    uint32_t off = 0u;
    if (!ic->has_cmd) {
        ic->cmd = tx[0];
        ic->has_cmd = true;
        off = 1u;
    }
    if (ic->cmd == JES68K_IPC_CMD_TTY_WRITE) {
        for (uint32_t i = off; i < len; i++) {
            jes68k_vt100_putc(&g_wasm_emu.vt, tx[i]);
        }
    }
}

static const jes68k_ipc_hal_t g_wasm_ipc = {
    .cs_set   = wasm_ipc_cs,
    .spi_txrx = wasm_ipc_txrx,
    .ctx      = &g_wasm_ipc_ctx,
};

static const char DEFAULT_WASM_MENU_CFG[] =
    "default=0\n"
    "timeout=0\n"
    "[NetBSD 11.1_STABLE (virt68k)]\n"
    "mode=virt68k\n"
    "kernel=/NETBSD/NETBSD.ELF\n"
    "[Linux 6.12.22 LTS (MC68030+68882)]\n"
    "mode=virt68k\n"
    "kernel=/LINUX/VMLINUX.ELF\n"
    "[SunOS 4.1.1 (Sun-3/80 Hydra)]\n"
    "mode=virt68k\n"
    "kernel=/SUN3X/VMUNIX\n"
    "[OpenBSD 5.5 (MVME147 / mvme68k)]\n"
    "mode=virt68k\n"
    "kernel=/OPENBSD/BSD\n"
    "[Commodore Amiga 3000 (ECS + AROS/Kickstart)]\n"
    "mode=amiga\n"
    "rom=/AMIGA/KICK31.ROM\n"
    "[Macintosh IIci / System 7.5]\n"
    "mode=mac\n"
    "rom=/MAC/MACIICI.ROM\n"
    "[Sega Genesis / Mega Drive]\n"
    "mode=genesis\n"
    "rom=/GENESIS/MINIPLANETS.GEN\n"
    "[TI-92 Plus / TI-89 CAS]\n"
    "mode=ti68k\n"
    "rom=/TI68K/TI92PLUS.ROM\n"
    "[Win311-030 (Windows 3.11 for the 68030)]\n"
    "mode=virt68k\n"
    "kernel=/WIN311/WIN311.ELF\n"
    "[JES-68K Stage-2 Hardware Monitor]\n"
    "mode=virt68k\n"
    "overlay=true\n";

static void wasm_menu_redraw(void) {
    jes68k_menu_render(&g_wasm_menu, &g_wasm_ipc);
    jes68k_vt100_render_rgba(&g_wasm_emu.vt, false);
}

WASM_EXPORT int jes68k_wasm_menu_enter(int countdown_sec) {
    if (!g_wasm_ready) return 0;
    jes68k_menu_parse_cfg(&g_wasm_menu, DEFAULT_WASM_MENU_CFG, sizeof(DEFAULT_WASM_MENU_CFG) - 1u);
    if (countdown_sec > 0) {
        g_wasm_menu.timeout_sec = (uint32_t)countdown_sec;
        g_wasm_menu.countdown_active = true;
    } else {
        g_wasm_menu.timeout_sec = 0u;
        g_wasm_menu.countdown_active = false;
        snprintf(g_wasm_menu.status_msg, sizeof(g_wasm_menu.status_msg),
                 "Arrows / 1-9 / Click to select, Enter to boot  [R]=Rescan");
    }
    g_wasm_menu_active = true;
    g_wasm_emu.mode = JES68K_EMU_MODE_VIRT68K;
    g_wasm_emu.sun3x.active = false;
    g_wasm_emu.mvme.active = false;
    g_wasm_emu.led_mask = 0x01u | (g_wasm_emu.net_gw.host_bridge_connected ? 0x08u : 0x00u);
    jes68k_vt100_reset(&g_wasm_emu.vt);
    wasm_menu_redraw();
    return (int)g_wasm_menu.count;
}

WASM_EXPORT void jes68k_wasm_menu_exit(void) {
    g_wasm_menu_active = false;
}

WASM_EXPORT int jes68k_wasm_menu_is_active(void) {
    return g_wasm_menu_active ? 1 : 0;
}

WASM_EXPORT int jes68k_wasm_menu_key(uint8_t ch) {
    if (!g_wasm_ready || !g_wasm_menu_active) return 0;
    jes68k_menu_action_t act = jes68k_menu_handle_byte(&g_wasm_menu, ch);
    if (act == JES68K_MENU_ACT_REDRAW) {
        wasm_menu_redraw();
    } else if (act == JES68K_MENU_ACT_RESCAN) {
        snprintf(g_wasm_menu.status_msg, sizeof(g_wasm_menu.status_msg),
                 "Rescanned MENU.CFG: %u boot entries ready", (unsigned)g_wasm_menu.count);
        wasm_menu_redraw();
    }
    return (int)act;
}

WASM_EXPORT void jes68k_wasm_menu_select(int idx) {
    if (!g_wasm_ready || !g_wasm_menu_active) return;
    if (idx < 0 || (uint32_t)idx >= g_wasm_menu.count) return;
    if (g_wasm_menu.selected != (uint32_t)idx) {
        g_wasm_menu.selected = (uint32_t)idx;
        g_wasm_menu.countdown_active = false;
        wasm_menu_redraw();
    }
}

WASM_EXPORT int jes68k_wasm_menu_get_selected(void) {
    return (int)g_wasm_menu.selected;
}

WASM_EXPORT int jes68k_wasm_menu_get_count(void) {
    return (int)g_wasm_menu.count;
}

WASM_EXPORT void jes68k_wasm_menu_set_status(const char *msg) {
    if (!g_wasm_ready || !g_wasm_menu_active || !msg) return;
    snprintf(g_wasm_menu.status_msg, sizeof(g_wasm_menu.status_msg), "%s", msg);
    g_wasm_menu.countdown_active = false;
    wasm_menu_redraw();
}

WASM_EXPORT int jes68k_wasm_init(void) {
    if (g_wasm_ready) {
        jes68k_emu_destroy(&g_wasm_emu);
        g_wasm_ready = false;
    }
    jes68k_hid_kbd_init(&g_wasm_kbd);
#ifdef __EMSCRIPTEN__
    jes68k_host_clock = browser_clock;
#endif
    if (!jes68k_emu_init(&g_wasm_emu)) return 0;
    g_wasm_ready = true;
    return 1;
}

WASM_EXPORT void jes68k_wasm_reset(void) {
    if (!g_wasm_ready) return;
    g_wasm_menu_active = false;
    g_wasm_emu.stage2_monitor_enabled = true;
    jes68k_emu_reset(&g_wasm_emu);
}

WASM_EXPORT void jes68k_wasm_step_frame(void) {
    if (!g_wasm_ready) return;
    if (g_wasm_menu_active) {
        g_wasm_emu.bt_tick_ms += 17u;
        uint32_t bt_led = jes68k_bt_led_state(&g_wasm_emu.bt, g_wasm_emu.bt_tick_ms) ? 0x10u : 0x00u;
        g_wasm_emu.led_mask = 0x01u | (g_wasm_emu.net_gw.host_bridge_connected ? 0x08u : 0x00u) | bt_led;
        return;
    }
    jes68k_emu_step_frame(&g_wasm_emu);
}

WASM_EXPORT void jes68k_wasm_render_vt100(void) {
    if (!g_wasm_ready) return;
    g_wasm_emu.vt.frame_cnt++;
    if (g_wasm_emu.mode == JES68K_EMU_MODE_SUN3X && g_wasm_emu.sun3x.active && g_wasm_emu.sun3x.show_bwtwo) {
        jes68k_sun3x_render_bwtwo(&g_wasm_emu.sun3x, g_wasm_emu.vt.fb_rgba);
        return;
    }
    if (jes68k_jdev_render(&g_wasm_emu, g_wasm_emu.vt.fb_rgba)) return;
    bool cursor_on = ((g_wasm_emu.vt.frame_cnt / 22u) & 1u) == 0u;
    jes68k_vt100_render_rgba(&g_wasm_emu.vt, cursor_on);
}

WASM_EXPORT uint32_t jes68k_wasm_step_cycles(uint32_t cycles) {
    if (!g_wasm_ready) return 0u;
    return jes68k_emu_step_cycles(&g_wasm_emu, cycles);
}

WASM_EXPORT uintptr_t jes68k_wasm_fb_ptr(void) {
    if (!g_wasm_ready) return 0u;
    return (uintptr_t)&g_wasm_emu.vt.fb_rgba[0];
}

WASM_EXPORT uint32_t jes68k_wasm_fb_size(void) {
    return JES68K_EMU_FB_W * JES68K_EMU_FB_H * 4u;
}

WASM_EXPORT void jes68k_wasm_key_byte(uint8_t b) {
    if (!g_wasm_ready) return;
    jes68k_emu_tty_push_rx(&g_wasm_emu, b);
}

/* Forward a standard 8-byte USB HID boot keyboard report through real RP2350B firmware translator */
WASM_EXPORT void jes68k_wasm_hid_key(uint8_t mod, uint8_t usage) {
    if (!g_wasm_ready) return;
    uint8_t rep[8] = { mod, 0u, usage, 0u, 0u, 0u, 0u, 0u };
    uint8_t seq[16];
    size_t n = jes68k_hid_kbd_process_report(&g_wasm_kbd, rep, seq, sizeof(seq));
    for (size_t i = 0u; i < n; i++) {
        jes68k_emu_tty_push_rx(&g_wasm_emu, seq[i]);
    }
    /* Release report so next identical keypress edges cleanly */
    uint8_t rel[8] = { 0u };
    (void)jes68k_hid_kbd_process_report(&g_wasm_kbd, rel, seq, sizeof(seq));
}

WASM_EXPORT void jes68k_wasm_set_mode(int mode) {
    if (!g_wasm_ready || mode < 0 || mode > 6) return;
    jes68k_emu_set_mode(&g_wasm_emu, (jes68k_emu_mode_t)mode);
}

WASM_EXPORT uint32_t jes68k_wasm_get_leds(void) {
    return g_wasm_ready ? g_wasm_emu.led_mask : 0u;
}

WASM_EXPORT int jes68k_wasm_is_halted(void) {
    return (g_wasm_ready && g_wasm_emu.sys_halted) ? 1 : 0;
}

WASM_EXPORT int jes68k_wasm_is_idle(void) {
    return (g_wasm_ready && g_wasm_emu.cpu_idle) ? 1 : 0;
}

WASM_EXPORT void jes68k_wasm_load_day1_rom(void) {
    if (!g_wasm_ready) return;
    g_wasm_menu_active = false;
    g_wasm_emu.stage2_monitor_enabled = false;
    jes68k_emu_reset(&g_wasm_emu);
    uint8_t rom[256];
    size_t rlen = jes68k_build_68030_bringup_rom(rom, sizeof(rom));
    jes68k_emu_load_raw_ram(&g_wasm_emu, 0u, rom, rlen);
    g_wasm_emu.rom_overlay = false;
    m68k_pulse_reset();
}

WASM_EXPORT int jes68k_wasm_load_elf(const uint8_t *buf, uint32_t len) {
    if (!g_wasm_ready || !buf || len < 52u) return 0;
    g_wasm_menu_active = false;
    return jes68k_emu_load_elf32_m68k(&g_wasm_emu, buf, len, "root=ld0a console=tty0") ? 1 : 0;
}

WASM_EXPORT int jes68k_wasm_load_netbsd(const uint8_t *elf, uint32_t elf_len,
                                       const uint8_t *rd, uint32_t rd_len) {
    if (!g_wasm_ready || !elf || elf_len < 52u) return 0;
    g_wasm_menu_active = false;
    const char *cmd = (rd && rd_len > 0u) ? "root=md0a console=tty0" : "root=ld0a console=tty0";
    return jes68k_emu_load_netbsd_with_ramdisk(&g_wasm_emu, elf, elf_len, rd, rd_len, cmd) ? 1 : 0;
}

WASM_EXPORT int jes68k_wasm_load_linux(const uint8_t *elf, uint32_t elf_len,
                                      const uint8_t *rd, uint32_t rd_len) {
    if (!g_wasm_ready || !elf || elf_len < 52u) return 0;
    g_wasm_menu_active = false;
    const char *cmd = (rd && rd_len > 0u)
        ? "console=ttyGF0 earlycon=early_gf_tty,0xff008000 rdinit=/init"
        : "root=/dev/vda rw console=ttyGF0 earlycon=early_gf_tty,0xff008000";
    if (!jes68k_emu_load_netbsd_with_ramdisk(&g_wasm_emu, elf, elf_len, rd, rd_len, cmd)) return 0;
    g_wasm_emu.tty_bare_lf = true; /* the goldfish console driver sends LF without CR */
    return 1;
}

/* Win311-030 (clean-room Windows 3.11 for the 68030). unix_ms: the visitor's local time */
WASM_EXPORT int jes68k_wasm_load_win311(const uint8_t *elf, uint32_t len, double unix_ms) {
    if (!g_wasm_ready || !elf || len < 52u || !(unix_ms >= 0.0 && unix_ms < 1.8e13)) return 0;
    g_wasm_menu_active = false;
    return jes68k_emu_load_win311(&g_wasm_emu, elf, len, (uint64_t)unix_ms * 1000000ull) ? 1 : 0;
}

/* evdev: Linux key code, as in the event queue */
WASM_EXPORT void jes68k_wasm_win311_key(int evdev, int down) {
    if (!g_wasm_ready || evdev <= 0 || evdev > 255) return;
    jes68k_input_key(&g_wasm_emu, (uint16_t)evdev, down != 0);
}

/* x, y in the 640x480 picture; buttons: 1 = left, 2 = right */
WASM_EXPORT void jes68k_wasm_win311_mouse(int x, int y, int buttons) {
    if (!g_wasm_ready) return;
    jes68k_input_pointer(&g_wasm_emu, x, y, (uint32_t)buttons & 3u);
}

/* 50 MHz instead of the board's 25 MHz; the clock keeps its pace */
WASM_EXPORT void jes68k_wasm_win311_double_speed(int on) {
    if (g_wasm_ready) g_wasm_emu.cpu_mult = on ? 2u : 1u;
}

WASM_EXPORT int jes68k_wasm_disk_init_sparse(uint32_t sectors) {
    if (!g_wasm_ready || sectors == 0u) return 0;
    return jes68k_emu_attach_sparse_disk(&g_wasm_emu, (uint64_t)sectors) ? 1 : 0;
}

WASM_EXPORT int jes68k_wasm_disk_write_chunk(uint32_t off_lo, uint32_t off_hi,
                                            const uint8_t *buf, uint32_t len) {
    if (!g_wasm_ready || !buf || len == 0u) return 0;
    uint64_t off = ((uint64_t)off_hi << 32) | (uint64_t)off_lo;
    return jes68k_emu_disk_write_bytes(&g_wasm_emu, off, buf, (size_t)len) ? 1 : 0;
}

WASM_EXPORT int jes68k_wasm_load_raw(uint32_t addr, const uint8_t *buf, uint32_t len, int boot_direct) {
    if (!g_wasm_ready || !buf || len == 0u) return 0;
    if (!jes68k_emu_load_raw_ram(&g_wasm_emu, addr, buf, len)) return 0;
    if (boot_direct) {
        g_wasm_emu.stage2_monitor_enabled = false;
        g_wasm_emu.rom_overlay = false;
        g_wasm_emu.sys_halted  = false;
        m68k_pulse_reset();
    }
    return 1;
}

WASM_EXPORT int jes68k_wasm_load_disk(const uint8_t *buf, uint32_t len) {
    if (!g_wasm_ready || !buf || len < 512u) return 0;
    return jes68k_emu_attach_disk(&g_wasm_emu, buf, len) ? 1 : 0;
}

/* Sega Genesis / Mega Drive Mode WASM Hooks */
WASM_EXPORT int jes68k_wasm_boot_genesis_demo(void) {
    if (!g_wasm_ready) return 0;
    g_wasm_menu_active = false;
    return jes68k_emu_boot_genesis_demo(&g_wasm_emu) ? 1 : 0;
}

WASM_EXPORT int jes68k_wasm_boot_genesis_rom(const uint8_t *buf, uint32_t len) {
    if (!g_wasm_ready || !buf || len < 512u) return 0;
    g_wasm_menu_active = false;
    return jes68k_emu_boot_genesis_rom(&g_wasm_emu, buf, len) ? 1 : 0;
}

WASM_EXPORT void jes68k_wasm_genesis_pad(int port, uint32_t buttons) {
    if (!g_wasm_ready) return;
    jes68k_genesis_set_pad(&g_wasm_emu.gen, port, (uint16_t)(buttons & 0xFFFFu));
}

/* Classic Macintosh IIci / System 7 Mode WASM Hooks */
WASM_EXPORT int jes68k_wasm_boot_mac_selftest(void) {
    if (!g_wasm_ready) return 0;
    g_wasm_menu_active = false;
    return jes68k_emu_boot_mac_selftest(&g_wasm_emu) ? 1 : 0;
}

WASM_EXPORT int jes68k_wasm_boot_mac_rom(const uint8_t *buf, uint32_t len) {
    if (!g_wasm_ready || !buf || len < 65536u) return 0;
    g_wasm_menu_active = false;
    return jes68k_emu_boot_mac_rom(&g_wasm_emu, buf, len, "User Mac IIci ROM") ? 1 : 0;
}

WASM_EXPORT void jes68k_wasm_mac_adb_key(uint8_t keycode, int down) {
    if (!g_wasm_ready) return;
    jes68k_mac_adb_key(&g_wasm_emu.mac, keycode, down != 0);
}

WASM_EXPORT void jes68k_wasm_mac_adb_mouse(int dx, int dy, int btn) {
    if (!g_wasm_ready) return;
    jes68k_mac_adb_mouse(&g_wasm_emu.mac, dx, dy, btn);
}

WASM_EXPORT void jes68k_wasm_mac_mouse_abs(int x, int y, int btn) {
    if (!g_wasm_ready) return;
    jes68k_mac_set_mouse_abs(&g_wasm_emu, x, y, btn);
}

/* Returns 1 while a real Mac IIci ROM is in silent POST RAM test (video disabled, chime finished) */
WASM_EXPORT int jes68k_wasm_mac_in_post(void) {
    if (!g_wasm_ready) return 0;
    if (g_wasm_emu.mode != JES68K_EMU_MODE_MAC_II || !g_wasm_emu.mac.rom_loaded || g_wasm_emu.mac.is_selftest_rom) {
        return 0;
    }
    return ((g_wasm_emu.mac.rbv.mon_p & 0x40u) != 0u && g_wasm_emu.mac.asc.mode == 0u) ? 1 : 0;
}

/* TI-89 / TI-92 Plus / Voyage 200 Mode WASM Hooks */
static jes68k_ti_keys_t g_wasm_ti_keys;

static void ti_keys_reset(void) {
    const int m = (int)g_wasm_emu.ti.model;
    jes68k_ti_keys_init(&g_wasm_ti_keys, m == JES68K_TI_MODEL_89 || m == JES68K_TI_MODEL_89T);
}

/* A key of the computer keyboard (see jes68k_ti_keys.h) goes down or up; id tells keys apart until they are released */
WASM_EXPORT void jes68k_wasm_ti68k_type(int id, int key, int mods, int down) {
    if (!g_wasm_ready) return;
    jes68k_ti_matrix_t m;
    g_wasm_ti_keys.mods = (uint8_t)mods;
    jes68k_ti_keys_key(&g_wasm_ti_keys, (uint8_t)id, (uint8_t)key, down != 0);
    jes68k_ti_keys_matrix(&g_wasm_ti_keys, &m);
    for (int c = 0; c < 10; c++)
        for (int r = 0; r < 8; r++) jes68k_ti68k_set_key(&g_wasm_emu.ti, c, r, ((m.rows[c] >> r) & 1u) != 0u);
    jes68k_ti68k_set_on_key(&g_wasm_emu.ti, m.on);
}

WASM_EXPORT int jes68k_wasm_boot_ti68k_builtin(void) {
    if (!g_wasm_ready) return 0;
    g_wasm_menu_active = false;
    const bool ok = jes68k_emu_boot_ti68k_builtin(&g_wasm_emu);
    ti_keys_reset();
    return ok ? 1 : 0;
}

WASM_EXPORT int jes68k_wasm_boot_ti68k_rom(const uint8_t *buf, uint32_t len, int is_ti89_hint) {
    if (!g_wasm_ready || !buf || len < 1024u) return 0;
    g_wasm_menu_active = false;
    const bool ok = jes68k_emu_boot_ti68k_rom(&g_wasm_emu, buf, len, is_ti89_hint ? "user_ti89.tib" : "user_ti92p.rom");
    ti_keys_reset();
    return ok ? 1 : 0;
}

WASM_EXPORT void jes68k_wasm_ti68k_clear_keys(void) {
    if (!g_wasm_ready) return;
    ti_keys_reset();
    jes68k_ti68k_clear_keys(&g_wasm_emu.ti);
}

/* Sun-3/80 ("Hydra", sun3x) Mode WASM Hooks (SunOS 4.1.1 + Clean-Room OpenMON / User PROM) */
WASM_EXPORT int jes68k_wasm_load_sun3x_kernel(const uint8_t *aout, uint32_t len, int single_user) {
    if (!g_wasm_ready || !aout || len < 32u) return 0;
    g_wasm_menu_active = false;
    const char *args = single_user ? "sd(0,0,0)vmunix -s" : "sd(0,0,0)vmunix";
    return jes68k_sun3x_boot_kernel(&g_wasm_emu, aout, len, args) ? 1 : 0;
}

WASM_EXPORT int jes68k_wasm_load_sun3x_prom(const uint8_t *prom, uint32_t len) {
    if (!g_wasm_ready || !prom || len < 65536u || len > JES68K_SUN3X_PROM_SIZE) return 0;
    g_wasm_menu_active = false;
    return jes68k_sun3x_load_prom(&g_wasm_emu, prom, len) ? 1 : 0;
}

WASM_EXPORT void jes68k_wasm_sun3x_set_video(int show_bwtwo) {
    if (!g_wasm_ready) return;
    g_wasm_emu.sun3x.show_bwtwo = (show_bwtwo != 0);
}

/* Motorola MVME147 (mvme68k) Mode WASM Hooks (OpenBSD 5.5 + 147Bug + PCC + WD33C93B + LANCE le0) */
WASM_EXPORT int jes68k_wasm_load_mvme147_kernel(const uint8_t *elf, uint32_t len, int single_user) {
    if (!g_wasm_ready || !elf || len < 52u) return 0;
    g_wasm_menu_active = false;
    return jes68k_mvme147_boot_elf(&g_wasm_emu, elf, len, single_user ? 0x02u : 0u) ? 1 : 0;
}

/* Commodore Amiga 3000 (ECS + AROS / Kickstart 2.04/3.1 + DF0 .ADF) WASM Hooks */
WASM_EXPORT int jes68k_wasm_boot_amiga_rom(const uint8_t *rom, uint32_t rom_len,
                                          const uint8_t *ext, uint32_t ext_len) {
    if (!g_wasm_ready || !rom || (rom_len != 262144u && rom_len != 524288u)) return 0;
    g_wasm_menu_active = false;
    const char *lbl = (ext && ext_len > 0u) ? "Amiga 3000 (AROS m68k ECS)" : "Amiga 3000 Kickstart ROM";
    return jes68k_emu_boot_amiga_rom(&g_wasm_emu, rom, rom_len, ext, ext_len, lbl) ? 1 : 0;
}

WASM_EXPORT int jes68k_wasm_amiga_insert_adf(const uint8_t *adf, uint32_t len) {
    if (!g_wasm_ready || !adf || len < 1024u) return 0;
    return jes68k_amiga_insert_adf(&g_wasm_emu.amiga, adf, len) ? 1 : 0;
}

WASM_EXPORT void jes68k_wasm_amiga_eject_adf(void) {
    if (!g_wasm_ready) return;
    jes68k_amiga_eject_adf(&g_wasm_emu.amiga);
}

WASM_EXPORT void jes68k_wasm_amiga_key(uint8_t rawkey, int down) {
    if (!g_wasm_ready) return;
    jes68k_amiga_key(&g_wasm_emu.amiga, rawkey, down != 0);
}

WASM_EXPORT void jes68k_wasm_amiga_mouse_delta(int dx, int dy, int lbtn, int rbtn) {
    if (!g_wasm_ready) return;
    jes68k_amiga_mouse_delta(&g_wasm_emu.amiga, dx, dy, lbtn, rbtn);
}

WASM_EXPORT void jes68k_wasm_amiga_mouse_abs(int x, int y, int lbtn, int rbtn) {
    if (!g_wasm_ready) return;
    jes68k_amiga_mouse_abs(&g_wasm_emu.amiga, x, y, lbtn, rbtn);
}

/* Unified 44.1 kHz Stereo Audio Drain (Genesis PSG+YM2612 & Mac ASC -> WebAudio) */
WASM_EXPORT uint32_t jes68k_wasm_audio_drain(float *out_l, float *out_r, uint32_t max_frames) {
    if (!g_wasm_ready || !out_l || !out_r || max_frames == 0u) return 0u;
    return jes68k_emu_drain_audio_f32(&g_wasm_emu, out_l, out_r, max_frames);
}

WASM_EXPORT uint32_t jes68k_wasm_drain_tty(uint8_t *out, uint32_t max_len) {
    if (!g_wasm_ready || !out || max_len == 0u) return 0u;
    return (uint32_t)jes68k_emu_tty_drain_tx(&g_wasm_emu, out, max_len);
}

/* First-Class Built-In Bluetooth 5.2 (Raspberry Pi RM2 CYW43439 Classic BR/EDR + BLE) WASM Hooks */
WASM_EXPORT void jes68k_wasm_bt_set_radio(int enable_classic, int enable_ble) {
    if (!g_wasm_ready) return;
    jes68k_bt_set_radio(&g_wasm_emu.bt, enable_classic != 0, enable_ble != 0);
}

WASM_EXPORT void jes68k_wasm_bt_set_scan(int enable) {
    if (!g_wasm_ready) return;
    jes68k_bt_set_scanning(&g_wasm_emu.bt, enable != 0);
    jes68k_bt_set_discoverable(&g_wasm_emu.bt, enable != 0);
}

WASM_EXPORT int jes68k_wasm_bt_pair_device(int transport, int dev_class, int pad_profile,
                                          const char *name, uint32_t addr_hi, uint32_t addr_lo) {
    if (!g_wasm_ready) return -1;
    uint8_t addr[6] = {
        (uint8_t)((addr_hi >> 8) & 0xFFu), (uint8_t)(addr_hi & 0xFFu),
        (uint8_t)((addr_lo >> 24) & 0xFFu), (uint8_t)((addr_lo >> 16) & 0xFFu),
        (uint8_t)((addr_lo >> 8) & 0xFFu), (uint8_t)(addr_lo & 0xFFu)
    };
    return jes68k_bt_pair_device(
        &g_wasm_emu.bt, addr,
        (jes68k_bt_transport_t)transport,
        (jes68k_bt_dev_class_t)dev_class,
        (jes68k_pad_profile_t)pad_profile,
        name ? name : "BT Device",
        -45
    );
}

WASM_EXPORT void jes68k_wasm_bt_unpair_all(void) {
    if (!g_wasm_ready) return;
    jes68k_bt_unpair_all(&g_wasm_emu.bt);
}

WASM_EXPORT int jes68k_wasm_bt_gamepad_mask(int player, uint32_t mask) {
    if (!g_wasm_ready || player < 0 || player > 1) return 0;
    uint16_t m = (uint16_t)(mask & 0x0FFFu);
    uint16_t prev = g_wasm_emu.bt.pad_state[player];
    jes68k_bt_set_gamepad_mask(&g_wasm_emu.bt, (uint8_t)player, m);
    if (g_wasm_menu_active && player == 0) {
        jes68k_menu_action_t act = jes68k_menu_handle_gamepad(&g_wasm_menu, m, prev);
        if (act == JES68K_MENU_ACT_REDRAW) wasm_menu_redraw();
        return (int)act;
    }
    return 0;
}

WASM_EXPORT void jes68k_wasm_bt_mouse_event(int dx, int dy, int wheel, int buttons) {
    if (!g_wasm_ready) return;
    if (dx < -127) dx = -127; else if (dx > 127) dx = 127;
    if (dy < -127) dy = -127; else if (dy > 127) dy = 127;
    if (wheel < -127) wheel = -127; else if (wheel > 127) wheel = 127;
    uint8_t rep[4] = {
        (uint8_t)(buttons & 0x07), (uint8_t)(int8_t)dx,
        (uint8_t)(int8_t)dy, (uint8_t)(int8_t)wheel
    };
    jes68k_bt_ingest_mouse_report(&g_wasm_emu.bt, rep, sizeof(rep));
}

WASM_EXPORT void jes68k_wasm_bt_kbd_tap(uint8_t mod, uint8_t usage) {
    if (!g_wasm_ready) return;
    uint8_t rep[8] = { mod, 0u, usage, 0u, 0u, 0u, 0u, 0u };
    uint8_t rel[8] = { 0u };
    if (g_wasm_menu_active) {
        uint8_t seq[16];
        size_t n = jes68k_hid_kbd_process_report(&g_wasm_kbd, rep, seq, sizeof(seq));
        (void)jes68k_hid_kbd_process_report(&g_wasm_kbd, rel, seq, sizeof(seq));
        for (size_t i = 0u; i < n; i++) (void)jes68k_wasm_menu_key(seq[i]);
        g_wasm_emu.bt.rx_kbd_reports++;
        return;
    }
    (void)jes68k_bt_ingest_kbd_report(&g_wasm_emu.bt, rep);
    (void)jes68k_bt_ingest_kbd_report(&g_wasm_emu.bt, rel);
}

WASM_EXPORT void jes68k_wasm_bt_console_rx(const uint8_t *buf, uint32_t len) {
    if (!g_wasm_ready || !buf || len == 0u) return;
    if (g_wasm_menu_active) {
        for (uint32_t i = 0u; i < len; i++) (void)jes68k_wasm_menu_key(buf[i]);
        g_wasm_emu.bt.rx_console_bytes += len;
        return;
    }
    jes68k_bt_ingest_console_rx(&g_wasm_emu.bt, buf, (size_t)len);
}

WASM_EXPORT const char *jes68k_wasm_bt_get_status_json(void) {
    if (!g_wasm_ready) return "{}";
    const jes68k_bt_t *bt = &g_wasm_emu.bt;
    size_t pos = 0u;
    int n = snprintf(g_bt_json_buf + pos, sizeof(g_bt_json_buf) - pos,
        "{\"radio\":%d,\"classic\":%d,\"ble\":%d,\"scan\":%d,\"connected\":%u,\"gamepads\":%u,"
        "\"pad0\":%u,\"pad1\":%u,\"rx_kbd\":%u,\"rx_mouse\":%u,\"rx_pad\":%u,\"rx_con\":%u,\"devices\":[",
        bt->radio_enabled ? 1 : 0, bt->classic_enabled ? 1 : 0, bt->ble_enabled ? 1 : 0,
        bt->scanning ? 1 : 0, (unsigned)jes68k_bt_connected_count(bt),
        (unsigned)jes68k_bt_connected_gamepads(bt),
        (unsigned)bt->pad_state[0], (unsigned)bt->pad_state[1],
        (unsigned)bt->rx_kbd_reports, (unsigned)bt->rx_mouse_reports,
        (unsigned)bt->rx_gamepad_reports, (unsigned)bt->rx_console_bytes);
    if (n > 0) pos += (size_t)n;
    bool first = true;
    static const char *const k_tr[3]  = { "Classic", "BLE", "USB" };
    static const char *const k_cls[5] = { "Keyboard", "Mouse", "Gamepad", "Combo", "Console" };
    for (uint32_t i = 0u; i < JES68K_BT_MAX_DEVICES && pos + 160u < sizeof(g_bt_json_buf); i++) {
        const jes68k_bt_device_t *d = &bt->devices[i];
        if (!d->in_use) continue;
        char safe_name[JES68K_BT_NAME_MAX];
        strncpy(safe_name, d->name, sizeof(safe_name) - 1u);
        safe_name[sizeof(safe_name) - 1u] = '\0';
        for (size_t j = 0u; safe_name[j]; j++) if (safe_name[j] == '"' || safe_name[j] == '\\') safe_name[j] = ' ';
        n = snprintf(g_bt_json_buf + pos, sizeof(g_bt_json_buf) - pos,
            "%s{\"name\":\"%s\",\"transport\":\"%s\",\"cls\":\"%s\",\"slot\":%u,\"conn\":%d,"
            "\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\"}",
            first ? "" : ",", safe_name,
            k_tr[d->transport <= JES68K_BT_TRANS_USB ? d->transport : 0],
            k_cls[d->dev_class <= JES68K_BT_DEV_CONSOLE ? d->dev_class : 0],
            (unsigned)d->player_slot, d->connected ? 1 : 0,
            d->addr[0], d->addr[1], d->addr[2], d->addr[3], d->addr[4], d->addr[5]);
        if (n > 0) pos += (size_t)n;
        first = false;
    }
    if (pos + 4u < sizeof(g_bt_json_buf)) {
        g_bt_json_buf[pos++] = ']';
        g_bt_json_buf[pos++] = '}';
        g_bt_json_buf[pos] = '\0';
    }
    return g_bt_json_buf;
}

/* Dual-100M Ethernet Virtual Gateway & Host WebSocket Bridge Hooks */
WASM_EXPORT void jes68k_wasm_net_set_mode(int mode) {
    if (!g_wasm_ready) return;
    g_wasm_emu.net_gw.mode = (mode == 1) ? JES68K_NET_MODE_PATCH : JES68K_NET_MODE_GATEWAY;
    g_wasm_emu.nic_patch_cable = (mode == 1);
}

WASM_EXPORT void jes68k_wasm_net_set_bridge(int connected) {
    if (!g_wasm_ready) return;
    g_wasm_emu.net_gw.host_bridge_connected = (connected != 0);
}

WASM_EXPORT uint32_t jes68k_wasm_net_drain_tx(uint8_t *out, uint32_t max_len) {
    if (!g_wasm_ready || !out || max_len < 2u) return 0u;
    return jes68k_net_host_drain_tx(&g_wasm_emu.net_gw, out, max_len);
}

WASM_EXPORT int jes68k_wasm_net_inject_rx(int nic_idx, const uint8_t *frame, uint32_t len) {
    if (!g_wasm_ready || !frame || len < 14u || len > JES68K_NET_MAX_FRAME) return 0;
    return jes68k_net_host_inject_rx(&g_wasm_emu, nic_idx, frame, (uint16_t)len) ? 1 : 0;
}

WASM_EXPORT const char *jes68k_wasm_get_telemetry_json(void) {
    if (!g_wasm_ready) return "{}";
    uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC);
    char dasm[96];
    (void)jes68k_emu_disasm(&g_wasm_emu, pc, dasm, sizeof(dasm));
    /* Escape double quotes if any in disassembly */
    for (size_t i = 0u; dasm[i]; i++) {
        if (dasm[i] == '"' || dasm[i] == '\\') dasm[i] = '\'';
    }

    char gtitle[49], mlabel[49], tlabel[49];
    strncpy(gtitle, g_wasm_emu.gen.cart_title, 48u); gtitle[48] = '\0';
    strncpy(mlabel, g_wasm_emu.mac.rom_label, 48u);  mlabel[48] = '\0';
    strncpy(tlabel, g_wasm_emu.ti.rom_label, 48u);   tlabel[48] = '\0';
    for (size_t i = 0u; gtitle[i]; i++) if (gtitle[i] == '"' || gtitle[i] == '\\') gtitle[i] = ' ';
    for (size_t i = 0u; mlabel[i]; i++) if (mlabel[i] == '"' || mlabel[i] == '\\') mlabel[i] = ' ';
    for (size_t i = 0u; tlabel[i]; i++) if (tlabel[i] == '"' || tlabel[i] == '\\') tlabel[i] = ' ';

    snprintf(g_telem_buf, sizeof(g_telem_buf),
        "{\"pc\":%u,\"sr\":%u,\"sp\":%u,\"vbr\":%u,\"cacr\":%u,"
        "\"d\":[%u,%u,%u,%u,%u,%u,%u,%u],"
        "\"a\":[%u,%u,%u,%u,%u,%u,%u,%u],"
        "\"dasm\":\"%s\","
        "\"cycles\":%.0f,\"rtc_ns\":%.0f,"
        "\"reads\":%.0f,\"writes\":%.0f,\"berr\":%u,\"irqs\":%u,"
        "\"overlay\":%d,\"halted\":%d,\"mode\":%d,\"leds\":%u,"
        "\"disk_sec\":%.0f,\"disk_alloc_kb\":%u,\"blk_rd\":%u,\"blk_wr\":%u,"
        "\"net0_tx\":%u,\"net0_rx\":%u,\"net1_tx\":%u,\"net1_rx\":%u,"
        "\"net_mode\":%u,\"net_bridge\":%d,\"net_gw_rep\":%u,\"net_routed\":%u,"
        "\"gen_loaded\":%d,\"gen_title\":\"%s\",\"gen_frames\":%u,\"gen_psg\":%u,\"gen_ym\":%u,\"gen_z80_cyc\":%.0f,\"gen_z80_run\":%d,"
        "\"mac_loaded\":%d,\"mac_label\":\"%s\",\"mac_scsi_cmds\":%u,\"mac_scsi_rd\":%u,\"mac_depth\":%u,"
        "\"ti_loaded\":%d,\"ti_label\":\"%s\",\"ti_model\":%d,\"ti_lcd\":%u,\"ti_ai1\":%u,\"ti_swaps\":%u,"
        "\"sun3x_active\":%d,\"sun3x_bwtwo\":%d,\"sun3x_prom\":%d,\"sun3x_le_tx\":%u,\"sun3x_le_rx\":%u,"
        "\"mvme_active\":%d,\"mvme_le_tx\":%u,\"mvme_le_rx\":%u,"
        "\"amiga_loaded\":%d,\"amiga_frames\":%u,\"amiga_blits\":%u,\"amiga_cop\":%u,\"amiga_adf\":%d,"
        "\"amiga_pal\":%d,\"amiga_cyl\":%u,\"amiga_label\":\"%s\"}",
        pc,
        m68k_get_reg(NULL, M68K_REG_SR),
        m68k_get_reg(NULL, M68K_REG_SP),
        m68k_get_reg(NULL, M68K_REG_VBR),
        m68k_get_reg(NULL, M68K_REG_CACR),
        m68k_get_reg(NULL, M68K_REG_D0), m68k_get_reg(NULL, M68K_REG_D1),
        m68k_get_reg(NULL, M68K_REG_D2), m68k_get_reg(NULL, M68K_REG_D3),
        m68k_get_reg(NULL, M68K_REG_D4), m68k_get_reg(NULL, M68K_REG_D5),
        m68k_get_reg(NULL, M68K_REG_D6), m68k_get_reg(NULL, M68K_REG_D7),
        m68k_get_reg(NULL, M68K_REG_A0), m68k_get_reg(NULL, M68K_REG_A1),
        m68k_get_reg(NULL, M68K_REG_A2), m68k_get_reg(NULL, M68K_REG_A3),
        m68k_get_reg(NULL, M68K_REG_A4), m68k_get_reg(NULL, M68K_REG_A5),
        m68k_get_reg(NULL, M68K_REG_A6), m68k_get_reg(NULL, M68K_REG_A7),
        dasm,
        (double)g_wasm_emu.total_cycles, (double)g_wasm_emu.rtc_ns,
        (double)g_wasm_emu.bus_reads, (double)g_wasm_emu.bus_writes,
        g_wasm_emu.bus_errors, g_wasm_emu.irqs_taken,
        g_wasm_emu.rom_overlay ? 1 : 0,
        g_wasm_emu.sys_halted ? 1 : 0,
        (int)g_wasm_emu.mode,
        g_wasm_emu.led_mask,
        (double)g_wasm_emu.blk.disk_sectors,
        g_wasm_emu.blk.disk_alloc_chunks * (JES68K_DISK_CHUNK_SIZE / 1024u),
        g_wasm_emu.blk.sectors_read, g_wasm_emu.blk.sectors_written,
        g_wasm_emu.net[0].tx_packets, g_wasm_emu.net[0].rx_packets,
        g_wasm_emu.net[1].tx_packets, g_wasm_emu.net[1].rx_packets,
        g_wasm_emu.net_gw.mode, g_wasm_emu.net_gw.host_bridge_connected ? 1 : 0,
        g_wasm_emu.net_gw.gw_replies, g_wasm_emu.net_gw.routed_packets,
        g_wasm_emu.gen.rom_loaded ? 1 : 0, gtitle, g_wasm_emu.gen.vdp.frame_cnt,
        g_wasm_emu.gen.psg.writes, g_wasm_emu.gen.ym.writes,
        (double)g_wasm_emu.gen.z80.total_cycles,
        (g_wasm_emu.gen.z80_reset_n && !g_wasm_emu.gen.z80_busreq) ? 1 : 0,
        g_wasm_emu.mac.rom_loaded ? 1 : 0, mlabel, g_wasm_emu.mac.scsi.cmds_executed,
        g_wasm_emu.mac.scsi.sectors_read, (unsigned)(1u << (g_wasm_emu.mac.rbv.mon_p & 3u)),
        g_wasm_emu.ti.rom_loaded ? 1 : 0, tlabel, (int)g_wasm_emu.ti.model,
        (unsigned)(0x4C00u + ((g_wasm_emu.ti.io2[0x17] & 3u) << 12)), g_wasm_emu.ti.ai1_count, g_wasm_emu.ti.lcd_frames,
        g_wasm_emu.sun3x.active ? 1 : 0, g_wasm_emu.sun3x.show_bwtwo ? 1 : 0,
        g_wasm_emu.sun3x.real_prom_loaded ? 1 : 0,
        g_wasm_emu.sun3x.lance.tx_packets, g_wasm_emu.sun3x.lance.rx_packets,
        g_wasm_emu.mvme.active ? 1 : 0,
        g_wasm_emu.mvme.lance.tx_packets, g_wasm_emu.mvme.lance.rx_packets,
        g_wasm_emu.amiga.rom_loaded ? 1 : 0, g_wasm_emu.amiga.frame_cnt,
        g_wasm_emu.amiga.blt_ops, g_wasm_emu.amiga.cop_instrs,
        g_wasm_emu.amiga.df0.inserted ? 1 : 0,
        g_wasm_emu.amiga.pal_mode ? 1 : 0,
        (unsigned)g_wasm_emu.amiga.df0.cyl,
        g_wasm_emu.amiga.rom_label);
    return g_telem_buf;
}
