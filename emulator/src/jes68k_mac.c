/*
 * JES-68K — Classic Macintosh IIci / System 7 Hardware Core
 * Authentic MC68030 (25 MHz) + PMMU + MC68882 FPU Mac IIci Platform:
 *   - 16 MB Bank A RAM (0x0000_0000, RBV VRAM) + 48 MB Bank B RAM (0x0400_0000)
 *   - 512 KB ROM @ 0x4080_0000 (overlaid at 0x0000_0000 until VIA1 access)
 *   - VIA1 (6522 @ 0x5000_0000): 60 Hz VBL, 1 Hz RTC/256B XPRAM, ADB Keyboard & Mouse
 *   - RBV (0x5002_6000) + Ariel RAMDAC CLUT (0x5002_4000): 640x480 1/2/4/8-bit video
 *   - NCR 5380 SCSI (0x5001_0000 + Pseudo-DMA 0x5000_6000 / 0x5001_2000) -> 512 MB disk
 *   - SCC (0x5000_4000) + ASC Apple Sound Chip (0x5001_4000) -> 44.1 kHz Stereo PCM
 *   - JES-68K Native Apple x Sega Crossover ($500F41FC = 0x4A455368 -> live YM2612)
 *   - Built-in 100% original open-source Mac IIci Diagnostic / Desktop Boot ROM
 */
#include "jes68k_emu.h"
#include "jes68k_mac.h"
#include "jes68k_mac_scsi_drv.h"
#include "jes68k_font8x8.h"
#include "m68k.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ============================================================================
 * 1. Apple RTC + 256-Byte Extended PRAM (Bit-Banged via VIA1 Port B bits 0..2)
 * ============================================================================ */
static void mac_rtc_init(jes68k_mac_rtc_t *r) {
    memset(r, 0, sizeof(*r));
    /* Seconds since 1904-01-01, local time */
    r->seconds = (uint32_t)(jes68k_start_date(3880678800ull - 2082844800ull, true) + 2082844800ull);
    /* Classic Mac IIci XPRAM defaults (valid magic 0xA8, 32-bit clean, 640x480, SCSI ID 0) */
    r->pram[0x00] = 0xA8u; /* Valid PRAM signature */
    r->pram[0x01] = 0x00u;
    r->pram[0x08] = 0x00u; /* Default startup SCSI ID 0 */
    r->pram[0x09] = 0x00u;
    r->pram[0x10] = 0xA8u;
    r->pram[0x11] = 0x00u;
    r->pram[0x12] = 0x00u;
    r->pram[0x13] = 0x22u;
    r->pram[0x78] = 0x00u; /* 32-bit addressing flag */
    r->pram[0x79] = 0x01u;
    r->pram[0x8A] = 0x05u; /* 32-bit Memory Manager enabled */
}

/* Seconds: z00x0001, z00x0101, z00x1001, z00x1101, where the chip ignores x */
static uint8_t mac_rtc_read_reg(const jes68k_mac_rtc_t *r, uint8_t cmd) {
    if ((cmd & 0x6Fu) == 0x01u) return (uint8_t)(r->seconds & 0xFFu);
    if ((cmd & 0x6Fu) == 0x05u) return (uint8_t)((r->seconds >> 8) & 0xFFu);
    if ((cmd & 0x6Fu) == 0x09u) return (uint8_t)((r->seconds >> 16) & 0xFFu);
    if ((cmd & 0x6Fu) == 0x0Du) return (uint8_t)((r->seconds >> 24) & 0xFFu);
    if (cmd >= 0xA1u && cmd <= 0xBDu) return r->pram[0x10u + ((cmd - 0xA1u) >> 2)];
    if (cmd >= 0xC1u && cmd <= 0xFDu) return r->pram[(cmd - 0xC1u) >> 2];
    return 0u;
}

static void mac_rtc_write_reg(jes68k_mac_rtc_t *r, uint8_t cmd, uint8_t val) {
    if (cmd == 0x35u) { r->write_protect = val & 0x80u; return; }
    if (r->write_protect) return;
    if ((cmd & 0x6Fu) == 0x01u) { r->seconds = (r->seconds & 0xFFFFFF00u) | val; return; }
    if ((cmd & 0x6Fu) == 0x05u) { r->seconds = (r->seconds & 0xFFFF00FFu) | ((uint32_t)val << 8); return; }
    if ((cmd & 0x6Fu) == 0x09u) { r->seconds = (r->seconds & 0xFF00FFFFu) | ((uint32_t)val << 16); return; }
    if ((cmd & 0x6Fu) == 0x0Du) { r->seconds = (r->seconds & 0x00FFFFFFu) | ((uint32_t)val << 24); return; }
    if (cmd >= 0x21u && cmd <= 0x3Du) { r->pram[0x10u + ((cmd - 0x21u) >> 2)] = val; return; }
    if (cmd >= 0x41u && cmd <= 0x7Du) { r->pram[(cmd - 0x41u) >> 2] = val; return; }
}

static void mac_rtc_clock_via_portb(jes68k_mac_t *mac, uint8_t orb) {
    jes68k_mac_rtc_t *r = &mac->rtc;
    bool en_n = (orb & 0x04u) != 0u;
    bool clk  = (orb & 0x02u) != 0u;
    bool data = (orb & 0x01u) != 0u;

    if (en_n) {
        r->state = 0u;
        r->bit_cnt = 0u;
        r->prev_clk = clk;
        return;
    }
    /* Rising edge of RTC clock */
    if (clk && !r->prev_clk) {
        if (r->state == 4u) {
            /* Shifting out read byte MSB first */
            if (r->shift_out & 0x80u) mac->via1.irb |= 0x01u;
            else                      mac->via1.irb &= (uint8_t)~0x01u;
            r->shift_out <<= 1;
            r->bit_cnt++;
            if (r->bit_cnt >= 8u) { r->state = 0u; r->bit_cnt = 0u; }
        } else {
            r->shift_in = (uint8_t)((r->shift_in << 1) | (data ? 1u : 0u));
            r->bit_cnt++;
            if (r->bit_cnt >= 8u) {
                uint8_t b = r->shift_in;
                r->bit_cnt = 0u;
                if (r->state == 0u) {
                    r->cmd = b;
                    if ((b & 0x78u) == 0x38u) {
                        r->state = 2u; /* Extended PRAM 2nd byte address */
                    } else if (b & 0x80u) {
                        r->shift_out = mac_rtc_read_reg(r, b);
                        r->state = 4u;
                    } else {
                        r->state = 3u;
                    }
                } else if (r->state == 2u) {
                    r->xaddr = (uint8_t)(((r->cmd & 0x07u) << 5) | ((b >> 2) & 0x1Fu));
                    if (r->cmd & 0x80u) {
                        r->shift_out = r->pram[r->xaddr];
                        r->state = 4u;
                    } else {
                        r->state = 3u;
                    }
                } else if (r->state == 3u) {
                    if ((r->cmd & 0x78u) == 0x38u) {
                        if (!r->write_protect) r->pram[r->xaddr] = b;
                    } else {
                        mac_rtc_write_reg(r, r->cmd, b);
                    }
                    r->state = 0u;
                }
            }
        }
    }
    r->prev_clk = clk;
}

/* ============================================================================
 * 2. Apple Desktop Bus (ADB) — Keyboard (Dev 2) & Relative Mouse (Dev 3)
 * ============================================================================ */
static void adb_reset(jes68k_adb_t *a) {
    memset(a, 0, sizeof(*a));
    a->state         = 3u;
    a->int_line      = true;
    a->kbd_addr      = 2u;
    a->kbd_handler   = 2u; /* Apple Extended Keyboard */
    a->mouse_addr    = 3u;
    a->mouse_handler = 1u; /* 100 dpi Apple Mouse */
    a->polled        = 3u;
}

void jes68k_mac_adb_key(jes68k_mac_t *mac, uint8_t mac_keycode, bool down) {
    if (!mac) return;
    jes68k_adb_t *a = &mac->adb;
    if (a->key_cnt >= JES68K_ADB_KEY_Q_SIZE) return;
    uint8_t code = (uint8_t)((mac_keycode & 0x7Fu) | (down ? 0x00u : 0x80u));
    a->key_q[a->key_tail] = code;
    a->key_tail = (uint8_t)((a->key_tail + 1u) % JES68K_ADB_KEY_Q_SIZE);
    a->key_cnt++;
}

void jes68k_mac_adb_mouse(jes68k_mac_t *mac, int dx, int dy, int btn_state) {
    if (!mac) return;
    jes68k_adb_t *a = &mac->adb;
    a->mouse_dx += dx;
    a->mouse_dy += dy;
    if (btn_state >= 0) {
        bool nb = (btn_state != 0);
        if (nb != a->mouse_btn) { a->mouse_btn = nb; a->mouse_dirty = true; }
    }
    if (dx != 0 || dy != 0) a->mouse_dirty = true;
}

/* 1:1 Zero-Drift Absolute Pointer Sync for Real Classic Mac OS (Basilisk II / Infinite Mac method):
 * Updates Low-Memory Globals MTemp ($0828), RawMouse ($082C), and CrsrNew ($08CE = 0xFF)
 * while still routing mouse button transitions through authentic ADB so clicks/drags/menus work! */
void jes68k_mac_set_mouse_abs(jes68k_emu_t *emu, int x, int y, int btn_state) {
    if (!emu || !emu->mac.rom_loaded) return;
    if (x < 0) x = 0; else if (x > 639) x = 639;
    if (y < 0) y = 0; else if (y > 479) y = 479;

    if (emu->mac.is_selftest_rom) {
        /* Self-test ROM uses direct ADB mouse deltas at (0x100804, 0x100806) */
        int cur_x = (int)jes68k_mac_read16(emu, 0x00100804u);
        int cur_y = (int)jes68k_mac_read16(emu, 0x00100806u);
        jes68k_mac_adb_mouse(&emu->mac, x - cur_x, y - cur_y, btn_state);
        return;
    }

    /* Wait until Mac IIci POST finishes and video + Cursor Manager are active */
    if ((emu->mac.rbv.mon_p & 0x40u) == 0u) {
        uint32_t pa_mtemp  = m68k_pmmu_peek_pa(0x0828u);
        uint32_t pa_raw    = m68k_pmmu_peek_pa(0x082Cu);
        uint32_t pa_cnew   = m68k_pmmu_peek_pa(0x08CEu);
        uint32_t pa_ccoupl = m68k_pmmu_peek_pa(0x08CFu);
        if (pa_mtemp != 0xFFFFFFFFu && pa_raw != 0xFFFFFFFFu &&
            pa_cnew != 0xFFFFFFFFu && pa_ccoupl != 0xFFFFFFFFu) {
            uint8_t coupled = jes68k_mac_read8(emu, pa_ccoupl);
            if (coupled != 0u) {
                uint32_t yx = (((uint32_t)(uint16_t)y) << 16) | (uint32_t)(uint16_t)x;
                jes68k_mac_write32(emu, pa_mtemp, yx);
                jes68k_mac_write32(emu, pa_raw,   yx);
                jes68k_mac_write8(emu,  pa_cnew,  0xFFu);
            }
        }
    }

    /* Route button press/release through real ADB (with dx=0, dy=0 so exact position is preserved!) */
    if (btn_state >= 0) {
        jes68k_mac_adb_mouse(&emu->mac, 0, 0, btn_state);
    }
}

static bool adb_has_service_request(const jes68k_adb_t *a) {
    return (a->key_cnt > 0u) || a->mouse_dirty || (a->mouse_dx != 0) || (a->mouse_dy != 0);
}

static void adb_exec_command(jes68k_adb_t *a, uint8_t cmd) {
    a->cmd     = cmd;
    a->buf_len = 0u;
    a->buf_pos = 0u;
    a->sending = false;

    uint8_t addr = (cmd >> 4) & 0x0Fu;
    uint8_t op   = (cmd >> 2) & 0x03u;
    uint8_t reg  = cmd & 0x03u;

    if (op == 0u && reg == 0u) {
        /* SendReset */
        a->kbd_addr = 2u; a->mouse_addr = 3u;
        a->key_head = a->key_tail = a->key_cnt = 0u;
        return;
    }
    if (op == 0u && reg == 1u) {
        /* Flush */
        if (addr == a->kbd_addr) a->key_head = a->key_tail = a->key_cnt = 0u;
        if (addr == a->mouse_addr) { a->mouse_dx = a->mouse_dy = 0; a->mouse_dirty = false; }
        return;
    }
    if (op == 3u) {
        /* Talk */
        a->polled = addr;
        if (addr == a->kbd_addr) {
            if (reg == 0u && a->key_cnt > 0u) {
                a->buf[0] = a->key_q[a->key_head];
                a->key_head = (uint8_t)((a->key_head + 1u) % JES68K_ADB_KEY_Q_SIZE);
                a->key_cnt--;
                if (a->key_cnt > 0u) {
                    a->buf[1] = a->key_q[a->key_head];
                    a->key_head = (uint8_t)((a->key_head + 1u) % JES68K_ADB_KEY_Q_SIZE);
                    a->key_cnt--;
                } else {
                    a->buf[1] = 0xFFu;
                }
                a->buf_len = 2u;
            } else if (reg == 2u) {
                a->buf[0] = 0xFFu; a->buf[1] = 0xFFu; a->buf_len = 2u;
            } else if (reg == 3u) {
                a->buf[0] = (uint8_t)(0x60u | (a->kbd_addr & 0x0Fu));
                a->buf[1] = a->kbd_handler;
                a->buf_len = 2u;
            }
        } else if (addr == a->mouse_addr) {
            if (reg == 0u && (a->mouse_dirty || a->mouse_dx != 0 || a->mouse_dy != 0)) {
                int dx = a->mouse_dx;
                int dy = a->mouse_dy;
                if (dx > 63) dx = 63; else if (dx < -64) dx = -64;
                if (dy > 63) dy = 63; else if (dy < -64) dy = -64;
                a->mouse_dx -= dx;
                a->mouse_dy -= dy;
                a->mouse_dirty = (a->mouse_dx != 0 || a->mouse_dy != 0);
                /* Authentic Apple Mouse Register 0 format:
                 * byte 0: bit7 = button UP (1=up, 0=down), bits 6..0 = 7-bit signed dy
                 * byte 1: bit7 = 1, bits 6..0 = 7-bit signed dx */
                a->buf[0] = (uint8_t)((a->mouse_btn ? 0x00u : 0x80u) | ((uint8_t)dy & 0x7Fu));
                a->buf[1] = (uint8_t)(0x80u | ((uint8_t)dx & 0x7Fu));
                a->buf_len = 2u;
            } else if (reg == 3u) {
                a->buf[0] = (uint8_t)(0x60u | (a->mouse_addr & 0x0Fu));
                a->buf[1] = a->mouse_handler;
                a->buf_len = 2u;
            }
        }
    } else if (op == 2u) {
        /* Listen: host will send 2 bytes */
        a->sending = true;
        a->buf_len = 0u;
    }
}

static void adb_update_state(jes68k_mac_t *mac, uint8_t new_st) {
    jes68k_adb_t *a = &mac->adb;
    if (new_st == a->state) return;
    a->state = new_st;

    if (new_st == 0u) {
        /* Command state: VIA1 Shift Register holds outgoing ADB command */
        adb_exec_command(a, mac->via1.sr);
        a->int_line        = true;  /* Command accepted (no autopoll collision) */
        a->sr_delay_cycles = 2000u; /* ~80 us byte shift time */
    } else if (new_st == 1u || new_st == 2u) {
        /* Data transfer state (Even/Odd):
         * /ADB_INT (bit 3) = 1 while shifting valid bytes, 0 on End-Of-Packet / No-Response! */
        if (a->sending) {
            if (a->buf_len < 8u) a->buf[a->buf_len++] = mac->via1.sr;
            uint8_t addr = (a->cmd >> 4) & 0x0Fu;
            uint8_t reg  = a->cmd & 0x03u;
            if (reg == 3u && a->buf_len >= 2u) {
                if (addr == a->kbd_addr && a->buf[1] == 0xFEu) a->kbd_addr = a->buf[0] & 0x0Fu;
                else if (addr == a->mouse_addr && a->buf[1] == 0xFEu) a->mouse_addr = a->buf[0] & 0x0Fu;
            }
            a->int_line        = true;
            a->sr_delay_cycles = 2000u;
        } else {
            if (a->buf_pos < a->buf_len) {
                mac->via1.sr = a->buf[a->buf_pos++];
                a->int_line  = true;  /* Valid data byte in SR */
            } else {
                mac->via1.sr = 0xFFu;
                a->int_line  = false; /* End of packet / timeout! */
            }
            a->sr_delay_cycles = 2000u;
        }
    } else {
        /* The Mac asked a device and went idle without fetching the answer: it waits for it here, the same way as for
         * one that comes by itself. Mac OS does this after every service request. */
        if (!a->sending && a->buf_len > 0u && a->buf_pos == 0u) {
            mac->via1.sr       = 0xFFu;
            a->int_line        = false;
            a->sr_delay_cycles = 2000u;
            return;
        }
        /* Idle state (3): remain QUIET (no SR IRQ!) until host key/mouse triggers an autopoll */
        a->buf_pos         = 0u;
        a->buf_len         = 0u;
        a->sending         = false;
        a->int_line        = !adb_has_service_request(a);
        a->sr_delay_cycles = 0u;
    }
}

/* ============================================================================
 * 3. NCR 5380 SCSI Controller + SCSI-1 ID 0 Hard Disk (512 MB Sparse Disk)
 * ============================================================================ */
static uint8_t scsi_phase_bits(jes68k_scsi_phase_t p) {
    /* Bits: MSG(4), C/D(2), I/O(1) -> matches NCR 5380 TCR[2:0] and CBSR[4:2] */
    switch (p) {
        case SCSI_PHASE_DATA_OUT: return 0x00u; /* MSG=0, C/D=0, I/O=0 */
        case SCSI_PHASE_DATA_IN:  return 0x01u; /* MSG=0, C/D=0, I/O=1 */
        case SCSI_PHASE_COMMAND:  return 0x02u; /* MSG=0, C/D=1, I/O=0 */
        case SCSI_PHASE_STATUS:   return 0x03u; /* MSG=0, C/D=1, I/O=1 */
        case SCSI_PHASE_MSG_IN:   return 0x07u; /* MSG=1, C/D=1, I/O=1 */
        default:                  return 0x00u;
    }
}

static uint32_t scsi_cdb_length(uint8_t op) {
    uint8_t grp = op >> 5;
    if (grp == 0u) return 6u;
    if (grp == 1u || grp == 2u) return 10u;
    if (grp == 5u) return 12u;
    return 6u;
}

/* Detect raw unpartitioned HFS volume (e.g. Mini vMac .dsk/.hfv: no "ER" at 0, "BD" HFS MDB at 1024) */
static bool scsi_has_raw_hfs(const jes68k_emu_t *emu) {
    if (!emu || emu->blk.disk_sectors < 64ull) return false;
    uint8_t b0[2] = {0, 0}, b2[2] = {0, 0};
    if (!jes68k_virtio_blk_read_bytes(&emu->blk, 0ull, b0, 2u)) return false;
    if (b0[0] == 'E' && b0[1] == 'R') return false; /* Already has a real Apple Partition Map! */
    if (!jes68k_virtio_blk_read_bytes(&emu->blk, 1024ull, b2, 2u)) return false;
    return (b2[0] == 'B' && b2[1] == 'D'); /* Classic HFS Master Directory Block signature */
}

static void be16_put(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)(v & 0xFFu); }
static void be32_put(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu); p[3] = (uint8_t)(v & 0xFFu);
}

/* Exact Mac IIci ROM SCSI boot driver checksum (ROM 0x40807444: add.w + rol.w #1, 0 -> 0xFFFF) */
static uint16_t mac_scsi_drv_checksum(const uint8_t *data, uint32_t len) {
    uint16_t sum = 0u;
    for (uint32_t i = 0u; i < len; i++) {
        sum = (uint16_t)(sum + data[i]);
        sum = (uint16_t)((sum << 1) | (sum >> 15));
    }
    return (sum == 0u) ? 0xFFFFu : sum;
}

static void scsi_synth_apm_sector(uint32_t lba, uint64_t hfs_secs, uint8_t *dst) {
    memset(dst, 0, 512u);
    const uint32_t drv_len = (uint32_t)sizeof(JES68K_MAC_SCSI_DRV);
    const uint16_t drv_blks = (uint16_t)((drv_len + 511u) / 512u);
    if (lba == 0u) {
        /* Driver Descriptor Map ("ER") */
        be16_put(dst + 0x00, 0x4552u); /* "ER" */
        be16_put(dst + 0x02, 512u);    /* sbBlkSize */
        be32_put(dst + 0x04, (uint32_t)(hfs_secs + 64ull));
        be16_put(dst + 0x10, 1u);      /* sbDrvrCount */
        be32_put(dst + 0x12, 32u);     /* ddBlock = sector 32 */
        be16_put(dst + 0x16, drv_blks);
        be16_put(dst + 0x18, 1u);      /* ddType = 1 (Mac OS 68k) */
    } else if (lba == 1u) {
        be16_put(dst + 0x00, 0x504Du); /* "PM" */
        be32_put(dst + 0x04, 3u);      /* pmMapBlkCnt = 3 entries */
        be32_put(dst + 0x08, 1u);      /* pmPyPartStart */
        be32_put(dst + 0x0C, 31u);     /* pmPartBlkCnt */
        memcpy(dst + 0x10, "Apple", 5u);
        memcpy(dst + 0x30, "Apple_partition_map", 19u);
        be32_put(dst + 0x54, 31u);
        be32_put(dst + 0x58, 0x00000037u);
    } else if (lba == 2u) {
        be16_put(dst + 0x00, 0x504Du); /* "PM" */
        be32_put(dst + 0x04, 3u);
        be32_put(dst + 0x08, 32u);     /* pmPyPartStart = sector 32 */
        be32_put(dst + 0x0C, 32u);     /* pmPartBlkCnt */
        memcpy(dst + 0x10, "Macintosh", 9u);   /* Mac IIci ROM checks "Maci" @ +0x10! */
        memcpy(dst + 0x30, "Apple_Driver", 12u);
        be32_put(dst + 0x54, drv_blks);
        be32_put(dst + 0x58, 0x00000037u);
        be32_put(dst + 0x60, drv_len);         /* pmBootSize */
        be32_put(dst + 0x74, mac_scsi_drv_checksum(JES68K_MAC_SCSI_DRV, drv_len)); /* pmBootCksum */
        memcpy(dst + 0x78, "68000", 5u);
    } else if (lba == 3u) {
        be16_put(dst + 0x00, 0x504Du); /* "PM" */
        be32_put(dst + 0x04, 3u);
        be32_put(dst + 0x08, 64u);     /* pmPyPartStart = sector 64 */
        be32_put(dst + 0x0C, (uint32_t)hfs_secs);
        memcpy(dst + 0x10, "JES-68K System 7", 16u);
        memcpy(dst + 0x30, "Apple_HFS", 9u);
        be32_put(dst + 0x54, (uint32_t)hfs_secs);
        be32_put(dst + 0x58, 0x00000037u);
    } else if (lba >= 32u && lba < 32u + drv_blks) {
        uint32_t off = (lba - 32u) * 512u;
        uint32_t rem = (off < drv_len) ? (drv_len - off) : 0u;
        if (rem > 512u) rem = 512u;
        if (rem > 0u) memcpy(dst, JES68K_MAC_SCSI_DRV + off, rem);
    }
}

/* Up to 128 sectors at a time go through data_buf */
static void scsi_load(jes68k_emu_t *emu) {
    jes68k_scsi_t *s = &emu->mac.scsi;
    const bool raw_hfs = scsi_has_raw_hfs(emu);
    const uint32_t cnt = s->blocks_left > sizeof(s->data_buf) / 512u ? (uint32_t)(sizeof(s->data_buf) / 512u) : s->blocks_left;
    for (uint32_t i = 0u; i < cnt; i++) {
        const uint64_t sec = s->lba + i;
        uint8_t *dst = s->data_buf + i * 512u;
        if (raw_hfs && sec < 64ull) scsi_synth_apm_sector((uint32_t)sec, emu->blk.disk_sectors, dst);
        else if (!jes68k_virtio_blk_read_bytes(&emu->blk, (sec - (raw_hfs ? 64ull : 0ull)) * 512ull, dst, 512u)) memset(dst, 0, 512u);
    }
    s->sectors_read += cnt;
    s->lba         += cnt;
    s->blocks_left -= cnt;
    s->data_pos     = 0u;
    s->data_len     = cnt * 512u;
    s->phase        = SCSI_PHASE_DATA_IN;
}

static void scsi_wait_for_blocks(jes68k_scsi_t *s) {
    s->write_blocks = s->blocks_left > sizeof(s->data_buf) / 512u ? (uint32_t)(sizeof(s->data_buf) / 512u) : s->blocks_left;
    s->data_pos     = 0u;
    s->data_len     = s->write_blocks * 512u;
    s->phase        = SCSI_PHASE_DATA_OUT;
}

static void scsi_store(jes68k_emu_t *emu) {
    jes68k_scsi_t *s = &emu->mac.scsi;
    const bool raw_hfs = scsi_has_raw_hfs(emu);
    for (uint32_t i = 0u; i < s->write_blocks; i++) {
        const uint64_t sec = s->lba + i;
        if (raw_hfs && sec < 64ull) continue;                         /* the partition map is not part of the file */
        (void)jes68k_virtio_blk_write_bytes(&emu->blk, (sec - (raw_hfs ? 64ull : 0ull)) * 512ull, s->data_buf + i * 512u, 512u);
    }
    s->sectors_written += s->write_blocks;
    s->lba         += s->write_blocks;
    s->blocks_left -= s->write_blocks;
}

static void scsi_execute_cdb(jes68k_emu_t *emu) {
    jes68k_scsi_t *s = &emu->mac.scsi;
    uint8_t op = s->cdb[0];
    s->cmds_executed++;
    s->data_len    = 0u;
    s->data_pos    = 0u;
    s->blocks_left = 0u;
    s->status_byte = 0x00u; /* GOOD */
    s->msg_byte    = 0x00u; /* COMMAND COMPLETE */

    bool raw_hfs = scsi_has_raw_hfs(emu);
    uint64_t total_secs = emu->blk.disk_sectors;
    if (total_secs == 0ull) total_secs = 512ull * 2048ull;
    uint64_t vis_secs = raw_hfs ? (total_secs + 64ull) : total_secs;

    switch (op) {
        case 0x00u: /* TEST UNIT READY */
        case 0x01u: /* REZERO UNIT */
        case 0x1Bu: /* START/STOP UNIT */
        case 0x1Eu: /* PREVENT/ALLOW MEDIUM REMOVAL */
        case 0x2Fu: /* VERIFY */
            s->phase = SCSI_PHASE_STATUS;
            break;

        case 0x03u: { /* REQUEST SENSE */
            uint32_t alloc = s->cdb[4] ? s->cdb[4] : 18u;
            if (alloc > 64u) alloc = 64u;
            memset(s->data_buf, 0, 64u);
            s->data_buf[0]  = 0x70u;
            s->data_buf[2]  = s->sense_key;
            s->data_buf[7]  = 10u;
            s->data_buf[12] = s->sense_asc;
            s->sense_key = s->sense_asc = 0u;
            s->data_len = alloc;
            s->phase = SCSI_PHASE_DATA_IN;
            break;
        }

        case 0x12u: { /* INQUIRY (Apple-compatible Quantum Fireball JES-68K) */
            uint32_t alloc = s->cdb[4];
            if (alloc == 0u) alloc = 36u;
            if (alloc > 96u) alloc = 96u;
            memset(s->data_buf, 0, 96u);
            s->data_buf[0] = 0x00u; /* Direct-access hard disk */
            s->data_buf[1] = 0x00u; /* Fixed */
            s->data_buf[2] = 0x01u; /* SCSI-1 */
            s->data_buf[3] = 0x01u; /* CCS response */
            s->data_buf[4] = 31u;   /* Additional length */
            memcpy(s->data_buf + 8,  "QUANTUM ", 8u);
            memcpy(s->data_buf + 16, "FIREBALL JES-68K", 16u);
            memcpy(s->data_buf + 32, "1.00", 4u);
            s->data_len = alloc;
            s->phase = SCSI_PHASE_DATA_IN;
            break;
        }

        case 0x25u: { /* READ CAPACITY(10) */
            uint32_t last_lba = (vis_secs > 0ull) ? (uint32_t)(vis_secs - 1ull) : 0u;
            s->data_buf[0] = (uint8_t)(last_lba >> 24);
            s->data_buf[1] = (uint8_t)(last_lba >> 16);
            s->data_buf[2] = (uint8_t)(last_lba >> 8);
            s->data_buf[3] = (uint8_t)(last_lba & 0xFFu);
            s->data_buf[4] = 0x00u; s->data_buf[5] = 0x00u;
            s->data_buf[6] = 0x02u; s->data_buf[7] = 0x00u; /* 512 B/sector */
            s->data_len = 8u;
            s->phase = SCSI_PHASE_DATA_IN;
            break;
        }

        case 0x1Au: { /* MODE SENSE(6) (includes Apple Page 0x30 signature for HD SC Setup) */
            uint8_t page = s->cdb[2] & 0x3Fu;
            uint32_t alloc = s->cdb[4] ? s->cdb[4] : 36u;
            if (alloc > 128u) alloc = 128u;
            memset(s->data_buf, 0, 128u);
            s->data_buf[0] = (uint8_t)(alloc - 1u);
            s->data_buf[3] = 8u; /* Block descriptor len */
            s->data_buf[9] = 0x02u; /* 512 bytes/block */
            if (page == 0x30u) {
                s->data_buf[12] = 0x30u;
                s->data_buf[13] = 22u;
                memcpy(s->data_buf + 14, "APPLE COMPUTER, INC   ", 22u);
            }
            s->data_len = alloc;
            s->phase = SCSI_PHASE_DATA_IN;
            break;
        }

        case 0x08u:   /* READ(6) */
        case 0x28u: { /* READ(10) */
            uint64_t lba = 0ull;
            uint32_t cnt = 0u;
            if (op == 0x08u) {
                lba = ((uint64_t)(s->cdb[1] & 0x1Fu) << 16) | ((uint64_t)s->cdb[2] << 8) | s->cdb[3];
                cnt = (s->cdb[4] == 0u) ? 256u : s->cdb[4];
            } else {
                lba = ((uint64_t)s->cdb[2] << 24) | ((uint64_t)s->cdb[3] << 16) |
                      ((uint64_t)s->cdb[4] << 8)  | s->cdb[5];
                cnt = ((uint32_t)s->cdb[7] << 8) | s->cdb[8];
            }
            if (cnt == 0u) { s->phase = SCSI_PHASE_STATUS; break; }
            s->lba = lba;
            s->blocks_left = cnt;
            scsi_load(emu);
            break;
        }

        case 0x0Au:   /* WRITE(6) */
        case 0x2Au: { /* WRITE(10) */
            uint64_t lba = 0ull;
            uint32_t cnt = 0u;
            if (op == 0x0Au) {
                lba = ((uint64_t)(s->cdb[1] & 0x1Fu) << 16) | ((uint64_t)s->cdb[2] << 8) | s->cdb[3];
                cnt = (s->cdb[4] == 0u) ? 256u : s->cdb[4];
            } else {
                lba = ((uint64_t)s->cdb[2] << 24) | ((uint64_t)s->cdb[3] << 16) |
                      ((uint64_t)s->cdb[4] << 8)  | s->cdb[5];
                cnt = ((uint32_t)s->cdb[7] << 8) | s->cdb[8];
            }
            if (cnt == 0u) { s->phase = SCSI_PHASE_STATUS; break; }
            s->lba = lba;
            s->blocks_left = cnt;
            scsi_wait_for_blocks(s);
            break;
        }

        default:
            s->status_byte = 0x02u; /* CHECK CONDITION */
            s->sense_key   = 0x05u; /* ILLEGAL REQUEST */
            s->sense_asc   = 0x20u; /* INVALID COMMAND */
            s->phase       = SCSI_PHASE_STATUS;
            break;
    }
}

static uint8_t scsi_read_data_byte(jes68k_emu_t *emu, bool auto_ack) {
    jes68k_scsi_t *s = &emu->mac.scsi;
    uint8_t val = 0u;
    if (s->phase == SCSI_PHASE_DATA_IN && s->data_pos < s->data_len) {
        val = s->data_buf[s->data_pos];
        if (auto_ack) {
            s->data_pos++;
            if (s->data_pos >= s->data_len) {
                if (s->blocks_left) scsi_load(emu);
                else                s->phase = SCSI_PHASE_STATUS;
            }
        }
    } else if (s->phase == SCSI_PHASE_STATUS) {
        val = s->status_byte;
        if (auto_ack) s->phase = SCSI_PHASE_MSG_IN;
    } else if (s->phase == SCSI_PHASE_MSG_IN) {
        val = s->msg_byte;
        if (auto_ack) { s->phase = SCSI_PHASE_BUS_FREE; s->bsy = false; }
    }
    return val;
}

static void scsi_write_data_byte(jes68k_emu_t *emu, uint8_t val, bool auto_ack) {
    jes68k_scsi_t *s = &emu->mac.scsi;
    s->out_data = val;
    if (!auto_ack) return;
    if (s->phase == SCSI_PHASE_COMMAND) {
        if (s->cdb_pos == 0u) s->cdb_len = scsi_cdb_length(val);
        if (s->cdb_pos < sizeof(s->cdb)) s->cdb[s->cdb_pos++] = val;
        if (s->cdb_pos >= s->cdb_len) {
            s->cdb_pos = 0u;
            scsi_execute_cdb(emu);
        }
    } else if (s->phase == SCSI_PHASE_DATA_OUT) {
        if (s->data_pos < s->data_len) s->data_buf[s->data_pos++] = val;
        if (s->data_pos >= s->data_len) {
            scsi_store(emu);
            if (s->blocks_left) scsi_wait_for_blocks(s);
            else                s->phase = SCSI_PHASE_STATUS;
        }
    }
}

static void ncr5380_check_select(jes68k_scsi_t *s) {
    /* Authentic NCR 5380 Selection: SEL asserted, Data Bus driven, not in Arbitration, target ID 0 only */
    if (!s->bsy && !(s->icr & 0x80u) && (s->icr & 0x04u) && (s->icr & 0x01u) && !(s->mr2 & 0x01u)) {
        uint8_t target_bits = s->out_data & 0x7Fu; /* Exclude initiator ID 7 (bit 7) */
        if (target_bits == 0x01u) {
            s->bsy       = true;
            s->target_id = 0u;
            s->phase     = SCSI_PHASE_COMMAND;
            s->cdb_pos   = 0u;
        }
    }
}

static uint8_t ncr5380_read(jes68k_emu_t *emu, uint32_t reg) {
    jes68k_scsi_t *s = &emu->mac.scsi;
    switch (reg & 7u) {
        case 0u: /* Current SCSI Data */
            if (s->bsy) return scsi_read_data_byte(emu, false);
            return s->out_data;
        case 1u: /* Initiator Command Register */
            return s->icr;
        case 2u: /* Mode Register 2 */
            return s->mr2;
        case 3u: /* Target Command Register */
            return s->tcr;
        case 4u: { /* Current SCSI Bus Status (CBSR) */
            uint8_t st = 0u;
            if (s->bsy || (s->icr & 0x08u) || (s->mr2 & 0x01u)) st |= 0x40u; /* BSY */
            if (s->sel || (s->icr & 0x04u))                     st |= 0x02u; /* SEL */
            if (s->icr & 0x80u)                                 st |= 0x80u; /* RST */
            if (s->bsy && s->phase != SCSI_PHASE_BUS_FREE) {
                if ((s->icr & 0x10u) == 0u) st |= 0x20u; /* REQ asserted while ACK=0 */
                st |= (uint8_t)(scsi_phase_bits(s->phase) << 2);
            }
            return st;
        }
        case 5u: { /* Bus and Status Register (BSR) */
            uint8_t bsr = 0u;
            if (s->icr & 0x10u) bsr |= 0x01u; /* ACK */
            if (s->irq)         bsr |= 0x10u; /* IRQ */
            if (s->bsy && s->phase != SCSI_PHASE_BUS_FREE) {
                bool pm = ((s->tcr & 7u) == scsi_phase_bits(s->phase));
                if (pm) bsr |= 0x08u; /* Phase Match */
                if ((s->mr2 & 0x02u) && pm && (s->phase == SCSI_PHASE_DATA_IN || s->phase == SCSI_PHASE_DATA_OUT)) {
                    bsr |= 0x40u; /* DRQ */
                }
            }
            return bsr;
        }
        case 6u: /* Input Data Register (DMA) */
            return scsi_read_data_byte(emu, true);
        case 7u: /* Reset Parity/Interrupt */
            s->irq = false;
            return 0u;
        default:
            return 0u;
    }
}

static void ncr5380_write(jes68k_emu_t *emu, uint32_t reg, uint8_t val) {
    jes68k_scsi_t *s = &emu->mac.scsi;
    switch (reg & 7u) {
        case 0u: /* Output Data Register */
            s->out_data = val;
            ncr5380_check_select(s);
            break;
        case 1u: { /* Initiator Command Register (ICR) */
            uint8_t prev = s->icr;
            /* Preserve read-only AIP (bit 6) and LA (bit 5) bits */
            s->icr = (uint8_t)((prev & 0x60u) | (val & 0x9Fu));
            if (val & 0x80u) {
                /* SCSI Bus Reset */
                s->bsy = s->sel = false;
                s->phase = SCSI_PHASE_BUS_FREE;
                s->cdb_pos = s->data_pos = s->data_len = 0u;
                break;
            }
            s->sel = (val & 0x04u) != 0u;
            /* Support both direct selection (SEL rising edge with ID0) and Apple Arb+Sel (SEL+DATA after ODR) */
            if ((val & 0x04u) && !(prev & 0x04u) && (s->out_data & 0x7Fu) == 0x01u) {
                s->bsy       = true;
                s->target_id = 0u;
                s->phase     = SCSI_PHASE_COMMAND;
                s->cdb_pos   = 0u;
            } else {
                ncr5380_check_select(s);
            }
            /* PIO handshake: latch outgoing byte / advance read byte on ACK rising edge (0 -> 1) */
            if ((val & 0x10u) && !(prev & 0x10u) && s->bsy) {
                if (s->phase == SCSI_PHASE_COMMAND || s->phase == SCSI_PHASE_DATA_OUT) {
                    scsi_write_data_byte(emu, s->out_data, true);
                } else if (s->phase == SCSI_PHASE_DATA_IN || s->phase == SCSI_PHASE_STATUS || s->phase == SCSI_PHASE_MSG_IN) {
                    (void)scsi_read_data_byte(emu, true);
                }
            }
            break;
        }
        case 2u: /* Mode Register 2 */
            s->mr2 = val;
            if (val & 0x01u) {
                s->icr |= 0x40u; /* AIP = Arbitration In Progress (won!) */
                s->icr &= (uint8_t)~0x20u; /* LA = 0 */
            } else {
                s->icr &= (uint8_t)~0x60u;
                ncr5380_check_select(s);
            }
            break;
        case 3u: s->tcr = val; break;
        case 4u: s->ser = val; break;
        case 5u: /* Start DMA Send */
        case 6u: /* Start DMA Target Receive */
        case 7u: /* Start DMA Initiator Receive */
            break;
        default: break;
    }
}

/* ============================================================================
 * 4. Apple Sound Chip (ASC @ 0x5001_4000) -> 44.1 kHz Stereo PCM
 * ============================================================================ */
static void asc_reset(jes68k_asc_t *a) {
    memset(a, 0, sizeof(*a));
    a->volume = 0xE0u;
    for (int i = 0; i < 1024; i++) { a->fifo_a[i] = 0x80u; a->fifo_b[i] = 0x80u; }
}

static uint8_t asc_read(jes68k_asc_t *a, uint32_t off) {
    off &= 0xFFFu;
    if (off < 0x400u) return a->fifo_a[off];
    if (off < 0x800u) return a->fifo_b[off - 0x400u];
    if (off == 0x800u) return 0x00u; /* Classic ASC version 0 */
    if (off == 0x801u) return a->mode;
    if (off == 0x802u) return a->ctrl;
    if (off == 0x804u) {
        /* Left: less than half full, full; right: the same. Software writes until it is full */
        return (uint8_t)((a->fa_cnt < 512u ? 0x01u : 0u) | (a->fa_cnt == 1024u ? 0x02u : 0u) |
                         (a->fb_cnt < 512u ? 0x04u : 0u) | (a->fb_cnt == 1024u ? 0x08u : 0u));
    }
    if (off >= 0x800u && off < 0x840u) return a->regs[off - 0x800u];
    return 0u;
}

static void asc_write(jes68k_asc_t *a, uint32_t off, uint8_t val) {
    off &= 0xFFFu;
    if (off < 0x400u) {
        if (a->mode == 1u) {
            if (a->fa_cnt < 1024u) {
                a->fifo_a[a->fa_tail] = val;
                a->fa_tail = (uint16_t)((a->fa_tail + 1u) & 1023u);
                a->fa_cnt++;
            }
        } else {
            a->fifo_a[off] = val;
        }
        return;
    }
    if (off < 0x800u) {
        if (a->mode == 1u) {
            if (a->fb_cnt < 1024u) {
                a->fifo_b[a->fb_tail] = val;
                a->fb_tail = (uint16_t)((a->fb_tail + 1u) & 1023u);
                a->fb_cnt++;
            }
        } else {
            a->fifo_b[off - 0x400u] = val;
        }
        return;
    }
    if (off >= 0x800u && off < 0x840u) {
        a->regs[off - 0x800u] = val;
        if (off == 0x801u) a->mode = val & 3u;
        else if (off == 0x802u) a->ctrl = val;
        else if (off == 0x803u && (val & 0x80u)) {
            a->fa_head = a->fa_tail = a->fa_cnt = 0u;
            a->fb_head = a->fb_tail = a->fb_cnt = 0u;
        } else if (off == 0x806u) {
            a->volume = val;
        } else if (off >= 0x810u && off < 0x830u) {
            int ch = (int)((off - 0x810u) / 8u);
            uint32_t b = (off - 0x810u) & 7u;
            if (b < 4u) {
                uint32_t sh = (3u - b) * 8u;
                a->wt_phase[ch] = (a->wt_phase[ch] & ~(0xFFu << sh)) | ((uint32_t)val << sh);
            } else {
                uint32_t sh = (7u - b) * 8u;
                a->wt_inc[ch] = (a->wt_inc[ch] & ~(0xFFu << sh)) | ((uint32_t)val << sh);
            }
        }
    }
}

/* One sample of the sound chip. In FIFO mode it asks for more when a buffer has become less than half full, and once more
   when the last sample is gone; the flag goes into the RBV. */
void jes68k_mac_asc_step(jes68k_mac_t *mac) {
    jes68k_asc_t *a = &mac->asc;
    int l = 0, r = 0;                                           /* 10 bits, signed */
    if (a->mode == 1u) {
        bool wants = false;
        if (a->fa_cnt > 0u) {
            l = ((int)a->fifo_a[a->fa_head] - 128) * 4;
            a->fa_head = (uint16_t)((a->fa_head + 1u) & 1023u); a->fa_cnt--;
            if (a->fa_cnt == 511u || a->fa_cnt == 0u) wants = true;
        }
        r = l;
        if (a->fb_cnt > 0u) {
            r = ((int)a->fifo_b[a->fb_head] - 128) * 4;
            a->fb_head = (uint16_t)((a->fb_head + 1u) & 1023u); a->fb_cnt--;
            if (a->fb_cnt == 511u || a->fb_cnt == 0u) wants = true;
        }
        if (wants) mac->rbv.ifr |= 0x10u;
    } else if (a->mode == 2u) {
        /* Four voices, each with its own 512 samples: the startup chime */
        for (int c = 0; c < 4; c++) {
            if (a->wt_inc[c] == 0u) continue;
            a->wt_phase[c] += a->wt_inc[c];
            const uint32_t idx = (a->wt_phase[c] >> 15) & 0x1FFu;
            l += (int)((c < 2) ? a->fifo_a[c * 512 + idx] : a->fifo_b[(c - 2) * 512 + idx]) - 128;
        }
        r = l;
    }
    a->out_l = (int16_t)((l * (a->volume >> 5) * 33) >> 2);
    a->out_r = (int16_t)((r * (a->volume >> 5) * 33) >> 2);
}

void jes68k_mac_tick_audio(jes68k_mac_t *mac, uint32_t samples) {
    jes68k_asc_t *a = &mac->asc;
    for (uint32_t i = 0u; i < samples; i++) {
        a->sample_accum += 22254.545 / 44100.0;
        if (a->sample_accum >= 1.0) { a->sample_accum -= 1.0; jes68k_mac_asc_step(mac); }
        if (a->audio_count == JES68K_MAC_AUDIO_FRAMES) {
            a->audio_head = (a->audio_head + 1u) % JES68K_MAC_AUDIO_FRAMES;
            a->audio_count--;
        }
        a->audio_l[a->audio_tail] = a->out_l;
        a->audio_r[a->audio_tail] = a->out_r;
        a->audio_tail = (a->audio_tail + 1u) % JES68K_MAC_AUDIO_FRAMES;
        a->audio_count++;
    }
}

uint32_t jes68k_mac_drain_audio_f32(jes68k_mac_t *mac, float *out_l, float *out_r, uint32_t max_frames) {
    jes68k_asc_t *a = &mac->asc;
    uint32_t n = 0u;
    while (n < max_frames && a->audio_count > 0u) {
        out_l[n] = (float)a->audio_l[a->audio_head] / 32768.0f;
        out_r[n] = (float)a->audio_r[a->audio_head] / 32768.0f;
        a->audio_head = (a->audio_head + 1u) % JES68K_MAC_AUDIO_FRAMES;
        a->audio_count--;
        n++;
    }
    return n;
}

/* ============================================================================
 * 5. RBV Video + Ariel RAMDAC CLUT (640x480 1/2/4/8-Bit Color QuickDraw)
 * ============================================================================ */
static void rbv_init_default_clut(jes68k_rbv_t *rbv) {
    memset(rbv, 0, sizeof(*rbv));
    /* Default: Monitor ID 6 (Apple 13" RGB 640x480 = 0x30), 8-bit mode (3) */
    rbv->mon_p = 0x33u;
    rbv->buf_b = 0x00u;

    /* Standard Mac CLUT: index 0 = White, 255 = Black, grayscale ramp + Apple colors */
    for (int i = 0; i < 256; i++) {
        uint8_t g = (uint8_t)(255 - i);
        rbv->clut_r[i] = g;
        rbv->clut_g[i] = g;
        rbv->clut_b[i] = g;
        rbv->clut_rgba[i] = 0xFF000000u | ((uint32_t)g << 16) | ((uint32_t)g << 8) | g;
    }
    rbv->clut_rgba[0]   = 0xFFFFFFFFu; /* Classic QuickDraw White */
    rbv->clut_rgba[254] = 0xFFFFFFFFu; /* Ariel 1-bit pixel 0 (0xFE) = White */
    rbv->clut_rgba[255] = 0xFF000000u; /* Classic QuickDraw Black (0xFF) */
}

static void rbv_clut_write_data(jes68k_rbv_t *rbv, uint8_t val) {
    uint8_t idx = rbv->clut_idx;
    if (rbv->clut_sub == 0u) {
        rbv->clut_r[idx] = val;
        rbv->clut_sub = 1u;
    } else if (rbv->clut_sub == 1u) {
        rbv->clut_g[idx] = val;
        rbv->clut_sub = 2u;
    } else {
        rbv->clut_b[idx] = val;
        rbv->clut_rgba[idx] = 0xFF000000u |
            ((uint32_t)rbv->clut_b[idx] << 16) |
            ((uint32_t)rbv->clut_g[idx] << 8)  |
            (uint32_t)rbv->clut_r[idx];
        rbv->clut_sub = 0u;
        rbv->clut_idx++;
    }
}

void jes68k_mac_render_fb(const jes68k_emu_t *emu, uint32_t *fb_rgba_640x480) {
    const jes68k_rbv_t *rbv = &emu->mac.rbv;
    const uint8_t *vram = emu->ram; /* RBV scans physical Bank A @ 0x0000_0000 */

    if (rbv->mon_p & 0x40u) {
        /* Video disabled */
        for (uint32_t i = 0u; i < 640u * 480u; i++) fb_rgba_640x480[i] = 0xFF000000u;
        return;
    }

    uint8_t depth = rbv->mon_p & 0x07u;
    if (depth == 0u) {
        /* 1-bit Classic Mac Monochrome (Ariel right-aligned CLUT: 0 -> 0xFE White, 1 -> 0xFF Black) */
        uint32_t c0 = rbv->clut_rgba[254];
        uint32_t c1 = rbv->clut_rgba[255];
        for (uint32_t y = 0u; y < 480u; y++) {
            const uint8_t *src = vram + y * 80u;
            uint32_t *dst = fb_rgba_640x480 + y * 640u;
            for (uint32_t bx = 0u; bx < 80u; bx++) {
                uint8_t b = src[bx];
                dst[0] = (b & 0x80u) ? c1 : c0;
                dst[1] = (b & 0x40u) ? c1 : c0;
                dst[2] = (b & 0x20u) ? c1 : c0;
                dst[3] = (b & 0x10u) ? c1 : c0;
                dst[4] = (b & 0x08u) ? c1 : c0;
                dst[5] = (b & 0x04u) ? c1 : c0;
                dst[6] = (b & 0x02u) ? c1 : c0;
                dst[7] = (b & 0x01u) ? c1 : c0;
                dst += 8;
            }
        }
    } else if (depth == 1u) {
        /* 2-bit 4-Color QuickDraw (Ariel CLUT 0xFC..0xFF) */
        for (uint32_t y = 0u; y < 480u; y++) {
            const uint8_t *src = vram + y * 160u;
            uint32_t *dst = fb_rgba_640x480 + y * 640u;
            for (uint32_t bx = 0u; bx < 160u; bx++) {
                uint8_t b = src[bx];
                dst[0] = rbv->clut_rgba[0xFCu | ((b >> 6) & 3u)];
                dst[1] = rbv->clut_rgba[0xFCu | ((b >> 4) & 3u)];
                dst[2] = rbv->clut_rgba[0xFCu | ((b >> 2) & 3u)];
                dst[3] = rbv->clut_rgba[0xFCu | (b & 3u)];
                dst += 4;
            }
        }
    } else if (depth == 2u) {
        /* 4-bit 16-Color QuickDraw (Ariel CLUT 0xF0..0xFF) */
        for (uint32_t y = 0u; y < 480u; y++) {
            const uint8_t *src = vram + y * 320u;
            uint32_t *dst = fb_rgba_640x480 + y * 640u;
            for (uint32_t bx = 0u; bx < 320u; bx++) {
                uint8_t b = src[bx];
                dst[0] = rbv->clut_rgba[0xF0u | (b >> 4)];
                dst[1] = rbv->clut_rgba[0xF0u | (b & 0x0Fu)];
                dst += 2;
            }
        }
    } else {
        /* 8-bit 256-Color QuickDraw (640 bytes/row) */
        for (uint32_t i = 0u; i < 640u * 480u; i++) {
            fb_rgba_640x480[i] = rbv->clut_rgba[vram[i]];
        }
    }
}

/* ============================================================================
 * 6. VIA1 (6522 @ 0x5000_0000) & Mac IIci Unified 32-Bit Bus Decode
 * ============================================================================ */
static uint64_t mac_now_cycles(const jes68k_emu_t *emu) {
    if (emu->mac.chunk_budget > 0u) {
        int rem = m68k_cycles_remaining();
        uint32_t used = (rem >= 0 && (uint32_t)rem <= emu->mac.chunk_budget)
            ? (emu->mac.chunk_budget - (uint32_t)rem) : emu->mac.chunk_budget;
        return emu->mac.chunk_start_cycles + (uint64_t)used;
    }
    return emu->total_cycles;
}

/* n clocks of the 6522 for both timers. Loading takes one clock, then N .. 0 and -1, which sets the flag: N + 2 in all.
 * Timer 1 loads its latch again after that, if it repeats; otherwise the counters just go on. */
static void via1_count(jes68k_via1_t *v, uint32_t n) {
    uint32_t left = n;
    while (left > 0u) {
        if (v->t1_load) { v->t1_load = false; v->t1c = v->t1l; left--; continue; }
        if (left <= v->t1c) { v->t1c = (uint16_t)(v->t1c - left); break; }
        left -= (uint32_t)v->t1c + 1u;
        v->t1c = 0xFFFFu;
        if (v->t1_active || (v->acr & 0x40u)) v->ifr |= 0x40u;
        if (v->acr & 0x40u) {
            v->t1_load = true;
            left %= (uint32_t)v->t1l + 2u;
        } else {
            v->t1_active = false;
        }
    }
    if (n > 0u && v->t2_load) { v->t2_load = false; n--; }
    if (v->t2_active && n > v->t2c) { v->t2_active = false; v->ifr |= 0x20u; }
    v->t2c = (uint16_t)(v->t2c - n);
}

static void via1_sync_timers(jes68k_emu_t *emu) {
    jes68k_via1_t *v = &emu->mac.via1;
    uint64_t eclk_now = mac_now_cycles(emu) >> 5; /* 783.36 kHz E-clock (~25 MHz / 32) */
    if (eclk_now <= v->t_last_eclk) return;
    uint64_t delta64 = eclk_now - v->t_last_eclk;
    v->t_last_eclk = eclk_now;
    via1_count(v, (delta64 > 0xFFFFFu) ? 0xFFFFFu : (uint32_t)delta64);
}

static uint8_t via1_read(jes68k_emu_t *emu, uint32_t reg) {
    jes68k_mac_t *mac = &emu->mac;
    jes68k_via1_t *v = &mac->via1;
    /* Accessing VIA1 clears Mac IIci reset ROM overlay (matching hardware & RTL!) */
    mac->rom_overlay = false;
    emu->modes.mac_rom_overlay = false;
    if ((reg & 0x0Fu) >= 4u && (reg & 0x0Fu) <= 9u) via1_sync_timers(emu);
    if ((reg & 0x0Fu) == 0x0Du) via1_sync_timers(emu);

    switch (reg & 0x0Fu) {
        case 0x00u: { /* ORB / IRB */
            uint8_t in_bits = v->irb;
            /* Bit 3 = ADB /INT: in idle it is also low as soon as any device has something to say */
            bool line = mac->adb.int_line && !(mac->adb.state == 3u && adb_has_service_request(&mac->adb));
            if (line) in_bits |= 0x08u;
            else      in_bits &= (uint8_t)~0x08u;
            return (uint8_t)((v->orb & v->ddrb) | (in_bits & ~v->ddrb));
        }
        case 0x01u:
        case 0x0Fu: /* ORA / IRA (bits 6,4,2,1 = 0x56 -> authentic Mac IIci BoxFlag 0x05 / Gestalt 11!) */
            return (uint8_t)((v->ora & v->ddra) | (v->ira & ~v->ddra));
        case 0x02u: return v->ddrb;
        case 0x03u: return v->ddra;
        case 0x04u: v->ifr &= (uint8_t)~0x40u; jes68k_emu_update_irqs(emu); return (uint8_t)(v->t1c & 0xFFu);
        case 0x05u: return (uint8_t)(v->t1c >> 8);
        case 0x06u: return (uint8_t)(v->t1l & 0xFFu);
        case 0x07u: return (uint8_t)(v->t1l >> 8);
        case 0x08u: v->ifr &= (uint8_t)~0x20u; jes68k_emu_update_irqs(emu); return (uint8_t)(v->t2c & 0xFFu);
        case 0x09u: return (uint8_t)(v->t2c >> 8);
        case 0x0Au: v->ifr &= (uint8_t)~0x04u; jes68k_emu_update_irqs(emu); return v->sr;
        case 0x0Bu: return v->acr;
        case 0x0Cu: return v->pcr;
        case 0x0Du: {
            uint8_t pend = v->ifr & 0x7Fu;
            if (pend & v->ier & 0x7Fu) pend |= 0x80u;
            return pend;
        }
        case 0x0Eu: return (uint8_t)(v->ier | 0x80u);
        default:    return 0u;
    }
}

static void via1_write(jes68k_emu_t *emu, uint32_t reg, uint8_t val) {
    jes68k_mac_t *mac = &emu->mac;
    jes68k_via1_t *v = &mac->via1;
    mac->rom_overlay = false;
    emu->modes.mac_rom_overlay = false;

    switch (reg & 0x0Fu) {
        case 0x00u: {
            v->orb = val;
            emu->modes.mac_via1_orb = val;
            mac_rtc_clock_via_portb(mac, val);
            adb_update_state(mac, (val >> 4) & 3u);
            break;
        }
        case 0x01u:
        case 0x0Fu: v->ora = val; break;
        case 0x02u: v->ddrb = val; break;
        case 0x03u: v->ddra = val; break;
        case 0x04u:
        case 0x06u: v->t1l = (uint16_t)((v->t1l & 0xFF00u) | val); break;
        case 0x05u:
            via1_sync_timers(emu);
            v->t1l = (uint16_t)((v->t1l & 0x00FFu) | ((uint16_t)val << 8));
            v->t1c = v->t1l;
            v->t1_load = true;
            v->t1_active = true;
            v->ifr &= (uint8_t)~0x40u;
            jes68k_emu_update_irqs(emu);
            break;
        case 0x07u: v->t1l = (uint16_t)((v->t1l & 0x00FFu) | ((uint16_t)val << 8)); break;
        case 0x08u: v->t2l = (uint16_t)((v->t2l & 0xFF00u) | val); break;
        case 0x09u:
            via1_sync_timers(emu);
            v->t2l = (uint16_t)((v->t2l & 0x00FFu) | ((uint16_t)val << 8));
            v->t2c = v->t2l;
            v->t2_load = true;
            v->t2_active = true;
            v->ifr &= (uint8_t)~0x20u;
            jes68k_emu_update_irqs(emu);
            break;
        case 0x0Au: v->sr = val; v->ifr &= (uint8_t)~0x04u; jes68k_emu_update_irqs(emu); break;
        case 0x0Bu: v->acr = val; break;
        case 0x0Cu: v->pcr = val; break;
        case 0x0Du: v->ifr &= (uint8_t)~(val & 0x7Fu); jes68k_emu_update_irqs(emu); break;
        case 0x0Eu:
            if (val & 0x80u) v->ier |= (val & 0x7Fu);
            else             v->ier &= (uint8_t)~(val & 0x7Fu);
            jes68k_emu_update_irqs(emu);
            break;
        default: break;
    }
}

static uint8_t rbv_read(jes68k_mac_t *mac, uint32_t off) {
    jes68k_rbv_t *r = &mac->rbv;
    switch (off & 0x1Fu) {
        case 0x00u: return r->buf_b;
        case 0x02u: return (uint8_t)(~r->sifr & 0x7Fu); /* Active-low slot flags */
        case 0x03u: {
            uint8_t pend = r->ifr & 0x7Fu;
            if (pend & r->ier & 0x7Fu) pend |= 0x80u;
            return pend;
        }
        case 0x10u: return r->mon_p;
        case 0x12u: return r->sier;
        case 0x13u: return (uint8_t)(r->ier | 0x80u);
        default:    return 0u;
    }
}

static void rbv_write(jes68k_mac_t *mac, uint32_t off, uint8_t val) {
    jes68k_rbv_t *r = &mac->rbv;
    switch (off & 0x1Fu) {
        case 0x00u: r->buf_b = val; break;
        case 0x03u:
            r->ifr &= (uint8_t)~(val & 0x7Fu);
            if (val & 0x40u) r->sifr &= (uint8_t)~0x40u;
            break;
        case 0x10u:
            /* Preserve Monitor ID bits 5..3 (13" RGB = 6 -> 0x30) while updating video disable & depth */
            r->mon_p = (uint8_t)(0x30u | (val & 0x47u));
            break;
        case 0x12u:
            if (val & 0x80u) r->sier |= (val & 0x7Fu);
            else             r->sier &= (uint8_t)~(val & 0x7Fu);
            break;
        case 0x13u:
            if (val & 0x80u) r->ier |= (val & 0x7Fu);
            else             r->ier &= (uint8_t)~(val & 0x7Fu);
            break;
        default: break;
    }
}

/* Apple IWM / SWIM Floppy Controller (0x5001_6000 / 0x50F1_6000) */
static uint8_t iwm_access(jes68k_mac_t *mac, uint32_t off, bool is_write, uint8_t val) {
    uint32_t reg = (off >> 9) & 0x0Fu;
    switch (reg) {
        case 0u: mac->iwm_phases &= (uint8_t)~1u; break;
        case 1u: mac->iwm_phases |= 1u; break;
        case 2u: mac->iwm_phases &= (uint8_t)~2u; break;
        case 3u: mac->iwm_phases |= 2u; break;
        case 4u: mac->iwm_phases &= (uint8_t)~4u; break;
        case 5u: mac->iwm_phases |= 4u; break;
        case 6u: mac->iwm_phases &= (uint8_t)~8u; break;
        case 7u: mac->iwm_phases |= 8u; break;
        case 8u: mac->iwm_motor = 0u; break;
        case 9u: mac->iwm_motor = 1u; break;
        case 10u: mac->iwm_drive = 0u; break;
        case 11u: mac->iwm_drive = 1u; break;
        case 12u: mac->iwm_q6 = 0u; break;
        case 13u: mac->iwm_q6 = 1u; break;
        case 14u: mac->iwm_q7 = 0u; break;
        case 15u: mac->iwm_q7 = 1u; break;
    }
    if (is_write) {
        if (mac->iwm_q7 && mac->iwm_q6 && !mac->iwm_motor) {
            mac->iwm_mode = val & 0x1Fu;
        }
        return 0u;
    }
    if (!mac->iwm_q7 && mac->iwm_q6) {
        /* Status Register: bits 4:0 = mode, bit 5 = motor ON, bit 7 = sense (1 = no disk / ready) */
        return (uint8_t)(0x80u | (mac->iwm_motor ? 0x20u : 0x00u) | (mac->iwm_mode & 0x1Fu));
    }
    if (mac->iwm_q7 && mac->iwm_q6) {
        return 0xFFu; /* Handshake register */
    }
    return 0xFFu; /* Data register (empty) */
}

uint8_t jes68k_mac_peek8(const jes68k_emu_t *emu, uint32_t addr) {
    const jes68k_mac_t *mac = &emu->mac;
    if (mac->rom_overlay && addr < 0x00100000u && mac->rom && mac->rom_size > 0u) {
        return mac->rom[addr & (mac->rom_size - 1u)];
    }
    if (addr < JES68K_MAC_BANKA_SIZE) return emu->ram[addr];
    if (addr >= JES68K_MAC_BANKB_BASE && addr < JES68K_MAC_BANKB_BASE + JES68K_MAC_BANKB_SIZE) {
        return emu->ram[JES68K_MAC_BANKA_SIZE + (addr - JES68K_MAC_BANKB_BASE)];
    }
    if (addr >= 0x40000000u && addr < 0x50000000u && mac->rom && mac->rom_size > 0u) {
        return mac->rom[addr & (mac->rom_size - 1u)];
    }
    return 0u;
}

uint8_t jes68k_mac_read8(jes68k_emu_t *emu, uint32_t addr) {
    jes68k_mac_t *mac = &emu->mac;
    /* 1. Bank A RAM (0x0000_0000..0x00FF_FFFF, hosts RBV VRAM; overlaid by ROM at reset) */
    if (addr < JES68K_MAC_BANKA_SIZE) {
        if (mac->rom_overlay && addr < 0x00100000u && mac->rom && mac->rom_size > 0u) {
            return mac->rom[addr & (mac->rom_size - 1u)];
        }
        return emu->ram[addr];
    }
    /* 2. Bank B RAM (0x0400_0000..0x06FF_FFFF = 48 MB fast OS RAM!) */
    if (addr >= JES68K_MAC_BANKB_BASE && addr < JES68K_MAC_BANKB_BASE + JES68K_MAC_BANKB_SIZE) {
        return emu->ram[JES68K_MAC_BANKA_SIZE + (addr - JES68K_MAC_BANKB_BASE)];
    }
    /* 3. Mac IIci 512 KB ROM (0x4000_0000..0x4FFF_FFFF, primary 0x4080_0000) */
    if (addr >= 0x40000000u && addr < 0x50000000u) {
        if (mac->rom && mac->rom_size > 0u) {
            return mac->rom[addr & (mac->rom_size - 1u)];
        }
        /* Fallback Mac II ROM checksum signature (preserves RTL/emulator parity test!) */
        uint32_t sig = 0x9779D2C4u;
        return (uint8_t)(sig >> ((3u - (addr & 3u)) * 8u));
    }
    /* 4. JES-68K Native Apple x Sega Crossover Window ($500F4200..$500F4208) */
    if ((addr & 0xFFFFF000u) == 0x500F4000u && emu->modes.crossover_unlocked) {
        if ((addr & ~3u) == 0x500F4200u) return emu->modes.ym2612_addr;
        if ((addr & ~3u) == 0x500F4204u) return emu->modes.ym2612_data;
        if ((addr & ~3u) == 0x500F4208u) return (uint8_t)(emu->modes.vdp_scroll_a_x >> ((addr & 1u) ? 0u : 8u));
    }
    /* 5. Mac IIci I/O Space (0x5000_0000..0x50FF_FFFF, mirrored at 0x50F0_0000) */
    if (addr >= 0x50000000u && addr < 0x51000000u) {
        uint32_t io = addr & 0x0003FFFFu;
        if (io < 0x02000u) return via1_read(emu, (io >> 9) & 0x0Fu);
        if (io >= 0x04000u && io < 0x06000u) {
            /* Zilog 8530 SCC (Ch B @ +0/+4, Ch A @ +2/+6):
             * RR0 = 0x7C (TxEOM | CTS | SYNC/HUNT=idle | DCD | TxEmpty), RR1 = 0x01 (AllSent), RR10 = 0x00 */
            if ((io & 4u) == 0u) {
                int ch = (io & 2u) ? 0 : 1;
                uint8_t r = mac->scc_ptr[ch];
                mac->scc_ptr[ch] = 0u;
                if (r == 0u) return 0x7Cu;
                if (r == 1u) return 0x01u;
                return 0x00u;
            }
            return 0x00u;
        }
        if ((io >= 0x06000u && io < 0x08000u) || (io >= 0x12000u && io < 0x14000u)) {
            return scsi_read_data_byte(emu, true); /* NCR5380 Pseudo-DMA */
        }
        if (io >= 0x10000u && io < 0x12000u) {
            return ncr5380_read(emu, (io >> 4) & 7u);
        }
        if (io >= 0x14000u && io < 0x16000u) {
            return asc_read(&mac->asc, io - 0x14000u);
        }
        if (io >= 0x16000u && io < 0x18000u) {
            return iwm_access(mac, io - 0x16000u, false, 0u);
        }
        if (io >= 0x24000u && io < 0x26000u) {
            if ((io & 0x0Fu) == 0u) return mac->rbv.clut_idx;
            return 0u;
        }
        if (io >= 0x26000u && io < 0x28000u) {
            return rbv_read(mac, io - 0x26000u);
        }
        return 0xFFu;
    }
    /* NuBus empty slots / unmapped high space: quiet read (real Mac ROM probes NuBus slots!) */
    return 0xFFu;
}

uint16_t jes68k_mac_read16(jes68k_emu_t *emu, uint32_t addr) {
    if (!emu->mac.rom_overlay && addr + 1u < JES68K_MAC_BANKA_SIZE) {
        return (uint16_t)(((uint16_t)emu->ram[addr] << 8) | emu->ram[addr + 1u]);
    }
    if (addr >= JES68K_MAC_BANKB_BASE && addr + 1u < JES68K_MAC_BANKB_BASE + JES68K_MAC_BANKB_SIZE) {
        uint32_t o = JES68K_MAC_BANKA_SIZE + (addr - JES68K_MAC_BANKB_BASE);
        return (uint16_t)(((uint16_t)emu->ram[o] << 8) | emu->ram[o + 1u]);
    }
    if (addr >= 0x40000000u && addr < 0x50000000u && emu->mac.rom && emu->mac.rom_size > 0u) {
        uint32_t o = addr & (emu->mac.rom_size - 1u);
        return (uint16_t)(((uint16_t)emu->mac.rom[o] << 8) | emu->mac.rom[(o + 1u) & (emu->mac.rom_size - 1u)]);
    }
    return (uint16_t)(((uint16_t)jes68k_mac_read8(emu, addr) << 8) | jes68k_mac_read8(emu, addr + 1u));
}

uint32_t jes68k_mac_read32(jes68k_emu_t *emu, uint32_t addr) {
    if (!emu->mac.rom_overlay && addr + 3u < JES68K_MAC_BANKA_SIZE) {
        return ((uint32_t)emu->ram[addr] << 24) | ((uint32_t)emu->ram[addr + 1u] << 16) |
               ((uint32_t)emu->ram[addr + 2u] << 8) | emu->ram[addr + 3u];
    }
    if (addr >= JES68K_MAC_BANKB_BASE && addr + 3u < JES68K_MAC_BANKB_BASE + JES68K_MAC_BANKB_SIZE) {
        uint32_t o = JES68K_MAC_BANKA_SIZE + (addr - JES68K_MAC_BANKB_BASE);
        return ((uint32_t)emu->ram[o] << 24) | ((uint32_t)emu->ram[o + 1u] << 16) |
               ((uint32_t)emu->ram[o + 2u] << 8) | emu->ram[o + 3u];
    }
    if (addr == 0x500F4200u && emu->modes.crossover_unlocked) return emu->modes.ym2612_addr;
    if (addr == 0x500F4204u && emu->modes.crossover_unlocked) return emu->modes.ym2612_data;
    if (addr == 0x500F4208u && emu->modes.crossover_unlocked) return emu->modes.vdp_scroll_a_x;
    return ((uint32_t)jes68k_mac_read16(emu, addr) << 16) | jes68k_mac_read16(emu, addr + 2u);
}

void jes68k_mac_write8(jes68k_emu_t *emu, uint32_t addr, uint8_t val) {
    jes68k_mac_t *mac = &emu->mac;
    if (addr < JES68K_MAC_BANKA_SIZE) {
        emu->ram[addr] = val;
        return;
    }
    if (addr >= JES68K_MAC_BANKB_BASE && addr < JES68K_MAC_BANKB_BASE + JES68K_MAC_BANKB_SIZE) {
        emu->ram[JES68K_MAC_BANKA_SIZE + (addr - JES68K_MAC_BANKB_BASE)] = val;
        return;
    }
    if (addr >= 0x50000000u && addr < 0x51000000u) {
        if ((addr & 0xFFFFF000u) == 0x500F4000u) return; /* Handled by 32-bit crossover below */
        uint32_t io = addr & 0x0003FFFFu;
        if (io < 0x02000u) { via1_write(emu, (io >> 9) & 0x0Fu, val); return; }
        if (io >= 0x04000u && io < 0x06000u) {
            if ((io & 4u) == 0u) {
                int ch = (io & 2u) ? 0 : 1;
                if (mac->scc_ptr[ch] == 0u) mac->scc_ptr[ch] = val & 0x0Fu;
                else { mac->scc_wr[mac->scc_ptr[ch]] = val; mac->scc_ptr[ch] = 0u; }
            }
            return;
        }
        if ((io >= 0x06000u && io < 0x08000u) || (io >= 0x12000u && io < 0x14000u)) {
            scsi_write_data_byte(emu, val, true);
            return;
        }
        if (io >= 0x10000u && io < 0x12000u) {
            emu->modes.mac_scsi_cmd = val;
            ncr5380_write(emu, (io >> 4) & 7u, val);
            return;
        }
        if (io >= 0x14000u && io < 0x16000u) { asc_write(&mac->asc, io - 0x14000u, val); return; }
        if (io >= 0x16000u && io < 0x18000u) { (void)iwm_access(mac, io - 0x16000u, true, val); return; }
        if (io >= 0x24000u && io < 0x26000u) {
            uint32_t r = io & 0x0Fu;
            if (r == 0u) { mac->rbv.clut_idx = val; mac->rbv.clut_sub = 0u; }
            else if (r == 4u) { rbv_clut_write_data(&mac->rbv, val); }
            return;
        }
        if (io >= 0x26000u && io < 0x28000u) {
            rbv_write(mac, io - 0x26000u, val);
            jes68k_emu_update_irqs(emu);
            return;
        }
    }
}

void jes68k_mac_write16(jes68k_emu_t *emu, uint32_t addr, uint16_t val) {
    if (addr + 1u < JES68K_MAC_BANKA_SIZE) {
        emu->ram[addr] = (uint8_t)(val >> 8);
        emu->ram[addr + 1u] = (uint8_t)(val & 0xFFu);
        return;
    }
    if (addr >= JES68K_MAC_BANKB_BASE && addr + 1u < JES68K_MAC_BANKB_BASE + JES68K_MAC_BANKB_SIZE) {
        uint32_t o = JES68K_MAC_BANKA_SIZE + (addr - JES68K_MAC_BANKB_BASE);
        emu->ram[o] = (uint8_t)(val >> 8);
        emu->ram[o + 1u] = (uint8_t)(val & 0xFFu);
        return;
    }
    jes68k_mac_write8(emu, addr, (uint8_t)(val >> 8));
    jes68k_mac_write8(emu, addr + 1u, (uint8_t)(val & 0xFFu));
}

void jes68k_mac_write32(jes68k_emu_t *emu, uint32_t addr, uint32_t val) {
    if (addr + 3u < JES68K_MAC_BANKA_SIZE) {
        emu->ram[addr]      = (uint8_t)(val >> 24);
        emu->ram[addr + 1u] = (uint8_t)((val >> 16) & 0xFFu);
        emu->ram[addr + 2u] = (uint8_t)((val >> 8) & 0xFFu);
        emu->ram[addr + 3u] = (uint8_t)(val & 0xFFu);
        return;
    }
    if (addr >= JES68K_MAC_BANKB_BASE && addr + 3u < JES68K_MAC_BANKB_BASE + JES68K_MAC_BANKB_SIZE) {
        uint32_t o = JES68K_MAC_BANKA_SIZE + (addr - JES68K_MAC_BANKB_BASE);
        emu->ram[o]      = (uint8_t)(val >> 24);
        emu->ram[o + 1u] = (uint8_t)((val >> 16) & 0xFFu);
        emu->ram[o + 2u] = (uint8_t)((val >> 8) & 0xFFu);
        emu->ram[o + 3u] = (uint8_t)(val & 0xFFu);
        return;
    }
    /* JES-68K Apple x Sega Native Crossover ($500F41FC = 0x4A455368) -> Live YM2612 FM! */
    if (addr == 0x500F41FCu && val == 0x4A455368u) {
        emu->modes.crossover_unlocked = true;
        return;
    }
    if (emu->modes.crossover_unlocked) {
        if (addr == 0x500F4200u) {
            emu->modes.ym2612_addr = (uint8_t)val;
            jes68k_ym2612_write(&emu->gen.ym, 0u, (uint8_t)val);
            return;
        }
        if (addr == 0x500F4204u) {
            emu->modes.ym2612_data = (uint8_t)val;
            emu->modes.ym2612_writes++;
            jes68k_ym2612_write(&emu->gen.ym, 1u, (uint8_t)val);
            return;
        }
        if (addr == 0x500F4208u) {
            emu->modes.vdp_scroll_a_x = (uint16_t)val;
            return;
        }
    }
    jes68k_mac_write16(emu, addr, (uint16_t)(val >> 16));
    jes68k_mac_write16(emu, addr + 2u, (uint16_t)(val & 0xFFFFu));
}

int jes68k_mac_active_ipl(const jes68k_mac_t *mac) {
    /* Level 2: RBV / VIA2 (Slot VBL, SCSI, ASC) */
    if ((mac->rbv.ifr & mac->rbv.ier & 0x7Fu) != 0u) return 2;
    /* Level 1: VIA1 (60 Hz VBL, 1 Hz RTC, Timers T1/T2, ADB Shift Register) */
    if ((mac->via1.ifr & mac->via1.ier & 0x7Fu) != 0u) return 1;
    return 0;
}

void jes68k_mac_tick_cycles(jes68k_mac_t *mac, uint32_t cpu_cycles) {
    /* Track sub-frame 60 Hz RBV Vertical Blanking phase (active scan 90% -> bit6=1, VBL 10% -> bit6=0) */
    const uint32_t frame_cycles = 416667u;
    const uint32_t vbl_start    = 375000u;
    uint32_t prev_accum = mac->vbl_cycle_accum;
    mac->vbl_cycle_accum += cpu_cycles;
    if (mac->vbl_cycle_accum >= frame_cycles) mac->vbl_cycle_accum -= frame_cycles;
    if (mac->vbl_cycle_accum >= vbl_start) {
        mac->rbv.sifr |= 0x40u; /* Active-low rSIFR bit 6 = 0 (in VBL!) */
        if (prev_accum < vbl_start && (mac->rbv.sier & 0x40u)) {
            mac->rbv.ifr |= 0x02u;
        }
    } else {
        mac->rbv.sifr &= (uint8_t)~0x40u; /* Active-low rSIFR bit 6 = 1 (active scan!) */
    }

    /* Delayed ADB Shift-Register completion IRQ (authentic serial shift timing!) */
    if (mac->adb.sr_delay_cycles > 0u) {
        if (cpu_cycles >= mac->adb.sr_delay_cycles) {
            mac->adb.sr_delay_cycles = 0u;
            mac->via1.ifr |= 0x04u;
        } else {
            mac->adb.sr_delay_cycles -= cpu_cycles;
        }
    }

    /* VIA1 timers run at E-clock = 783.36 kHz (~1 tick per 32 MC68030 cycles @ 25 MHz) */
    uint32_t e_ticks = cpu_cycles >> 5;
    if (e_ticks == 0u) e_ticks = 1u;
    jes68k_via1_t *v = &mac->via1;
    uint64_t end_eclk = (mac->chunk_start_cycles + cpu_cycles) >> 5;
    if (end_eclk > v->t_last_eclk) {
        e_ticks = (uint32_t)(end_eclk - v->t_last_eclk);
        v->t_last_eclk = end_eclk;
    } else if (v->t_last_eclk > 0ull) {
        e_ticks = 0u; /* Already synced live inside via1_read/write! */
    }

    via1_count(v, e_ticks);
}

void jes68k_mac_vbl_tick(jes68k_mac_t *mac) {
    mac->frame_cnt++;
    mac->via1.ifr |= 0x02u; /* VIA1 60 Hz VBL (CA1) */
    mac->rbv.sifr |= 0x40u; /* RBV Slot VBL */
    if (mac->rbv.sier & 0x40u) mac->rbv.ifr |= 0x02u;

    /* If ADB is in Idle (state 3) and a key or mouse event arrived, trigger autopoll! */
    if (mac->adb.state == 3u && mac->adb.sr_delay_cycles == 0u && adb_has_service_request(&mac->adb)) {
        jes68k_adb_t *a = &mac->adb;
        const bool mouse = a->mouse_dirty || a->mouse_dx != 0 || a->mouse_dy != 0;
        if ((a->polled == a->mouse_addr && mouse) || (a->polled == a->kbd_addr && a->key_cnt > 0u)) {
            adb_exec_command(a, (uint8_t)((a->polled << 4) | 0x0Cu));
        } else {
            /* The device that is asked has nothing to say, but another one has: an empty packet with a service request.
             * Mac OS takes a packet for the polled device's, so the other one must not answer here; it is asked next. */
            mac->adb.buf_len = 0u;
            mac->adb.buf_pos = 0u;
        }
        /* Keep buf_pos = 0 (4080A622 discards initial vSR and transitions 3 -> 1 to read buf[0]!) */
        mac->via1.sr      = 0xFFu;
        mac->adb.int_line = false; /* /ADB_INT = 0 wakes Idle autopoll */
        mac->via1.ifr    |= 0x04u;
    }

    /* 1 Hz Apple RTC tick */
    mac->sec_frame_cnt++;
    if (mac->sec_frame_cnt >= 60u) {
        mac->sec_frame_cnt = 0u;
        mac->rtc.seconds++;
        mac->via1.ifr |= 0x01u; /* VIA1 1-second IRQ (CA2) */
    }
}

/* ============================================================================
 * 7. Lifecycle, Real Mac IIci ROM Loader & Built-In Open-Source Diagnostic ROM
 * ============================================================================ */
void jes68k_mac_init(jes68k_mac_t *mac) {
    memset(mac, 0, sizeof(*mac));
    jes68k_mac_reset(mac);
}

void jes68k_mac_destroy(jes68k_mac_t *mac) {
    if (!mac) return;
    if (mac->rom) { free(mac->rom); mac->rom = NULL; }
    mac->rom_size = 0u;
    mac->rom_loaded = false;
}

void jes68k_mac_reset(jes68k_mac_t *mac) {
    mac->rom_overlay = true;
    memset(&mac->via1, 0, sizeof(mac->via1));
    mac->via1.ira  = 0x7Fu;
    mac->via1.irb  = 0xFFu;
    mac->via1.ddrb = 0x37u;
    mac_rtc_init(&mac->rtc);
    adb_reset(&mac->adb);
    rbv_init_default_clut(&mac->rbv);
    memset(&mac->scsi, 0, sizeof(mac->scsi));
    asc_reset(&mac->asc);
    memset(mac->scc_rr, 0, sizeof(mac->scc_rr));
    memset(mac->scc_wr, 0, sizeof(mac->scc_wr));
    mac->iwm_mode = mac->iwm_q6 = mac->iwm_q7 = mac->iwm_motor = mac->iwm_drive = mac->iwm_phases = 0u;
    mac->frame_cnt = mac->vbl_cycle_accum = mac->sec_frame_cnt = 0u;
}

bool jes68k_mac_load_rom(jes68k_mac_t *mac, const uint8_t *data, size_t len, const char *label) {
    if (!mac || !data || len < 65536u || len > JES68K_MAC_MAX_ROM_SIZE) return false;
    /* Round up to power of 2 (128K, 256K, 512K, 1M) for clean hardware mirror masking */
    uint32_t sz = 65536u;
    while (sz < len && sz < JES68K_MAC_MAX_ROM_SIZE) sz <<= 1;

    uint8_t *buf = (uint8_t *)calloc(1u, sz);
    if (!buf) return false;
    memcpy(buf, data, len);

    if (mac->rom) free(mac->rom);
    mac->rom             = buf;
    mac->rom_size        = sz;
    mac->rom_loaded      = true;
    mac->is_selftest_rom = false;
    memset(mac->rom_label, 0, sizeof(mac->rom_label));
    if (label && label[0]) {
        strncpy(mac->rom_label, label, sizeof(mac->rom_label) - 1u);
    } else {
        memcpy(mac->rom_label, "Macintosh IIci ROM", 19u);
    }
    jes68k_mac_reset(mac);
    return true;
}

/* --- Tiny Big-Endian MC68030 Assembler for Built-In Mac IIci Diagnostic ROM --- */
typedef struct {
    uint8_t *buf;
    uint32_t off;
} mac_asm_t;

static void ma_w16(mac_asm_t *a, uint16_t w) {
    a->buf[a->off++] = (uint8_t)(w >> 8);
    a->buf[a->off++] = (uint8_t)(w & 0xFFu);
}
static void ma_w32(mac_asm_t *a, uint32_t l) {
    ma_w16(a, (uint16_t)(l >> 16));
    ma_w16(a, (uint16_t)(l & 0xFFFFu));
}
static void ma_wr32(uint8_t *b, uint32_t o, uint32_t l) {
    b[o] = (uint8_t)(l >> 24); b[o + 1] = (uint8_t)(l >> 16);
    b[o + 2] = (uint8_t)(l >> 8); b[o + 3] = (uint8_t)l;
}

/*
 * Build a 100% original open-source MC68030 Macintosh IIci Diagnostic / Desktop ROM!
 * Executes native 68030 code @ 0x4080_0040:
 *   1. Sets 68030 VBR = 0x0010_0000 (keeps Bank A 0x0000_0000..0x0004_AFFF pure RBV VRAM!)
 *   2. Clears Mac IIci reset ROM overlay via VIA1 ($5000_0000)
 *   3. Programs Ariel RAMDAC CLUT ($5002_4000 / $5002_4004) & RBV 640x480 8bpp ($5002_6010)
 *   4. Draws the iconic 1989 Snow White Desktop, 6-color Rainbow Menu Bar, Classic Mac
 *      Finder Window, and Happy-JES 68030 icon straight into Bank A VRAM!
 *   5. Executes a real NCR5380 SCSI INQUIRY (0x12) on SCSI ID 0 ($5001_0000) and displays
 *      the live returned disk vendor/model string inside the Mac window!
 *   6. Loads a warm harmonic sine wave into the Apple Sound Chip (ASC @ $5001_4000) for a
 *      classic startup chime!
 *   7. Runs a live 60 Hz VIA1 VBL + ADB Mouse/Keyboard polling loop moving a crisp classic
 *      Mac arrow cursor smoothly across the 640x480 desktop & echoing ADB keys!
 */
bool jes68k_mac_load_selftest_rom(jes68k_mac_t *mac) {
    const uint32_t ROM_SZ = 65536u;
    uint8_t *rom = (uint8_t *)calloc(1u, ROM_SZ);
    if (!rom) return false;

    const uint32_t ROM_BASE   = 0x40800000u;
    const uint32_t OFF_FONT   = 0x2000u; /* 96 ASCII glyphs * 8 bytes */
    const uint32_t OFF_PAL    = 0x2400u; /* 16 RGB palette triplets (48 bytes) */
    const uint32_t OFF_CURSOR = 0x2440u; /* 16x16 Classic Mac Arrow Cursor bitmap (256 bytes) */
    const uint32_t OFF_SINE   = 0x2600u; /* 512-byte warm harmonic wavetable for ASC chime */
    const uint32_t OFF_ADBMAP = 0x2800u; /* 128-byte Apple ADB keycode -> ASCII table */
    const uint32_t OFF_STRS   = 0x2A00u;

    /* Embed 8x8 ASCII font */
    for (int ch = 0; ch < 96; ch++) {
        memcpy(rom + OFF_FONT + (uint32_t)ch * 8u, JES68K_FONT8X8[ch], 8u);
    }

    /* 16-Color Classic Macintosh IIci Snow White / Platinum Palette */
    static const uint8_t k_mac_pal[16][3] = {
        { 255, 255, 255 }, /*  0: Pure White */
        {  18,  18,  20 }, /*  1: Crisp Black */
        { 170, 174, 182 }, /*  2: Desktop Gray Light */
        { 132, 136, 146 }, /*  3: Desktop Gray Dark */
        { 230, 227, 218 }, /*  4: Snow White Fog */
        { 196, 192, 182 }, /*  5: Window Border / Pinstripe */
        {  97, 187,  70 }, /*  6: Apple Rainbow Green */
        { 253, 184,  39 }, /*  7: Apple Rainbow Yellow */
        { 245, 130,  31 }, /*  8: Apple Rainbow Orange */
        { 224,  58,  62 }, /*  9: Apple Rainbow Red */
        { 150,  61, 151 }, /* 10: Apple Rainbow Purple */
        {   0, 157, 220 }, /* 11: Apple Rainbow Blue */
        {  46,  86, 158 }, /* 12: Classic System 7 Cobalt */
        { 216, 232, 248 }, /* 13: Soft Highlight Sky */
        {  54, 186,  92 }, /* 14: Status LED Green */
        {  88,  84,  78 }, /* 15: Muted Charcoal */
    };
    for (int i = 0; i < 16; i++) {
        rom[OFF_PAL + i * 3 + 0] = k_mac_pal[i][0];
        rom[OFF_PAL + i * 3 + 1] = k_mac_pal[i][1];
        rom[OFF_PAL + i * 3 + 2] = k_mac_pal[i][2];
    }

    /* Classic 16x16 Macintosh Arrow Pointer (0xFF=transparent, 0=white outline, 1=black fill) */
    static const char *k_arrow[16] = {
        "1...............",
        "11..............",
        "101.............",
        "1001............",
        "10001...........",
        "100001..........",
        "1000001.........",
        "10000001........",
        "100000001.......",
        "1000011111......",
        "101001..........",
        "11.1001.........",
        "1..1001.........",
        "....1001........",
        "....1001........",
        ".....11.........",
    };
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            char c = k_arrow[y][x];
            rom[OFF_CURSOR + y * 16 + x] = (c == '1') ? 1u : (c == '0') ? 0u : 0xFFu;
        }
    }

    /* Warm harmonic chord wavetable for Apple Sound Chip (ASC) startup chime */
    for (int i = 0; i < 512; i++) {
        double t = (2.0 * M_PI * (double)i) / 512.0;
        double s = 0.65 * sin(t) + 0.25 * sin(2.0 * t) + 0.10 * sin(3.0 * t);
        rom[OFF_SINE + i] = (uint8_t)(128 + (int)(s * 96.0));
    }

    /* Authentic Apple ADB Hardware Keycode (0x00..0x7F) -> ASCII Lookup Table */
    static const uint8_t k_adb_to_ascii[128] = {
        [0x00]='A',[0x01]='S',[0x02]='D',[0x03]='F',[0x04]='H',[0x05]='G',[0x06]='Z',[0x07]='X',
        [0x08]='C',[0x09]='V',[0x0B]='B',[0x0C]='Q',[0x0D]='W',[0x0E]='E',[0x0F]='R',[0x10]='Y',
        [0x11]='T',[0x12]='1',[0x13]='2',[0x14]='3',[0x15]='4',[0x16]='6',[0x17]='5',[0x18]='=',
        [0x19]='9',[0x1A]='7',[0x1B]='-',[0x1C]='8',[0x1D]='0',[0x1E]=']',[0x1F]='O',[0x20]='U',
        [0x21]='[',[0x22]='I',[0x23]='P',[0x25]='L',[0x26]='J',[0x27]='\'',[0x28]='K',[0x29]=';',
        [0x2A]='\\',[0x2B]=',',[0x2C]='/',[0x2D]='N',[0x2E]='M',[0x2F]='.',[0x31]=' ',[0x32]='`',
    };
    memcpy(rom + OFF_ADBMAP, k_adb_to_ascii, sizeof(k_adb_to_ascii));

    /* Strings stored at fixed offsets from OFF_STRS */
    const uint32_t S_MENU  = ROM_BASE + OFF_STRS + 0x000u;
    const uint32_t S_TITLE = ROM_BASE + OFF_STRS + 0x060u;
    const uint32_t S_L1    = ROM_BASE + OFF_STRS + 0x0C0u;
    const uint32_t S_L2    = ROM_BASE + OFF_STRS + 0x120u;
    const uint32_t S_L3    = ROM_BASE + OFF_STRS + 0x180u;
    const uint32_t S_L4    = ROM_BASE + OFF_STRS + 0x1E0u;
    const uint32_t S_L5    = ROM_BASE + OFF_STRS + 0x240u;
    const uint32_t S_L6    = ROM_BASE + OFF_STRS + 0x2A0u;
    const uint32_t S_L7    = ROM_BASE + OFF_STRS + 0x300u;
    const uint32_t S_L8    = ROM_BASE + OFF_STRS + 0x360u;

    strcpy((char *)rom + OFF_STRS + 0x000u, "  File   Edit   View   Special         JES-68K Macintosh IIci");
    strcpy((char *)rom + OFF_STRS + 0x060u, " JES-68K Macintosh IIci (MC68030)");
    strcpy((char *)rom + OFF_STRS + 0x0C0u, "Welcome to JES-68K Classic Mac IIci Mode!");
    strcpy((char *)rom + OFF_STRS + 0x120u, "CPU: Motorola MC68030RC @ 25 MHz + PMMU + MC68882 FPU");
    strcpy((char *)rom + OFF_STRS + 0x180u, "RAM: 16 MB Bank A (RBV) + 48 MB Bank B (64 MB Total)");
    strcpy((char *)rom + OFF_STRS + 0x1E0u, "Video: Mac IIci RBV + Ariel CLUT @ 640x480 8-bit QuickDraw");
    strcpy((char *)rom + OFF_STRS + 0x240u, "SCSI ID 0 INQUIRY (NCR5380): ");
    strcpy((char *)rom + OFF_STRS + 0x2A0u, "ADB Mouse & Keyboard Live! Move pointer or type below:");
    strcpy((char *)rom + OFF_STRS + 0x300u, "To boot real System 7: drag & drop your 512 KB Mac IIci");
    strcpy((char *)rom + OFF_STRS + 0x360u, ".rom file + a System 7 .hda / .dsk SCSI hard disk image!");

    /* === Assemble MC68030 Diagnostic ROM Code === */
    mac_asm_t a = { rom, 0x0040u };

    /* 0x0040: Boot Entry -> jump immediately to high ROM address (0x4080_0048) */
    a.off = 0x0040u;
    ma_w16(&a, 0x4EF9u); ma_w32(&a, ROM_BASE + 0x0050u); /* jmp 0x40800050 */

    /* --- Subroutine: draw_str (A0=cstring, D0=x, D1=y, D2=fg_color) @ 0x1000 --- */
    const uint32_t SUB_DRAWSTR = ROM_BASE + 0x1000u;
    a.off = 0x1000u;
    /* movem.l d0-d5/a0-a3, -(sp) = 48E7 FCF0 */
    ma_w16(&a, 0x48E7u); ma_w16(&a, 0xFCF0u);
    /* Next char loop */
    uint32_t ds_loop = a.off;
    ma_w16(&a, 0x7600u); /* moveq #0, d3 */
    ma_w16(&a, 0x1618u); /* move.b (a0)+, d3 */
    ma_w16(&a, 0x6700u); uint32_t ds_done_p = a.off; ma_w16(&a, 0u); /* beq.w done */
    ma_w16(&a, 0x0443u); ma_w16(&a, 32u); /* subi.w #32, d3 */
    ma_w16(&a, 0x0C43u); ma_w16(&a, 96u); /* cmpi.w #96, d3 */
    ma_w16(&a, 0x6502u); /* bcs.s +2 */
    ma_w16(&a, 0x7600u); /* moveq #0, d3 */
    ma_w16(&a, 0xE74Bu); /* lsl.w #3, d3 (glyph offset = ch * 8) */
    ma_w16(&a, 0x43F9u); ma_w32(&a, ROM_BASE + OFF_FONT); /* lea font, a1 */
    ma_w16(&a, 0xD2C3u); /* adda.w d3, a1 */
    /* Compute VRAM start: A2 = y*640 + x (mulu #640, d4) */
    ma_w16(&a, 0x3801u); /* move.w d1, d4 */
    ma_w16(&a, 0xC8FCu); ma_w16(&a, 640u); /* mulu.w #640, d4 */
    ma_w16(&a, 0x2444u); /* movea.l d4, a2 */
    ma_w16(&a, 0xD4C0u); /* adda.w d0, a2 */
    /* 8 rows (d4 = 7..0) */
    ma_w16(&a, 0x7807u); /* moveq #7, d4 */
    uint32_t ds_row = a.off;
    ma_w16(&a, 0x1619u); /* move.b (a1)+, d3 */
    ma_w16(&a, 0x7A07u); /* moveq #7, d5 */
    ma_w16(&a, 0x264Au); /* movea.l a2, a3 */
    uint32_t ds_col = a.off;
    ma_w16(&a, 0xD603u); /* add.b d3, d3 (MSB -> Carry) */
    ma_w16(&a, 0x6404u); /* bcc.s +4 (skip move.b d2, (a3)) */
    ma_w16(&a, 0x1682u); /* move.b d2, (a3) (2 bytes!) -> wait: addq #1 is 2 bytes, so bcc.s +2! */
    /* Fix right here: move.b d2, (a3) is 2 bytes (1682), so bcc.s +2 (6402)! */
    a.off -= 4u;
    ma_w16(&a, 0x6402u); /* bcc.s +2 */
    ma_w16(&a, 0x1682u); /* move.b d2, (a3) */
    ma_w16(&a, 0x528Bu); /* addq.l #1, a3 */
    ma_w16(&a, 0x51CDu); ma_w16(&a, (uint16_t)(ds_col - a.off)); /* dbf d5, ds_col */
    ma_w16(&a, 0xD5FCu); ma_w32(&a, 640u); /* adda.l #640, a2 */
    ma_w16(&a, 0x51CCu); ma_w16(&a, (uint16_t)(ds_row - a.off)); /* dbf d4, ds_row */
    ma_w16(&a, 0x5040u); /* addq.w #8, d0 (advance x by 8) */
    ma_w16(&a, 0x6000u); ma_w16(&a, (uint16_t)(ds_loop - a.off)); /* bra.w ds_loop */
    uint32_t ds_done = a.off;
    rom[ds_done_p]     = (uint8_t)((uint16_t)(ds_done - ds_done_p) >> 8);
    rom[ds_done_p + 1] = (uint8_t)((uint16_t)(ds_done - ds_done_p) & 0xFFu);
    ma_w16(&a, 0x4CDFu); ma_w16(&a, 0x0F3Fu); /* movem.l (sp)+, d0-d5/a0-a3 */
    ma_w16(&a, 0x4E75u); /* rts */

    /* --- Subroutine: fill_rect (D0=x, D1=y, D2=w, D3=h, D4=color) @ 0x1100 --- */
    const uint32_t SUB_FILLRECT = ROM_BASE + 0x1100u;
    a.off = 0x1100u;
    ma_w16(&a, 0x48E7u); ma_w16(&a, 0xFCC0u); /* movem.l d0-d5/a0-a1, -(sp) */
    ma_w16(&a, 0x3A01u); /* move.w d1, d5 */
    ma_w16(&a, 0xCAFCu); ma_w16(&a, 640u); /* mulu.w #640, d5 */
    ma_w16(&a, 0x2245u); /* movea.l d5, a1 */
    ma_w16(&a, 0xD2C0u); /* adda.w d0, a1 */
    ma_w16(&a, 0x5343u); /* subq.w #1, d3 (h-1) */
    uint32_t fr_row = a.off;
    ma_w16(&a, 0x3A02u); /* move.w d2, d5 */
    ma_w16(&a, 0x5345u); /* subq.w #1, d5 (w-1) */
    ma_w16(&a, 0x2049u); /* movea.l a1, a0 */
    uint32_t fr_col = a.off;
    ma_w16(&a, 0x10C4u); /* move.b d4, (a0)+ */
    ma_w16(&a, 0x51CDu); ma_w16(&a, (uint16_t)(fr_col - a.off)); /* dbf d5, fr_col */
    ma_w16(&a, 0xD3FCu); ma_w32(&a, 640u); /* adda.l #640, a1 */
    ma_w16(&a, 0x51CBu); ma_w16(&a, (uint16_t)(fr_row - a.off)); /* dbf d3, fr_row */
    ma_w16(&a, 0x4CDFu); ma_w16(&a, 0x033Fu); /* movem.l (sp)+, d0-d5/a0-a1 */
    ma_w16(&a, 0x4E75u); /* rts */

    /* --- Subroutine: draw_cursor_toggle (save/draw at 0x0010_1000) @ 0x1200 ---
     * D0=x, D1=y, D2=0 (restore old @ x,y) or D2=1 (save & draw new @ x,y) */
    const uint32_t SUB_CURSOR = ROM_BASE + 0x1200u;
    const uint32_t RAM_CUR_BG = 0x00101000u; /* 256-byte saved pixels under cursor */
    a.off = 0x1200u;
    ma_w16(&a, 0x48E7u); ma_w16(&a, 0xFCF0u); /* movem.l d0-d5/a0-a3, -(sp) */
    ma_w16(&a, 0x3A01u); ma_w16(&a, 0xCAFCu); ma_w16(&a, 640u); /* d5 = y*640 */
    ma_w16(&a, 0x2245u); ma_w16(&a, 0xD2C0u); /* a1 = vram + y*640 + x */
    ma_w16(&a, 0x41F9u); ma_w32(&a, RAM_CUR_BG); /* a0 = saved_bg */
    ma_w16(&a, 0x45F9u); ma_w32(&a, ROM_BASE + OFF_CURSOR); /* a2 = cursor_bmp */
    ma_w16(&a, 0x760Fu); /* moveq #15, d3 (16 rows) */
    uint32_t cu_row = a.off;
    ma_w16(&a, 0x2649u); /* movea.l a1, a3 */
    ma_w16(&a, 0x780Fu); /* moveq #15, d4 (16 cols) */
    uint32_t cu_col = a.off;
    ma_w16(&a, 0x4A42u); /* tst.w d2 */
    ma_w16(&a, 0x6604u); /* bne.s +4 (draw mode) */
    /* Restore: move.b (a0)+, (a3)+ ; bra.s next */
    ma_w16(&a, 0x16D8u); /* move.b (a0)+, (a3)+ (2B) */
    ma_w16(&a, 0x600Cu); /* bra.s +12 (skip save+draw!) */
    /* Save & Draw: */
    ma_w16(&a, 0x10D3u); /* move.b (a3), (a0)+ (2B) */
    ma_w16(&a, 0x1A1Au); /* move.b (a2)+, d5 (2B) */
    ma_w16(&a, 0x0C05u); ma_w16(&a, 0x00FFu); /* cmpi.b #$FF, d5 (4B) */
    ma_w16(&a, 0x6702u); /* beq.s +2 (2B) */
    ma_w16(&a, 0x1685u); /* move.b d5, (a3) (2B) */
    ma_w16(&a, 0x528Bu); /* addq.l #1, a3 (2B) -> wait: total save+draw = 2+2+4+2+2+2 = 14B! */
    /* Patch bra.s offset accurately: 14 bytes = 0x600E! */
    rom[a.off - 16u] = 0x60u; rom[a.off - 15u] = 0x0Eu;
    ma_w16(&a, 0x51CCu); ma_w16(&a, (uint16_t)(cu_col - a.off)); /* dbf d4, cu_col */
    ma_w16(&a, 0xD3FCu); ma_w32(&a, 640u); /* adda.l #640, a1 */
    ma_w16(&a, 0x51CBu); ma_w16(&a, (uint16_t)(cu_row - a.off)); /* dbf d3, cu_row */
    ma_w16(&a, 0x4CDFu); ma_w16(&a, 0x0F3Fu);
    ma_w16(&a, 0x4E75u); /* rts */

    /* --- VIA1 Level-1 Autovector ISR @ 0x1300 --- */
    const uint32_t ISR_VIA1 = ROM_BASE + 0x1300u;
    a.off = 0x1300u;
    /* Clear VIA1 VBL flag (write 0x7F to IFR 0x5000_1A00), increment vbl_flag @ 0x0010_0800 */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x007Fu); ma_w32(&a, 0x50001A00u);
    ma_w16(&a, 0x5279u); ma_w32(&a, 0x00100800u); /* addq.w #1, vbl_cnt */
    ma_w16(&a, 0x4E73u); /* rte */

    /* --- Main Mac IIci Diagnostic Boot Routine @ 0x0050 --- */
    a.off = 0x0050u;
    ma_w16(&a, 0x46FCu); ma_w16(&a, 0x2700u); /* move #$2700, sr */

    /* 1. Clear Mac IIci Reset ROM Overlay by touching VIA1 ($5000_0000) */
    ma_w16(&a, 0x4A39u); ma_w32(&a, 0x50000000u); /* tst.b $50000000 */

    /* 2. Relocate MC68030 VBR to 0x0010_0000 so Bank A 0x0000_0000 is pure 640x480 VRAM! */
    ma_w16(&a, 0x203Cu); ma_w32(&a, 0x00100000u); /* move.l #$00100000, d0 */
    ma_w16(&a, 0x4E7Bu); ma_w16(&a, 0x0801u);     /* movec d0, vbr */
    /* Install VIA1 Level-1 Autovector (Vector 25 = offset 0x64 -> 0x0010_0064) */
    ma_w16(&a, 0x23FCu); ma_w32(&a, ISR_VIA1); ma_w32(&a, 0x00100064u);

    /* 3. Program Ariel RAMDAC CLUT ($5002_4000 index=0, $5002_4004 RGB stream) */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0000u); ma_w32(&a, 0x50024000u);
    ma_w16(&a, 0x41F9u); ma_w32(&a, ROM_BASE + OFF_PAL);
    ma_w16(&a, 0x702Fu); /* moveq #47, d0 (16 * 3 bytes) */
    uint32_t pal_lp = a.off;
    ma_w16(&a, 0x13D8u); ma_w32(&a, 0x50024004u); /* move.b (a0)+, $50024004 */
    ma_w16(&a, 0x51C8u); ma_w16(&a, (uint16_t)(pal_lp - a.off));

    /* 4. Set RBV Monitor Register ($5002_6010) to 8-bit 640x480 Color QuickDraw (0x33) */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0033u); ma_w32(&a, 0x50026010u);

    /* 5. Paint Classic 50% Stipple Macintosh Desktop across 640x480 VRAM (32-bit move.l = 2x faster!) */
    ma_w16(&a, 0x207Cu); ma_w32(&a, 0x00000000u); /* movea.l #0, a0 */
    ma_w16(&a, 0x303Cu); ma_w16(&a, 479u); /* y = 479..0 */
    uint32_t bg_y = a.off;
    ma_w16(&a, 0x323Cu); ma_w16(&a, 159u); /* 160 longwords (640 px) per row */
    ma_w16(&a, 0x0800u); ma_w16(&a, 0u);   /* btst #0, d0 */
    ma_w16(&a, 0x6608u);                   /* bne.s +8 */
    ma_w16(&a, 0x243Cu); ma_w32(&a, 0x02030203u); /* move.l #$02030203, d2 (6B) */
    ma_w16(&a, 0x6006u);                   /* bra.s +6 (2B) */
    ma_w16(&a, 0x243Cu); ma_w32(&a, 0x03020302u); /* move.l #$03020302, d2 (6B) */
    uint32_t bg_x = a.off;
    ma_w16(&a, 0x20C2u); /* move.l d2, (a0)+ */
    ma_w16(&a, 0x51C9u); ma_w16(&a, (uint16_t)(bg_x - a.off));
    ma_w16(&a, 0x51C8u); ma_w16(&a, (uint16_t)(bg_y - a.off));

    /* Helper macro-like inline calls to SUB_FILLRECT(x, y, w, h, col) */
#define CALL_RECT(x, y, w, h, col) do { \
    ma_w16(&a, 0x303Cu); ma_w16(&a, (x)); \
    ma_w16(&a, 0x323Cu); ma_w16(&a, (y)); \
    ma_w16(&a, 0x343Cu); ma_w16(&a, (w)); \
    ma_w16(&a, 0x363Cu); ma_w16(&a, (h)); \
    ma_w16(&a, 0x383Cu); ma_w16(&a, (col)); \
    ma_w16(&a, 0x4EB9u); ma_w32(&a, SUB_FILLRECT); \
} while (0)
#define CALL_STR(addr, x, y, col) do { \
    ma_w16(&a, 0x41F9u); ma_w32(&a, (addr)); \
    ma_w16(&a, 0x303Cu); ma_w16(&a, (x)); \
    ma_w16(&a, 0x323Cu); ma_w16(&a, (y)); \
    ma_w16(&a, 0x343Cu); ma_w16(&a, (col)); \
    ma_w16(&a, 0x4EB9u); ma_w32(&a, SUB_DRAWSTR); \
} while (0)

    /* 6. Classic White Menu Bar (y=0..19) + 1px Black Divider + 6-Stripe Rainbow Apple Badge */
    CALL_RECT(0, 0, 640, 20, 0);
    CALL_RECT(0, 20, 640, 1, 1);
    for (int i = 0; i < 6; i++) {
        CALL_RECT(14, (uint16_t)(4 + i * 2), 10, 2, (uint16_t)(6 + i));
    }
    CALL_STR(S_MENU, 28, 6, 1);

    /* 7. Classic Macintosh Finder Window (x=56, y=56, w=528, h=350) with fast edge borders & Drop Shadow */
    CALL_RECT(584, 60,  4, 350, 1);   /* Right drop shadow strip */
    CALL_RECT(60,  406, 528, 4, 1);   /* Bottom drop shadow strip */
    CALL_RECT(56,  56, 528,  2, 1);   /* Top border */
    CALL_RECT(56,  404, 528, 2, 1);   /* Bottom border */
    CALL_RECT(56,  58,   2, 346, 1);  /* Left border */
    CALL_RECT(582, 58,   2, 346, 1);  /* Right border */
    CALL_RECT(58,  81, 524, 323, 0);  /* Crisp white interior */
    CALL_RECT(58,  58, 524, 22,  4);  /* Title bar Snow White fill */
    CALL_RECT(58,  80, 524, 1,   1);  /* Title bar divider */
    /* Classic Horizontal Pinstripes in Title Bar */
    for (int i = 0; i < 6; i++) {
        CALL_RECT(66, (uint16_t)(62 + i * 3), 508, 1, 5);
    }
    /* Close box */
    CALL_RECT(70, 63, 12, 12, 1);
    CALL_RECT(72, 65, 8,  8,  0);
    /* Centered Title Mask + Text */
    CALL_RECT(188, 61, 268, 16, 4);
    CALL_STR(S_TITLE, 192, 65, 1);

    /* Happy-JES Compact Mac Icon inside window top-left (x=76, y=96) */
    CALL_RECT(76,  96, 40, 44, 1);  /* Bezel outline */
    CALL_RECT(78,  98, 36, 40, 4);  /* Snow White shell */
    CALL_RECT(82, 102, 28, 20, 1);  /* CRT screen */
    CALL_RECT(84, 104, 24, 16, 13); /* Warm sky glow */
    CALL_RECT(89, 108, 2,  4,  1);  /* Left eye */
    CALL_RECT(101,108, 2,  4,  1);  /* Right eye */
    CALL_RECT(91, 115, 10, 2,  1);  /* Smile */
    CALL_RECT(97, 128, 12, 2,  1);  /* Floppy slot */
    CALL_RECT(82, 128, 4,  4, 14);  /* Green PWR LED */

    /* Hardware Info Text */
    CALL_STR(S_L1, 130, 100, 12);
    CALL_STR(S_L2, 130, 118, 1);
    CALL_STR(S_L3, 130, 132, 1);
    CALL_STR(S_L4, 76,  156, 1);
    CALL_STR(S_L5, 76,  174, 12);
    CALL_STR(S_L6, 76,  204, 1);

    /* Live ADB Typing Box (x=76, y=222, w=488, h=76) */
    CALL_RECT(76, 222, 488, 76, 1);
    CALL_RECT(78, 224, 484, 72, 13);

    /* System 7 Bring-Your-Own ROM Instructions */
    CALL_RECT(76, 316, 488, 66, 4);
    CALL_STR(S_L7, 86, 330, 15);
    CALL_STR(S_L8, 86, 348, 15);

    /* 8. Execute REAL NCR5380 SCSI INQUIRY (0x12) on SCSI ID 0 ($5001_0000)! */
    /* Select ID 0: write 0x01 -> ODR ($5001_0000), write 0x05 -> ICR ($5001_0010), write 0x01 -> ICR */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0001u); ma_w32(&a, 0x50010000u);
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0005u); ma_w32(&a, 0x50010010u);
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0001u); ma_w32(&a, 0x50010010u);
    /* Send 6-byte INQUIRY CDB [0x12, 0x00, 0x00, 0x00, 0x24, 0x00] via Pseudo-DMA $5000_6000 */
    static const uint8_t k_inq[6] = { 0x12, 0x00, 0x00, 0x00, 0x24, 0x00 };
    for (int i = 0; i < 6; i++) {
        ma_w16(&a, 0x13FCu); ma_w16(&a, k_inq[i]); ma_w32(&a, 0x50006000u);
    }
    /* Read 36 bytes INQUIRY response via Pseudo-DMA $5000_6000 into RAM 0x0010_0900 */
    ma_w16(&a, 0x41F9u); ma_w32(&a, 0x00100900u);
    ma_w16(&a, 0x7023u); /* 36 bytes */
    uint32_t sc_lp = a.off;
    ma_w16(&a, 0x10F9u); ma_w32(&a, 0x50006000u); /* move.b $50006000, (a0)+ */
    ma_w16(&a, 0x51C8u); ma_w16(&a, (uint16_t)(sc_lp - a.off));
    /* Drain Status & Message bytes cleanly */
    ma_w16(&a, 0x4A39u); ma_w32(&a, 0x50006000u);
    ma_w16(&a, 0x4A39u); ma_w32(&a, 0x50006000u);
    /* NUL-terminate vendor+product at 0x0010_0908 + 24 = 0x0010_0920 and draw it! */
    ma_w16(&a, 0x4239u); ma_w32(&a, 0x00100920u);
    CALL_STR(0x00100908u, 310, 174, 1);

    /* 9. Load ASC Wavetable ($5001_4000) & Play Brief Classic Mac Chime! */
    ma_w16(&a, 0x41F9u); ma_w32(&a, ROM_BASE + OFF_SINE);
    ma_w16(&a, 0x43F9u); ma_w32(&a, 0x50014000u);
    ma_w16(&a, 0x303Cu); ma_w16(&a, 511u);
    uint32_t asc_lp = a.off;
    ma_w16(&a, 0x12D8u); /* move.b (a0)+, (a1)+ */
    ma_w16(&a, 0x51C8u); ma_w16(&a, (uint16_t)(asc_lp - a.off));
    /* Ch0 = F#4 (~370 Hz -> inc=0x0004_4000), Ch1 = C#5 (~554 Hz), enable wavetable mode=2 */
    ma_w16(&a, 0x23FCu); ma_w32(&a, 0x00044000u); ma_w32(&a, 0x50014814u);
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0002u); ma_w32(&a, 0x50014801u);

    /* 10. Init Live Cursor @ (320, 240) in RAM (0x0010_0804=X, 0x0010_0806=Y, 0x0010_0808=chime_t) */
    ma_w16(&a, 0x33FCu); ma_w16(&a, 320u); ma_w32(&a, 0x00100804u);
    ma_w16(&a, 0x33FCu); ma_w16(&a, 240u); ma_w32(&a, 0x00100806u);
    ma_w16(&a, 0x33FCu); ma_w16(&a, 24u);  ma_w32(&a, 0x00100808u); /* Chime frames remaining */
    ma_w16(&a, 0x33FCu); ma_w16(&a, 86u);  ma_w32(&a, 0x0010080Au); /* Typing cursor X */
    /* Draw initial cursor */
    ma_w16(&a, 0x303Cu); ma_w16(&a, 320u);
    ma_w16(&a, 0x323Cu); ma_w16(&a, 240u);
    ma_w16(&a, 0x7401u);
    ma_w16(&a, 0x4EB9u); ma_w32(&a, SUB_CURSOR);

    /* Enable VIA1 60 Hz VBL IRQ (IER $5000_1C00 <- 0x82) and enable CPU interrupts */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0082u); ma_w32(&a, 0x50001C00u);
    ma_w16(&a, 0x46FCu); ma_w16(&a, 0x2000u);

    /* === 60 Hz Interactive ADB Mouse & Keyboard Loop === */
    uint32_t main_lp = a.off;
    /* Wait for VBL tick (vbl_cnt != 0) */
    ma_w16(&a, 0x4A79u); ma_w32(&a, 0x00100800u);
    ma_w16(&a, 0x67F8u); /* beq.s -8 */
    ma_w16(&a, 0x4279u); ma_w32(&a, 0x00100800u);

    /* Stop startup chime after chime_t frames */
    ma_w16(&a, 0x4A79u); ma_w32(&a, 0x00100808u);
    ma_w16(&a, 0x6710u); /* beq.s +16 (skip 6+2+8 = 16 bytes) */
    ma_w16(&a, 0x5379u); ma_w32(&a, 0x00100808u); /* subq.w #1, chime_t (6B) */
    ma_w16(&a, 0x6608u);                          /* bne.s +8 (2B) */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0000u); ma_w32(&a, 0x50014801u); /* ASC mode=0 (8B) */

    /* Poll ADB Mouse (Dev 3 Talk Reg 0 = 0x3C):
     *   SR <- 0x3C; VIA1 ORB ST=0 (0x00); ST=1 (0x10) -> read byte0 (btn/dy); ST=2 (0x20) -> byte1 (dx)
     * ST=3 (idle) never follows: while the bus is idle, the keyboard chip asks the devices by itself, and a key that it
     * has fetched would be lost, because this loop asks again instead of taking it. */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x003Cu); ma_w32(&a, 0x50001400u); /* SR = 0x3C */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0004u); ma_w32(&a, 0x50000000u); /* ST=0 (RTC EN_N=1) */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0014u); ma_w32(&a, 0x50000000u); /* ST=1 */
    ma_w16(&a, 0x1A39u); ma_w32(&a, 0x50001400u);                      /* move.b SR, d5 (btn+dy) */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0024u); ma_w32(&a, 0x50000000u); /* ST=2 */
    ma_w16(&a, 0x1C39u); ma_w32(&a, 0x50001400u);                      /* move.b SR, d6 (dx) */

    /* If d5 == 0xFF and d6 == 0xFF -> no mouse movement */
    ma_w16(&a, 0x0C05u); ma_w16(&a, 0x00FFu);
    ma_w16(&a, 0x6608u); /* bne.s +8 (got packet!) */
    ma_w16(&a, 0x0C06u); ma_w16(&a, 0x00FFu); /* 4B */
    ma_w16(&a, 0x6700u); uint32_t no_mouse_p = a.off; ma_w16(&a, 0u); /* beq.w no_mouse (4B) */

    /* Restore old cursor before moving */
    ma_w16(&a, 0x3039u); ma_w32(&a, 0x00100804u);
    ma_w16(&a, 0x3239u); ma_w32(&a, 0x00100806u);
    ma_w16(&a, 0x7400u);
    ma_w16(&a, 0x4EB9u); ma_w32(&a, SUB_CURSOR);

    /* Sign-extend 7-bit dx (d6) and dy (d5) via lsl.b #1 ; asr.b #1 ; ext.w */
    ma_w16(&a, 0xE30Eu); /* lsl.b #1, d6 */
    ma_w16(&a, 0xE206u); /* asr.b #1, d6 */
    ma_w16(&a, 0x4886u); /* ext.w d6 */
    ma_w16(&a, 0xD046u); /* add.w d6, d0 */
    ma_w16(&a, 0x4A40u); ma_w16(&a, 0x6C02u); ma_w16(&a, 0x7000u); /* clamp x >= 0 */
    ma_w16(&a, 0x0C40u); ma_w16(&a, 623u); ma_w16(&a, 0x6F04u); ma_w16(&a, 0x303Cu); ma_w16(&a, 623u);

    ma_w16(&a, 0xE30Du); /* lsl.b #1, d5 */
    ma_w16(&a, 0xE205u); /* asr.b #1, d5 */
    ma_w16(&a, 0x4885u); /* ext.w d5 */
    ma_w16(&a, 0xD245u); /* add.w d5, d1 */
    ma_w16(&a, 0x4A41u); ma_w16(&a, 0x6C02u); ma_w16(&a, 0x7200u); /* clamp y >= 0 */
    ma_w16(&a, 0x0C41u); ma_w16(&a, 463u); ma_w16(&a, 0x6F04u); ma_w16(&a, 0x323Cu); ma_w16(&a, 463u);

    ma_w16(&a, 0x33C0u); ma_w32(&a, 0x00100804u);
    ma_w16(&a, 0x33C1u); ma_w32(&a, 0x00100806u);
    ma_w16(&a, 0x7401u);
    ma_w16(&a, 0x4EB9u); ma_w32(&a, SUB_CURSOR);

    uint32_t no_mouse = a.off;
    rom[no_mouse_p]     = (uint8_t)((uint16_t)(no_mouse - no_mouse_p) >> 8);
    rom[no_mouse_p + 1] = (uint8_t)((uint16_t)(no_mouse - no_mouse_p) & 0xFFu);

    /* Poll ADB Keyboard (Dev 2 Talk Reg 0 = 0x2C) -> echo keydown code into typing box! */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x002Cu); ma_w32(&a, 0x50001400u); /* SR = 0x2C */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0004u); ma_w32(&a, 0x50000000u); /* ST=0 */
    ma_w16(&a, 0x13FCu); ma_w16(&a, 0x0014u); ma_w32(&a, 0x50000000u); /* ST=1 */
    ma_w16(&a, 0x1A39u); ma_w32(&a, 0x50001400u);                      /* move.b SR, d5 (key0) */
    /* If bit 7 == 0 (keydown!), map authentic Apple ADB keycode via OFF_ADBMAP -> ASCII */
    ma_w16(&a, 0x4A05u); /* tst.b d5 */
    ma_w16(&a, 0x6B00u); uint32_t no_key_p = a.off; ma_w16(&a, 0u); /* bmi.w no_key */
    ma_w16(&a, 0x0245u); ma_w16(&a, 0x007Fu); /* andi.w #$7F, d5 */
    ma_w16(&a, 0x41F9u); ma_w32(&a, ROM_BASE + OFF_ADBMAP); /* lea adb_map, a0 */
    ma_w16(&a, 0x1A30u); ma_w16(&a, 0x5000u); /* move.b (0, a0, d5.w), d5 */
    ma_w16(&a, 0x0C05u); ma_w16(&a, 0x0020u); /* cmpi.b #32, d5 */
    ma_w16(&a, 0x6500u); uint32_t nonprint_p = a.off; ma_w16(&a, 0u); /* bcs.w no_key */
    ma_w16(&a, 0x13C5u); ma_w32(&a, 0x00100820u);
    ma_w16(&a, 0x4239u); ma_w32(&a, 0x00100821u);
    ma_w16(&a, 0x41F9u); ma_w32(&a, 0x00100820u);
    ma_w16(&a, 0x3039u); ma_w32(&a, 0x0010080Au); /* x */
    ma_w16(&a, 0x323Cu); ma_w16(&a, 244u);        /* y */
    ma_w16(&a, 0x7401u);                          /* black */
    ma_w16(&a, 0x4EB9u); ma_w32(&a, SUB_DRAWSTR);
    /* Advance typing_x by 8, wrap at 540 */
    ma_w16(&a, 0x5040u);
    ma_w16(&a, 0x0C40u); ma_w16(&a, 540u);
    ma_w16(&a, 0x6504u); ma_w16(&a, 0x303Cu); ma_w16(&a, 86u);
    ma_w16(&a, 0x33C0u); ma_w32(&a, 0x0010080Au);
    uint32_t no_key = a.off;
    rom[no_key_p]       = (uint8_t)((uint16_t)(no_key - no_key_p) >> 8);
    rom[no_key_p + 1]   = (uint8_t)((uint16_t)(no_key - no_key_p) & 0xFFu);
    rom[nonprint_p]     = (uint8_t)((uint16_t)(no_key - nonprint_p) >> 8);
    rom[nonprint_p + 1] = (uint8_t)((uint16_t)(no_key - nonprint_p) & 0xFFu);

    /* Loop forever */
    ma_w16(&a, 0x4EF9u); ma_w32(&a, ROM_BASE + main_lp);

#undef CALL_RECT
#undef CALL_STR

    /* Reset vectors at offset 0 (overlaid at 0x0000_0000 on reset!) */
    ma_wr32(rom, 0x000u, 0x001FFFF0u);         /* Initial SSP in Bank A above VBR/VRAM */
    ma_wr32(rom, 0x004u, ROM_BASE + 0x0040u);  /* Initial PC = 0x4080_0040 */
    memcpy(rom + 0x010u, "JES-68K!", 8u);      /* our own ROM: the board's loader looks for this mark (jes68k_mac_boot.h) */

    bool ok = jes68k_mac_load_rom(mac, rom, ROM_SZ, "JES-68K Mac IIci Self-Test ROM");
    free(rom);
    if (ok) mac->is_selftest_rom = true;
    return ok;
}
