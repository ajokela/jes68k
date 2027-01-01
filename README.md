# Model JES-68K (`jes68k`) — 32-Bit Motorola MC68030 Workstation & Classic 68K Console

**Status:** Rev 0.1 6-Layer KiCad 10 PCB, ECP5-85F RTL, RP2350B + RM2 Bluetooth 5.2 Firmware & Live WebAssembly Console (December 2026)  
**Showcase:** [jes.quest/jes68k](https://jes.quest/jes68k/) · **Live Emulator:** [jes68k.jes.quest](https://jes68k.jes.quest/)  
**8-Bit Sibling:** [Joki Entertainment System (Model JES-01)](https://github.com/ajokela/joki-entertainment-systems) (`W65C02S` + `Z84C00`)

---

## Project Vision

Just as **Model JES-01** united two rival 8-bit eras (`W65C02S` NES + `Z84C00` Sega Master System / CP/M 2.2) into one compact console with a native 9-bit flagship mode, **Model JES-68K (`jes68k`)** is its 32-bit Motorola 68K big sibling: pairing a physical socketed **`MC68030RC`** (32-bit CPU + hardware MMU) and optional **`MC68881RC`/`MC68882RC`** 32-bit FPU with a **Lattice ECP5 `LFE5U-85F`** FPGA, **128 MB 32-bit SDRAM**, **Dual 100 Mbit RMII Ethernet**, **Cisco RJ45 RS-232 console**, and seamless built-in **Bluetooth 5.2 (Raspberry Pi RM2)** inside a 3D-printed **Frog Design "Snow White"** Mini Macintosh IIci enclosure.

One chassis boots true 32-bit UNIX workstations (**NetBSD 11**, **Linux 6.12 LTS**, **OpenBSD 5.5**, **SunOS 4.1.1**), **Classic Macintosh IIci / System 7**, **Commodore Amiga 3000 (ECS)**, **Sega Genesis / Mega Drive** (sharing JES-01's 9-bit `RGB333` 512-color palette depth + the matching `JES-DG64` 64-pin cart dock), and **TI-89 / TI-92 Plus / Voyage 200**, plus **Win311-030**, our own Windows 3.11 for the 68030.

**What runs where today:** all of these systems run in the browser emulator. The FPGA designs for the real board cover Linux, NetBSD, OpenBSD, Win311-030, Sega Genesis, the TI calculators and the Mac IIci so far, tested in simulation; SunOS and the Amiga still need their chipset logic there ([plan](docs/07-fpga-systems-plan.md)). On the board the real `MC68030` and `MC68882` run every system; the table names the CPU of the original machine. No board has been built yet.

| Target Mode | Core Architecture | Video | Audio | Media / I/O |
|---|---|---|---|---|
| **Classic Macintosh** | `68000` (Plus/SE) or `68020/030` (Mac II) | `512×342` 1-bit B&W or `640×480` 256-color | 22 kHz PWM / Apple Sound Chip (ASC) | microSD SCSI volumes, USB/BT keyboard & mouse, AppleTalk/TCP-IP via ESP32 |
| **Sega Genesis / Mega Drive** | `68000` @ 7.67 MHz + `Z80` @ 3.58 MHz | `320×224` 9-bit `RGB333` (512 colors) | Yamaha `YM2612` 6-Ch FM + `SN76489` PSG | microSD + optional `J_ACC` USB-C 64-pin Genesis cart dock (`JES-DG64`), 8BitDo M30 BT pad |
| **TI-89 / TI-92 Plus / Voyage 200** | `68000` @ 10–16 MHz (`128–256 KB` RAM, `1–4 MB` ROM/Flash) | `160×100` (TI-89) or `240×128` (TI-92/V200) 1-bit + 4/7-level grayscale | 1-bit PWM via virtual link port (`$60000E`) | microSD RAM/Flash persistence + virtual link port (`.89z`/`.92p`/`.9xz`), USB/BT QWERTY keyboard |
| **JES-68K Native Crossover** *(Idea)* | 68K (`System 7` / bare-metal) + `Z80` | Dual-plane hardware scrolling sprite VDP | Direct `YM2612` 6-Ch FM + PCM access | Alternate-universe 1989 Apple × Sega multimedia workstation |

---

## Documentation & Engineering Index

1. [`ARCHITECTURE.md`](ARCHITECTURE.md) — Complete system architecture reference covering the 6-layer mainboard, power distribution tree, MC68030/MC68882 bus bridge, ECP5-85F RTL, RP2350B + RM2 Bluetooth 5.2 controller, `JES-DG64` cart dock, and multi-OS software stack.
2. [`docs/01-prior-art-and-silicon-research.md`](docs/01-prior-art-and-silicon-research.md) — Modern zero-donor 68K Mac clones (`ITXPlus`, `DosFox`, `SE/30 Reloaded`, `UNIXintosh68K`), FPGA/MCU implementations (`Plus Too`, `NanoMac`, `Pico-Mac`, `Mac-IIpi`), historical 1980s–90s Mac clones (`Outbound`, `Unitron`, `Akkord`, `NuTek`, Atari ST / Amiga bridges), and PCBWay physical `MC68030` manufacturing findings.
3. [`docs/02-all-modern-architectures.md`](docs/02-all-modern-architectures.md) — Three 100% modern PCBWay turnkey SMD architecture options (Single-FPGA ECP5/Gowin, Zero-BGA Bare-Metal `RP2350B` / `ESP32-P4` / `i.MX RT1170`, and Bare-Metal ARM SoM carrier), the **TI-89 / TI-92 Plus / Voyage 200** 68K CAS target mode, and the native Mac + Genesis crossover concept.
4. [`docs/03-industrial-design-and-enclosure.md`](docs/03-industrial-design-and-enclosure.md) — Hartmut Esslinger / Frog Design **Snow White** reference links, exact 3D-printing geometry rules (`2 mm × 2 mm` ribs on `10 mm` pitch, face-down textured PEI, matte Platinum/Fog filaments, PCBWay SLA/MJF options), and Mini Mac IIci vs. Mini Compact Mac form factors.
5. [`docs/04-hardware-architecture-and-bom.md`](docs/04-hardware-architecture-and-bom.md) — Locked-in **Rev 0.1 6-layer PCB architecture** (physical `MC68030RC` + `MC68881RC`/`MC68882RC` FPU + `LFE5U-85F-8BG381I` + 128 MB SDRAM + `RP2350B` + `RM2` Bluetooth 5.2 + HDMI + 3.5 mm I2S audio + Dual 100 Mbit RMII Ethernet + RS-232 RJ45 console + Dual USB-A / Dual USB-C + microSD) and companion **`JES-DG64`** 64-pin Sega Genesis dock.
6. [`hardware/`](hardware/) — Programmatic KiCad 10 PCB generators ([`build_jes68k_pcb.py`](hardware/build_jes68k_pcb.py), [`build_genesis_dock_pcb.py`](hardware/cart_dock_genesis/build_genesis_dock_pcb.py)), PCBWay Gerber/render exporter ([`export_fab_and_renders.py`](hardware/export_fab_and_renders.py)), and automated IC/GPIO-parity/DRC/zero-via-in-pad audit ([`verify_all_ics.py`](hardware/verify_all_ics.py), **115/115 passing**).
7. [`enclosures/`](enclosures/) — Parametric OpenSCAD **Snow White** Mini Mac IIci ([`jes68k_console_case.scad`](enclosures/jes68k_console_case.scad)) and matching `JES-DG64` Sega Genesis Dock ([`jes_dg64_dock_case.scad`](enclosures/jes_dg64_dock_case.scad)) shells + [`build_enclosures.py`](enclosures/build_enclosures.py) STL/PNG pipeline.
8. [`rtl/`](rtl/) — Synthesizable Lattice ECP5-85F Verilog SoC ([`jes68k_ecp5_top.v`](rtl/jes68k_ecp5_top.v), 205/205 LPF pin parity) & Icarus Verilog testbenches for `MC68030` ↔ `NetBSD/virt68k` (128 MB SDRAM, `640×480` graphics screen, keyboard and mouse event queue, `vioif(4)` Dual 10/100 RMII/MDIO Ethernet, `ld(4)` microSD block DMA, HDMI `LVCMOS33D` + `PCM5102A` I2S audio), Classic Mac II/SE/30, JES-68K Crossover, and TI-89 / TI-92 Plus.
9. [`firmware/`](firmware/), [`boot/`](boot/) & [`tools/`](tools/) — Flashable Pico SDK + TinyUSB `RP2350B` firmware projects (`jes68k_sysctrl` & `jes_dg64_dock`), `NetBSD/virt68k` Big-Endian `bootinfo` & `MC68030` Day-1 bring-up ROM builder ([`boot/m68k_bootrom/`](boot/m68k_bootrom/)), host CLI ([`jes68k_cart_tool.py`](tools/jes68k_cart_tool.py)), microSD packager ([`jes68k_sd_builder.py`](tools/jes68k_sd_builder.py)), and unified [`Makefile`](Makefile) (`make test`, `make pcb`, `make fab`, `make enclosures`, `make bitstream`).
10. [`docs/05-bringup-and-production-guide.md`](docs/05-bringup-and-production-guide.md), [`JTAG.md`](JTAG.md), & [`PRE_ORDER_CHECKS.md`](PRE_ORDER_CHECKS.md) — PCBWay 6-layer/4-layer order specs, pre-order verification checklist, JTAG flying-lead guide, Snow White FDM 3D-printing settings, firmware/bitstream build commands, and 5-stage hardware bring-up checklist.
11. [`docs/07-fpga-systems-plan.md`](docs/07-fpga-systems-plan.md) — Which systems the board's FPGA design covers today, what is missing for the others, and in which order they are built

---

## Locked-In Rev 0.1 Decisions

- [x] **Silicon lane:** **Path 1** — Physical socketed **`MC68030RC` (PGA-128)** + optional/socketed **`MC68881RC` / `MC68882RC` FPU (PGA-68, auto-`~SENSE`)** + **Lattice ECP5 `LFE5U-85F-8BG381I`** (`caBGA-381`, drop-in compatible with `-8BG381C`/`-6BG381I`/`-6BG381C`) + **128 MB 32-bit SDRAM** + **`RP2350B`** System/USB Coprocessor + **Raspberry Pi RM2 Bluetooth 5.2** (`6-layer` PCBWay standard FR4, `150 × 128 mm`).
- [x] **NetBSD & Retro Targets:** **`NetBSD/virt68k`** (NetBSD 11 `M68030` Goldfish + VirtIO-MMIO over Dual 100 Mbit RMII LAN + microSD + HDMI) + **Linux 6.12 `m68k`** + **Classic Macintosh System 7.1–7.5.5 / Mac OS 8.1** (`256-color 640×480` + `NetBSD/mac68k`) + **Sega Genesis** (`JES-DG64` USB-C dock) + **TI-89 / TI-92 Plus / Voyage 200**.
- [x] **Enclosure form factor:** **Form Factor A** — Mini **Macintosh IIci** horizontal desktop (`150 × 128 mm` PCB, rear-edge HDMI / 3.5 mm audio / Dual 100 Mbit RJ45 / RS-232 RJ45 / Dual USB-A / Dual USB-C + front microSD & light-pipes).
- [x] **ROM policy:** Never commit copyrighted Apple Mac ROMs, commercial Sega ROMs, or TI AMS/TI-92 ROMs; load user-supplied ROM files (or official TI `.89u`/`.9xu`/`.v2u` upgrades via a clean-room boot stub, plus optional GPL **PedroM** open-source TI-68k OS) from microSD at runtime. Apple's IIci ROM and System 7.5.3, which the public emulator page starts, are not in this repository; that page is not affiliated with or approved by Apple.
