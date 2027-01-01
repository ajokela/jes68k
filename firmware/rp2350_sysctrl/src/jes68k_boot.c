#include "jes68k_hw.h"
#include <stddef.h>

/* Standard IEEE 802.3 CRC-32 for bitstream verification */
uint32_t jes68k_crc32(const uint8_t *data, uint32_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

const char *jes68k_mode_name(jes68k_mode_t mode) {
    switch (mode) {
    case JES68K_MODE_NETBSD_VIRT68K: return "NetBSD/virt68k (MC68030)";
    case JES68K_MODE_MAC_SYSTEM7:    return "Classic Mac System 7/8 (MC68030)";
    case JES68K_MODE_SEGA_GENESIS:   return "Sega Genesis / Mega Drive";
    case JES68K_MODE_TI68K_CAS:      return "TI-89 / TI-92 Plus CAS";
    case JES68K_MODE_MVME147:        return "OpenBSD/mvme68k (MVME147)";
    default:                        return "Unknown";
    }
}

const char *jes68k_mode_sd_path(jes68k_mode_t mode) {
    switch (mode) {
    case JES68K_MODE_NETBSD_VIRT68K: return "/JES68K/BIT/VIRT68K.BIT";
    case JES68K_MODE_MAC_SYSTEM7:    return "/JES68K/BIT/MAC68K.BIT";
    case JES68K_MODE_SEGA_GENESIS:   return "/JES68K/BIT/GENESIS.BIT";
    case JES68K_MODE_TI68K_CAS:      return "/JES68K/BIT/TI68K.BIT";
    case JES68K_MODE_MVME147:        return "/JES68K/BIT/MVME147.BIT";
    default:                        return "/JES68K/BIT/VIRT68K.BIT";
    }
}

void jes68k_sys_init(jes68k_sys_state_t *st, const jes68k_sys_hal_t *hal) {
    st->active_mode = JES68K_MODE_NETBSD_VIRT68K;
    st->fpga_configured = (hal->get_fpga_done != NULL) ? hal->get_fpga_done() : false;
    st->usb_power_enabled = false;
    st->usb_fault_latched = false;
    st->sd_bus_owned_by_rp = false;
    st->last_bitstream_crc32 = 0u;
    st->mode_unknown = false;
    st->fpga_used = false;
    st->menu_requested = false;
    st->leaving = NULL;
    st->leaving_ctx = NULL;

    /* Safe power-on defaults: release SD bus, keep hub reset until power OK */
    hal->sd_spi_claim(false);
    hal->set_hub_reset_n(false);

    /* CRIT-2: If USB-C CC sense reports a 500 mA PC debug port, keep host ports OFF */
    if (hal->usb_source_allows_host_pwr && !hal->usb_source_allows_host_pwr()) {
        hal->set_usb_host_pwr(false);
        return;
    }

    hal->set_usb_host_pwr(true);
    if (!hal->get_usb_fault_n()) {
        hal->set_usb_host_pwr(false);
        st->usb_fault_latched = true;
    } else {
        st->usb_power_enabled = true;
        hal->set_hub_reset_n(true);
    }
}

/* Releases FPGA_PROGRAM_N and polls INIT_N & DONE (ECP5-85F Master SPI takes ~20-50 ms) */
static bool release_and_wait_done(const jes68k_sys_hal_t *hal) {
    hal->set_fpga_prog_n(true);
    uint32_t max_polls = hal->delay_ms ? 250u : 8u;
    for (uint32_t p = 0; p < max_polls; p++) {
        if (hal->get_fpga_init_n() && hal->get_fpga_done()) {
            /* V4-CRIT-FW2: Wait >= 5 ms after FPGA_DONE rises so ECP5 clears its 1.34 ms por_cnt
             * internal reset (65536 cycles @ 50 MHz) + 200 us SDRAM init before any IPC / SD handoff! */
            if (hal->delay_ms) hal->delay_ms(5u);
            return true;
        }
        if (hal->delay_ms) hal->delay_ms(1u);
    }
    return false;
}

int jes68k_sys_restart_fpga(jes68k_sys_state_t *st, const jes68k_sys_hal_t *hal) {
    st->fpga_configured = false;
    hal->set_fpga_prog_n(false);
    if (hal->delay_ms) hal->delay_ms(10u);
    if (!release_and_wait_done(hal)) return -6;
    st->fpga_configured = true;
    st->fpga_used = false;
    return 0;
}

bool jes68k_sys_card_is_ours(const jes68k_sys_state_t *st) {
    return !st->mode_unknown && (st->active_mode == JES68K_MODE_SEGA_GENESIS || st->active_mode == JES68K_MODE_TI68K_CAS);
}

/*
 * Unbrickable microSD -> ECP5 QSPI Config Flash bitstream loader:
 * 1. Assert FPGA_PROGRAM_N LOW so ECP5 tri-states ALL Bank 3 SDIO & Bank 8 Flash I/Os.
 * 2. Claim hardware SPI0 on J_SD only while ECP5 is held in reset (zero bus contention!).
 * 3. Read and validate target mode bitstream from microSD, program U_FL_FPGA.
 * 4. Release SPI0 back to Hi-Z BEFORE releasing FPGA_PROGRAM_N HIGH!
 * 5. Wait for INIT_N & DONE HIGH so ECP5 cleanly owns 4-bit SDIO for NetBSD/Mac/Genesis.
 */
int jes68k_sys_load_mode_from_sd(jes68k_sys_state_t *st, const jes68k_sys_hal_t *hal, jes68k_mode_t mode) {
    if (mode >= JES68K_MODE_COUNT) return -1;

    /* V4-H8: Validate microSD presence & target bitstream file BEFORE pulling FPGA_PROG_N=0
     * so a missing SD card or missing .BIT file NEVER wipes the running ECP5 FPGA! */
    if (!hal->sd_card_present()) {
        return -2;
    }
    if (hal->validate_sd_bitstream) {
        int vrc = hal->validate_sd_bitstream(mode);
        if (vrc != 0) {
            return vrc;
        }
    }

    if (st->leaving) st->leaving(st->leaving_ctx); /* the last moment to save what the running system has in SDRAM */

    /* Step 1: Hold ECP5 in reset (tri-states SDIO & Config Flash pins!) */
    st->fpga_configured = false;
    hal->set_fpga_prog_n(false);

    /* Step 2: Claim SPI0 on microSD */
    hal->sd_spi_claim(true);
    st->sd_bus_owned_by_rp = true;

    uint32_t crc32 = 0u;
    int rc = 0;

    if (hal->stream_sd_to_flash) {
        /* Production multi-MB streaming path: FAT32 -> 4 KB W25Q128 erase/program/verify */
        uint32_t total_bytes = 0u;
        rc = hal->stream_sd_to_flash(mode, &total_bytes, &crc32);
        hal->sd_spi_claim(false);
        st->sd_bus_owned_by_rp = false;
        if (rc != 0) {
            hal->set_fpga_prog_n(true);
            return rc;
        }
    } else {
        static uint8_t buf[4096]; /* too large for the stack of the RP2350 */
        uint32_t blen = 0;
        rc = hal->sd_read_bitstream(mode, buf, (uint32_t)sizeof(buf), &blen);
        if (rc != 0 || blen < 16u) {
            hal->sd_spi_claim(false);
            st->sd_bus_owned_by_rp = false;
            hal->set_fpga_prog_n(true);
            return -3;
        }

        /* Verify Lattice ECP5 bitstream magic preamble (0xBD 0xB3 sync word) */
        bool sync_ok = false;
        for (uint32_t i = 0; i + 3 < blen; i++) {
            if (buf[i] == 0xBDu && buf[i + 1] == 0xB3u) {
                sync_ok = true;
                break;
            }
        }
        if (!sync_ok) {
            hal->sd_spi_claim(false);
            st->sd_bus_owned_by_rp = false;
            hal->set_fpga_prog_n(true);
            return -4;
        }

        /* Step 3: Program U_FL_FPGA while ECP5 is still held in reset */
        rc = hal->flash_program_bitstream(buf, blen);

        /* Step 4: ALWAYS release RP2350B SPI0 to Hi-Z BEFORE releasing FPGA_PROGRAM_N! */
        hal->sd_spi_claim(false);
        st->sd_bus_owned_by_rp = false;
        if (rc != 0) {
            hal->set_fpga_prog_n(true);
            return -5;
        }
        crc32 = jes68k_crc32(buf, blen);
    }

    /* Step 5: Let the FPGA load it */
    if (!release_and_wait_done(hal)) return -6;

    st->active_mode = mode;
    st->fpga_configured = true;
    st->mode_unknown = false;
    st->fpga_used = false;
    st->last_bitstream_crc32 = crc32;
    return 0;
}

void jes68k_sys_poll_usb_safety(jes68k_sys_state_t *st, const jes68k_sys_hal_t *hal) {
    if (st->usb_power_enabled && !hal->get_usb_fault_n()) {
        hal->set_usb_host_pwr(false);
        hal->set_hub_reset_n(false);
        st->usb_power_enabled = false;
        st->usb_fault_latched = true;
    }
}
