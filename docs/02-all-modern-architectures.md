# 02 — All-Modern Turnkey Architectures for Mac + Sega Genesis

With **all-modern, in-stock, 100% PCBWay pick-and-placeable silicon**, three clean architectures can unite **Classic Macintosh** and **Sega Genesis / Mega Drive** on a single compact motherboard.

---

## Why Macintosh + Sega Genesis Belong Together

| Platform | CPU(s) | Video | Audio |
|---|---|---|---|
| **Macintosh Plus / SE** | `68000` @ 7.83 MHz | `512×342` 1-bit B&W | 22 kHz PWM |
| **Macintosh II / SE/30** | `68020/030` @ 16–33 MHz | `640×480` 256-color | Apple Sound Chip (ASC) |
| **Sega Genesis / Mega Drive** | `68000` @ 7.67 MHz + `Z80` @ 3.58 MHz | `320×224` **9-bit `RGB333` (512 colors)** | **Yamaha `YM2612` 6-Ch FM** + `SN76489` PSG |

Both machines are anchored on the **Motorola 68000**, and the Sega Genesis even brings along a **Z80** (for FM/PCM sound + Sega Master System compatibility) and the **exact same 9-bit `RGB333` color space** used by JES-01.

---

## Architecture Comparison (100% Modern PCBWay Turnkey SMD)

### Option A: Single-FPGA Motherboard *(True Gate-Level Hardware)*
- **Core Silicon:** **Lattice ECP5 (`LFE5U-45F`)** or **Gowin `GW2A-18` / `GW5A-25`** + **32 MB SDRAM** + SPI Flash + HDMI TMDS + **`ESP32-WROOM-32E`** (Bluetooth keyboard, mouse, and 8BitDo M30 6-button controller + microSD) + USB-C Host (`J_ACC` for a companion **64-pin Genesis Cart Dock `JES-DG64`**).
- **Strengths:**
  - **Cycle-accurate gate-level silicon** for both platforms: mature open-source Verilog/VHDL cores already exist for **Sega Genesis** (`FX68K` + `T80` Z80 + `JT12` YM2612 + VDP) and **Macintosh Plus** (`Plus Too` / MiSTer `MacPlus` booting **System 6–7.5.5**).
  - Switching between *Sonic the Hedgehog 2* and *Macintosh System 7.1* is a ~200 ms bitstream reload from SPI flash.
  - **Free bonus 68K cores on the exact same PCB:** Commodore Amiga 500 (`Minimig`), Atari ST (`MiSTery`), Sharp X68000, SNK Neo Geo, and all of JES-01.
- **Tradeoffs:**
  - Fine-pitch BGA FPGA routing (4–6 layer PCB).
  - Macintosh side is **B&W (`512×342` Mac Plus/SE)** unless a color 68020/030 Mac II RTL core is written/ported later.

### Option B: Zero-BGA Bare-Metal MCU Motherboard *(Direct JES-01 DNA)*
- **Core Silicon:**
  - **Path B1 (`RP2350B`):** Exact QFN-80 `RP2350B` + `ESP32-WROOM-32E` + `HSTX HDMI` + `microSD` + `USB-C Host` stack already built for JES-01, upgraded to **16 MB QSPI PSRAM** (dual `APS6404L` or HyperRAM).
  - **Path B2 (`ESP32-P4` or NXP `i.MX RT1170`):** Higher-clock modern QFN/LQFP MCU (`400 MHz` dual RISC-V or `1 GHz` Cortex-M7) for effortless headroom on `YM2612` FM synthesis + 68030 color graphics without overclocking.
- **Strengths:**
  - **256-Color Macintosh II (`640×480`, System 7.1 / 7.5.5 / Mac OS 8.1)** with Apple Sound Chip HDMI audio, microSD SCSI drives, and **AppleTalk / TCP-IP bridged over the ESP32's Wi-Fi**.
  - **Full-speed 60 fps Sega Genesis** (`68000` + `Z80` + `YM2612` FM + `SN76489` + `JES-DG64` 64-pin USB-C cartridge dock).
  - **Zero BGAs**, 4-layer board, ~$30–$40 BOM, 100% DigiKey/LCSC in-stock, instant cold boot straight to the Happy Mac chime with zero Linux OS layer.
  - Maximum reuse of JES-01 KiCad footprints, USB-C Host cart bridge protocol, HSTX HDMI driver, and ESP32 Bluepad32/SPI IPC stack.
- **Tradeoffs:**
  - CPUs run in bare-metal C/C++ emulation rather than gate-level FPGA logic.

### Option C: Bare-Metal ARM SoM Carrier *(Quadra 840AV Speed & True Color)*
- **Core Silicon:** **Raspberry Pi CM4 / CM5 / Zero 2 W** mounted on a custom PCBWay carrier motherboard with retro I/O (HDMI, USB-C Host, optional real **ADB Mini-DIN-4** and **LocalTalk Mini-DIN-8**, 3.5 mm audio, power switch, optical LEDs).
- **Strengths:** Effortless **24-bit True Color `1024×768`**, 100+ MHz 68040+FPU+MMU speed in **System 7.5.5 / Mac OS 8.1** (plus PowerPC **Mac OS 9** via SheepShaver) and cycle-accurate Genesis/Sega CD/32X.
- **Tradeoffs:** Feels more like a carrier board around an off-the-shelf Linux/bare-metal module than a bespoke silicon computer.

---

## System Block Diagram (Option A vs. Option B)

```mermaid
flowchart LR
  subgraph OptionA["Option A: Gate-Level FPGA (Mac Plus B&W + Genesis)"]
    FPGA["Lattice ECP5 / Gowin GW2A\n(FX68K + T80 + YM2612 / MacPlus RTL)"]
    SDRAM["32 MB SDRAM"]
    HDMI_A["HDMI 1.4b Output"]
    ESP_A["ESP32-WROOM-32E\n(BT Kbd/Mouse/M30 + SD)"]
    DOCK_A["J_ACC USB-C\nJES-DG64 64-Pin Cart Dock"]
    FPGA <--> SDRAM
    FPGA --> HDMI_A
    ESP_A <--> FPGA
    DOCK_A <--> FPGA
  end

  subgraph OptionB["Option B: Zero-BGA Bare-Metal (Color Mac II + Genesis)"]
    MCU["RP2350B / ESP32-P4 / i.MX RT1170\n(Bare-Metal 68030 Mac II + Genesis Core)"]
    PSRAM["16 MB QSPI PSRAM / HyperRAM"]
    HDMI_B["HSTX / TMDS HDMI\n(640x480 256-Color + Audio)"]
    ESP_B["ESP32-WROOM-32E\n(BT Kbd/Mouse/M30 + Wi-Fi AppleTalk + SD)"]
    DOCK_B["J_ACC USB-C\nJES-DG64 64-Pin Cart Dock"]
    MCU <--> PSRAM
    MCU --> HDMI_B
    ESP_B <--> MCU
    DOCK_B <--> MCU
  end
```

---

## The Native "JES-16" Crossover Mode Concept

Borrowing directly from JES-01's unlocked **Dual-CPU 9-Bit Co-Op** magic knock (`$41FF`), `jes68k` can offer an unlocked **Apple × Sega Multimedia Mode**:
- Exposes the **Yamaha `YM2612` 6-channel FM synthesizer**, **`SN76489` PSG**, **`Z80` audio coprocessor**, and a **dual-plane hardware-scrolling sprite VDP** as memory-mapped registers accessible from either bare-metal 68K homebrew OR a **Macintosh System 7 Desk Accessory / application**.
- Imagine an alternate-universe 1989 Apple × Sega desktop machine where a System 7 music tracker sequences real 6-channel Genesis FM patches live, or a 68K arcade game drives hardware sprite planes at 60 fps alongside QuickDraw menus.

---

## Companion Peripheral: `JES-DG64` 64-Pin Sega Genesis Cart Dock

Following the exact modular `J_ACC` USB-C Host pattern from `JES-DN72` (72-pin NES) and `JES-DS50` (50-pin SMS):
- Dedicated **RP2350B** PIO bus reader + `SN74LVCH16T245` (`Ioff` battery-save safe) level shifters + `AP2171` 5 V current-limited rail + 64-pin (`2.54 mm` pitch) Genesis cartridge connector.
- Streams real Sega Genesis cartridges (and reads/writes SRAM/FRAM saves) over USB-C into the console or onto a desktop PC.
