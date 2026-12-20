# JES-16 (`jes68k`) — 16-Bit Macintosh + Sega Genesis Hybrid Concept

**Status:** Early Architecture & Industrial Design Seed (December 2026)  
**Sibling Project:** [Joki Entertainment System (Model JES-01)](../joki-entertainment-systems) (8-bit `W65C02S` + `Z84C00`)

---

## Project Vision

Just as **Model JES-01** united two rival 8-bit eras (`W65C02S` NES + `Z84C00` Sega Master System / CP/M 2.2) into one compact console with a native 9-bit flagship mode, **`jes68k` (Model JES-16)** explores the 1989 16-bit sequel: uniting **Classic Apple Macintosh** (`System 6` / `System 7.1–7.5.5` / `Mac OS 8.1`) and **Sega Genesis / Mega Drive** (`68000` + `Z80` + `YM2612` FM + 9-bit `RGB333` VDP) on **100% modern, PCBWay turnkey SMD silicon** inside a 3D-printed **Frog Design "Snow White"** retro enclosure.

Both machines share the **Motorola 68000** family—and remarkably, the Sega Genesis even shares the exact **9-bit `RGB333` (512-color)** palette depth popularized by JES-01.

| Target Mode | Core Architecture | Video | Audio | Media / I/O |
|---|---|---|---|---|
| **Classic Macintosh** | `68000` (Plus/SE) or `68020/030` (Mac II) | `512×342` 1-bit B&W or `640×480` 256-color | 22 kHz PWM / Apple Sound Chip (ASC) | microSD SCSI volumes, USB/BT keyboard & mouse, AppleTalk/TCP-IP via ESP32 |
| **Sega Genesis / Mega Drive** | `68000` @ 7.67 MHz + `Z80` @ 3.58 MHz | `320×224` 9-bit `RGB333` (512 colors) | Yamaha `YM2612` 6-Ch FM + `SN76489` PSG | microSD + optional `J_ACC` USB-C 64-pin Genesis cart dock (`JES-DG64`), 8BitDo M30 BT pad |
| **JES-16 Native Crossover** *(Idea)* | 68K (`System 7` / bare-metal) + `Z80` | Dual-plane hardware scrolling sprite VDP | Direct `YM2612` 6-Ch FM + PCM access | Alternate-universe 1989 Apple × Sega multimedia workstation |

---

## Documentation Index

1. [`docs/01-prior-art-and-silicon-research.md`](docs/01-prior-art-and-silicon-research.md) — Modern zero-donor 68K Mac clones (`ITXPlus`, `DosFox`, `SE/30 Reloaded`, `UNIXintosh68K`), FPGA/MCU implementations (`Plus Too`, `NanoMac`, `Pico-Mac`, `Mac-IIpi`), historical 1980s–90s Mac clones (`Outbound`, `Unitron`, `Akkord`, `NuTek`, Atari ST / Amiga bridges), and PCBWay physical `MC68030` manufacturing findings.
2. [`docs/02-all-modern-architectures.md`](docs/02-all-modern-architectures.md) — Three 100% modern PCBWay turnkey SMD architecture options (Single-FPGA ECP5/Gowin, Zero-BGA Bare-Metal `RP2350B` / `ESP32-P4` / `i.MX RT1170`, and Bare-Metal ARM SoM carrier) plus the native Mac + Genesis crossover concept.
3. [`docs/03-industrial-design-and-enclosure.md`](docs/03-industrial-design-and-enclosure.md) — Hartmut Esslinger / Frog Design **Snow White** reference links, exact 3D-printing geometry rules (`2 mm × 2 mm` ribs on `10 mm` pitch, face-down textured PEI, matte Platinum/Fog filaments, PCBWay SLA/MJF options), and Mini Mac IIci vs. Mini Compact Mac form factors.

---

## Open Decisions for Kickoff

- [ ] **Silicon lane:** Gate-level **FPGA** (ECP5 / Gowin — cycle-accurate Mac Plus B&W + Genesis + bonus Amiga/ST/Neo Geo) vs. **Zero-BGA Bare-Metal MCU** (`RP2350B` / `ESP32-P4` / `i.MX RT1170` — 256-color Mac II System 7.5.5 + 60 fps Genesis, direct JES-01 KiCad reuse) vs. **FPGA + RP2350B hybrid**.
- [ ] **Macintosh color target:** Crisp B&W `512×342` Mac Plus/SE vs. 256-color `640×480` Mac II / SE/30.
- [ ] **Enclosure form factor:** Mini **Macintosh IIci** horizontal desktop box + separate `JES-DG64` 64-pin Genesis cart dock vs. Mini **SE/30** upright cube with integrated 4–5" 4:3 IPS LCD.
- [ ] **ROM policy:** Never commit copyrighted Apple Mac ROMs or commercial Sega ROMs; load user-supplied ROM files from microSD at runtime (same clean legal boundary as JES-01).
