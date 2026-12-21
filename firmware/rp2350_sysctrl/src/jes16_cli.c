#include "jes16_cli.h"

#include <stdio.h>
#include <string.h>

const char *jes16_mode_sd_path(jes16_mode_t mode) {
    switch (mode) {
    case JES16_MODE_NETBSD_VIRT68K: return "/JES16/BIT/VIRT68K.BIT";
    case JES16_MODE_MAC_SYSTEM7:    return "/JES16/BIT/MAC68K.BIT";
    case JES16_MODE_SEGA_GENESIS:   return "/JES16/BIT/GENESIS.BIT";
    case JES16_MODE_TI68K_CAS:      return "/JES16/BIT/TI68K.BIT";
    default:                        return "/JES16/BIT/VIRT68K.BIT";
    }
}

int jes16_cli_exec(
    jes16_sys_state_t      *st,
    const jes16_sys_hal_t  *hal,
    const char             *line,
    char                   *resp,
    size_t                  resp_cap
) {
    if (!st || !hal || !line || !resp || resp_cap == 0u) return -1;

    /* Trim leading whitespace */
    while (*line == ' ' || *line == '\t') line++;

    if (strncmp(line, "help", 4u) == 0) {
        snprintf(resp, resp_cap,
            "JES-16 System Controller CLI:\r\n"
            "  status                     - Board & FPGA status\r\n"
            "  mode netbsd|mac|genesis|ti - Load ECP5 bitstream from microSD\r\n"
            "  usb on|off                 - Toggle J_USBA/J_ACC 5V host power\r\n");
        return 0;
    }

    if (strncmp(line, "status", 6u) == 0) {
        snprintf(resp, resp_cap,
            "mode=%s fpga_done=%u usb_pwr=%u usb_flt=%u crc32=0x%08X\r\n",
            jes16_mode_name(st->active_mode),
            st->fpga_configured ? 1u : 0u,
            st->usb_power_enabled ? 1u : 0u,
            st->usb_fault_latched ? 1u : 0u,
            (unsigned)st->last_bitstream_crc32);
        return 0;
    }

    if (strncmp(line, "mode ", 5u) == 0) {
        const char *arg = line + 5u;
        jes16_mode_t m;
        if (strncmp(arg, "netbsd", 6u) == 0)       m = JES16_MODE_NETBSD_VIRT68K;
        else if (strncmp(arg, "mac", 3u) == 0)     m = JES16_MODE_MAC_SYSTEM7;
        else if (strncmp(arg, "genesis", 7u) == 0) m = JES16_MODE_SEGA_GENESIS;
        else if (strncmp(arg, "ti", 2u) == 0)      m = JES16_MODE_TI68K_CAS;
        else {
            snprintf(resp, resp_cap, "ERR unknown mode (use netbsd|mac|genesis|ti)\r\n");
            return -2;
        }
        int rc = jes16_sys_load_mode_from_sd(st, hal, m);
        if (rc == 0) {
            snprintf(resp, resp_cap, "OK loaded %s (%s) crc32=0x%08X\r\n",
                     jes16_mode_name(m), jes16_mode_sd_path(m), (unsigned)st->last_bitstream_crc32);
        } else {
            snprintf(resp, resp_cap, "ERR load failed rc=%d\r\n", rc);
        }
        return rc;
    }

    if (strncmp(line, "usb on", 6u) == 0) {
        st->usb_fault_latched = false;
        hal->set_usb_host_pwr(true);
        hal->set_hub_reset_n(true);
        st->usb_power_enabled = true;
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
