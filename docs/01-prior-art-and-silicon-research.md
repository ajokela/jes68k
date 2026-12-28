# 01 — Prior Art, Classic Mac Clones & Physical 68K Manufacturing Research

> **Research from before the board was designed.** The JES-68K that came out of it uses the real `MC68030RC` and `MC68882RC` for every
> system, Genesis and TI calculators included; its FPGA only plays the chips around them. FPGA copies of the 68000 mentioned here
> are other people's projects or rejected options. See [`07-fpga-systems-plan.md`](07-fpga-systems-plan.md).

This document summarizes what has already been built in the classic 68K Macintosh cloning world—both modern homebrew and 1980s–90s commercial history—plus practical PCBWay assembly findings for physical Motorola 68K silicon.

---

## 1. The Core Challenge of Cloning a Classic Macintosh

Unlike a generic Motorola 68000 single-board computer (running a monitor, BASIC, or FUZIX), booting **Mac OS System 6 or System 7** requires satisfying two hard architectural constraints:

1. **The Macintosh Toolbox ROM:** Apple embedded QuickDraw, Window Manager, Memory Manager, and drivers inside copyrighted 64 KB–1 MB ROMs (`128 KB` on Mac Plus, `256 KB` on SE/Mac II, `512 KB–1 MB` on later 68030/040 machines). Every authentic System 6/7 clone requires a user-supplied genuine Mac ROM image.
2. **Custom & Semi-Custom Support Silicon:**
   - **IWM (Integrated Woz Machine):** Custom floppy disk controller IC (long obsolete).
   - **VIA (MOS 6522):** System timers, interrupts, keyboard/ADB, and RTC interface.
   - **SCC (Zilog 8530):** Dual serial / AppleTalk / LocalTalk ports.
   - **SCSI (NCR 5380):** Hard disk interface (vital for System 7 HFS volumes; today commonly fed by SD-to-SCSI emulators like **BlueSCSI**).
   - **Video/RAM Interleaving (Compact Macs):** The 68000 alternates bus cycles with video scanout reading the 1-bit `512×342` framebuffer directly out of shared main RAM.
   - **System 7 RAM Floor:** Comfortably requires **2 MB–4 MB+ RAM** (a 4 MB Mac Plus runs up to **System 7.5.5**, though **System 7.0/7.1** is snappier on an 8 MHz 68000; **A/UX** and System 7 Virtual Memory require a working MMU such as the `68030` or `68020 + 68851`).

---

## 2. Modern Homebrew Physical 68K Clones

- **`DosFox` Mac Plus Clone & `OSHintosh`:** Demonstrated that a real physical Motorola 68000 Macintosh Plus can be built from scratch without donor Apple custom ICs by replacing the obsolete IWM with a PLD-based bypass (**`Shim-IWM` / `SCHWIM`**), replacing the custom Sony sound/reset IC with discrete components, and using community reverse-engineered PAL logic (Porchy, Hkz, Bolle). `OSHintosh` takes this further as a diskless 68000 Mac booting from a ROM disk.
- **`ITXPlus` (by `max1zzz`, building on `DosFox`):** A complete **Mini-ITX, 24-pin ATX** Macintosh Plus motherboard built with **zero harvested Apple chips**:
  - Socketed real **Motorola 68000** CPU + **4 MB soldered RAM** (boots System 3–6 and System 7.0–7.5.5).
  - PLD-based `SCHWIM` IWM replacement + DosFox discrete Sony sound replacement.
  - Onboard **RP2040 VGA scan converter** (GuruThree), PS/2 keyboard/mouse adapters (Tashtari), and an internal **50-pin SCSI header** (for BlueSCSI).
- **`SE Reloaded` & `SE/30 Reloaded` (Bolle / Kai Robinson):** 1:1 physical PCB reproductions of classic compact Mac logic boards to rescue battery-bombed machines. Run genuine 68000/68030 silicon, **System 7**, and **A/UX**, though they typically transplant Apple's custom ICs from donor boards.
- **`UNIXintosh68K`:** Physical **Motorola 68030 + 68882 FPU** paired with an **Artix-7 FPGA** and large RAM pool targeting 32-bit Unix (`A/UX`) and classic Mac compatibility.

---

## 3. Modern FPGA & Microcontroller Mac Clones (No Physical 68K)

- **Big Mess o' Wires `Plus Too` → MiSTer `MacPlus` / `NanoMac` (Tang Nano 20K):** Steve Chamberlin's pioneering open-source FPGA recreation of a Mac Plus (soft `TG68` / `FX68K` 68000 + synthesized VIA, SCC, IWM/SCSI, and video). Modern ports run **System 6 and System 7** over HDMI with USB peripherals and SD disk images.
- **`Pico-Mac` / `umac` (RP2040):** Matt Evans' compact software 68000 emulator running Mac 128K/512K (System 1–6) on a Raspberry Pi Pico with VGA/USB/SD.
- **`Mac-IIpi` & Adafruit Fruit Jam Ports (RP2350):** Takes advantage of the RP2350's larger SRAM, PSRAM, and HSTX/DVI output to emulate a **68030 Macintosh II** booting **256-color System 7.1 / 7.5.3** with sound.
- **Color Mac II in Pure FPGA RTL:** Much rarer and harder than Mac Plus due to NuBus, Color QuickDraw video cards, and 68020/030+MMU complexity (experimental efforts like `lbmactwo_MiSTer` exist, but there is no universally mature drop-in color Mac II FPGA core yet).

---

## 4. Historical Commercial 68K Clones (1985–1994)

Before Apple's official mid-1990s PowerPC clone licensing program (Power Computing, Motorola StarMax, UMAX), 68K clones lived in a legal minefield over the Macintosh ROM:

- **Outbound Laptop (1989) & Notebook (1991) (USA):** Real 68000/68030 Mac-compatible portables predating the PowerBook. Shipped with **empty ROM sockets** requiring owners to pull physical Apple ROMs from a donor Mac Plus/SE. Apple eventually signed a cross-licensing deal with Outbound in 1990.
- **Unitron Mac 512 (Brazil, ~1985–86):** Reverse-engineered 512K Mac clone created under Brazil's electronics market-reserve policy; blocked from mass production after U.S. trade-sanction pressure backed by Apple.
- **Akkord "Jonathan" (Taiwan, 1990):** Compact Mac Plus clone with empty donor-ROM sockets; terminated after Apple-triggered police raids in Taiwan.
- **NuTek One & Duet (USA, 1993):** Four-year clean-room ROM/OS rewrite to avoid Apple copyright—could **not** boot real System 7 (ran a Motif-based look-alike OS with spotty compatibility) and folded in 1994.
- **Atari ST (`Spectre GCR`) & Amiga (`Emplant` / `ShapeShifter`):** Clever non-standalone hardware/software bridges that used the host computer's **own physical 68000/68030/68040 CPU** plus donor Mac ROMs to run authentic System 6/7 natively—often outrunning Apple's own desktops.

---

## 5. PCBWay PCBA & Physical 68K Silicon Verdict

Before deciding to go **all-modern silicon**, we evaluated whether PCBWay could pick-and-place a physical `MC68030` or modern `68K` derivative:

| Part / Package | PCBWay SMT PnP? | Key Findings |
|---|---|---|
| **`MC68030FE` / `MC68EC030FE`** (`CQFP-132` / `PQFP-132`, `0.635 mm` pitch, `24.13 × 24.13 mm`) | **Technically yes** (via consigned parts) | Obsolete ~25+ years (not at DigiKey/Mouser/LCSC). Risk of remarked/pulled Shenzhen parts (`EC030` lacking MMU sold as full `030`), 30-year moisture popcorning under lead-free 255 °C reflow (needs pre-bake + leaded SnPb paste), and fragile bent 0.635 mm pins on pulls. |
| **`MC68030RC` / `MC68030RP`** (`PGA-128`, `13×13` grid, `2.54 mm` pitch) | **No** (through-hole) | Best choice *if* using vintage silicon: have PCBWay hand-solder (or leave DNP) a **128-pin PGA socket** on a 4-layer board, then insert a tested ceramic 25–50 MHz CPU yourself. |
| **`MC68SEC000`** (`TQFP-64`, 3.3 V static CMOS) | **Depleted / EOL** | Officially End-of-Life by NXP and depleted at DigiKey/Mouser. |
| **NXP ColdFire** (modern in-production 68K descendant) | Yes, **but incompatible** | Dropped legacy 68K instructions/addressing modes; cannot execute unmodified classic Mac ROMs natively. |

**Conclusion:** Since vintage silicon isn't a requirement for `jes68k`, **all-modern, in-stock turnkey PCBWay SMD silicon** eliminates obsolete-part sourcing risk, lowers BOM cost, and enables full color System 7 + Sega Genesis on one clean board.
