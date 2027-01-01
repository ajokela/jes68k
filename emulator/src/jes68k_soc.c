/*
 * JES-68K — Full-Speed C11 / WebAssembly MC68030 + ECP5 SoC Core
 * Connects Musashi v4.60 (MC68030 + PMMU) to the exact JES-68K physical bus map:
 *   0x0000_0000..0x07FF_FFFF : 128 MB 32-bit Big-Endian SDRAM (+ Boot ROM reset overlay 0..7)
 *   0xFF00_0000              : Goldfish PIC -> MC68030 /IPL[2:0] (Level 2 autovector)
 *   0xFF00_4000..0xFF00_4FFF : 4 KB On-Chip Stage-1 Boot ROM (exact rtl/jes68k_bootrom.v)
 *   0xFF00_6000              : Goldfish RTC (64-bit ns counter)
 *   0xFF00_8000              : Goldfish TTY v1 (PUT_CHAR + DMA WRITE_BUFFER/READ_BUFFER + RX FIFO)
 *   0xFF00_9000              : JES-68K / BI_VIRT_CTRL_BASE (ID, Overlay Clear, Reset, Halt)
 *   0xFF01_0000              : VirtIO-MMIO v2 Slot 0 (virtio-blk ld0 microSD)
 *   0xFF01_0200              : VirtIO-MMIO v2 Slot 1 (virtio-net vioif0, MAC 02:4A:45:53:68:01)
 *   0xFF01_0400              : VirtIO-MMIO v2 Slot 2 (virtio-net vioif1, MAC 02:4A:45:53:68:02)
 *   0x4080_0000 / 0x5000_xxxx: Classic Mac II / JES-68K Native Crossover ($500F41FC)
 *   0x0060_0000..0x0060_001F : TI-89 / TI-92 Plus / Voyage 200 I/O block
 */
#include "jes68k_emu.h"
#include "jes68k_bootinfo.h"
#include "m68k.h"

#include <stdlib.h>
#include <string.h>

/* Active singleton bound to Musashi callbacks */
static jes68k_emu_t *g_emu = NULL;

/* ============================================================================
 * Seamless First-Class Bluetooth 5.2 (RM2 CYW43439) -> Vintage Hardware Bridge
 * Translates BT Classic + BLE + USB HID keyboards, mice, game controllers,
 * and SPP/NUS consoles directly into native 68k hardware (0 OS drivers!).
 * ============================================================================ */
static int bt_hid_to_adb(uint8_t u) {
    /* Letters A(0x04)..Z(0x1D) -> Apple ADB keycodes */
    static const uint8_t k_adb_az[26] = {
        0x00, 0x0B, 0x08, 0x02, 0x0E, 0x03, 0x05, 0x04, 0x22, 0x26,
        0x28, 0x25, 0x2E, 0x2D, 0x1F, 0x23, 0x0C, 0x0F, 0x01, 0x11,
        0x20, 0x09, 0x0D, 0x07, 0x10, 0x06
    };
    static const uint8_t k_adb_num[10] = { 0x12, 0x13, 0x14, 0x15, 0x17, 0x16, 0x1A, 0x1C, 0x19, 0x1D };
    if (u >= 0x04u && u <= 0x1Du) return (int)k_adb_az[u - 0x04u];
    if (u >= 0x1Eu && u <= 0x27u) return (int)k_adb_num[u - 0x1Eu];
    switch (u) {
        case 0x28u: return 0x24; /* Return */
        case 0x29u: return 0x35; /* Escape */
        case 0x2Au: return 0x33; /* Delete/Backspace */
        case 0x2Bu: return 0x30; /* Tab */
        case 0x2Cu: return 0x31; /* Space */
        case 0x2Du: return 0x1B; /* - */
        case 0x2Eu: return 0x18; /* = */
        case 0x2Fu: return 0x21; /* [ */
        case 0x30u: return 0x1E; /* ] */
        case 0x31u: return 0x2A; /* \ */
        case 0x33u: return 0x29; /* ; */
        case 0x34u: return 0x27; /* ' */
        case 0x35u: return 0x32; /* ` */
        case 0x36u: return 0x2B; /* , */
        case 0x37u: return 0x2F; /* . */
        case 0x38u: return 0x2C; /* / */
        case 0x4Fu: return 0x3C; /* Right */
        case 0x50u: return 0x3B; /* Left */
        case 0x51u: return 0x3D; /* Down */
        case 0x52u: return 0x3E; /* Up */
        default:    return -1;
    }
}

static int bt_hid_to_amiga(uint8_t u) {
    static const uint8_t k_amg_az[26] = {
        0x20, 0x35, 0x33, 0x22, 0x12, 0x23, 0x24, 0x25, 0x17, 0x26,
        0x27, 0x28, 0x37, 0x36, 0x18, 0x19, 0x10, 0x13, 0x21, 0x14,
        0x16, 0x34, 0x11, 0x32, 0x15, 0x31
    };
    if (u >= 0x04u && u <= 0x1Du) return (int)k_amg_az[u - 0x04u];
    if (u >= 0x1Eu && u <= 0x27u) return (int)(0x01u + (u - 0x1Eu)); /* 1..9 -> 0x01..0x09, 0 -> 0x0A */
    switch (u) {
        case 0x28u: return 0x44; /* Enter */
        case 0x29u: return 0x45; /* Esc */
        case 0x2Au: return 0x41; /* Backspace */
        case 0x2Bu: return 0x42; /* Tab */
        case 0x2Cu: return 0x40; /* Space */
        case 0x2Du: return 0x0B; /* - */
        case 0x2Eu: return 0x0C; /* = */
        case 0x2Fu: return 0x1A; /* [ */
        case 0x30u: return 0x1B; /* ] */
        case 0x31u: return 0x0D; /* \ */
        case 0x33u: return 0x29; /* ; */
        case 0x34u: return 0x2A; /* ' */
        case 0x35u: return 0x00; /* ` */
        case 0x36u: return 0x38; /* , */
        case 0x37u: return 0x39; /* . */
        case 0x38u: return 0x3A; /* / */
        case 0x4Fu: return 0x4E; /* Right */
        case 0x50u: return 0x4F; /* Left */
        case 0x51u: return 0x4D; /* Down */
        case 0x52u: return 0x4C; /* Up */
        default:    return -1;
    }
}

static void emu_bt_on_tty(void *ctx, const uint8_t *data, size_t len) {
    jes68k_emu_t *emu = (jes68k_emu_t *)ctx;
    if (!emu || !data) return;
    /* Route BT Keyboard VT100 + BLE NUS / Classic SPP straight into active OS console! */
    if (emu->mode == JES68K_EMU_MODE_VIRT68K ||
        (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) ||
        (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active)) {
        for (size_t i = 0u; i < len; i++) {
            jes68k_emu_tty_push_rx(emu, data[i]);
        }
    }
}

static void emu_bt_on_hid_key(void *ctx, uint8_t hid_code, uint8_t modifiers, bool pressed) {
    jes68k_emu_t *emu = (jes68k_emu_t *)ctx;
    if (!emu) return;
    (void)modifiers;
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        int adb = bt_hid_to_adb(hid_code);
        if (adb >= 0) jes68k_mac_adb_key(&emu->mac, (uint8_t)adb, pressed);
    } else if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        int amg = bt_hid_to_amiga(hid_code);
        if (amg >= 0) jes68k_amiga_key(&emu->amiga, (uint8_t)amg, pressed);
    }
}

static void emu_bt_on_mouse(void *ctx, int8_t dx, int8_t dy, int8_t wheel, uint8_t buttons) {
    jes68k_emu_t *emu = (jes68k_emu_t *)ctx;
    if (!emu) return;
    (void)wheel;
    int lbtn = (buttons & JES68K_MOUSE_BTN_LEFT) ? 1 : 0;
    int rbtn = (buttons & JES68K_MOUSE_BTN_RIGHT) ? 1 : 0;
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        jes68k_mac_adb_mouse(&emu->mac, dx, dy, lbtn);
    } else if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        jes68k_amiga_mouse_delta(&emu->amiga, dx, dy, lbtn, rbtn);
    }
}

static void emu_bt_on_gamepad(void *ctx, uint8_t player, uint16_t pad_mask) {
    jes68k_emu_t *emu = (jes68k_emu_t *)ctx;
    if (!emu || player >= 2u) return;
    /* Transparently present BT/USB game controllers as native Genesis 6-button & Amiga Port 1 joystick! */
    jes68k_genesis_set_pad(&emu->gen, (int)player, pad_mask);
    if (player == 0u) {
        jes68k_amiga_set_joystick(&emu->amiga, pad_mask);
    }
}

static inline uint32_t emu_bt_led_bit(jes68k_emu_t *emu) {
    emu->bt_tick_ms += 17u;
    return jes68k_bt_led_state(&emu->bt, emu->bt_tick_ms) ? 0x10u : 0x00u;
}

/* Exact Stage-1 Boot ROM words from rtl/jes68k_bootrom.v */
static void load_exact_stage1_bootrom(uint32_t rom[1024]) {
    for (uint32_t i = 0u; i < 1024u; i++) rom[i] = 0x4E714E71u; /* NOP fill */
    rom[0x000] = 0x07FFFFF0u; /* Initial SSP (top of 128 MB SDRAM) */
    rom[0x001] = 0xFF004040u; /* Initial PC  (0xFF004040) */

    rom[0x010] = 0x227CFF00u; /* 0x0040 */
    rom[0x011] = 0x800041FAu; /* 0x0044 */
    rom[0x012] = 0x00B87000u; /* 0x0048 */
    rom[0x013] = 0x10186704u; /* 0x004C */
    rom[0x014] = 0x228060F8u; /* 0x0050 */

    rom[0x015] = 0x247C0001u; /* 0x0054 */
    rom[0x016] = 0x0000203Cu; /* 0x0058 */
    rom[0x017] = 0xA55A1234u; /* 0x005C */
    rom[0x018] = 0x24802212u; /* 0x0060 */
    rom[0x019] = 0xB280662Cu; /* 0x0064 */

    rom[0x01A] = 0x247C07FFu; /* 0x0068 */
    rom[0x01B] = 0x0000203Cu; /* 0x006C */
    rom[0x01C] = 0xCAFEBABEu; /* 0x0070 */
    rom[0x01D] = 0x24802212u; /* 0x0074 */
    rom[0x01E] = 0xB2806618u; /* 0x0078 */

    rom[0x01F] = 0x247CFF00u; /* 0x007C */
    rom[0x020] = 0x90007001u; /* 0x0080 */
    rom[0x021] = 0x248041FAu; /* 0x0084 */
    rom[0x022] = 0x00C87000u; /* 0x0088 */
    rom[0x023] = 0x1018670Eu; /* 0x008C */
    rom[0x024] = 0x228060F8u; /* 0x0090 */

    rom[0x025] = 0x41FA00CAu; /* 0x0094 */
    rom[0x026] = 0x60F04E71u; /* 0x0098 */
    rom[0x027] = 0x4E71247Cu; /* 0x009C */
    rom[0x028] = 0x00001000u; /* 0x00A0 */
    rom[0x029] = 0x0C924A45u; /* 0x00A4 */
    rom[0x02A] = 0x53316606u; /* 0x00A8 */
    rom[0x02B] = 0x4EF90000u; /* 0x00AC */
    rom[0x02C] = 0x10044E72u; /* 0x00B0 */
    rom[0x02D] = 0x270060FAu; /* 0x00B4 */

    /* 0x0100: "\x1B[1;32mJES-68K MC68030 Boot ROM v1.0\r\n\x1B[0m128MB SDRAM: \0" */
    rom[0x040] = 0x1B5B313Bu; rom[0x041] = 0x33326D4Au; rom[0x042] = 0x45532D36u; rom[0x043] = 0x384B204Du;
    rom[0x044] = 0x43363830u; rom[0x045] = 0x33302042u; rom[0x046] = 0x6F6F7420u; rom[0x047] = 0x524F4D20u;
    rom[0x048] = 0x76312E30u; rom[0x049] = 0x0D0A1B5Bu; rom[0x04A] = 0x306D3132u; rom[0x04B] = 0x384D4220u;
    rom[0x04C] = 0x53445241u; rom[0x04D] = 0x4D3A2000u; rom[0x04E] = 0x00000000u; rom[0x04F] = 0x00000000u;

    /* 0x0150: "\x1B[32mOK\x1B[0m\r\n\0" */
    rom[0x054] = 0x1B5B3332u; rom[0x055] = 0x6D4F4B1Bu; rom[0x056] = 0x5B306D0Du; rom[0x057] = 0x0A000000u;
    /* 0x0160: "\x1B[31mFAIL\x1B[0m\r\n\0" */
    rom[0x058] = 0x1B5B3331u; rom[0x059] = 0x6D464149u; rom[0x05A] = 0x4C1B5B30u; rom[0x05B] = 0x6D0D0A00u;
}

static void tty_emit_tx_byte(jes68k_emu_t *emu, uint8_t ch) {
    if (ch == '\n' && emu->tty_bare_lf) jes68k_vt100_putc(&emu->vt, '\r');
    jes68k_vt100_putc(&emu->vt, ch);
    if (emu->tty_tx_cnt < sizeof(emu->tty_tx_log)) {
        emu->tty_tx_log[emu->tty_tx_tail] = ch;
        emu->tty_tx_tail = (emu->tty_tx_tail + 1u) % sizeof(emu->tty_tx_log);
        emu->tty_tx_cnt++;
    }
}

static uint32_t popcount32(uint32_t x) {
    uint32_t c = 0u;
    while (x) { x &= (x - 1u); c++; }
    return c;
}

uint64_t (*jes68k_host_clock)(int32_t *utc_offset_sec) = NULL;

uint64_t jes68k_start_date(uint64_t fixed, bool local) {
    int32_t ahead = 0;
    if (!jes68k_host_clock) return fixed;
    const uint64_t utc = jes68k_host_clock(&ahead);
    return local ? utc + (uint64_t)(int64_t)ahead : utc;
}

static uint64_t rtc_now_ns(const jes68k_emu_t *emu, int idx) {
    return emu->rtc_ns + emu->rtc[idx].time_offset_ns;
}

static void rtc_check_alarms(jes68k_emu_t *emu) {
    bool changed = false;
    for (int i = 0; i < 2; i++) {
        jes68k_gfrtc_t *r = &emu->rtc[i];
        if (r->alarm_armed && rtc_now_ns(emu, i) >= r->alarm_ns) {
            r->alarm_armed = false;
            if (!r->irq_pending) {
                r->irq_pending = true;
                changed = true;
            }
        }
    }
    if (changed) jes68k_emu_update_irqs(emu);
}

void jes68k_emu_update_irqs(jes68k_emu_t *emu) {
    if (emu->mode == JES68K_EMU_MODE_GENESIS && emu->gen.rom_loaded) {
        if (g_emu == emu) m68k_set_irq(jes68k_genesis_active_ipl(&emu->gen));
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        if (g_emu == emu) m68k_set_irq(jes68k_mac_active_ipl(&emu->mac));
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_TI68K && emu->ti.rom_loaded) {
        if (g_emu == emu) m68k_set_irq(jes68k_ti68k_active_ipl(&emu->ti));
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        if (g_emu == emu) m68k_set_irq(jes68k_sun3x_active_ipl(&emu->sun3x));
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        if (g_emu == emu) m68k_set_irq(jes68k_amiga_active_ipl(&emu->amiga));
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        if (g_emu == emu) m68k_set_irq(jes68k_mvme147_active_ipl(emu));
        return;
    }
    /* Map exact NetBSD/virt68k & QEMU hw/m68k/virt.c IRQ lines onto PIC #1..#6 (IPL 1..6) */
    for (uint32_t i = 0u; i < JES68K_NPICS; i++) emu->pic[i].raw_irq = 0u;

    /* PIC #1 (IPL 1): bit 31 = gftty0 (IRQ 39) */
    if (emu->tty_irq_en && emu->tty_rx_cnt > 0u) {
        emu->pic[JES68K_PIC_TTY].raw_irq |= (1u << 31);
    }
    /* PIC #2 (IPL 2): bit 0 = virtio-blk ld0, bit 1 = vioif0, bit 2 = vioif1 */
    if (emu->blk.irq_status != 0u)    emu->pic[JES68K_PIC_VIRTIO0].raw_irq |= (1u << 0);
    if (emu->net[0].irq_status != 0u) emu->pic[JES68K_PIC_VIRTIO0].raw_irq |= (1u << 1);
    if (emu->net[1].irq_status != 0u) emu->pic[JES68K_PIC_VIRTIO0].raw_irq |= (1u << 2);

    /* PIC #6 (IPL 6): bit 0 = gfrtc0 (hardclock timer), bit 1 = gfrtc1 (TODR) */
    if (emu->rtc[0].irq_enabled && emu->rtc[0].irq_pending) emu->pic[JES68K_PIC_RTC].raw_irq |= (1u << 0);
    if (emu->rtc[1].irq_enabled && emu->rtc[1].irq_pending) emu->pic[JES68K_PIC_RTC].raw_irq |= (1u << 1);

    /* Highest active IPL (6 down to 1) drives MC68030 /IPL[2:0] */
    int highest_ipl = M68K_IRQ_NONE;
    for (int i = (int)JES68K_NPICS - 1; i >= 0; i--) {
        if ((emu->pic[i].raw_irq & emu->pic[i].enable) != 0u) {
            highest_ipl = i + 1; /* PIC 0 -> IPL 1 ... PIC 5 -> IPL 6 */
            break;
        }
    }
    if (g_emu == emu) {
        m68k_set_irq(highest_ipl);
    }
}

/* Calculator on the MC68030: the monitor's memory exists only in supervisor mode; it also holds the two reset vectors. */
static bool ti_at_monitor(jes68k_emu_t *emu, uint32_t addr) {
    if (!emu->ti.on_68030 || g_emu != emu) return false;
    if (emu->ti.rom_overlay && addr < 8u) return true;
    return (addr & 0x80000000u) && (m68k_get_reg(NULL, M68K_REG_SR) & 0x2000u);
}
static uint32_t ti_mon_read(jes68k_emu_t *emu, uint32_t addr, unsigned bytes) {
    jes68k_ti68k_t *ti = &emu->ti;
    if (addr & 0x80000000u) ti->rom_overlay = false;
    const uint32_t v = jes68k_ti68k_mon_read16(ti, addr);
    if (bytes == 1u) return (addr & 1u) ? v & 0xFFu : v >> 8;
    return bytes == 2u ? v : (v << 16) | jes68k_ti68k_mon_read16(ti, addr + 2u);
}

/* Calculator: a port write acknowledged an interrupt or put the processor to sleep. That counts from the next instruction. */
static void ti_irq_changed(jes68k_emu_t *emu) {
    emu->ti.irq_changed = false;
    if (g_emu != emu) return;
    m68k_set_irq(jes68k_ti68k_active_ipl(&emu->ti));
    m68k_end_timeslice();
}
static uint32_t ti_cycles_now(void) { return g_emu->ti.cpu_ahead + (uint32_t)m68k_cycles_run(); }

/* Musashi Interrupt Acknowledge & RESET Callbacks */
int jes68k_cpu_int_ack(int int_level) {
    if (g_emu) {
        g_emu->irqs_taken++;
        if (g_emu->mode == JES68K_EMU_MODE_GENESIS && g_emu->gen.rom_loaded) {
            jes68k_genesis_int_ack(&g_emu->gen, int_level);
            m68k_set_irq(jes68k_genesis_active_ipl(&g_emu->gen));
        } else if (g_emu->mode == JES68K_EMU_MODE_TI68K && g_emu->ti.rom_loaded) {
            if (!g_emu->ti.on_68030) jes68k_ti68k_int_ack(&g_emu->ti, int_level); /* the monitor does it there */
            m68k_set_irq(jes68k_ti68k_active_ipl(&g_emu->ti));
        } else if (g_emu->mode == JES68K_EMU_MODE_MVME147 && g_emu->mvme.active) {
            return jes68k_mvme147_int_ack(g_emu, int_level);
        }
    }
    return M68K_INT_ACK_AUTOVECTOR;
}

void jes68k_cpu_reset_instr(void) {
    if (!g_emu) return;
    if (g_emu->mode == JES68K_EMU_MODE_AMIGA && g_emu->amiga.rom_loaded) {
        jes68k_amiga_cpu_reset_instr(g_emu);
        jes68k_emu_update_irqs(g_emu);
        return;
    }
    for (uint32_t i = 0u; i < JES68K_NPICS; i++) g_emu->pic[i].enable = 0u;
    g_emu->tty_irq_en = false;
    jes68k_emu_update_irqs(g_emu);
}

/* ----------------------------------------------------------------------------
 * Unified 32-Bit Word Peripheral Read/Write Decode (100% NetBSD/virt68k spec)
 * ---------------------------------------------------------------------------- */
static uint32_t soc_mmio_read32(jes68k_emu_t *emu, uint32_t addr) {
    uint32_t page = addr & 0xFFFFF000u;
    uint32_t off  = addr & 0x00000FFCu;

    /* 4 KB Stage-1 Boot ROM @ 0xFF00_4000 (when bootrom_mapped; otherwise PIC #5 for NetBSD!) */
    if (page == JES68K_ADDR_BOOTROM_BASE && emu->bootrom_mapped) {
        return emu->bootrom[(addr >> 2) & 0x3FFu];
    }
    /* 6 Goldfish PICs @ 0xFF00_0000..0xFF00_5FFF (IPL 1..6, exact sys/dev/goldfish/gfpic.c) */
    if (addr >= 0xFF000000u && addr < 0xFF006000u) {
        uint32_t pidx = (addr - 0xFF000000u) >> 12;
        uint32_t pend = emu->pic[pidx].raw_irq & emu->pic[pidx].enable;
        switch (off) {
            case 0x00u: return popcount32(pend); /* GFPIC_STATUS */
            case 0x04u: return pend;             /* GFPIC_PENDING */
            default:    return 0u;
        }
    }
    /* 2 Goldfish RTCs @ 0xFF00_6000 (Hardclock Timer) & 0xFF00_7000 (TODR) */
    if (addr >= 0xFF006000u && addr < 0xFF008000u) {
        int ridx = (addr >= 0xFF007000u) ? 1 : 0;
        jes68k_gfrtc_t *r = &emu->rtc[ridx];
        switch (off) {
            case 0x00u: { /* TIME_LOW (latches TIME_HIGH) */
                uint64_t now = rtc_now_ns(emu, ridx);
                r->time_high_latch = (uint32_t)(now >> 32);
                return (uint32_t)(now & 0xFFFFFFFFu);
            }
            case 0x04u: return r->time_high_latch;
            case 0x08u: return (uint32_t)(r->alarm_ns & 0xFFFFFFFFu);
            case 0x0Cu: return (uint32_t)(r->alarm_ns >> 32);
            case 0x10u: return r->irq_enabled ? 1u : 0u;
            case 0x18u: return r->alarm_armed ? 1u : 0u;
            default:    return 0u;
        }
    }
    /* Goldfish TTY v1 @ 0xFF00_8000 */
    if (page == JES68K_ADDR_GFTTY_BASE) {
        switch (off) {
            case 0x04u: return emu->tty_rx_cnt;
            case 0x10u: return emu->tty_data_ptr;
            case 0x14u: return emu->tty_data_len;
            case 0x18u: return emu->tty_data_ptr_hi;
            case 0x20u: return 1u; /* VERSION = 1 (Physical DMA) */
            default:    return 0u;
        }
    }
    /* JES-68K / BI_VIRT_CTRL_BASE @ 0xFF00_9000 */
    if (page == JES68K_ADDR_CTRL_BASE) {
        if (off == 0x00u) {
            return 0x4A160100u |
                   (emu->rom_overlay ? 0x04u : 0x00u) |
                   (emu->sys_halted  ? 0x02u : 0x00u) | 0x01u;
        }
        if (off == 0x04u) return 0x0000003Fu;
        return 0u;
    }
    if (page == JES68K_ADDR_JDEV_BASE) return jes68k_jdev_read(emu, off);
    /* 128 VirtIO-MMIO Slots @ 0xFF01_0000..0xFF01_FFFF (step 0x200; empty slots 3..127 return OASIS magic+v2, dev_id=0) */
    if (addr >= 0xFF010000u && addr < 0xFF020000u) {
        uint32_t slot = (addr - 0xFF010000u) >> 9;
        uint32_t voff = addr & 0x1FFu;
        if (slot == 0u) return jes68k_virtio_blk_read(emu, voff);
        if (slot == 1u) return jes68k_virtio_net_read(emu, 0, voff);
        if (slot == 2u) return jes68k_virtio_net_read(emu, 1, voff);
        if (voff == 0x00u) return 0x76697274u; /* "virt" LE on BE bus -> silent empty-slot probe in Linux & NetBSD! */
        if (voff == 0x04u) return 0x02000000u; /* Version 2 LE */
        return 0u; /* Empty VirtIO slot: DEVICE_ID == 0 */
    }

    /* Multi-Mode Peripherals (mirrors rtl/jes68k_mac_ti_genesis_modes.v) */
    if (emu->mode == JES68K_EMU_MODE_MAC_II || emu->mode == JES68K_EMU_MODE_GENESIS) {
        if (addr == 0x40800000u) return 0x9779D2C4u; /* Mac II ROM ID probe */
        if ((addr & 0xFFFF0000u) == 0x50000000u) {
            emu->modes.mac_rom_overlay = false;
            return (uint32_t)emu->modes.mac_via1_orb;
        }
        if ((addr & 0xFFFF0000u) == 0x50010000u) return (uint32_t)emu->modes.mac_scsi_cmd;
        if (emu->modes.crossover_unlocked || emu->mode == JES68K_EMU_MODE_GENESIS) {
            if (addr == 0x500F4200u) return (uint32_t)emu->modes.ym2612_addr;
            if (addr == 0x500F4204u) return (uint32_t)emu->modes.ym2612_data;
            if (addr == 0x500F4208u) return (uint32_t)emu->modes.vdp_scroll_a_x;
        }
    } else if (emu->mode == JES68K_EMU_MODE_TI68K && (addr & 0x00FFFF00u) == 0x00600000u) {
        switch (addr & 0xFFu) {
            case 0x0Eu: return (uint32_t)emu->modes.ti_link_ctrl;
            case 0x10u: return (uint32_t)emu->modes.ti_lcd_dma_base;
            case 0x17u: return (uint32_t)emu->modes.ti_timer_val;
            case 0x18u: return (uint32_t)emu->modes.ti_key_col_mask;
            case 0x1Bu: return (uint32_t)emu->modes.ti_key_row_state;
            default:    return 0u;
        }
    }

    emu->bus_errors++;
    return 0xFFFFFFFFu;
}

static void soc_mmio_write32(jes68k_emu_t *emu, uint32_t addr, uint32_t val) {
    uint32_t page = addr & 0xFFFFF000u;
    uint32_t off  = addr & 0x00000FFCu;

    /* 6 Goldfish PICs @ 0xFF00_0000..0xFF00_5FFF */
    if (addr >= 0xFF000000u && addr < 0xFF006000u) {
        uint32_t pidx = (addr - 0xFF000000u) >> 12;
        switch (off) {
            case 0x08u: emu->pic[pidx].enable = 0u; break;        /* GFPIC_DISABLE_ALL */
            case 0x0Cu: emu->pic[pidx].enable &= ~val; break;     /* GFPIC_DISABLE */
            case 0x10u: emu->pic[pidx].enable |= val; break;      /* GFPIC_ENABLE */
            default: break;
        }
        jes68k_emu_update_irqs(emu);
        return;
    }
    /* 2 Goldfish RTCs @ 0xFF00_6000 & 0xFF00_7000 (Alarm Timer + TODR) */
    if (addr >= 0xFF006000u && addr < 0xFF008000u) {
        int ridx = (addr >= 0xFF007000u) ? 1 : 0;
        jes68k_gfrtc_t *r = &emu->rtc[ridx];
        switch (off) {
            case 0x04u: r->time_write_high = val; break;
            case 0x00u: {
                uint64_t target = ((uint64_t)r->time_write_high << 32) | (uint64_t)val;
                r->time_offset_ns = target - emu->rtc_ns;
                break;
            }
            case 0x0Cu: r->alarm_high_latch = val; break;
            case 0x08u:
                r->alarm_ns    = ((uint64_t)r->alarm_high_latch << 32) | (uint64_t)val;
                r->alarm_armed = true;
                rtc_check_alarms(emu);
                break;
            case 0x10u:
                r->irq_enabled = (val & 1u) != 0u;
                jes68k_emu_update_irqs(emu);
                break;
            case 0x14u:
                r->alarm_armed = false;
                break;
            case 0x1Cu:
                r->irq_pending = false;
                jes68k_emu_update_irqs(emu);
                break;
            default: break;
        }
        return;
    }
    if (page == JES68K_ADDR_GFTTY_BASE) {
        switch (off) {
            case 0x00u: /* PUT_CHAR */
                tty_emit_tx_byte(emu, (uint8_t)(val & 0xFFu));
                break;
            case 0x08u: /* CMD */
                switch (val & 0x07u) {
                    case 0u: emu->tty_irq_en = false; jes68k_emu_update_irqs(emu); break;
                    case 1u: emu->tty_irq_en = true;  jes68k_emu_update_irqs(emu); break;
                    case 2u: /* CMD_WRITE_BUFFER (SDRAM -> HDMI VT100 + Serial) */
                        for (uint32_t i = 0u; i < emu->tty_data_len; i++) {
                            uint32_t p = emu->tty_data_ptr + i;
                            if (p < JES68K_EMU_RAM_SIZE) {
                                tty_emit_tx_byte(emu, emu->ram[p]);
                            }
                        }
                        break;
                    case 3u: { /* CMD_READ_BUFFER (RX FIFO -> SDRAM) */
                        uint32_t n = emu->tty_data_len;
                        if (n > emu->tty_rx_cnt) n = emu->tty_rx_cnt;
                        for (uint32_t i = 0u; i < n; i++) {
                            uint8_t b = emu->tty_rx_fifo[emu->tty_rx_head];
                            emu->tty_rx_head = (emu->tty_rx_head + 1u) % JES68K_TTY_FIFO_SIZE;
                            emu->tty_rx_cnt--;
                            uint32_t p = emu->tty_data_ptr + i;
                            if (p < JES68K_EMU_RAM_SIZE) emu->ram[p] = b;
                        }
                        jes68k_emu_update_irqs(emu);
                        break;
                    }
                    default: break;
                }
                break;
            case 0x10u: emu->tty_data_ptr    = val; break;
            case 0x14u: emu->tty_data_len    = val; break;
            case 0x18u: emu->tty_data_ptr_hi = val; break;
            default: break;
        }
        return;
    }
    if (page == JES68K_ADDR_CTRL_BASE) {
        if (off == 0x00u) {
            switch (val & 0x07u) {
                case 1u: emu->rom_overlay = false; break; /* CTRL_CLEAR_OVERLAY */
                case 2u: emu->rom_overlay = true;  break; /* CTRL_RESET */
                case 3u: emu->sys_halted  = true;  break; /* CTRL_HALT */
                default: break;
            }
        } else if (off == 0x04u) {
            /* QEMU/NetBSD virtctrl CMD register: 1=RESET, 2=HALT, 3=PANIC */
            if (val == 2u || val == 3u) emu->sys_halted = true;
            else if (val == 1u) jes68k_emu_reset(emu);
        }
        return;
    }
    if (addr >= 0xFF010000u && addr < 0xFF020000u) {
        uint32_t slot = (addr - 0xFF010000u) >> 9;
        uint32_t voff = addr & 0x1FFu;
        if (slot == 0u) jes68k_virtio_blk_write(emu, voff, val);
        else if (slot == 1u) jes68k_virtio_net_write(emu, 0, voff, val);
        else if (slot == 2u) jes68k_virtio_net_write(emu, 1, voff, val);
        return;
    }

    /* Multi-Mode Peripherals */
    if (emu->mode == JES68K_EMU_MODE_MAC_II || emu->mode == JES68K_EMU_MODE_GENESIS) {
        if (addr == 0x500F41FCu && val == 0x4A455368u) {
            emu->modes.crossover_unlocked = true;
            return;
        }
        if ((addr & 0xFFFF0000u) == 0x50000000u) {
            emu->modes.mac_rom_overlay = false;
            emu->modes.mac_via1_orb = (uint8_t)(val & 0xFFu);
            return;
        }
        if ((addr & 0xFFFF0000u) == 0x50010000u) {
            emu->modes.mac_scsi_cmd = (uint8_t)(val & 0xFFu);
            return;
        }
        if (emu->modes.crossover_unlocked || emu->mode == JES68K_EMU_MODE_GENESIS) {
            if (addr == 0x500F4200u) { emu->modes.ym2612_addr = (uint8_t)val; return; }
            if (addr == 0x500F4204u) { emu->modes.ym2612_data = (uint8_t)val; emu->modes.ym2612_writes++; return; }
            if (addr == 0x500F4208u) { emu->modes.vdp_scroll_a_x = (uint16_t)val; return; }
        }
    } else if (emu->mode == JES68K_EMU_MODE_TI68K && (addr & 0x00FFFF00u) == 0x00600000u) {
        switch (addr & 0xFFu) {
            case 0x0Eu:
                emu->modes.ti_link_ctrl = (uint8_t)val;
                emu->modes.ti_pwm_audio = (((val & 1u) ^ ((val >> 1) & 1u)) != 0u);
                return;
            case 0x10u: emu->modes.ti_lcd_dma_base = (uint16_t)val; return;
            case 0x17u: emu->modes.ti_timer_val    = (uint8_t)val;  return;
            case 0x18u: emu->modes.ti_key_col_mask = (uint16_t)(val & 0x3FFu); return;
            default: return;
        }
    }

    emu->bus_errors++;
}

/* ----------------------------------------------------------------------------
 * Big-Endian 8/16/32-Bit Bus Accessors
 * ---------------------------------------------------------------------------- */
uint8_t jes68k_bus_read8(jes68k_emu_t *emu, uint32_t addr) {
    emu->bus_reads++;
    if (emu->mode == JES68K_EMU_MODE_GENESIS && emu->gen.rom_loaded) {
        return jes68k_genesis_read8(&emu->gen, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        return jes68k_mac_read8(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_TI68K && emu->ti.rom_loaded) {
        if (ti_at_monitor(emu, addr)) return (uint8_t)ti_mon_read(emu, addr, 1u);
        return jes68k_ti68k_read8(&emu->ti, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        return jes68k_sun3x_read8(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        return jes68k_amiga_read8(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        return jes68k_mvme147_read8(emu, addr);
    }
    if (emu->rom_overlay && addr < 8u) {
        uint32_t w = emu->bootrom[addr >> 2];
        return (uint8_t)(w >> ((3u - (addr & 3u)) * 8u));
    }
    if (addr < JES68K_EMU_RAM_SIZE) {
        return emu->ram[addr];
    }
    uint32_t w = soc_mmio_read32(emu, addr & ~3u);
    return (uint8_t)(w >> ((3u - (addr & 3u)) * 8u));
}

uint16_t jes68k_bus_read16(jes68k_emu_t *emu, uint32_t addr) {
    emu->bus_reads++;
    if (emu->mode == JES68K_EMU_MODE_GENESIS && emu->gen.rom_loaded) {
        return jes68k_genesis_read16(&emu->gen, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        return jes68k_mac_read16(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_TI68K && emu->ti.rom_loaded) {
        if (ti_at_monitor(emu, addr)) return (uint16_t)ti_mon_read(emu, addr, 2u);
        return jes68k_ti68k_read16(&emu->ti, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        return jes68k_sun3x_read16(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        return jes68k_amiga_read16(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        return jes68k_mvme147_read16(emu, addr);
    }
    if (emu->rom_overlay && addr < 8u) {
        uint32_t w = emu->bootrom[addr >> 2];
        return (uint16_t)((addr & 2u) ? (w & 0xFFFFu) : (w >> 16));
    }
    if (addr + 1u < JES68K_EMU_RAM_SIZE) {
        return (uint16_t)(((uint16_t)emu->ram[addr] << 8) | (uint16_t)emu->ram[addr + 1u]);
    }
    if (emu->bootrom_mapped && (addr & 0xFFFFF000u) == JES68K_ADDR_BOOTROM_BASE) {
        uint32_t w = emu->bootrom[(addr >> 2) & 0x3FFu];
        return (uint16_t)((addr & 2u) ? (w & 0xFFFFu) : (w >> 16));
    }
    uint32_t w = soc_mmio_read32(emu, addr & ~3u);
    return (uint16_t)((addr & 2u) ? (w & 0xFFFFu) : (w >> 16));
}

uint32_t jes68k_bus_read32(jes68k_emu_t *emu, uint32_t addr) {
    emu->bus_reads++;
    if (emu->mode == JES68K_EMU_MODE_GENESIS && emu->gen.rom_loaded) {
        return jes68k_genesis_read32(&emu->gen, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        return jes68k_mac_read32(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_TI68K && emu->ti.rom_loaded) {
        if (ti_at_monitor(emu, addr)) return ti_mon_read(emu, addr, 4u);
        return jes68k_ti68k_read32(&emu->ti, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        return jes68k_sun3x_read32(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        return jes68k_amiga_read32(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        return jes68k_mvme147_read32(emu, addr);
    }
    if (emu->rom_overlay && addr < 8u) {
        return emu->bootrom[addr >> 2];
    }
    if (addr + 3u < JES68K_EMU_RAM_SIZE) {
        return ((uint32_t)emu->ram[addr] << 24) |
               ((uint32_t)emu->ram[addr + 1u] << 16) |
               ((uint32_t)emu->ram[addr + 2u] << 8) |
               (uint32_t)emu->ram[addr + 3u];
    }
    if ((addr & 3u) != 0u) {
        return ((uint32_t)jes68k_bus_read16(emu, addr) << 16) | (uint32_t)jes68k_bus_read16(emu, addr + 2u);
    }
    return soc_mmio_read32(emu, addr);
}

void jes68k_bus_write8(jes68k_emu_t *emu, uint32_t addr, uint8_t val) {
    emu->bus_writes++;
    if (emu->mode == JES68K_EMU_MODE_GENESIS && emu->gen.rom_loaded) {
        jes68k_genesis_write8(&emu->gen, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        jes68k_mac_write8(emu, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_TI68K && emu->ti.rom_loaded) {
        if (ti_at_monitor(emu, addr)) jes68k_ti68k_mon_write8(&emu->ti, addr, val);
        else jes68k_ti68k_write8(&emu->ti, addr, val);
        if (emu->ti.irq_changed) ti_irq_changed(emu);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        jes68k_sun3x_write8(emu, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        jes68k_amiga_write8(emu, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        jes68k_mvme147_write8(emu, addr, val);
        return;
    }
    if (addr < JES68K_EMU_RAM_SIZE) {
        emu->ram[addr] = val;
        return;
    }
    /* Byte write to MMIO (e.g., TI-68k or Mac VIA1 byte register) */
    soc_mmio_write32(emu, addr, (uint32_t)val);
}

void jes68k_bus_write16(jes68k_emu_t *emu, uint32_t addr, uint16_t val) {
    emu->bus_writes++;
    if (emu->mode == JES68K_EMU_MODE_GENESIS && emu->gen.rom_loaded) {
        jes68k_genesis_write16(&emu->gen, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        jes68k_mac_write16(emu, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_TI68K && emu->ti.rom_loaded) {
        if (ti_at_monitor(emu, addr)) {
            for (uint32_t i = 0u; i < 2u; i++) jes68k_ti68k_mon_write8(&emu->ti, addr + i, (uint8_t)(val >> (8u * (2u - 1u - i))));
            if (emu->ti.irq_changed) ti_irq_changed(emu);
            return;
        }
        jes68k_ti68k_write16(&emu->ti, addr, val);
        if (emu->ti.irq_changed) ti_irq_changed(emu);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        jes68k_sun3x_write16(emu, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        jes68k_amiga_write16(emu, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        jes68k_mvme147_write16(emu, addr, val);
        return;
    }
    if (addr + 1u < JES68K_EMU_RAM_SIZE) {
        emu->ram[addr]      = (uint8_t)(val >> 8);
        emu->ram[addr + 1u] = (uint8_t)(val & 0xFFu);
        return;
    }
    soc_mmio_write32(emu, addr, (uint32_t)val);
}

void jes68k_bus_write32(jes68k_emu_t *emu, uint32_t addr, uint32_t val) {
    emu->bus_writes++;
    if (emu->mode == JES68K_EMU_MODE_GENESIS && emu->gen.rom_loaded) {
        jes68k_genesis_write32(&emu->gen, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        jes68k_mac_write32(emu, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_TI68K && emu->ti.rom_loaded) {
        if (ti_at_monitor(emu, addr)) {
            for (uint32_t i = 0u; i < 4u; i++) jes68k_ti68k_mon_write8(&emu->ti, addr + i, (uint8_t)(val >> (8u * (4u - 1u - i))));
            if (emu->ti.irq_changed) ti_irq_changed(emu);
            return;
        }
        jes68k_ti68k_write32(&emu->ti, addr, val);
        if (emu->ti.irq_changed) ti_irq_changed(emu);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        jes68k_sun3x_write32(emu, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        jes68k_amiga_write32(emu, addr, val);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        jes68k_mvme147_write32(emu, addr, val);
        return;
    }
    if (addr + 3u < JES68K_EMU_RAM_SIZE) {
        emu->ram[addr]      = (uint8_t)(val >> 24);
        emu->ram[addr + 1u] = (uint8_t)((val >> 16) & 0xFFu);
        emu->ram[addr + 2u] = (uint8_t)((val >> 8) & 0xFFu);
        emu->ram[addr + 3u] = (uint8_t)(val & 0xFFu);
        return;
    }
    if ((addr & 0xFFFFF000u) == JES68K_ADDR_JDEV_BASE) {
        if ((addr & 3u) == 0u) jes68k_jdev_write(emu, addr, val);
        return;
    }
    soc_mmio_write32(emu, addr, val);
}

/* Musashi Memory Interface Trampolines */
unsigned int m68k_read_memory_8(unsigned int address)  { return g_emu ? jes68k_bus_read8(g_emu, address)  : 0u; }
unsigned int m68k_read_memory_16(unsigned int address) { return g_emu ? jes68k_bus_read16(g_emu, address) : 0u; }
unsigned int m68k_read_memory_32(unsigned int address) { return g_emu ? jes68k_bus_read32(g_emu, address) : 0u; }
void m68k_write_memory_8(unsigned int address, unsigned int value)  { if (g_emu) jes68k_bus_write8(g_emu, address, (uint8_t)value); }
void m68k_write_memory_16(unsigned int address, unsigned int value) { if (g_emu) jes68k_bus_write16(g_emu, address, (uint16_t)value); }
void m68k_write_memory_32(unsigned int address, unsigned int value) { if (g_emu) jes68k_bus_write32(g_emu, address, (uint32_t)value); }

/* Side-effect-free disassembler reads (never touch MMIO or increment bus_errors) */
static uint8_t disasm_peek8(const jes68k_emu_t *emu, uint32_t addr) {
    if (!emu || !emu->ram) return 0u;
    if (emu->mode == JES68K_EMU_MODE_GENESIS && emu->gen.rom_loaded) {
        return jes68k_genesis_peek8(&emu->gen, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        return jes68k_mac_peek8(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_TI68K && emu->ti.rom_loaded) {
        return jes68k_ti68k_peek8(&emu->ti, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        return jes68k_sun3x_peek8(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        return jes68k_amiga_peek8(emu, addr);
    }
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        return jes68k_mvme147_peek8(emu, addr);
    }
    if (emu->bootrom_mapped && (addr & 0xFFFFF000u) == JES68K_ADDR_BOOTROM_BASE) {
        uint32_t w = emu->bootrom[(addr >> 2) & 0x3FFu];
        return (uint8_t)(w >> ((3u - (addr & 3u)) * 8u));
    }
    if (addr < JES68K_EMU_RAM_SIZE) return emu->ram[addr];
    return 0u;
}
unsigned int m68k_read_disassembler_8(unsigned int address)  { return disasm_peek8(g_emu, address); }
unsigned int m68k_read_disassembler_16(unsigned int address) {
    return ((unsigned int)disasm_peek8(g_emu, address) << 8) | disasm_peek8(g_emu, address + 1u);
}
unsigned int m68k_read_disassembler_32(unsigned int address) {
    return ((unsigned int)m68k_read_disassembler_16(address) << 16) | m68k_read_disassembler_16(address + 2u);
}

/* ----------------------------------------------------------------------------
 * Lifecycle, Media Loaders, Execution & Debug Helpers
 * ---------------------------------------------------------------------------- */
bool jes68k_emu_init(jes68k_emu_t *emu) {
    memset(emu, 0, sizeof(*emu));
    emu->ram = (uint8_t *)calloc(1u, JES68K_EMU_RAM_SIZE);
    if (!emu->ram) return false;

    load_exact_stage1_bootrom(emu->bootrom);
    emu->nic_patch_cable = false;
    jes68k_net_init(&emu->net_gw);
    emu->stage2_monitor_enabled = true;
    jes68k_genesis_init(&emu->gen);
    jes68k_mac_init(&emu->mac);
    jes68k_ti68k_init(&emu->ti);
    jes68k_sun3x_init(&emu->sun3x);
    jes68k_amiga_init(&emu->amiga);
    jes68k_mvme147_init(&emu->mvme);
    const jes68k_bt_sink_t bt_sink = {
        .on_tty_bytes     = emu_bt_on_tty,
        .on_hid_key       = emu_bt_on_hid_key,
        .on_mouse_event   = emu_bt_on_mouse,
        .on_gamepad_state = emu_bt_on_gamepad,
        .on_led_update    = NULL,
        .ctx              = emu,
    };
    jes68k_bt_init(&emu->bt, &bt_sink);
    jes68k_emu_attach_default_demo_disk(emu);

    g_emu = emu;
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68030);
    m68k_set_int_ack_callback(jes68k_cpu_int_ack);
    m68k_set_reset_instr_callback(jes68k_cpu_reset_instr);
    jes68k_emu_reset(emu);
    return true;
}

void jes68k_emu_destroy(jes68k_emu_t *emu) {
    if (!emu) return;
    jes68k_genesis_destroy(&emu->gen);
    jes68k_mac_destroy(&emu->mac);
    jes68k_ti68k_destroy(&emu->ti);
    jes68k_sun3x_destroy(&emu->sun3x);
    jes68k_amiga_destroy(&emu->amiga);
    jes68k_mvme147_destroy(&emu->mvme);
    jes68k_virtio_blk_free_disk(&emu->blk);
    if (emu->ram) {
        free(emu->ram);
        emu->ram = NULL;
    }
    if (g_emu == emu) g_emu = NULL;
}

void jes68k_emu_reset(jes68k_emu_t *emu) {
    g_emu = emu;
    emu->mode           = JES68K_EMU_MODE_VIRT68K;
    emu->rom_overlay    = true;
    emu->bootrom_mapped = true;
    emu->sys_halted     = false;
    memset(emu->pic, 0, sizeof(emu->pic));
    memset(emu->rtc, 0, sizeof(emu->rtc));
    emu->rtc_ns = 0ull;
    emu->cpu_mult = 1u;
    emu->rtc[1].time_offset_ns = jes68k_start_date(1797850000ull, false) * 1000000000ull; /* fixed: 2026-12-21 */

    emu->tty_irq_en = false;
    emu->tty_bare_lf = false;
    emu->tty_rx_head = emu->tty_rx_tail = emu->tty_rx_cnt = 0u;
    emu->tty_tx_head = emu->tty_tx_tail = emu->tty_tx_cnt = 0u;

    jes68k_vt100_reset(&emu->vt);
    jes68k_virtio_blk_reset(&emu->blk);
    const uint8_t mac0[6] = { 0x02, 0x4A, 0x45, 0x53, 0x68, 0x01 };
    const uint8_t mac1[6] = { 0x02, 0x4A, 0x45, 0x53, 0x68, 0x02 };
    jes68k_virtio_net_reset(&emu->net[0], mac0);
    jes68k_virtio_net_reset(&emu->net[1], mac1);
    jes68k_jdev_reset(emu);
    jes68k_net_reset(&emu->net_gw);

    memset(&emu->modes, 0, sizeof(emu->modes));
    emu->modes.mac_rom_overlay  = true;
    emu->modes.mac_via1_orb     = 0xFFu;
    emu->modes.ti_lcd_dma_base  = 0x0980u;
    emu->modes.ti_key_col_mask  = 0x3FFu;
    emu->modes.ti_key_row_state = 0xFFu;

    emu->bus_reads = emu->bus_writes = 0ull;
    emu->bus_errors = emu->irqs_taken = 0u;
    emu->total_cycles = 0ull;
    emu->led_mask = 0x0Bu; /* PWR=1, 68K=1, Z80=0, LAN=1 */

    if (emu->stage2_monitor_enabled) {
        jes68k_emu_stage_monitor(emu);
    }

    m68k_set_cpu_type(M68K_CPU_TYPE_68030);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
}

void jes68k_emu_set_mode(jes68k_emu_t *emu, jes68k_emu_mode_t mode) {
    emu->mode = mode;
    if (mode != JES68K_EMU_MODE_SUN3X)   emu->sun3x.active = false;
    if (mode != JES68K_EMU_MODE_MVME147) emu->mvme.active  = false;
    emu->led_mask = 0x01u; /* PWR always on */
    if (mode == JES68K_EMU_MODE_VIRT68K) emu->led_mask |= 0x02u | 0x08u; /* 68K + LAN */
    if (mode == JES68K_EMU_MODE_MAC_II)  emu->led_mask |= 0x02u;         /* 68K */
    if (mode == JES68K_EMU_MODE_GENESIS) emu->led_mask |= 0x02u | 0x04u; /* 68K + Z80 */
    if (mode == JES68K_EMU_MODE_TI68K)   emu->led_mask |= 0x02u;         /* 68K */
    if (mode == JES68K_EMU_MODE_SUN3X)   emu->led_mask |= 0x02u | 0x08u; /* 68K + LAN */
    if (mode == JES68K_EMU_MODE_AMIGA)   emu->led_mask |= 0x02u;         /* 68K */
    if (mode == JES68K_EMU_MODE_MVME147) emu->led_mask |= 0x02u | 0x08u; /* 68K + LAN */
}

void jes68k_emu_stage_monitor(jes68k_emu_t *emu) {
    /* Stage default bootinfo TLV at 0x0000_0800 for inspection by monitor/kernels */
    jes68k_boot_params_t bp = {
        .sdram_base = JES68K_SDRAM_BASE,
        .sdram_size = JES68K_SDRAM_SIZE,
        .fpu_type   = FPU_68882,
        .cmdline    = "root=ld0a console=tty0",
    };
    (void)jes68k_build_virt68k_bootinfo(emu->ram + 0x00000800u, 1024u, &bp);

    /* Stage native MC68030 Interactive Hardware Monitor ("JES1" @ 0x0000_1000) */
    (void)jes68k_build_stage2_monitor(emu->ram + 0x00001000u, 0x7000u);
}

bool jes68k_emu_load_raw_ram(jes68k_emu_t *emu, uint32_t addr, const uint8_t *data, size_t len) {
    if (!emu || !emu->ram || !data || addr + len > JES68K_EMU_RAM_SIZE) return false;
    memcpy(emu->ram + addr, data, len);
    return true;
}

static uint16_t be16_at(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static uint32_t be32_at(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/*
 * Load a standard ELF32 Big-Endian EM_68K kernel (e.g. NetBSD/virt68k GENERIC)
 * + optional inst-ramdisk.fs into 128 MB SDRAM, writing NetBSD/virt68k bootinfo
 * IMMEDIATELY at (max_end + 1) & ~1 (matching QEMU hw/m68k/virt.c & locore.s!).
 */
bool jes68k_emu_load_netbsd_with_ramdisk(jes68k_emu_t *emu,
                                        const uint8_t *elf, size_t len,
                                        const uint8_t *ramdisk, size_t rd_len,
                                        const char *cmdline) {
    if (!emu || !elf || len < 52u) return false;
    if (elf[0] != 0x7Fu || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F') return false;
    if (elf[4] != 1u || elf[5] != 2u) return false;        /* ELF32 Big-Endian */
    if (be16_at(elf + 18) != 4u) return false;             /* EM_68K = 4 */

    uint32_t entry   = be32_at(elf + 24);
    uint32_t phoff   = be32_at(elf + 28);
    uint16_t phentsz = be16_at(elf + 42);
    uint16_t phnum   = be16_at(elf + 44);
    if (phoff + (uint32_t)phentsz * phnum > len) return false;

    memset(emu->ram, 0, JES68K_EMU_RAM_SIZE);
    jes68k_jdev_reset(emu);
    uint32_t max_end = 0x00010000u;

    for (uint16_t i = 0u; i < phnum; i++) {
        const uint8_t *ph = elf + phoff + (uint32_t)i * phentsz;
        uint32_t p_type   = be32_at(ph + 0);
        if (p_type != 1u) continue; /* PT_LOAD */
        uint32_t p_offset = be32_at(ph + 4);
        uint32_t p_paddr  = be32_at(ph + 12);
        uint32_t p_filesz = be32_at(ph + 16);
        uint32_t p_memsz  = be32_at(ph + 20);
        if (p_offset + p_filesz > len) return false;
        if (p_paddr + p_memsz > JES68K_EMU_RAM_SIZE) return false;
        memcpy(emu->ram + p_paddr, elf + p_offset, p_filesz);
        if (p_memsz > p_filesz) {
            memset(emu->ram + p_paddr + p_filesz, 0, p_memsz - p_filesz);
        }
        if (p_paddr + p_memsz > max_end) max_end = p_paddr + p_memsz;
    }

    /* Optional ramdisk (NetBSD inst-ramdisk.fs or Linux initrd.cpio.gz) aligned at top of 128 MB RAM */
    uint32_t rd_addr = 0u;
    uint32_t rd_alloc_sz = 0u;
    if (ramdisk && rd_len > 0u && rd_len < (JES68K_EMU_RAM_SIZE / 2u)) {
        rd_addr = (JES68K_EMU_RAM_SIZE - (uint32_t)rd_len) & ~0x1FFFu; /* 8 KB aligned */
        rd_alloc_sz = (uint32_t)rd_len;
        memcpy(emu->ram + rd_addr, ramdisk, rd_len);
    }

    /* Write NetBSD/virt68k bootinfo IMMEDIATELY at (max_end + 1) & ~1 (matches locore.s _end!) */
    uint32_t bi_addr = (max_end + 1u) & ~1u;
    jes68k_boot_params_t bp = {
        .sdram_base   = JES68K_SDRAM_BASE,
        .sdram_size   = JES68K_SDRAM_SIZE,
        .fpu_type     = FPU_68882,
        .cmdline      = (cmdline && cmdline[0]) ? cmdline : "root=md0a console=tty0",
        .ramdisk_addr = rd_addr,
        .ramdisk_size = rd_alloc_sz,
    };
    if (bi_addr + 512u <= JES68K_EMU_RAM_SIZE) {
        (void)jes68k_build_virt68k_bootinfo(emu->ram + bi_addr, 512u, &bp);
    }

    emu->stage2_monitor_enabled = false;
    jes68k_emu_reset(emu);
    emu->bootrom_mapped = false; /* Expose PIC #5 at 0xFF00_4000 for NetBSD! */
    emu->rom_overlay    = false;
    if (entry < JES68K_EMU_RAM_SIZE) {
        m68k_set_reg(M68K_REG_SP, 0x07FFFFF0u);
        m68k_set_reg(M68K_REG_PC, entry);
        m68k_set_reg(M68K_REG_A0, bi_addr);
    }
    return true;
}

bool jes68k_emu_load_elf32_m68k(jes68k_emu_t *emu, const uint8_t *elf, size_t len, const char *cmdline) {
    return jes68k_emu_load_netbsd_with_ramdisk(emu, elf, len, NULL, 0u, cmdline);
}

bool jes68k_emu_load_win311(jes68k_emu_t *emu, const uint8_t *elf, size_t len, uint64_t unix_ns) {
    if (!jes68k_emu_load_elf32_m68k(emu, elf, len, NULL)) return false;
    emu->rtc[0].time_offset_ns = unix_ns;
    return true;
}

bool jes68k_emu_attach_sparse_disk(jes68k_emu_t *emu, uint64_t sectors) {
    if (!emu || sectors == 0ull) return false;
    return jes68k_virtio_blk_alloc_sparse(&emu->blk, sectors);
}

bool jes68k_emu_disk_write_bytes(jes68k_emu_t *emu, uint64_t byte_off, const uint8_t *data, size_t len) {
    if (!emu || !data || len == 0u) return false;
    return jes68k_virtio_blk_write_bytes(&emu->blk, byte_off, data, (uint32_t)len);
}

bool jes68k_emu_attach_disk(jes68k_emu_t *emu, const uint8_t *data, size_t len) {
    if (!emu || !data || len < 512u) return false;
    uint64_t secs = (uint64_t)((len + 511u) / 512u);
    if (!jes68k_virtio_blk_alloc_sparse(&emu->blk, secs)) return false;
    return jes68k_virtio_blk_write_bytes(&emu->blk, 0ull, data, (uint32_t)len);
}

void jes68k_emu_attach_default_demo_disk(jes68k_emu_t *emu) {
    /* 512 MB (1,048,576 sectors) sparse virtual microSD — ample room for NetBSD sysinst partitioning,
     * using only 64 KB of host/WASM RAM until written! */
    const uint64_t secs = 512ull * 1024ull * 2ull; /* 512 MB */
    if (!jes68k_virtio_blk_alloc_sparse(&emu->blk, secs)) return;

    uint8_t hdr[1024];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "JES68K-SDHC-512M", 16u);
    hdr[510] = 0x55u;
    hdr[511] = 0xAAu;
    memcpy(hdr + 512u, "JES-68K Rev 0.1 Virtual 512MB microSD (VirtIO-blk ld0 @ 0xFF010000)\n", 68u);
    (void)jes68k_virtio_blk_write_bytes(&emu->blk, 0ull, hdr, sizeof(hdr));
}

bool jes68k_emu_boot_genesis_rom(jes68k_emu_t *emu, const uint8_t *rom, size_t len) {
    if (!emu || !jes68k_genesis_load_rom(&emu->gen, rom, len)) return false;
    g_emu = emu;
    emu->sys_halted = false;
    emu->cpu_idle   = false;
    emu->bus_errors = 0u;
    emu->irqs_taken = 0u;
    emu->total_cycles = 0ull;
    jes68k_emu_set_mode(emu, JES68K_EMU_MODE_GENESIS);
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
    return true;
}

bool jes68k_emu_boot_genesis_demo(jes68k_emu_t *emu) {
    if (!emu || !jes68k_genesis_load_demo_rom(&emu->gen)) return false;
    g_emu = emu;
    emu->sys_halted = false;
    emu->cpu_idle   = false;
    emu->bus_errors = 0u;
    emu->irqs_taken = 0u;
    emu->total_cycles = 0ull;
    jes68k_emu_set_mode(emu, JES68K_EMU_MODE_GENESIS);
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
    return true;
}

bool jes68k_emu_boot_mac_rom(jes68k_emu_t *emu, const uint8_t *rom, size_t len, const char *label) {
    if (!emu || !jes68k_mac_load_rom(&emu->mac, rom, len, label)) return false;
    g_emu = emu;
    memset(emu->ram, 0, JES68K_EMU_RAM_SIZE);
    emu->sys_halted = false;
    emu->cpu_idle   = false;
    emu->bus_errors = 0u;
    emu->irqs_taken = 0u;
    emu->total_cycles = 0ull;
    emu->modes.mac_rom_overlay = true;
    jes68k_emu_set_mode(emu, JES68K_EMU_MODE_MAC_II);
    m68k_set_cpu_type(M68K_CPU_TYPE_68030);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
    return true;
}

bool jes68k_emu_boot_mac_selftest(jes68k_emu_t *emu) {
    if (!emu || !jes68k_mac_load_selftest_rom(&emu->mac)) return false;
    g_emu = emu;
    memset(emu->ram, 0, JES68K_EMU_RAM_SIZE);
    emu->sys_halted = false;
    emu->cpu_idle   = false;
    emu->bus_errors = 0u;
    emu->irqs_taken = 0u;
    emu->total_cycles = 0ull;
    emu->modes.mac_rom_overlay = true;
    jes68k_emu_set_mode(emu, JES68K_EMU_MODE_MAC_II);
    m68k_set_cpu_type(M68K_CPU_TYPE_68030);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
    return true;
}

bool jes68k_emu_boot_ti68k_builtin(jes68k_emu_t *emu) {
    if (!emu || !jes68k_ti68k_load_builtin_os(&emu->ti)) return false;
    g_emu = emu;
    emu->sys_halted   = false;
    emu->cpu_idle     = false;
    emu->bus_errors   = 0u;
    emu->irqs_taken   = 0u;
    emu->total_cycles = 0ull;
    jes68k_emu_set_mode(emu, JES68K_EMU_MODE_TI68K);
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
    return true;
}

bool jes68k_emu_boot_ti68k_rom(jes68k_emu_t *emu, const uint8_t *rom, size_t len, const char *filename) {
    if (!emu || !jes68k_ti68k_load_rom(&emu->ti, rom, len, filename)) return false;
    g_emu = emu;
    emu->sys_halted   = false;
    emu->cpu_idle     = false;
    emu->bus_errors   = 0u;
    emu->irqs_taken   = 0u;
    emu->total_cycles = 0ull;
    jes68k_emu_set_mode(emu, JES68K_EMU_MODE_TI68K);
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
    return true;
}

bool jes68k_emu_ti68k_use_68030(jes68k_emu_t *emu) {
    if (!emu || emu->mode != JES68K_EMU_MODE_TI68K || !emu->ti.rom_loaded) return false;
    emu->ti.on_68030 = true;
    jes68k_ti68k_reset(&emu->ti);
    /* The board keeps the coprocessors silent for a calculator, so that line F exceptions come as on a 68000. This type
     * of the processor model does the same; otherwise it behaves as the 68030 for everything the monitor needs. */
    m68k_set_cpu_type(M68K_CPU_TYPE_68020);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
    return true;
}

bool jes68k_emu_boot_amiga_rom(jes68k_emu_t *emu, const uint8_t *rom, size_t len,
                              const uint8_t *ext_rom, size_t ext_len, const char *label) {
    if (!emu || !jes68k_amiga_load_rom(&emu->amiga, rom, len, label)) return false;
    if (!jes68k_amiga_load_ext_rom(&emu->amiga, ext_rom, ext_len)) return false;
    g_emu = emu;
    emu->sys_halted   = false;
    emu->cpu_idle     = false;
    emu->bus_errors   = 0u;
    emu->irqs_taken   = 0u;
    emu->total_cycles = 0ull;
    jes68k_amiga_reset(emu);
    jes68k_emu_set_mode(emu, JES68K_EMU_MODE_AMIGA);
    m68k_set_cpu_type(M68K_CPU_TYPE_68030);
    m68k_set_irq(M68K_IRQ_NONE);
    m68k_pulse_reset();
    return true;
}

uint32_t jes68k_emu_drain_audio_f32(jes68k_emu_t *emu, float *out_l, float *out_r, uint32_t max_frames) {
    if (!emu || !out_l || !out_r || max_frames == 0u) return 0u;
    if (emu->mode == JES68K_EMU_MODE_GENESIS && emu->gen.rom_loaded) {
        return jes68k_genesis_drain_audio_f32(&emu->gen, out_l, out_r, max_frames);
    }
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        return jes68k_mac_drain_audio_f32(&emu->mac, out_l, out_r, max_frames);
    }
    if (emu->mode == JES68K_EMU_MODE_TI68K && emu->ti.rom_loaded) {
        return jes68k_ti68k_drain_audio_f32(&emu->ti, out_l, out_r, max_frames);
    }
    if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        return jes68k_amiga_drain_audio_f32(&emu->amiga, out_l, out_r, max_frames);
    }
    return 0u;
}

void jes68k_emu_tty_push_rx(jes68k_emu_t *emu, uint8_t byte) {
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        jes68k_sun3x_tty_push_rx(emu, byte);
        return;
    }
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        jes68k_mvme147_tty_push_rx(emu, byte);
        return;
    }
    if (emu->tty_rx_cnt >= JES68K_TTY_FIFO_SIZE) return;
    emu->tty_rx_fifo[emu->tty_rx_tail] = byte;
    emu->tty_rx_tail = (emu->tty_rx_tail + 1u) % JES68K_TTY_FIFO_SIZE;
    emu->tty_rx_cnt++;
    jes68k_emu_update_irqs(emu);
}

void jes68k_emu_tty_push_str(jes68k_emu_t *emu, const char *s) {
    if (!s) return;
    while (*s) jes68k_emu_tty_push_rx(emu, (uint8_t)*s++);
}

size_t jes68k_emu_tty_drain_tx(jes68k_emu_t *emu, uint8_t *out, size_t max_len) {
    size_t n = 0u;
    while (n < max_len && emu->tty_tx_cnt > 0u) {
        out[n++] = emu->tty_tx_log[emu->tty_tx_head];
        emu->tty_tx_head = (emu->tty_tx_head + 1u) % sizeof(emu->tty_tx_log);
        emu->tty_tx_cnt--;
    }
    return n;
}

uint32_t jes68k_emu_step_cycles(jes68k_emu_t *emu, uint32_t cycles) {
    if (!emu || emu->sys_halted) return 0u;
    g_emu = emu;
    uint32_t done = 0u;
    bool saw_active = false;
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        while (done < cycles && !emu->sys_halted) {
            uint32_t chunk = cycles - done;
            if (chunk > 8192u) chunk = 8192u;
            jes68k_emu_update_irqs(emu);
            int ran = m68k_execute((int)chunk);
            if (ran <= 0) {
                emu->total_cycles += (uint64_t)chunk;
                jes68k_sun3x_tick_cycles(emu, chunk);
                done += chunk;
                continue;
            }
            saw_active = true;
            emu->total_cycles += (uint64_t)ran;
            jes68k_sun3x_tick_cycles(emu, (uint32_t)ran);
            done += (uint32_t)ran;
        }
        emu->cpu_idle = !saw_active;
        emu->led_mask = 0x01u | (emu->sys_halted ? 0u : 0x02u) | 0x08u;
        return done;
    }
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        while (done < cycles && !emu->sys_halted) {
            uint32_t chunk = cycles - done;
            if (chunk > 8192u) chunk = 8192u;
            jes68k_mvme147_tick_cycles(emu, 0u);
            jes68k_emu_update_irqs(emu);
            emu->mvme.chunk_budget = chunk;
            int ran = m68k_execute((int)chunk);
            emu->mvme.chunk_budget = 0u;
            if (ran <= 0) {
                emu->total_cycles += (uint64_t)chunk;
                jes68k_mvme147_tick_cycles(emu, chunk);
                done += chunk;
                continue;
            }
            saw_active = true;
            emu->total_cycles += (uint64_t)ran;
            jes68k_mvme147_tick_cycles(emu, (uint32_t)ran);
            done += (uint32_t)ran;
        }
        emu->cpu_idle = !saw_active;
        emu->led_mask = 0x01u | (emu->sys_halted ? 0u : 0x02u) | 0x08u;
        return done;
    }

    /* Slice into <= 8192-cycle chunks (~327 us) so NetBSD 100 Hz RTC hardclock alarms fire on time! */
    const uint64_t ns_per_cycle = (emu->cpu_mult == 2u) ? 20ull : 40ull;
    while (done < cycles && !emu->sys_halted) {
        uint32_t chunk = cycles - done;
        if (chunk > 8192u) chunk = 8192u;
        rtc_check_alarms(emu);
        jes68k_emu_update_irqs(emu);
        int ran = m68k_execute((int)chunk);
        if (ran < 0) ran = 0;
        /* If CPU is in STOP waiting for hardclock/TTY IRQ, advance RTC cleanly so timer fires! */
        if (ran == 0) {
            emu->rtc_ns += (uint64_t)chunk * ns_per_cycle;
            done += chunk;
            rtc_check_alarms(emu);
            continue;
        }
        saw_active = true;
        emu->total_cycles += (uint64_t)ran;
        emu->rtc_ns += (uint64_t)ran * ns_per_cycle;
        done += (uint32_t)ran;
    }
    emu->cpu_idle = !saw_active;
    rtc_check_alarms(emu);
    return done;
}

void jes68k_emu_step_frame(jes68k_emu_t *emu) {
    g_emu = emu;

    /* Mode 2: Playable Sega Genesis / Mega Drive (MC68000 @ 7.67 MHz + Z80 @ 3.58 MHz, 262 NTSC scanlines) */
    if (emu->mode == JES68K_EMU_MODE_GENESIS && emu->gen.rom_loaded) {
        jes68k_genesis_t *g = &emu->gen;
        g->pad_th_cnt[0] = g->pad_th_cnt[1] = 0u;
        g->vdp.vint_pending = false;
        g->vdp.hint_counter = (int16_t)g->vdp.reg[10];
        const double samples_per_sub = ((double)JES68K_AUDIO_RATE / ((double)JES68K_EMU_FPS * (double)JES68K_GEN_SCANLINES)) / 3.0;
        const double us_per_sub      = (1000000.0 / ((double)JES68K_EMU_FPS * (double)JES68K_GEN_SCANLINES)) / 3.0;
        static const uint16_t k_sub_m68k[3] = { 163u, 163u, 162u }; /* 488 cycles/line */
        static const int      k_sub_z80[3]  = {  76,   76,   76  }; /* 228 cycles/line = 3.58 MHz */
        static const uint16_t k_sub_hcnt[3] = {  16u, 104u, 180u }; /* Active -> Mid -> HBlank (>=160) */

        for (uint16_t line = 0u; line < JES68K_GEN_SCANLINES; line++) {
            g->vdp.cur_line = line;
            if (line == 224u) {
                g->vdp.vint_pending = true;
                jes68k_emu_update_irqs(emu);
                /* Assert Z80 VBlank /INT for 1 full scanline (authentic Mega Drive timing!) */
                g->z80_irq_lines = 1u;
                jes68k_z80_set_irq(&g->z80, true);
            } else if (g->z80_irq_lines > 0u) {
                g->z80_irq_lines--;
                if (g->z80_irq_lines == 0u) jes68k_z80_set_irq(&g->z80, false);
            }

            /* 3 sub-scanline slices keep 68k, Z80, YM2612 timers & Ch6 PCM DAC sample-accurate! */
            for (int s = 0; s < 3; s++) {
                g->vdp.h_counter = k_sub_hcnt[s];
                int ran = m68k_execute((int)k_sub_m68k[s]);
                if (ran > 0) emu->total_cycles += (uint64_t)ran;
                jes68k_genesis_step_z80(g, k_sub_z80[s]);
                jes68k_ym2612_tick_us(&g->ym, us_per_sub);
                g->audio_phase += samples_per_sub;
                uint32_t nsamp = (uint32_t)g->audio_phase;
                if (nsamp > 0u) {
                    g->audio_phase -= (double)nsamp;
                    jes68k_genesis_tick_audio(g, nsamp);
                }
            }

            if (line < 224u) {
                jes68k_genesis_render_scanline(g, line, emu->vt.fb_rgba);
                g->vdp.hint_counter--;
                if (g->vdp.hint_counter < 0) {
                    g->vdp.hint_counter = (int16_t)g->vdp.reg[10];
                    g->vdp.hint_pending = true;
                    jes68k_emu_update_irqs(emu);
                }
            }
        }
        jes68k_genesis_fill_overscan(g, emu->vt.fb_rgba);
        g->vdp.frame_cnt++;
        emu->cpu_idle = false;
        emu->led_mask = 0x03u | ((g->z80_reset_n && !g->z80_busreq) ? 0x04u : 0x00u) | emu_bt_led_bit(emu);
        return;
    }

    /* Mode 1: Classic Macintosh IIci / System 7 (MC68030 @ 25 MHz, VIA1/RBV/ADB/NCR5380) */
    if (emu->mode == JES68K_EMU_MODE_MAC_II && emu->mac.rom_loaded) {
        uint32_t budget = JES68K_EMU_CPU_HZ / JES68K_EMU_FPS;
        uint32_t done = 0u, heard = 0u;
        while (done < budget && !emu->sys_halted) {
            uint32_t chunk = budget - done;
            if (chunk > 8192u) chunk = 8192u;
            /* The sound keeps up with the CPU, which has to refill the chip's buffers in time */
            const uint32_t due = (uint32_t)((uint64_t)(JES68K_AUDIO_RATE / JES68K_EMU_FPS) * done / budget);
            jes68k_mac_tick_audio(&emu->mac, due - heard);
            heard = due;
            jes68k_emu_update_irqs(emu);
            emu->mac.chunk_start_cycles = emu->total_cycles;
            emu->mac.chunk_budget       = chunk;
            int ran = m68k_execute((int)chunk);
            emu->mac.chunk_budget       = 0u;
            if (ran <= 0) {
                emu->total_cycles += (uint64_t)chunk;
                jes68k_mac_tick_cycles(&emu->mac, chunk);
                done += chunk;
                continue;
            }
            emu->total_cycles += (uint64_t)ran;
            jes68k_mac_tick_cycles(&emu->mac, (uint32_t)ran);
            done += (uint32_t)ran;
        }
        jes68k_mac_vbl_tick(&emu->mac);
        jes68k_emu_update_irqs(emu);
        jes68k_mac_render_fb(emu, emu->vt.fb_rgba);
        jes68k_mac_tick_audio(&emu->mac, JES68K_AUDIO_RATE / JES68K_EMU_FPS - heard);
        emu->cpu_idle = false;
        emu->led_mask = 0x03u | emu_bt_led_bit(emu); /* PWR + 68K + BT */
        return;
    }

    /* Mode 3: TI-89 / TI-92 Plus / Voyage 200 (MC68000 at 12 MHz, timers in steps of 1/16384 s) */
    if (emu->mode == JES68K_EMU_MODE_TI68K && emu->ti.rom_loaded) {
        jes68k_ti68k_t *ti = &emu->ti;
        ti->cycles_now = ti_cycles_now;
        ti->frame_frac += JES68K_TI_TICK_HZ;
        uint32_t ticks = ti->frame_frac / JES68K_EMU_FPS;
        ti->frame_frac %= JES68K_EMU_FPS;
        while (ticks--) {
            ti->tick_frac += JES68K_TI_CPU_HZ;
            const uint32_t len = ti->tick_frac / JES68K_TI_TICK_HZ; /* processor cycles until the next tick */
            ti->tick_frac %= JES68K_TI_TICK_HZ;
            jes68k_emu_update_irqs(emu);
            while (ti->cpu_ahead < len && !jes68k_ti68k_cpu_sleeps(ti)) { /* ends early when a port write changes the interrupts */
                const int ran = m68k_execute((int)(len - ti->cpu_ahead));
                if (ran <= 0) break;
                emu->total_cycles += (uint64_t)ran;
                ti->cpu_ahead += (uint32_t)ran;
                jes68k_emu_update_irqs(emu);
            }
            ti->cpu_ahead = ti->cpu_ahead > len ? ti->cpu_ahead - len : 0u;
            jes68k_ti68k_sound_next_tick(ti, len);
            jes68k_ti68k_tick(ti);
        }
        jes68k_ti68k_render_fb(ti, emu->vt.fb_rgba);
        emu->cpu_idle = false;
        emu->led_mask = 0x03u | emu_bt_led_bit(emu); /* PWR + 68K + BT */
        return;
    }

    /* Mode 4: Sun-3/80 ("Hydra", sun3x) MC68030 + MC68882 + IOMMU + ESP100 + LANCE */
    if (emu->mode == JES68K_EMU_MODE_SUN3X && emu->sun3x.active) {
        uint32_t budget = JES68K_EMU_CPU_HZ / JES68K_EMU_FPS;
        uint32_t done = 0u;
        bool saw_active = false;
        while (done < budget && !emu->sys_halted) {
            uint32_t chunk = budget - done;
            if (chunk > 8192u) chunk = 8192u;
            jes68k_emu_update_irqs(emu);
            int ran = m68k_execute((int)chunk);
            if (ran <= 0) {
                emu->total_cycles += (uint64_t)chunk;
                jes68k_sun3x_tick_cycles(emu, chunk);
                done += chunk;
                continue;
            }
            saw_active = true;
            emu->total_cycles += (uint64_t)ran;
            jes68k_sun3x_tick_cycles(emu, (uint32_t)ran);
            done += (uint32_t)ran;
        }
        emu->cpu_idle = !saw_active;
        emu->vt.frame_cnt++;
        if (emu->sun3x.show_bwtwo) {
            jes68k_sun3x_render_bwtwo(&emu->sun3x, emu->vt.fb_rgba);
        } else {
            bool cursor_on = ((emu->vt.frame_cnt / 22u) & 1u) == 0u;
            jes68k_vt100_render_rgba(&emu->vt, cursor_on);
        }
        emu->led_mask = 0x01u | (emu->sys_halted ? 0u : 0x02u) | 0x08u | emu_bt_led_bit(emu); /* PWR + 68K + LAN + BT */
        return;
    }

    /* Mode 5: Commodore Amiga 3000 (MC68030 + ECS Agnus/Denise/Paula + Dual CIA + Ramsey) */
    if (emu->mode == JES68K_EMU_MODE_AMIGA && emu->amiga.rom_loaded) {
        jes68k_amiga_step_frame(emu);
        emu->led_mask = (emu->led_mask & ~0x10u) | emu_bt_led_bit(emu);
        return;
    }

    /* Mode 6: Motorola MVME147 (OpenBSD/mvme68k 5.5) */
    if (emu->mode == JES68K_EMU_MODE_MVME147 && emu->mvme.active) {
        if (!emu->sys_halted) {
            jes68k_emu_step_cycles(emu, JES68K_MVME147_CPU_HZ / JES68K_EMU_FPS);
        }
        emu->vt.frame_cnt++;
        bool cursor_on = ((emu->vt.frame_cnt / 22u) & 1u) == 0u;
        jes68k_vt100_render_rgba(&emu->vt, cursor_on);
        emu->led_mask = 0x01u | (emu->sys_halted ? 0u : 0x02u) | 0x08u | emu_bt_led_bit(emu); /* PWR + 68K + LAN + BT */
        return;
    }

    /* Default Mode 0/3: NetBSD/virt68k / Stage-2 Monitor / TI-68k (25 MHz / 60 Hz) */
    if (!emu->sys_halted) {
        jes68k_emu_step_cycles(emu, JES68K_EMU_CPU_HZ / JES68K_EMU_FPS * ((emu->cpu_mult == 2u) ? 2u : 1u));
    } else {
        emu->rtc_ns += 16666667ull;
    }
    emu->vt.frame_cnt++;
    jes68k_jdev_frame(emu);
    if (!jes68k_jdev_render(emu, emu->vt.fb_rgba)) {
        bool cursor_on = ((emu->vt.frame_cnt / 22u) & 1u) == 0u; /* ~1.4 Hz blink matching RTL */
        jes68k_vt100_render_rgba(&emu->vt, cursor_on);
    }

    /* Update live front-panel LEDs (bit0=PWR, bit1=68K, bit2=Z80, bit3=LAN, bit4=BT) */
    uint32_t leds = 0x01u | emu_bt_led_bit(emu);
    if (!emu->sys_halted) leds |= 0x02u;
    if (emu->mode == JES68K_EMU_MODE_GENESIS) leds |= 0x04u;
    if (emu->net[0].link_up || emu->net[1].link_up) leds |= 0x08u;
    emu->led_mask = leds;
}

uint32_t jes68k_emu_disasm(jes68k_emu_t *emu, uint32_t pc, char *out, size_t out_cap) {
    if (!emu || !out || out_cap == 0u) return 0u;
    g_emu = emu;
    char tmp[128];
    unsigned int sz = m68k_disassemble(tmp, pc, M68K_CPU_TYPE_68030);
    size_t n = strlen(tmp);
    if (n >= out_cap) n = out_cap - 1u;
    memcpy(out, tmp, n);
    out[n] = '\0';
    return (uint32_t)sz;
}
