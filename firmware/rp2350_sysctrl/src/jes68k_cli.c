#include "jes68k_cli.h"
#include "jes68k_rtc.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* A number of up to max_digits digits, and the character behind it if there has to be one */
static bool number(const char **p, uint32_t max_digits, char behind, uint32_t *v) {
    uint32_t n = 0u;
    for (*v = 0u; n < max_digits && isdigit((unsigned char)**p); n++) *v = *v * 10u + (uint32_t)(*(*p)++ - '0');
    if (n == 0u || (behind && **p != behind)) return false;
    if (behind) (*p)++;
    return true;
}

static void blanks(const char **p) { while (**p == ' ' || **p == '\t') (*p)++; }

/* "2026-12-29 21:45[:07] [-06:00]", local time; without a zone t->zone stays */
static bool parse_time(const char *p, jes68k_time_t *t) {
    uint32_t y, mo, d, h, mi, s = 0u, zh, zm = 0u;
    if (!number(&p, 4u, '-', &y) || !number(&p, 2u, '-', &mo) || !number(&p, 2u, ' ', &d)) return false;
    blanks(&p);
    if (!number(&p, 2u, ':', &h) || !number(&p, 2u, '\0', &mi)) return false;
    if (*p == ':') { p++; if (!number(&p, 2u, '\0', &s)) return false; }
    if (*p != '\0' && *p != ' ' && *p != '\t') return false;
    blanks(&p);
    if (*p == '+' || *p == '-') {
        const int32_t sign = *p++ == '-' ? -1 : 1;
        if (!number(&p, 2u, '\0', &zh)) return false;
        if (*p == ':') { p++; if (!number(&p, 2u, '\0', &zm)) return false; }
        const int32_t zone = sign * (int32_t)(60u * zh + zm);
        if (zm % 15u != 0u || zm > 45u || zone < JES68K_ZONE_MIN || zone > JES68K_ZONE_MAX) return false;
        t->zone = (int16_t)zone;
    }
    blanks(&p);
    if (*p != '\0' || y < JES68K_RTC_FIRST_YEAR || y > JES68K_RTC_LAST_YEAR || mo < 1u || mo > 12u || d < 1u || d > jes68k_days_in_month((uint16_t)y, (uint8_t)mo) ||
        h > 23u || mi > 59u || s > 59u) return false;
    const jes68k_date_t date = { .year = (uint16_t)y, .month = (uint8_t)mo, .day = (uint8_t)d, .hour = (uint8_t)h, .minute = (uint8_t)mi, .second = (uint8_t)s };
    t->utc = jes68k_date_to_unix(&date) - (uint32_t)(60 * (int32_t)t->zone);
    return true;
}

static int clock_command(const jes68k_sys_hal_t *hal, const char *arg, char *resp, size_t resp_cap) {
    jes68k_time_t t = { 0u, 0 };
    blanks(&arg);
    int rc = jes68k_rtc_get(hal, &t);
    if (*arg != '\0' && rc != JES68K_RTC_NO_CHIP) {
        if (!parse_time(arg, &t)) {
            snprintf(resp, resp_cap, "ERR use: clock 2026-12-29 21:45[:07] [-06:00]  (local time, time zone)\r\n");
            return -2;
        }
        rc = jes68k_rtc_set(hal, &t);
    }
    if (rc == JES68K_RTC_NO_CHIP) {
        snprintf(resp, resp_cap, "ERR the clock chip does not answer\r\n");
        return -1;
    }
    if (rc == JES68K_RTC_NOT_SET) {
        snprintf(resp, resp_cap, "clock=not set (clock 2026-12-29 21:45 -06:00 sets it; is there a battery in the holder?)\r\n");
        return 0;
    }
    jes68k_date_t d;
    const unsigned away = (unsigned)(t.zone < 0 ? -t.zone : t.zone);
    jes68k_date_from_unix(jes68k_time_local(&t), &d);
    snprintf(resp, resp_cap, "clock=%04u-%02u-%02u %02u:%02u:%02u UTC%c%02u:%02u (battery switch %s)\r\n", (unsigned)d.year, (unsigned)d.month, (unsigned)d.day,
             (unsigned)d.hour, (unsigned)d.minute, (unsigned)d.second, t.zone < 0 ? '-' : '+', away / 60u, away % 60u,
             rc == JES68K_RTC_OK ? "on" : "OFF: the time is lost without power");
    return 0;
}

int jes68k_cli_exec(
    jes68k_sys_state_t      *st,
    const jes68k_sys_hal_t  *hal,
    const char             *line,
    char                   *resp,
    size_t                  resp_cap
) {
    return jes68k_cli_exec_ext(st, hal, NULL, line, resp, resp_cap);
}

int jes68k_cli_exec_ext(
    jes68k_sys_state_t      *st,
    const jes68k_sys_hal_t  *hal,
    jes68k_bt_t             *bt,
    const char             *line,
    char                   *resp,
    size_t                  resp_cap
) {
    if (!st || !hal || !line || !resp || resp_cap == 0u) return -1;

    /* Trim leading whitespace */
    while (*line == ' ' || *line == '\t') line++;

    if (strncmp(line, "help", 4u) == 0) {
        snprintf(resp, resp_cap,
            "JES-68K System Controller CLI:\r\n"
            "  status                       - Board, FPGA, USB & Bluetooth status\r\n"
            "  mode netbsd|mac|genesis|ti|openbsd - Load ECP5 bitstream from microSD\r\n"
            "  menu                         - Stop the running system and open the boot menu\r\n"
            "  clock [2026-12-29 21:45 -06:00] - Show or set date and time\r\n"
            "  usb on|off                   - Toggle J_USBA/J_ACC 5V host power\r\n"
            "  bt status|list|scan|pair|on|off|clear|unpair - Built-in RM2 BT 5.2 (Classic+BLE)\r\n");
        return 0;
    }

    if (strncmp(line, "clock", 5u) == 0 && (line[5] == '\0' || line[5] == ' ' || line[5] == '\t')) {
        return clock_command(hal, line + 5, resp, resp_cap);
    }

    if (strncmp(line, "status", 6u) == 0) {
        snprintf(resp, resp_cap,
            "mode=%s fpga_done=%u usb_pwr=%u usb_flt=%u bt=%s bt_conn=%u crc32=0x%08X\r\n",
            st->mode_unknown ? "unknown (as in the FPGA's flash)" : jes68k_mode_name(st->active_mode),
            st->fpga_configured ? 1u : 0u,
            st->usb_power_enabled ? 1u : 0u,
            st->usb_fault_latched ? 1u : 0u,
            (bt && bt->radio_enabled) ? "ON" : "OFF",
            bt ? (unsigned)jes68k_bt_connected_count(bt) : 0u,
            (unsigned)st->last_bitstream_crc32);
        return 0;
    }

    if (strncmp(line, "bt", 2u) == 0 && (line[2] == '\0' || line[2] == ' ' || line[2] == '\t')) {
        if (!bt) {
            snprintf(resp, resp_cap, "ERR Bluetooth RM2 controller not initialized\r\n");
            return -4;
        }
        const char *arg = line + 2u;
        while (*arg == ' ' || *arg == '\t') arg++;
        jes68k_bt_cyw43_poll();
        if (*arg == '\0' || strncmp(arg, "status", 6u) == 0) {
            jes68k_bt_format_status(bt, resp, resp_cap);
            return 0;
        }
        if (strncmp(arg, "list", 4u) == 0) {
            jes68k_bt_format_devices(bt, resp, resp_cap);
            return 0;
        }
        if (strncmp(arg, "pair", 4u) == 0) {
            jes68k_bt_set_radio(bt, true, true);
            jes68k_bt_set_scanning(bt, true);
            jes68k_bt_set_discoverable(bt, true);
            jes68k_bt_cyw43_start_pairing();
            snprintf(resp, resp_cap, "OK BT 5.2 Classic+BLE scanning & pairable as '%s'\r\n", bt->local_name);
            return 0;
        }
        if (strncmp(arg, "scan", 4u) == 0) {
            jes68k_bt_set_radio(bt, true, true);
            jes68k_bt_set_scanning(bt, true);
            jes68k_bt_cyw43_start_scan();
            snprintf(resp, resp_cap, "OK BT 5.2 Classic+BLE inquiry & LE scan active\r\n");
            return 0;
        }
        if (strncmp(arg, "on", 2u) == 0) {
            jes68k_bt_set_radio(bt, true, true);
            jes68k_bt_cyw43_set_power(true);
            snprintf(resp, resp_cap, "OK BT 5.2 Classic+BLE radio ON\r\n");
            return 0;
        }
        if (strncmp(arg, "off", 3u) == 0) {
            jes68k_bt_set_radio(bt, false, false);
            jes68k_bt_cyw43_set_power(false);
            snprintf(resp, resp_cap, "OK BT 5.2 radio OFF\r\n");
            return 0;
        }
        if (strncmp(arg, "clear", 5u) == 0 || strncmp(arg, "unpair", 6u) == 0) {
            jes68k_bt_unpair_all(bt);
            jes68k_bt_cyw43_clear_bonds();
            snprintf(resp, resp_cap, "OK cleared all bonded Bluetooth devices\r\n");
            return 0;
        }
        snprintf(resp, resp_cap, "ERR unknown bt subcommand (status|list|scan|pair|on|off|clear|unpair)\r\n");
        return -5;
    }

    if (strncmp(line, "mode ", 5u) == 0) {
        const char *arg = line + 5u;
        jes68k_mode_t m;
        if (strncmp(arg, "netbsd", 6u) == 0)       m = JES68K_MODE_NETBSD_VIRT68K;
        else if (strncmp(arg, "mac", 3u) == 0)     m = JES68K_MODE_MAC_SYSTEM7;
        else if (strncmp(arg, "genesis", 7u) == 0) m = JES68K_MODE_SEGA_GENESIS;
        else if (strncmp(arg, "ti", 2u) == 0)      m = JES68K_MODE_TI68K_CAS;
        else if (strncmp(arg, "openbsd", 7u) == 0) m = JES68K_MODE_MVME147;
        else {
            snprintf(resp, resp_cap, "ERR unknown mode (use netbsd|mac|genesis|ti|openbsd)\r\n");
            return -2;
        }
        int rc = jes68k_sys_load_mode_from_sd(st, hal, m);
        if (rc == 0) {
            snprintf(resp, resp_cap, "OK loaded %s (%s) crc32=0x%08X\r\n",
                     jes68k_mode_name(m), jes68k_mode_sd_path(m), (unsigned)st->last_bitstream_crc32);
        } else {
            snprintf(resp, resp_cap, "ERR load failed rc=%d\r\n", rc);
        }
        return rc;
    }

    if (strncmp(line, "menu", 4u) == 0 && (line[4] == '\0' || line[4] == ' ')) {
        st->menu_requested = true; /* the main loop opens it */
        snprintf(resp, resp_cap, "OK opening the boot menu\r\n");
        return 0;
    }

    if (strncmp(line, "usb on", 6u) == 0) {
        st->usb_fault_latched = false;
        hal->set_usb_host_pwr(true);
        hal->set_hub_reset_n(true);
        st->usb_power_enabled = true;
        if (hal->start_usb_host_core) {
            hal->start_usb_host_core();
        }
        snprintf(resp, resp_cap, "OK usb host power ON\r\n");
        return 0;
    }

    if (strncmp(line, "usb off", 7u) == 0) {
        hal->set_usb_host_pwr(false);
        hal->set_hub_reset_n(false);
        st->usb_power_enabled = false;
        snprintf(resp, resp_cap, "OK usb host power OFF\r\n");
        return 0;
    }

    snprintf(resp, resp_cap, "ERR unknown command (try 'help')\r\n");
    return -3;
}
