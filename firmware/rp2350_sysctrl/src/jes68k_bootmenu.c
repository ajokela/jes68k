#include "jes68k_bootmenu.h"
#include "jes68k_rtc.h"

#include <stdio.h>
#include <string.h>

static const char *error_text(int rc) {
    switch (rc) {
    case -18:  return "This system's bitstream does not answer";
    case -19:  return "microSD card not readable";
    case -21:
    case -31:  return "File not found on the microSD card";
    case -24:  return "Not a possible size for a Genesis game";
    case -25:  return "No game chosen: put ROM files in /GENESIS";
    case -27:  return "Not the software of a TI calculator";
    case -29:  return "The file for its disk is not on the microSD card";
    case -30:  return "Its disk file is in pieces: copy it to an empty card";
    case -28:  return "Put a calculator's ROM dump or .89U file in /TI68K";
    case -41:  return "Not the ROM of a Macintosh IIci, or damaged";
    case -42:  return "Its disk image has no partition map: see MAC/README.TXT";
    case -43:  return "No ROM chosen: put your Mac IIci's in /MAC";
    case -26:
    case JES68K_DOCK_ERR_SAVE:       return "Its save on the microSD card is not readable";
    case -23:
    case -33:
    case JES68K_DOCK_ERR_SDRAM:      return "SDRAM check failed";
    case JES68K_DOCK_ERR_GONE:       return "The dock is not connected";
    case JES68K_DOCK_ERR_TIMEOUT:    return "The dock does not answer";
    case JES68K_DOCK_ERR_WRONG:      return "Not a JES-DG64 dock, or old dock firmware";
    case JES68K_DOCK_ERR_NO_CART:    return "No cartridge in the dock, or it was pulled";
    case JES68K_DOCK_ERR_FAULT:      return "Cartridge draws too much current";
    case JES68K_DOCK_ERR_BAD_HEADER: return "Cartridge not readable: clean its contacts";
    case JES68K_DOCK_ERR_BAD_SIZE:   return "Cartridge header with an impossible size";
    case JES68K_DOCK_ERR_CANCELLED:  return "Copy stopped";
    case -102: return "No microSD card to load the bitstream from";
    case -106: return "The FPGA does not start";
    case -113: return "Bitstream file missing in /JES68K/BIT";
    default:   return (rc <= -100) ? "Loading the bitstream failed" : "Loading failed";
    }
}

static void set_message(jes68k_bootmenu_t *bm, const char *text) {
    snprintf(bm->menu->status_msg, sizeof(bm->menu->status_msg), "%s", text);
    bm->menu->countdown_active = false;
}

/* ---- the clock ---- */

/* Its line on the screen; true = it has changed */
static bool look_at_clock(jes68k_bootmenu_t *bm) {
    jes68k_time_t t;
    char line[sizeof(bm->menu->clock)], text[48];
    const int rc = jes68k_rtc_get(bm->hal, &t);
    if (rc == JES68K_RTC_NO_CHIP) {
        snprintf(line, sizeof(line), "Clock: its chip does not answer");
    } else if (rc == JES68K_RTC_NOT_SET) {
        snprintf(line, sizeof(line), "Clock: not set, press T");
    } else {
        jes68k_time_text(&t, text, sizeof(text));
        snprintf(line, sizeof(line), "Clock: %s%s", text, rc == JES68K_RTC_NO_BATTERY ? ", lost when switched off" : "");
    }
    if (strcmp(line, bm->menu->clock) == 0) return false;
    memcpy(bm->menu->clock, line, sizeof(line));
    return true;
}

static void show(jes68k_bootmenu_t *bm) {
    (void)look_at_clock(bm);
    jes68k_menu_render(bm->menu, bm->ipc);
}

static void open_clock_page(jes68k_bootmenu_t *bm) {
    jes68k_time_t t;
    const int rc = jes68k_rtc_get(bm->hal, &t);
    if (rc != JES68K_RTC_NO_CHIP) jes68k_clock_edit_open(&bm->menu->edit, rc == JES68K_RTC_NOT_SET ? NULL : &t);
    show(bm);
}

static void set_clock(jes68k_bootmenu_t *bm) {
    jes68k_time_t t;
    bool only_zone;
    if (!bm->menu->edit.open) return;
    jes68k_clock_edit_result(&bm->menu->edit, &t, &only_zone);
    if (only_zone) (void)jes68k_rtc_set_zone(bm->hal, t.zone);
    else (void)jes68k_rtc_set(bm->hal, &t);
    bm->menu->edit.open = false;
    show(bm); /* the clock's line tells what came of it */
}

/* The CPU is held, so the FPGA has let go of the card */
static int mount_card(jes68k_bootmenu_t *bm, jes68k_fat32_t *fs, bool read_list) {
    bm->hal->sd_spi_claim(true);
    bm->sys->sd_bus_owned_by_rp = true;
    int rc = bm->mount(bm->ctx, fs);
    if (rc == 0 && read_list) rc = jes68k_menu_load_from_fat32(bm->menu, fs);
    bm->hal->sd_spi_claim(false);
    bm->sys->sd_bus_owned_by_rp = false;
    return rc;
}

int jes68k_bootmenu_check_bitstream(jes68k_bootmenu_t *bm, jes68k_mode_t mode) {
    const bool    free_card = jes68k_sys_card_is_ours(bm->sys);
    static uint8_t hdr[256];
    jes68k_fat32_t      fs;
    jes68k_fat32_file_t file;
    int rc = -4;
    if (!bm->hal->sd_card_present()) return -2;
    if (!bm->hal->get_fpga_done()) return 0;
    if (!free_card && !jes68k_ipc_acquire_cpu_hold(bm->ipc, bm->hal->delay_ms, 25u)) return 0; /* a foreign design */

    bm->hal->sd_spi_claim(true);
    if (bm->mount(bm->ctx, &fs) != 0) {
        rc = -12;
    } else if (jes68k_fat32_open(&fs, jes68k_mode_sd_path(mode), &file) != 0 || file.size_bytes < 64u) {
        rc = -13;
    } else {
        const int32_t n = jes68k_fat32_read(&fs, &file, hdr, (uint32_t)sizeof(hdr));
        for (int32_t i = 0; i + 1 < n && rc != 0; i++) if (hdr[i] == 0xBDu && hdr[i + 1] == 0xB3u) rc = 0; /* sync word */
    }
    bm->hal->sd_spi_claim(false);
    if (rc != 0 && !free_card && !bm->open) jes68k_ipc_set_cpu_hold(bm->ipc, false);
    return rc;
}

/* ---- battery RAM ---- */

/* The card, with keyboard and gamepads served before each sector: a game may be running */
typedef struct {
    jes68k_bootmenu_t *bm;
    jes68k_fat32_t     card;
} served_t;

static int served_read(void *ctx, uint32_t lba, uint8_t out[512]) {
    served_t *s = (served_t *)ctx;
    if (s->bm->idle) s->bm->idle(s->bm->ctx);
    return s->card.read_sector(s->card.ctx, lba, out);
}

static int served_write(void *ctx, uint32_t lba, const uint8_t in[512]) {
    served_t *s = (served_t *)ctx;
    if (s->bm->idle) s->bm->idle(s->bm->ctx);
    return s->bm->write_sector(s->card.ctx, lba, in);
}

static int with_card(jes68k_bootmenu_t *bm, uint32_t now_ms, bool store) {
    served_t s = { .bm = bm };
    bm->hal->sd_spi_claim(true);
    bm->sys->sd_bus_owned_by_rp = true;
    int rc = bm->mount(bm->ctx, &s.card);
    if (rc == 0) {
        jes68k_fat32_t fs = s.card;
        fs.read_sector = served_read;
        fs.ctx         = &s;
        rc = store ? jes68k_saves_store(&bm->saves, bm->ipc, &fs, served_write, now_ms) : jes68k_saves_restore(&bm->saves, bm->ipc, &fs);
    } else {
        if (store) jes68k_saves_wait(&bm->saves, now_ms);
        rc = -100;
    }
    bm->hal->sd_spi_claim(false);
    bm->sys->sd_bus_owned_by_rp = false;
    return rc;
}

static void store_save(jes68k_bootmenu_t *bm, uint32_t now_ms) {
    if (!bm->write_sector) return;
    if (bm->hal->sd_card_present()) (void)with_card(bm, now_ms, true);
    else bm->saves.retry_ms = 0u; /* the next card gets its chance at once */
}

/* The CPU is held, so the card is ours */
static void store_mac_settings(jes68k_bootmenu_t *bm) {
    jes68k_fat32_t fs;
    if (!bm->mac.dirty || !bm->write_sector || !bm->hal->sd_card_present()) return;
    bm->hal->sd_spi_claim(true);
    bm->sys->sd_bus_owned_by_rp = true;
    if (bm->mount(bm->ctx, &fs) == 0) (void)jes68k_mac_settings_store(&bm->mac, &fs, bm->write_sector);
    bm->hal->sd_spi_claim(false);
    bm->sys->sd_bus_owned_by_rp = false;
}

/* The game is in SDRAM, the CPU not let go yet */
static int on_game_ready(void *ctx) {
    jes68k_bootmenu_t *bm = (jes68k_bootmenu_t *)ctx;
    if (bm->sys->active_mode == JES68K_MODE_MAC_SYSTEM7) { jes68k_mac_settings_begin(&bm->mac, bm->ipc); return 0; }
    if (!jes68k_saves_begin(&bm->saves, bm->ipc, bm->started_ms)) return 0;
    const int rc = bm->hal->sd_card_present() ? with_card(bm, bm->started_ms, false) : -100;
    if (rc == -100) {
        jes68k_ipc_tty_puts(bm->ipc, bm->hal->sd_card_present() ? "\r\n  microSD card not readable" : "\r\n  No microSD card");
        jes68k_ipc_tty_puts(bm->ipc, bm->saves.ti ? ": what you archive now is gone when it stops.\r\n" : ": what you save in this game is gone when it stops.\r\n");
        bm->hal->delay_ms(3000u);
        return 0;
    }
    if (rc < 0) {
        bm->saves.active = false;
        return -6;
    }
    if (rc > 0) jes68k_ipc_tty_puts(bm->ipc, bm->saves.ti ? "\r\n  Archived variables: from the microSD card.\r\n" : "\r\n  Battery RAM: from the microSD card.\r\n");
    return 0;
}

void jes68k_bootmenu_autosave(jes68k_bootmenu_t *bm, uint32_t now_ms) {
    if (bm->open || !bm->saves.active || !jes68k_sys_card_is_ours(bm->sys)) return;
    if (jes68k_saves_look(&bm->saves, bm->ipc, now_ms)) store_save(bm, now_ms);
}

/* A calculator that is just tidying up its archive may finish: stopped half-way through, it could lose what it was moving.
 * 0.3 s without a change will do, and after 5 s it has had its chance. */
static void let_it_finish(jes68k_bootmenu_t *bm) {
    uint32_t last = 0u, now = 0u, still = 0u;
    if (bm->sys->mode_unknown || bm->sys->active_mode != JES68K_MODE_TI68K_CAS || !jes68k_saves_count(&bm->saves, bm->ipc, &last)) return;
    for (uint32_t t = 0u; t < 5000u && still < 300u; t += 20u) {
        bm->hal->delay_ms(20u);
        if (bm->idle) bm->idle(bm->ctx);
        if (!jes68k_saves_count(&bm->saves, bm->ipc, &now)) return;
        still = now == last ? still + 20u : 0u;
        last  = now;
    }
}

/* The CPU has just been stopped for good: what is not on the card yet goes there now */
static void save_the_rest(jes68k_bootmenu_t *bm, uint32_t now_ms) {
    uint32_t count = 0u;
    jes68k_mac_settings_look(&bm->mac, bm->ipc);
    store_mac_settings(bm);
    const bool ti = jes68k_saves_count(&bm->saves, bm->ipc, &count);
    if (ti) bm->hal->delay_ms(10u); /* the FPGA finishes a block that is being erased */
    if (ti && jes68k_saves_count(&bm->saves, bm->ipc, &count) && count != bm->saves.stored) {
        jes68k_ipc_tty_puts(bm->ipc, "\x1b[2J\x1b[H\r\n  Saving what is in the archive ...\r\n");
    }
    if (jes68k_saves_look_all(&bm->saves, bm->ipc, bm->idle, bm->ctx)) store_save(bm, now_ms);
}

void jes68k_bootmenu_leave_game(jes68k_bootmenu_t *bm, uint32_t now_ms) {
    if (!bm->open && (bm->saves.active || bm->mac.active)) {
        let_it_finish(bm);
        if (jes68k_ipc_acquire_cpu_hold(bm->ipc, bm->hal->delay_ms, 25u)) save_the_rest(bm, now_ms);
    }
    bm->saves.active = false;
    bm->ti.active    = false;
    bm->mac.active   = false;
}

int jes68k_bootmenu_open(jes68k_bootmenu_t *bm, uint32_t now_ms, bool by_hand) {
    const bool was_open = bm->open;
    const bool card_in  = bm->hal->sd_card_present();
    bm->open      = false;
    bm->ti.active = false;

    if (by_hand && !was_open) let_it_finish(bm);
    if (jes68k_ipc_acquire_cpu_hold(bm->ipc, bm->hal->delay_ms, 25u)) {
        if (by_hand && !was_open) {
            bm->sys->fpga_used = true;
            save_the_rest(bm, now_ms);
        }
    } else {
        int rc = jes68k_sys_load_mode_from_sd(bm->sys, bm->hal, JES68K_MODE_NETBSD_VIRT68K);
        if (rc != 0) return -100 + rc;
        if (!jes68k_ipc_acquire_cpu_hold(bm->ipc, bm->hal->delay_ms, 25u)) return -18;
    }
    jes68k_ipc_send_hid_input(bm->ipc, 0u, 0u, 0u, 0, 0); /* what is held down now is not meant for the next system */

    jes68k_fat32_t fs;
    if (was_open && card_in) store_mac_settings(bm);
    if (was_open && card_in && bm->saves.active && bm->saves.dirty) store_save(bm, now_ms); /* another card, another try */
    if (card_in && mount_card(bm, &fs, true) == 0) {
        if (by_hand) bm->menu->countdown_active = false;
        if (bm->mac.dirty) set_message(bm, "The Mac's settings are NOT saved: card write-protected or full?");
        else if (bm->saves.active && bm->saves.dirty) set_message(bm, bm->saves.ti ? "Archive NOT saved: is the card write-protected or full?" : "Game NOT saved: is the microSD card write-protected or full?");
        else if (bm->saves.active && bm->saves.beside) {
            char msg[64];
            snprintf(msg, sizeof(msg), "Other save kept, this one is in %s", strrchr(bm->saves.path, '/') + 1);
            set_message(bm, msg);
        } else if (bm->saves.active && bm->saves.ti && by_hand && !was_open) {
            set_message(bm, "Calculator off: what you archived is kept, its RAM is not");
        }
    } else {
        jes68k_menu_init(bm->menu);
        set_message(bm, card_in ? "microSD card not readable: it must be FAT32"
                                : (bm->saves.active && bm->saves.dirty) ? (bm->saves.ti ? "The archive is NOT saved yet: put in a microSD card" : "The game is NOT saved yet: put in a microSD card")
                                : "No microSD card. Put one in, and the list appears.");
    }

    if (!was_open || bm->cart.title[0] == '\0') bm->dock_seen = 0u; /* look (again) at what is in the dock */
    if (bm->dock_seen > 0u) {
        jes68k_menu_set_dock_cart(bm->menu, bm->cart.title);
    } else {
        bm->cart.title[0] = '\0';
    }
    bm->card    = (jes68k_debounce_t){ .stable = card_in, .raw = card_in, .since_ms = now_ms };
    bm->tick_ms = now_ms;
    bm->dock_ms = now_ms;
    bm->open    = true;
    show(bm);
    return 0;
}

static bool on_progress(void *ctx, uint32_t done, uint32_t total) {
    jes68k_bootmenu_t *bm = (jes68k_bootmenu_t *)ctx;
    uint32_t percent = done * 100u / total; /* 8 MB * 100 still fits */
    if (percent != bm->shown_percent) {
        char line[48];
        snprintf(line, sizeof(line), "\r  %3u %% of %u KB", (unsigned)percent, (unsigned)(total / 1024u));
        jes68k_ipc_tty_puts(bm->ipc, line);
        bm->shown_percent = percent;
    }
    return !bm->busy || bm->busy(bm->ctx);
}

static void start_item(jes68k_bootmenu_t *bm, uint32_t now_ms, const jes68k_menu_item_t *item) {
    int rc = 0;
    bm->saves.active = false; /* what was in SDRAM goes now */
    bm->started_ms   = now_ms;
    jes68k_menu_on_ready(on_game_ready, bm);
    if (item->from_dock) {
        bm->shown_percent = 101u;
        rc = jes68k_dock_start(bm->dock, bm->sys, bm->hal, bm->ipc, &bm->cart, on_progress, bm);
    } else {
        jes68k_fat32_t fs;
        memset(&fs, 0, sizeof(fs));
        if (item->payload[0] != '\0') {
            if (!jes68k_ipc_acquire_cpu_hold(bm->ipc, bm->hal->delay_ms, 25u)) rc = -18;
            else if (mount_card(bm, &fs, false) != 0) rc = -19;
        }
        if (rc == 0) rc = jes68k_menu_boot_item(item, bm->sys, bm->hal, bm->ipc, &fs, NULL);
    }
    if (rc == 0) {
        bm->open = false;
        if (item->mode == JES68K_MODE_TI68K_CAS) jes68k_ti_input_start(&bm->ti, bm->ipc);
        return;
    }

    /* Back to the menu; if the FPGA has no screen to show it on now, open() gives it one */
    if (!jes68k_ipc_acquire_cpu_hold(bm->ipc, bm->hal->delay_ms, 25u) && jes68k_bootmenu_open(bm, now_ms, true) != 0) return;
    char msg[64];
    snprintf(msg, sizeof(msg), "%s (%d)", error_text(rc), rc);
    set_message(bm, msg);
    show(bm);
}

void jes68k_bootmenu_action(jes68k_bootmenu_t *bm, uint32_t now_ms, jes68k_menu_action_t act) {
    if (!bm->open) return;
    if (act == JES68K_MENU_ACT_REDRAW) {
        show(bm);
    } else if (act == JES68K_MENU_ACT_RESCAN) {
        (void)jes68k_bootmenu_open(bm, now_ms, true);
    } else if (act == JES68K_MENU_ACT_CLOCK) {
        open_clock_page(bm);
    } else if (act == JES68K_MENU_ACT_CLOCK_SET) {
        set_clock(bm);
    } else if (act == JES68K_MENU_ACT_MONITOR) {
        const jes68k_menu_item_t monitor = {
            .title = "Stage-1 MC68030 Boot Monitor", .mode = JES68K_MODE_NETBSD_VIRT68K, .overlay_en = true
        };
        start_item(bm, now_ms, &monitor);
    } else if (act == JES68K_MENU_ACT_BOOT && bm->menu->selected < bm->menu->count) {
        const jes68k_menu_item_t item = bm->menu->items[bm->menu->selected]; /* the list may be read again meanwhile */
        start_item(bm, now_ms, &item);
    }
}

static void poll_dock(jes68k_bootmenu_t *bm, uint32_t now_ms) {
    if (!bm->dock || now_ms - bm->dock_ms < JES68K_BOOTMENU_DOCK_MS) return;
    bm->dock_ms = now_ms;
    bool cart = false;
    (void)jes68k_dock_ping(bm->dock, &cart);
    if (!cart) {
        if (bm->cart.title[0] != '\0') {
            bm->cart.title[0] = '\0';
            jes68k_menu_set_dock_cart(bm->menu, NULL);
            show(bm);
        }
        bm->dock_seen = 0u;
        return;
    }
    /* The second time in a row it is all the way in: then 5 V for a moment to read its name */
    if (bm->dock_seen >= 2u || ++bm->dock_seen < 2u) return;
    int rc = jes68k_dock_identify(bm->dock, &bm->cart);
    if (rc == 0) {
        jes68k_menu_set_dock_cart(bm->menu, bm->cart.title);
    } else {
        char msg[64];
        bm->cart.title[0] = '\0';
        snprintf(msg, sizeof(msg), "%s (%d)", error_text(rc), rc);
        snprintf(bm->menu->status_msg, sizeof(bm->menu->status_msg), "%s", msg);
    }
    show(bm);
}

void jes68k_bootmenu_poll(jes68k_bootmenu_t *bm, uint32_t now_ms) {
    if (!bm->open) return;
    if (jes68k_debounce(&bm->card, now_ms, bm->hal->sd_card_present(), JES68K_BOOTMENU_CARD_MS)) {
        (void)jes68k_bootmenu_open(bm, now_ms, true);
        return;
    }
    poll_dock(bm, now_ms);
    if (now_ms - bm->tick_ms >= 1000u) {
        bm->tick_ms = now_ms;
        const jes68k_menu_action_t act = jes68k_menu_tick_1s(bm->menu);
        if (act != JES68K_MENU_ACT_NONE) jes68k_bootmenu_action(bm, now_ms, act);
        else if (!bm->menu->edit.open && look_at_clock(bm)) jes68k_menu_render_clock(bm->menu, bm->ipc);
    }
}
