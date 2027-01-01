# Model JES-68K (`jes68k`) — System Architecture

> **Real 1988 Motorola 68030 + 68882 Silicon · Lattice ECP5-85F FPGA SoC · 128 MB 32-Bit SDRAM · Dual 100M Ethernet · RP2350B + Built-In Bluetooth 5.2 · 9 Classic & Modern 68K Worlds**

This document is the canonical end-to-end architectural reference for **Model JES-68K** (repository: `jes68k`), the 32-bit flagship sibling to the 8-bit **Model JES-01**. Every pin count, bus signal, clock frequency, memory address, register bit, IC part number, and verification pipeline documented here is derived directly from the live hardware generator, FPGA RTL, RP2350B firmware, C11/WebAssembly emulator, and full-board co-simulation sources in this repository.

---

## Table of Contents

1. [Design Philosophy & System Overview](#1-design-philosophy--system-overview)
2. [Hardware & 6-Layer Mainboard Architecture](#2-hardware--6-layer-mainboard-architecture)
3. [Power Distribution & Voltage-Domain Isolation](#3-power-distribution--voltage-domain-isolation)
4. [Lattice ECP5-85F FPGA SoC Architecture](#4-lattice-ecp5-85f-fpga-soc-architecture)
5. [Physical Memory Map, Interrupts & Control Registers](#5-physical-memory-map-interrupts--control-registers)
6. [RP2350B System Controller & First-Class Built-In Bluetooth 5.2](#6-rp2350b-system-controller--first-class-built-in-bluetooth-52)
7. [Companion Dock: JES-DG64 64-Pin Sega Genesis USB-C Reader](#7-companion-dock-jes-dg64-64-pin-sega-genesis-usb-c-reader)
8. [Multi-System Target Matrix (9 68K Worlds)](#8-multi-system-target-matrix-9-68k-worlds)
9. [Industrial Design & Mechanical Architecture](#9-industrial-design--mechanical-architecture)
10. [C11 / WebAssembly Emulator & Virtual Verification Stack](#10-c11--webassembly-emulator--virtual-verification-stack)
11. [Repository Map](#11-repository-map)

---

## 1. Design Philosophy & System Overview

Model JES-68K solves a classic retro-workstation engineering problem: **how to run genuine, unmodified 5 V Motorola 68030 (with real on-die PMMU) and optional 68881/68882 FPU silicon alongside modern open-source BSD/Linux kernels and classic 68K computers/consoles in a single compact desktop appliance.**

Its architecture is partitioned into **three cleanly isolated compute planes**:

1. **5 V Vintage Silicon Bay:** Socketed `MC68030RC` (PGA-128, 25 MHz) + socketed `MC68881RC`/`MC68882RC` FPU (PGA-68, CpID=1) running natively at 5 V with hardware-decoded FPU auto-detection (`~SENSE`) and zero-contention dual-rail `Ioff` level translation (`5× SN74LVCH16T245DGGR` + `1× SN74LVC16T245DGGR` on `U_LS6`).
2. **3.3 V Lattice ECP5-85F Reconfigurable SoC:** Implements the 128 MB 32-bit SDRAM controller, 6-port DMA arbiter, 100 MHz oversampled `MC68030` bus bridge, Goldfish PIC/RTC/TTY peripherals, VirtIO-MMIO v2 block and dual 100BASE-TX RMII Ethernet engines, `640×480@60` HDMI video (VT100 text console and a true-color graphics screen), a keyboard and mouse event queue, I2S audio, and mode-specific retro chipsets.
3. **3.3 V RP2350B Management, USB Host & Wireless Plane:** Dual-core ARM Cortex-M33 microcontroller paired with an onboard **Raspberry Pi Radio Module 2 (`CYW43439`)** for built-in Bluetooth 5.2 (Classic BR/EDR + BLE) and Wi-Fi 4, plus an `FE1.1s` 4-port USB 2.0 host hub. It handles unbrickable FPGA bitstream flashing, interactive MicroSD Boot Menu loading, seamless OS-agnostic Bluetooth/USB HID translation, and `JES-DG64` cartridge dock communication.

```mermaid
flowchart LR
    subgraph V5["5 V Vintage Silicon Bay"]
        CPU["MC68030RC (PGA-128, 25 MHz, On-Die PMMU)"]
        FPU["MC68881RC / MC68882RC (PGA-68, CpID=1, ~SENSE Auto-Detect)"]
        CPU <-->|"Direct 5 V D[31:0], A[4:1], FC, /AS, /DS"| FPU
    end

    LS["5x SN74LVCH16T245 + 1x SN74LVC16T245 (Ioff Dual-Rail Shifters) + 2x SN74AHCT1G125 + BSS138 Open-Drain"]

    subgraph FPGA["3.3 V Lattice ECP5-85F SoC (LFE5U-85F-8BG381I · 205/205 I/Os)"]
        BRIDGE["MC68030 Bus Bridge (100 MHz 2x) + 6x Goldfish PIC + 2x RTC + TTY"]
        ARB["6-Port Priority SDRAM Arbiter + JEDEC CL=2 Ctrl"]
        VIO_BLK["VirtIO-MMIO v2 Block (ld0) + SDIO/SPI Engine"]
        VIO_NET["2x VirtIO-MMIO v2 Net (vioif0 / vioif1) + RMII MACs"]
        AV["HDMI 640x480@60: VT100 80x30 or Graphics + I2S Audio"]
        IPC["SPI Mode-0 IPC Loader + Unified HID Bridge"]
        BRIDGE <--> ARB
        VIO_BLK <--> ARB
        VIO_NET <--> ARB
        IPC <--> ARB
        BRIDGE --> AV
        ARB --> AV
        IPC --> AV
    end

    subgraph EXT_FPGA["FPGA Direct Peripherals"]
        SDRAM["2x Alliance AS4C32M16SB-7TCN (128 MB 32-Bit SDRAM @ 50 MHz)"]
        FLASH["W25Q128JVSIQ (16 MB QSPI Config Flash)"]
        SD["Hirose DM3AT microSD (Shared 4-Bit SDIO / SPI0 Tap)"]
        ETH0["LAN8720A PHY #0 (PHYAD=0) + RJ45 MagJack"]
        ETH1["LAN8720A PHY #1 (PHYAD=1) + RJ45 MagJack"]
        HDMI["HDMI Type-A (LVCMOS33D TMDS)"]
        DAC["PCM5102A I2S DAC + TPA6132A2 3.5 mm Audio"]
        CON["MAX3232E (+-15kV) + Cisco RJ45 RS-232 (115200 8N1)"]
    end

    subgraph CTRL["RP2350B System Controller & Wireless Plane"]
        RP["RP2350B (QFN-80, Dual Cortex-M33)"]
        RM2["Raspberry Pi RM2 (Infineon CYW43439, BT 5.2 Classic+BLE + Wi-Fi 4)"]
        HUB["FE1.1s 4-Port USB 2.0 Hub (PIO-USB Host)"]
        USBA["Dual Stacked USB-A (Kbd / Mouse / Gamepad)"]
        JACC["J_ACC USB-C Accessory Port -> JES-DG64 Cart Dock"]
        RP <-->|"4-Pin gSPI (PIO GPIOBASE=16)"| RM2
        RP <-->|"PIO-USB D+/D-"| HUB
        HUB --> USBA
        HUB --> JACC
    end

    CPU <--> LS
    LS <--> BRIDGE
    ARB <--> SDRAM
    FPGA <--> FLASH
    VIO_BLK <--> SD
    VIO_NET <--> ETH0
    VIO_NET <--> ETH1
    AV --> HDMI
    AV --> DAC
    BRIDGE <--> CON
    RP <-->|"Bank 8 SPI IPC + UART1 + Config"| IPC
    RP -.->|"Fallback SPI0 (FPGA_PROG_N=0)"| SD
```

---

## 2. Hardware & 6-Layer Mainboard Architecture

The mainboard (`hardware/jes68k_rev01.kicad_pcb`, generated programmatically by [`hardware/build_jes68k_pcb.py`](hardware/build_jes68k_pcb.py) and audited by [`hardware/verify_all_ics.py`](hardware/verify_all_ics.py)) is a single-sided SMT + through-hole hybrid board engineered for standard 6-layer fabrication.

### 2.1 Board Physical Metrics & 6-Layer Stackup

| Parameter | Specification |
|---|---|
| **Dimensions** | `150.0 × 128.0 mm`, `1.6 mm` FR-4, `3.0 mm` corner radius, 4× M3 mounting holes (`H1..H4` at `5.5 mm` corner insets) |
| **Assembly Style** | Top-side SMT + through-hole PGA sockets & rear/front connectors (`360` BOM parts / `350` POP SMT, `495` nets, `0` non-EP via-in-SMD-pad, `115/115` automated audit) |
| **ECP5 User I/O Allocation** | `205 / 205` pins 100% locked across 7 banks (`hardware/jes68k_rev01.lpf` & `hardware/jes68k_rev01_pinout.json`) |
| **RF Keepout Zone** | All 6 copper layers cleared underneath the Raspberry Pi RM2 PCB antenna tip while preserving a solid GND return under the shielded `CYW43439` RF can |

| Layer | Role | Controlled Impedance / Notes |
|---|---|---|
| `F.Cu` (L1) | Top Component & High-Speed Signal Layer | Primary BGA fanout, SDRAM, RMII, short ends of the fast pairs (HDMI, USB and Ethernet run mainly on `In2.Cu` and `In3.Cu`), locked `0.80 mm` buck switching loops |
| `In1.Cu` (L2) | Solid Ground Plane (`GND`) | Continuous unbroken RF/high-speed return reference beneath L1 |
| `In2.Cu` (L3) | Inner Horizontal Signal Layer (`SigH`) | Horizontal bus routing (`CPU_A[31:0]`, `CPU_D[31:0]`, SDRAM) |
| `In3.Cu` (L4) | Inner Vertical Signal Layer (`SigV`) | Vertical bus routing orthogonal to L3 to minimize crosstalk |
| `In4.Cu` (L5) | Solid Power Plane (`+3V3`) | Low-inductance main digital distribution plane with multi-via buck stitching |
| `B.Cu` (L6) | Bottom Signal & Split Power Floods (`+5V`, `+1V1`, `GND`) | Heavy `+5V` vintage bay & `+1V1` ECP5 core floods that reach down to the core capacitors at the lower edge of the BGA; no parts on this side |

### 2.2 5 V Vintage Bay & Physical MC68881/MC68882 FPU Interconnect

Both the `MC68030RC` (128-pin PGA, Case `789C-01`) and `MC68881RC`/`MC68882RC` (68-pin PGA, Case `765A-03`) reside strictly in the 5 V domain so CPU-to-FPU coprocessor transfers occur directly at full 5 V speed without crossing the FPGA level shifters:

* **Direct 32-Bit Coprocessor Bus:** `D[31:0]`, `A[4:1]`, `R/W`, `/AS`, `/DS`, `/RESET`, and `CPU_CLK_5V` connect directly between CPU and FPU (`A0 = SIZE = +5V` strapped for 32-bit port width per Motorola `MC68881UM` Table 9-2).
* **Combinational CpID=1 Hardware Decode (`2× MC74ACT138`):** Decodes `FC[2:0] == 3'b111`, `A[19:16] == 4'b0010` (Coprocessor Space), and `A[15:13] == 3'b001` (CpID 1) directly in 5 V logic to generate `/FPU_CS_N`.
* **Automatic Empty-Socket Detection (`~SENSE`):** Pin `B4` (`~SENSE`) on the PGA-68 FPU socket is grounded internally inside every physical `MC68881`/`MC68882` chip and pulled up via `10 kΩ` on the PCB. If no FPU is populated, the hardware decoder automatically gates `/FPU_CS_N` inactive and returns a clean `/BERR` on CpID=1 accesses so NetBSD/Linux/Mac OS cleanly detects *FPU absent* (taking Line-F emulation without hanging the bus).
* **Bus Termination Combiner (`MC74ACT08`):** Combines the FPGA's translated `/DSACK0`, `/DSACK1`, and `/BERR` with the FPU's local `/DSACK0` and `/DSACK1` outputs without bus contention.
* **Clock & Reset Protection:**
  * `2× SN74AHCT1G125` single-gate buffers translate the FPGA's `ODDRX1F`-driven `25 MHz` clock cleanly to 5 V TTL/CMOS thresholds for `MC68030` and `MC68882`.
  * **CPU Clock That Never Stops (`Y4` + `U_KEEPCLK`):** a `68030` may be damaged if its clock stops while it has power. Whenever the FPGA is empty, resetting or being reprogrammed, a second `50 MHz` oscillator halved by an `SN74LVC1G80` feeds the clock buffers with `25 MHz` through `330 Ω`. The FPGA takes over once its PLL has locked ([`rtl/jes68k_cpu_clk_out.v`](rtl/jes68k_cpu_clk_out.v)).
  * `BSS138` open-drain MOSFETs drive bidirectional `/RESET` and `/HALT` so the `MC68030` `RESET` instruction can safely pull `/RESET` low while the FPGA samples it.
  * **Unconfigured-FPGA Reset Guard (`Q_DONE`):** Holds `/RESET` actively low whenever `FPGA_DONE == 0`, preventing an unconfigured FPGA from releasing the `MC68030` into an undefined bus state during power-up or bitstream hot-swap.

### 2.3 Rear 8-Port & Front 5-LED Panel Layout

| Face | Interface / Indicator (Left → Right) | Implementation |
|---|---|---|
| **Rear Panel** | 1. `J_PWR` USB-C 5 V Power Input | `5.1 kΩ` CC1/CC2 Rd (sensed via `47 kΩ` cold-socket-safe `R_CC_ADC1/2` → RP2350B ADC2/3), `1812` `3.5 A` PPTC + TVS |
| | 2. `J_ACC` USB-C Accessory Host Port | Dedicated `AP2171WG-7` 1 A switch + `47 µF` reservoir + `56 kΩ` DFP Rp; connects `JES-DG64` dock |
| | 3. `J_USBA` Dual Stacked USB-A Host | Downstream of `FE1.1s` hub, two individual `AP2151WG-7` 500 mA switches + `47 µF` reservoirs |
| | 4. `J_ETH` RJ45 100BASE-TX (`vioif0`) | `LAN8720A` (`PHYAD=0`) + integrated magnetics MagJack |
| | 5. `J_ETH1` RJ45 100BASE-TX (`vioif1`) | `LAN8720A` (`PHYAD=1`) + integrated magnetics MagJack |
| | 6. `J_CON` Cisco-Pinout RJ45 Console | `MAX3232ECSE+` (`±15 kV` ESD) true RS-232 (`115200 8N1`), wired-OR RX with RP2350B via `BAT54A` |
| | 7. `J_AUDIO` 3.5 mm Stereo Headphone | `PCM5102A` I2S DAC → 2:1 `10 kΩ` attenuator → `TPA6132A2` cap-free amp on quiet `+3V3_ANA` rail |
| | 8. `J_HDMI` HDMI Type-A Video | `LVCMOS33D` (`SLEWRATE=FAST`) TMDS from ECP5 Bank 1; `AP2331SA-7` 200 mA `+5V_HDMI` switch; DDC/CEC/HPD wired to the RP2350B (`I2C0`), not used by the firmware yet |
| **Front Panel** | `SW_RST` Reset Button | Captive plunger → RP2350B `GPIO22` (`BTN_RST_N`) |
| | 5× Acrylic Light-Pipe LEDs | `D_PWR` (Power), `D_68K` (MC68030 Active), `D_Z80` (Audio/Genesis Mode), `D_ETH` (LAN Link/Act), `D_BT` (Royal Blue Bluetooth 5.2 on RP2350B `GPIO41`) |
| | `SW_MODE` Boot Menu Button | Captive plunger → RP2350B `GPIO23` (`BTN_MODE_N`): stops the running system and opens the boot menu |
| | `J_SD` Push-Push microSD Slot | Hirose `DM3AT-SF-PEJM5` recessed in a stylized 3.5" floppy thumb bay |

---

## 3. Power Distribution & Voltage-Domain Isolation

Model JES-68K runs from a single **5 V / 3 A USB-C** input (`J_PWR`), splitting into five isolated power rails engineered for thermal headroom, audio silence, and zero back-powering across the 5 V / 3.3 V boundary.

```mermaid
flowchart LR
    VBUS["J_PWR USB-C +5V (3.5A 1812 PPTC + Pre-Fuse TVS)"] --> V5["+5V Vintage & USB Rail (1oz B.Cu Plane)"]
    V5 --> CPU5["MC68030RC + MC68882RC + 5V Glue + U_LS6 VccB"]
    V5 --> USBSW["1x AP2171 (1A J_ACC) + 2x AP2151 (500mA USB-A1/A2) + 47uF"]
    V5 --> BUCK33["U_BUCK33: AP63300WU-7 (3.33V / 3A Sync Buck, SRP5030T 3.3uH)"]
    V5 --> BUCK11["U_BUCK11: AP63200WU-7 (1.10V / 2A Sync Buck, +3V3-Sequenced EN)"]
    V5 --> LDO33A["U_LDO33A: AP2112K-3.3 (Low-Noise LDO, ~55 mA Audio Only)"]

    BUCK33 --> V33["+3V3 Main Digital Rail (In4.Cu Plane)"]
    V33 --> DIG33["ECP5 VCCIO0..8 + 2x SDRAM + RP2350B + RM2 + W25Q128 + FE1.1s + MAX3232E + Shifter VccA + VccB of U_LS1..U_LS5"]
    V33 --> FB_ETH["Ferrite Bead Filter -> +3V3_ETH (2x LAN8720A PHYs)"]
    V33 --> LDO25["U_LDO25: AP2112K-2.5 (2.5V / 600 mA LDO)"]

    LDO25 --> V25["+2V5 Rail (ECP5 VCCAUX)"]
    BUCK11 --> V11["+1V1 Core Rail (ECP5 VCC)"]
    LDO33A --> V33A["+3V3_ANA Quiet Rail (PCM5102A DAC -> 2:1 Atten -> TPA6132A2 Amp)"]
```

**Key Electrical Protections:**
* **Zero Back-Powering (`Ioff`):** All six 16-bit bus transceivers (`U_LS1..U_LS5` `SN74LVCH16T245DGGR` with bus-hold; `U_LS6` non-bus-hold `SN74LVC16T245DGGR` so pull-ups never fight bus-hold) feature partial-power-down `Ioff` circuitry, eliminating floating CMOS shoot-through during MC68030 reset and asymmetric rail ramps.
* **CPU-Side Logic Levels:** `VCCB` is `+3V3` on `U_LS1..U_LS5` and `+5V` on `U_LS6`, which only drives the CPU. The `MC68030` and `MC68882` guarantee only 2.4 V for a high: with `+5V` on `VCCB` these inputs would need 3.5 V, with `+3V3` they need 2.0 V, and they still accept 5 V signals.
* **FPGA Power-On Protection (`Q_LSOE`):** The address shifters `U_LS3` and `U_LS4` stay off until the FPGA core has had its `+1V1` for 3 to 12 ms. Before that, a driven pin on the FPGA's left side has a low-impedance path to its neighbour, and Lattice warns of possible damage (`FPGA-DS-02012`, section 3.6).
* **Audio / Ethernet Rail Separation:** The dual `LAN8720A` PHYs (~180 mA combined) draw from a dedicated ferrite-filtered `+3V3_ETH` branch off the 3 A `+3V3` buck, keeping `U_LDO33A` cool (~55 mA) and completely free of Ethernet switching noise (`TPA6132A2` strapped `G0=+3V3_ANA, G1=GND` for `0 dB` gain / `22 mW` headroom).
* **USB Source-Current Sensing & Fault Protection:** `PWR_CC1/2` are sampled through `47 kΩ` series isolation resistors (`R_CC_ADC1/2`, preserving cold-socket `vRd-3.0` on unpowered plug-in!) by RP2350B `ADC2`/`ADC3` (`GPIO42`/`GPIO43`) so downstream USB host switches (`AP2171WG-7` 1 A on `J_ACC`, `AP2151WG-7` 500 mA on `USB-A1`/`USB-A2`) stay OFF on 500 mA PC debug connections and enable cleanly on `≥ 1.5 A / 3.0 A` USB-C supplies, with 15 ms software debounce on `USB_FLG_N`.

---

## 4. Lattice ECP5-85F FPGA SoC Architecture

The top-level RTL ([`rtl/jes68k_ecp5_top.v`](rtl/jes68k_ecp5_top.v)) targets the **Lattice `LFE5U-85F-8BG381I`** (pin-compatible with `-8BG381C`/`-6BG381I`/`-6BG381C`, `84k LUT4`, `208 × 18 kb` EBR, `156 × 18×18` DSP slices) and achieves **100% 205/205 pin parity** with `hardware/jes68k_rev01.lpf`.

### 4.1 Single-PLL Phase-Locked Clock Tree (`500 MHz` VCO `EHXPLLL`)

A single `50.000 MHz` master crystal oscillator (`ASE-50.000MHZ` buffered by a `553MLFT` 1:4 low-skew clock fanout IC driving ECP5 ball `G2`, `U_ETH`, and `U_ETH1`) feeds an internal `EHXPLLL` (`VCO = 500 MHz`) producing four globally phase-locked clocks (eliminating multi-clock CDC hazards between CPU, SDRAM, Ethernet, and HDMI):

| Output | Divider | Frequency | Consumers |
|---|---|---|---|
| `CLKOP` | `/10` | **50.0 MHz** | SDRAM controller, 6-port arbiter, VirtIO-MMIO engines, Dual RMII Ethernet MACs (`ETH_REFCLK`), IPC loader, peripheral tick |
| `CLKOS` | `/5` | **100.0 MHz** | `MC68030` Bus Bridge (`BUS_2X_MODE=1`, `10 ns` sampling captures every `15 ns` back-to-back `/AS` high pulse) |
| `CLKOS2` | `/4` | **125.0 MHz** | HDMI `10:1` TMDS serializer DDR bit clock (`250 Mbps` / lane for `640×480@60`) |
| `CLKOS3` | `/20` | **25.0 MHz** | HDMI `640×480@60` pixel clock + `MC68030RC` / `MC68882RC` CPU clock (output via `ODDRX1F`, switched on after PLL lock) |

* **SDRAM Clock Alignment:** `SDRAM_CLK` (`50 MHz`) is driven via an inverted `ODDRX1F` (`180°` phase shift relative to FPGA launch edges) so setup/hold margins at both `AS4C32M16SB-7TCN` packages are centered across PVT.

### 4.2 FPGA Bank Floorplan (205 / 205 Locked User I/Os)

| Bank | Pins Used | Voltage | Functional Assignment |
|---|---|---|---|
| `VCCIO0` | 27 | `3.3 V` | `MC68030` control & handshake (`RW`, `/AS`, `/DS`, `SIZ[1:0]`, `FC[2:0]`, `/DSACK[1:0]`, `/STERM`, `/BERR`, `/IPL[2:0]`, `/BR`, `/BG`, `/BGACK`, `/AVEC`, `/CIIN`, `/CBACK`, `DATA_DIR`) |
| `VCCIO1` | 33 | `3.3 V` | HDMI `LVCMOS33D` (`D0..D2`, `CLK`), Dual RMII Ethernet (`ETH0` + `ETH1` + shared `MDC/MDIO`), I2S Audio (`BCK/LRCK/DATA/MUTE_N`), `DATA_OE_N`, `CPU_CLK`, `CPU_RST_N`, `CPU_HALT_N`, `IPC_UART_RX` |
| `VCCIO2` | 34 | `3.3 V` | SDRAM Address `A[12:0]`, `BA[1:0]`, `CLK/CKE/CS/RAS/CAS/WE`, `DQM[3:0]`, `DQ[8:0]` |
| `VCCIO3` | 33 | `3.3 V` | SDRAM `DQ[31:9]`, 4-bit microSD (`SD_CLK`, `SD_CMD`, `SD_D[3:0]`, `SD_CD_N`), Front LEDs (`LED_68K`, `LED_Z80`, `LED_ETH`) |
| `VCCIO6` | 33 | `3.3 V` | `CLK_50M` (`G2`) + `MC68030` translated 32-bit Data Bus `FPGA_D[31:0]` |
| `VCCIO7` | 32 | `3.3 V` | `MC68030` translated 32-bit Address Bus `FPGA_A[31:0]` |
| `VCCIO8` | 13 | `3.3 V` | `W25Q128` QSPI Flash (`CS/MOSI/MISO/WP/HOLD`) + RP2350B IPC Bus (`IPC_CLK`, `IPC_CS_N`, `IPC_D[3:0]`, `IPC_IRQ_N`, `IPC_UART_TX`) |

### 4.3 Hardened MC68030 Bus Bridge & 6-Port SDRAM Arbiter

* **Zero-Contention Level-Shifter State Machine ([`rtl/jes68k_m68030_virt68k_bridge.v`](rtl/jes68k_m68030_virt68k_bridge.v)):**
  * Optional 2-FF synchronizers (`USE_INPUT_SYNC=1`) sanitize async `MC68030` `/AS`, `/DS`, `R/W`, and `/RESET`.
  * `fpga_data_dir`, `fpga_data_oe_n`, and internal `fpga_d_oe` are **100% registered and hard-interlocked** with mandatory turnaround dead-time (`ST_WR_ENABLE` / `ST_TURNAROUND`) so the FPGA and `U_LS1`/`U_LS2` can never fight on `FPGA_D[31:0]`.
  * Asserts `/CIIN` (`fpga_ciin_n = 0`) automatically on every non-SDRAM, non-BootROM MMIO cycle so the `MC68030` on-die 256 B data cache never caches peripheral registers.
  * Implements the full Motorola `MC68030UM` Table 7-4 big-endian dynamic bus-sizing byte-lane decoder (`SIZ[1:0]` + `A[1:0]` → 4-bit `DQM`).
* **6-Port Priority SDRAM Arbiter ([`rtl/jes68k_sdram_arbiter.v`](rtl/jes68k_sdram_arbiter.v) + [`rtl/jes68k_sdram_ctrl.v`](rtl/jes68k_sdram_ctrl.v)):**
  * Arbitrates 32-bit big-endian accesses to the `128 MB` (`32M × 32`, 4 banks × 8192 rows × 1024 cols, CL=2, auto-refresh) SDRAM. **5 masters** take one word at a time, in strict priority order:
    1. **RP2350B IPC DMA Loader** (active while CPU is held in reset for zero-overhead kernel/ROM/bootinfo staging)
    2. **MC68030RC CPU** (main instruction/data bus)
    3. **`vioif0` Ethernet DMA** (VirtIO-MMIO Net #0)
    4. **`vioif1` Ethernet DMA** (VirtIO-MMIO Net #1)
    5. **`ld0` microSD Block DMA** (VirtIO-MMIO Block)
  * The **graphics screen** is the sixth: it reads 32 words at a time (39 clocks) into a 1024-pixel buffer. It waits for the others while that buffer is at least half full and goes before them below that, so the picture never tears or drops pixels and the CPU loses no more than it must.

### 4.4 RTL Subsystems Summary

| Module | File | Function |
|---|---|---|
| Top-Level SoC | [`rtl/jes68k_ecp5_top.v`](rtl/jes68k_ecp5_top.v) | `EHXPLLL`, `ODDRX1F`, shared microSD tri-state mux, peripheral wiring |
| CPU Clock Output | [`rtl/jes68k_cpu_clk_out.v`](rtl/jes68k_cpu_clk_out.v) | Drives the `25 MHz` CPU clock only while the PLL is locked; otherwise the pin is off and `Y4` + `U_KEEPCLK` on the board supply the clock |
| CPU Bus Bridge | [`rtl/jes68k_m68030_virt68k_bridge.v`](rtl/jes68k_m68030_virt68k_bridge.v) | 100 MHz `MC68030` bridge, 6× Goldfish PIC, 2× 64-bit Goldfish RTC, full-duplex DMA Goldfish TTY, `virtctrl` |
| Stage-1 Boot ROM | [`rtl/jes68k_bootrom.v`](rtl/jes68k_bootrom.v) | 4 KB `68030` ROM mapped at `0xFF00_4000` (and reset overlay `0x0000_0000..0x0000_0007`) |
| SDRAM Controller | [`rtl/jes68k_sdram_ctrl.v`](rtl/jes68k_sdram_ctrl.v) | Dual `AS4C32M16SB-7TCN` JEDEC init (PREALL, 2× autorefresh, MRS CL=2), periodic refresh, DQM byte masking, 32-word burst read for the screen |
| SDRAM Arbiter | [`rtl/jes68k_sdram_arbiter.v`](rtl/jes68k_sdram_arbiter.v) | Decides who uses the SDRAM next: IPC link, CPU, two network ports, SD card, graphics screen |
| Graphics & Input | [`rtl/jes68k_video_input.v`](rtl/jes68k_video_input.v) | `640×480` graphics screen straight from SDRAM + keyboard and mouse event queue (section 5.3) |
| VirtIO Block + SD | [`rtl/jes68k_virtio_blk_sd.v`](rtl/jes68k_virtio_blk_sd.v) | VirtIO-MMIO v2 block device (`DeviceID=2`) with hardware microSD SPI/SDHC engine + DMA |
| VirtIO Net + RMII | [`rtl/jes68k_virtio_net_mmio.v`](rtl/jes68k_virtio_net_mmio.v), [`rtl/jes68k_eth_rmii_mac.v`](rtl/jes68k_eth_rmii_mac.v) | Dual VirtIO-MMIO v2 NICs (`DeviceID=1`), 100BASE-TX RMII MACs with hardware IEEE 802.3 CRC-32 & Clause-22 MDIO |
| HDMI Video | [`rtl/jes68k_hdmi_vt100.v`](rtl/jes68k_hdmi_vt100.v) | `640×480@60` TMDS output, 80×30 ANSI/VT100 terminal with 4 KB EBR TX FIFO + backpressure |
| I2S Audio | [`rtl/jes68k_hdmi_audio.v`](rtl/jes68k_hdmi_audio.v) | Stereo 48 kHz I2S transmitter for `PCM5102A` + hardware mute control |
| IPC Loader & HID | [`rtl/jes68k_ipc_sdram_loader.v`](rtl/jes68k_ipc_sdram_loader.v) | 9-command SPI Mode-0 slave (SDRAM DMA, CPU reset/SD handoff, HDMI menu draw, unified BT/USB HID bridge) |
| Sega Genesis | [`rtl/genesis/`](rtl/genesis/) | Picture chip, Z80, YM2612, SN76489, joypads, cartridge banks and battery RAM around the real `MC68030`; takes the place of the `virt68k` devices in its own bitstream (`make bitstream-genesis`, [details](docs/07-fpga-systems-plan.md)) |
| TI calculators | [`rtl/ti/`](rtl/ti/) | Display with gray levels, keys, timers, flash memory and beeper of a TI-89, TI-89 Titanium, TI-92 Plus or Voyage 200, and 8 KB for the 68030's helper program ([`boot/ti68k_monitor/`](boot/ti68k_monitor/)); its own bitstream (`make bitstream-ti`, [details](docs/07-fpga-systems-plan.md)) |
| Multi-Mode Logic | [`rtl/jes68k_mac_ti_genesis_modes.v`](rtl/jes68k_mac_ti_genesis_modes.v) | Early sketch for Classic Mac and TI-68k; not part of any FPGA design yet (section 8) |

---

## 5. Physical Memory Map, Interrupts & Control Registers

The primary native hardware map achieves **100% binary parity with upstream `NetBSD/virt68k 11.1_STABLE (GENERIC)` and upstream `Linux 6.12 LTS (m68k virt)`**, allowing stock kernels to boot unmodified on physical `MC68030` silicon.

### 5.1 Physical Address Map (`virt68k` Native Hardware Mode)

| Physical Address Range | Size | Device / Region | Notes |
|---|---|---|---|
| `0x0000_0000 – 0x07FF_FFFF` | 128 MB | Main 32-Bit Big-Endian SDRAM | Bytes `0x0..0x7` overlay to Boot ROM reset vectors at power-on until `CTRL_CLEAR_OVERLAY` |
| `0xFF00_0000 – 0xFF00_0FFF` | 4 KB | Goldfish PIC #0 (`gfpic0`) | Routes to `MC68030` **IPL 1** (IRQ 31 = `gftty0`) |
| `0xFF00_1000 – 0xFF00_1FFF` | 4 KB | Goldfish PIC #1 (`gfpic1`) | Routes to `MC68030` **IPL 2** (IRQ 0 = `ld0`, IRQ 1 = `vioif0`, IRQ 2 = `vioif1`) |
| `0xFF00_2000 – 0xFF00_2FFF` | 4 KB | Goldfish PIC #2 (`gfpic2`) | Routes to `MC68030` **IPL 3** |
| `0xFF00_3000 – 0xFF00_3FFF` | 4 KB | Goldfish PIC #3 (`gfpic3`) | Routes to `MC68030` **IPL 4** |
| `0xFF00_4000 – 0xFF00_4FFF` | 4 KB | Stage-1 Boot ROM / `gfpic4` | Mapped to 4 KB `jes68k_bootrom` at reset; exposes `gfpic4` (**IPL 5**) once `CTRL_UNMAP_BOOTROM` is written |
| `0xFF00_5000 – 0xFF00_5FFF` | 4 KB | Goldfish PIC #5 (`gfpic5`) | Routes to `MC68030` **IPL 6** (IRQ 0 = `gfrtc0` timer, IRQ 1 = `gfrtc1` TODR) |
| `0xFF00_6000 – 0xFF00_6FFF` | 4 KB | Goldfish RTC #0 (`gfrtc0`) | 64-bit nanosecond system clock + 32+32 pipelined alarm comparator. The boot menu sets it to the date, like `gfrtc1`; Win311-030 reads its date here |
| `0xFF00_7000 – 0xFF00_7FFF` | 4 KB | Goldfish RTC #1 (`gfrtc1`) | Date and time in nanoseconds since 1970 (TODR), set by the boot menu from the battery-backed clock chip `U_RTC`; Linux and NetBSD read it when they start |
| `0xFF00_8000 – 0xFF00_8FFF` | 4 KB | Goldfish TTY (`gftty0`) | Full-duplex DMA TX + 64-byte RX FIFO → mirrored to HDMI VT100, Cisco RS-232, and RP2350B USB/BT console |
| `0xFF00_9000 – 0xFF00_9FFF` | 4 KB | System Control (`virtctrl0`) | Board ID (`0x4A16_01xx`), overlay/bootrom control, soft reset (`128`-cycle `/RESET` pulse), halt |
| `0xFF00_A000 – 0xFF00_AFFF` | 4 KB | Graphics screen + input queue | `640×480` true color from SDRAM to HDMI; keyboard and mouse events (section 5.3) |
| `0xFF01_0000 – 0xFF01_01FF` | 512 B | VirtIO-MMIO Slot 0 (`ld0`) | `virtio-blk` v2 (`DeviceID=2`) backed by microSD |
| `0xFF01_0200 – 0xFF01_03FF` | 512 B | VirtIO-MMIO Slot 1 (`vioif0`) | `virtio-net` v2 (`DeviceID=1`) backed by `LAN8720A` #0 (`PHYAD=0`) |
| `0xFF01_0400 – 0xFF01_05FF` | 512 B | VirtIO-MMIO Slot 2 (`vioif1`) | `virtio-net` v2 (`DeviceID=1`) backed by `LAN8720A` #1 (`PHYAD=1`) |
| `0xFF01_0600 – 0xFF01_FFFF` | 62.5 KB | VirtIO-MMIO Slots 3–127 | Empty slots respond cleanly with LE `"virt"`, `Version=2`, `DeviceID=0` for OS probe loops |
| CPU Space (`FC=111`) | — | IACK (`A[19:16]=0xF`) / FPU (`CpID=1`) | Autovectored `/AVEC` for IPL 1–6; CpID=1 routed to 5 V `MC68882`; CpID 2–7 return `/BERR` |

### 5.2 System Control Registers (`0xFF00_9000`)

| Offset | R/W | Register | Bit / Value Semantics |
|---|---|---|---|
| `+0x00` | R | `JES68K_CTRL_STATUS` | `[31:8] = 0x4A1601` (ID/Rev), `[3] = bootrom_mapped`, `[2] = rom_overlay`, `[1] = sys_halt_latched`, `[0] = 1` |
| `+0x00` | W | `JES68K_CTRL_CMD` | `1` = Clear reset vector overlay (`0x0..0x7` → SDRAM); `2` = Re-arm Boot ROM + pulse `/RESET` (128 cycles); `3` = Assert `/HALT`; `4` = Unmap Boot ROM (expose `gfpic4`) |
| `+0x04` | R | `VIRTCTRL_FEATURES` | `0x0000_003F` (QEMU/NetBSD `virtctrl` compatibility) |
| `+0x04` | W | `VIRTCTRL_CMD` | `1` = Reset; `2` = Halt; `3` = Panic/Halt |

### 5.3 Graphics Screen & Input Queue (`0xFF00_A000`)

32-bit big-endian accesses only. After a reset the screen is off and HDMI shows the text console. An operating system without a driver for it sees no difference.

| Offset | R/W | Meaning |
|---|---|---|
| `+0x00` | R | `"JFB1"` (`0x4A46_4231`): the graphics screen is there |
| `+0x04` | RW | Bit 0: `1` = graphics, `0` = text console |
| `+0x08` | RW | Physical address of the picture, a multiple of 128; used from the next frame on. One word `0x00RRGGBB` per pixel, 640 per line |
| `+0x0C` | R | `{640, 480}` |
| `+0x10` | R | `{frame counter[15:0], 14'd0, underflow, vertical blank}`; writing bit 1 clears `underflow` |
| `+0x20` | R | `"JIN1"` (`0x4A49_4E31`): the input queue is there |
| `+0x24` | R | Bit 31 = events were lost, `[30:0]` = events waiting (up to 511); any write empties the queue |
| `+0x28` | R | Oldest event `{type[3:0], code[11:0], value[15:0]}`, `0xFFFF_FFFF` if there is none; any write removes it |

Events are numbered as in Linux: type 1 = key or button, 2 = relative movement, 0 = end of one report. The RP2350B makes them out of USB and Bluetooth keyboards and mice, so an operating system needs no USB or Bluetooth driver.

---

## 6. RP2350B System Controller & First-Class Built-In Bluetooth 5.2

The **RP2350B (QFN-80)** runs bare-metal Pico SDK C11 firmware ([`firmware/rp2350_sysctrl/`](firmware/rp2350_sysctrl/)) and serves as the machine's intelligent board management controller, interactive boot loader, USB host, and **first-class wireless Bluetooth 5.2 hub**.

### 6.1 RP2350B GPIO Allocation (`jes68k_hw.h`, 1:1 Audited Against PCB)

| GPIO Group | Pins | Interface & Function |
|---|---|---|
| Bank 8 Fast IPC & UART1 | `GPIO0..9` | `IPC_CLK`, `IPC_CS_N`, `IPC_D[3:0]`, `IPC_IRQ_N`, `FPGA_PROG_N`, `IPC_UART_TX/RX` (`115200 8N1` console bridge) |
| ECP5 Config & Flash | `GPIO10..15` | `FPGA_INIT_N`, `FPGA_DONE`, Hardware `SPI1` (`MISO/CS_N/CCLK/MOSI`) to `W25Q128JVSIQ` for unbrickable flashing |
| HDMI Sideband | `GPIO16..19` | Hardware `I2C0` (`HDMI_SDA/SCL`) EDID/DDC, `HDMI_CEC`, `HDMI_HPD`: wired, not used by the firmware yet |
| Power Safety & Buttons | `GPIO20..23` | `USB_PWR_EN`, `USB_FLG_N`, Front `BTN_RST_N`, Front `BTN_MODE_N` |
| USB Hub & Debug UART | `GPIO26, 28..31` | `HUB_RST_N` (`FE1.1s`), `UART0` debug header (`J_UART`), `PIO-USB` Host `D+/D-` (`GPIO30..31`) |
| Shared microSD Fallback | `GPIO32..36` | Hardware `SPI0` (`MISO/CS_N/CLK/MOSI/CD_N`) active only when FPGA tri-states SD bus (`FPGA_PROG_N=0` or IPC `SD_HOLD`) |
| **Built-In Bluetooth 5.2** | `GPIO37..41` | **Raspberry Pi RM2 (`CYW43439`)**: `WL_ON/BT_ON` (`37`), `DIO` (`38`), `CLK` (`39`), `CS_N` (`40`) via PIO `GPIOBASE=16`; Royal Blue `D_BT` LED (`41`) |

### 6.2 SPI Mode-0 IPC Protocol (`rtl/jes68k_ipc_sdram_loader.v`)

The RP2350B controls the FPGA and stages arbitrary 68K kernels, ROMs, and bootinfo structs directly into the 128 MB SDRAM over an 11-command SPI Mode-0 protocol:

| Opcode | Command | Function |
|---|---|---|
| `0x01` | `CMD_STATUS` | Returns `{4'hA, sd_ready, sdram_init_done, pll_locked, cpu_hold}` |
| `0x02` | `CMD_CPU_HOLD` | Holds the `68030` in reset and lets go of the microSD pins, so the RP2350B can use the card. In the Genesis design it also resets the whole console |
| `0x03` | `CMD_SET_ADDR` | Sets 27-bit auto-incrementing SDRAM byte address (`[26:0]`) |
| `0x04` | `CMD_WRITE_STREAM` | Streams 32-bit big-endian words directly into SDRAM via Priority Port 0 |
| `0x05` | `CMD_READ_WORD` | Reads back 32-bit SDRAM word at current address for CRC/verify |
| `0x06` | `CMD_SET_OVERLAY` | Boot ROM over the reset vectors, and Boot ROM unmap |
| `0x07` | `CMD_TTY_WRITE` | Writes ANSI/VT100 text to the HDMI text screen and the serial port: this draws the boot menu while the `68030` is held |
| `0x08` | `CMD_HID_INPUT` | Pushes atomic 5-byte unified wireless+wired HID snapshots (`pad1[11:0]`, `pad2[11:0]`, `mouse_dx`, `mouse_dy`, `mouse_btn`) directly into FPGA hardware registers |
| `0x09` | `CMD_HID_EVENT` | Puts one 32-bit keyboard or mouse event into the queue that graphical systems read (section 5.3) |
| `0x0A` | `CMD_DISK_AREA` | Which sectors of the microSD card the system gets as its disk (first sector, number of sectors). The FPGA refuses everything outside them, so a system cannot damage the boot menu or another system's disk |
| `0x0B` | `CMD_SET_CLOCK` | Date and time for both Goldfish clocks: 8 bytes, big-endian, nanoseconds since 1970. Only while the `68030` is held |

### 6.3 First-Class Built-In Bluetooth 5.2 Architecture (`jes68k_bt.h` / `jes68k_bt_cyw43.c`)

Bluetooth on Model JES-68K is **explicitly hardware-transparent** — no 68K OS driver, stack, or ROM patch is ever required. All Classic BR/EDR (`HID Host`, `SPP RFCOMM`) and BLE 5.2 (`HOGP`, `Nordic UART Service`) pairing, bonding (up to 8 devices), reconnection, and report decoding execute natively on the RP2350B + RM2 (`CYW43439`) and merge seamlessly with wired USB HID inputs:

```mermaid
flowchart LR
    subgraph WIRELESS["Bluetooth 5.2 Classic BR/EDR + BLE (RM2 CYW43439)"]
        BT_KBD["BT Keyboards (Classic HID / BLE HOGP)"]
        BT_MS["BT Mice (Classic HID / BLE HOGP)"]
        BT_PAD["BT Gamepads (8BitDo / Xbox / DS4 / DualSense / Switch Pro)"]
        BT_SPP["Wireless Serial Console (Classic SPP / BLE NUS)"]
    end

    subgraph WIRED["Wired USB Host (FE1.1s Hub via PIO-USB)"]
        USB_HID["USB Keyboards, Mice & Gamepads"]
    end

    CORE["RP2350B Unified Input Bridge (jes68k_bt.c: OR-Merge & Canonical 12-Bit Pad Decoder)"]

    subgraph GUESTS["Presented as Native Hardware to Every 68K OS / ROM"]
        G_UNIX["NetBSD / Linux / OpenBSD / Boot Menu -> Goldfish TTY / UART"]
        G_WIN["Win311-030 -> Event Queue at 0xFF00A000"]
        G_MAC["Classic Mac IIci / System 7 -> Native Apple Desktop Bus (ADB)"]
        G_AMIGA["Amiga 3000 / AROS -> Native CIA Keyboard + JOY0DAT / JOY1DAT"]
        G_SUN["Sun-3/80 (SunOS 4.1.1) -> Native Sun Type-4 / zsc0 Serial"]
        G_GEN["Sega Genesis / Mega Drive -> Native 6-Button $A10003 / $A10005"]
        G_TI["TI-89 / TI-92 Plus -> Native TI-68k Key Matrix"]
    end

    BT_KBD --> CORE
    BT_MS --> CORE
    BT_PAD --> CORE
    BT_SPP --> CORE
    USB_HID --> CORE

    CORE -->|"serial console input"| G_UNIX
    CORE -->|"CMD_HID_EVENT (0x09)"| G_WIN
    CORE -->|"CMD_HID_INPUT (0x08)"| G_MAC
    CORE -->|"CMD_HID_INPUT (0x08)"| G_AMIGA
    CORE -->|"CMD_HID_INPUT (0x08)"| G_SUN
    CORE -->|"CMD_HID_INPUT (0x08)"| G_GEN
    CORE -->|"CMD_HID_INPUT (0x08)"| G_TI
```

### 6.4 Cold Boot, Unbrickable Recovery & MicroSD Boot Menu Sequence

```mermaid
sequenceDiagram
    participant User as User / Power-On
    participant RP as RP2350B + RM2
    participant SD as Shared microSD
    participant Flash as W25Q128 QSPI Flash
    participant FPGA as Lattice ECP5-85F
    participant CPU as MC68030RC (5V)

    User->>RP: Power-On (Q_DONE holds CPU /RESET low)
    RP->>FPGA: Boot default bitstream from W25Q128 (or reflash via SPI1 if recovery requested)
    FPGA-->>RP: FPGA_DONE = 1, SDRAM JEDEC Init Complete
    RP->>FPGA: IPC CMD_CPU_HOLD (1)
    Note over FPGA,SD: FPGA tri-states SD pins; MC68030 held in reset
    RP->>SD: Mount FAT32 & parse /JES68K/MENU.CFG
    RP->>FPGA: IPC CMD_TTY_WRITE (Render interactive Boot Menu on HDMI + RS-232 + BT SPP)
    User->>RP: Select OS/ROM via USB/BT Keyboard, Gamepad, or Serial
    RP->>SD: Stream ELF kernel / ROM / initrd (or switch ECP5 mode bitstream)
    RP->>FPGA: IPC CMD_SET_ADDR + CMD_WRITE_STREAM (DMA image + Linux/NetBSD bootinfo to SDRAM)
    RP->>FPGA: IPC CMD_SET_OVERLAY + CMD_CPU_HOLD (0)
    Note over FPGA,CPU: FPGA reclaims microSD for ld0 & releases MC68030 /RESET
    CPU->>FPGA: Fetch Reset SSP/PC & boot selected 68K OS natively
```

**Back to the menu from a running system:** `Ctrl`+`Alt`+`Home` on a keyboard for one second, `Home` on a gamepad for two seconds, or the front `SW_MODE` button. The RP2350B handles all three itself, so they work whatever the running system does. It holds the `68030`, takes the microSD card back and shows the menu; a Genesis game's battery RAM goes to the card first. If the next system needs another bitstream, loading it takes about seven seconds.

### 6.4 The Date

The clock chip `U_RTC` with its coin cell keeps UTC and the time zone (`firmware/rp2350_sysctrl/src/jes68k_rtc.c`). The boot menu shows the date; `T` on a keyboard or `X` on a gamepad opens the page that sets it. The command line on the second serial port of `J_PWR` does the same: `clock`, `clock 2026-12-29 21:45 -06:00`. Just before it starts a system, the menu passes the date on:

| System | How the date gets there | Which time |
|---|---|---|
| Linux, NetBSD | `CMD_SET_CLOCK` into the Goldfish clocks | UTC |
| Win311-030 | the same, with `clock=local` in `MENU.CFG` | local time |
| OpenBSD | `date_addr=` in `MENU.CFG`: eight bytes in memory, from which the MVME147's start-up program sets its clock | UTC |
| Genesis, TI calculators | not at all: the Genesis has no clock, and TI's own software sets the calculator's clock to zero at every cold start | |

- **While nobody has set the clock,** or if the chip does not answer, nothing is passed on. OpenBSD then starts at the date on which the card was written, the others at 1970 or what they find on their disk.
- **It goes one way.** A date that is set inside a running system lasts until that system ends; the clock chip keeps its own.
- **Summer time** is a change of the zone, by hand.

---

## 7. Companion Dock: JES-DG64 64-Pin Sega Genesis USB-C Reader

To dump and run authentic physical Sega Genesis / Mega Drive cartridges without compromising the mainboard's compact 6-layer layout, Model JES-68K pairs with the external **`JES-DG64`** companion dock ([`hardware/cart_dock_genesis/`](hardware/cart_dock_genesis/) & [`firmware/cart_dock_genesis/`](firmware/cart_dock_genesis/)).

| Subsystem | Specification |
|---|---|
| **PCB** | `118.0 × 68.0 mm`, 4-layer FR-4, EDAC `345-064-520-201` 64-pin edge connector (`2.54 mm` pitch) |
| **Controller** | `RP2350B` (QFN-80) speaking USB CDC/Vendor over rear USB-C to mainboard `J_ACC` |
| **5 V / 3.3 V Translation** | `2× SN74LVCH16T245` (`U_LS_A`/`U_LS_D`) + `1× SN74LVC16T245` (`U_LS_AUX`, non-bus-hold, all `Ioff` protected) + `2× SN74AHCT574` address latches for full 24-bit word-addressed Genesis ROM (`A[23:1]`) + 16-bit data (`D[15:0]`) |
| **SRAM-Safe Power Gating** | Software-switched `AP2171WG-7` 5 V cartridge rail is meant to prevent battery-backed SRAM corruption on hot insertion/removal; the dock's firmware drives all strobes before the 5 V come and until they are gone, and cuts them at once when a cartridge is pulled (`JECD_CMD_POWER_OFF` or the ACTION button before ejecting) |
| **Framing Protocol (`JECD`)** | Shared across the JES family (`0x01=NES72`, `0x02=SMS50`, `0x03=GENESIS64`): `[0..3]="JECD"`, `[4]=cmd`, `[5]=status`, `[6..7]=len (LE <= 1024)`, `[8..N]=payload`, `[N+1..N+2]=CRC-16/CCITT-FALSE` |
| **Supported Commands** | `0x01 PING`, `0x02 PROBE_CART` (parses `$0100` Sega header/checksum/SRAM range), `0x03 READ_ROM`, `0x04 READ_SRAM`, `0x05 WRITE_SRAM`, `0x06 POWER_OFF` |

---

## 8. Multi-System Target Matrix (9 68K Worlds)

Model JES-68K has nine distinct 68000/68030 computing environments. **All nine run in the C11/WebAssembly emulator. The FPGA designs cover seven of them so far:** Linux, NetBSD, OpenBSD, Win311-030, Genesis games, TI calculators and the Mac IIci start in the full-board simulation (`make test-cosim-linux`, `test-cosim-netbsd`, `test-cosim-mvme`, `test-cosim-win311`, `test-cosim-genesis`, `test-cosim-ti`, `test-cosim-mac`). SunOS and the Amiga need chipset logic that has not been written for the FPGA yet ([plan](docs/07-fpga-systems-plan.md)), and no board has been built. On the board the real `MC68030` + `MC68882` run the software of every system; the FPGA is the rest of the machine.

| # | System / OS | CPU / MMU / FPU Mode | Video & Audio | Storage, Network & Input |
|---|---|---|---|---|
| **1** | **NetBSD 11 (`virt68k`)** | `MC68030` + PMMU + `MC68882` | `640×480` HDMI VT100 (`gftty0`) + Cisco RS-232 | `ld0` microSD (`virtio-blk`), dual `vioif0`/`vioif1` 100M Ethernet, USB/BT kbd |
| **2** | **Linux 6.12 LTS (`m68k virt`)** | `MC68030` + PMMU + `MC68882` | `640×480` HDMI VT100 (`gftty0`) + Cisco RS-232 | `virtio-blk` / initramfs, dual `virtio-net` 100M Ethernet, USB/BT kbd |
| **3** | **OpenBSD 5.5 (`mvme68k`)** | `MC68030` + PMMU + `MC68882` (MVME147) | PCC + `Z8530` SCC Serial (`115200 8N1`) | `WD33C93` SCSI + `Am7990` LANCE Ethernet + `MK48T02` NVRAM/RTC |
| **4** | **SunOS 4.1.1 (`Sun-3/80`)** | `MC68030` + PMMU + `MC68882` (Sun-3x) | `bwtwo` Monochrome Framebuffer + `Z8530` (`zsc0/zsc1`) | `ESP` (`NCR53C90`) SCSI + `LANCE` Ethernet + Sun Type-4 Kbd/Mouse |
| **5** | **Classic Mac IIci (System 7)** | `MC68030` + PMMU + `MC68882` | `640×480` NuBus/RBV Framebuffer + ASC Audio | `NCR5380` SCSI Disk + Native ADB Keyboard & Mouse (via BT/USB) |
| **6** | **Commodore Amiga 3000 (ECS)** | `MC68030` + PMMU + `MC68882` | ECS Denise/Agnus `640×480` + Paula 4-Ch Audio | Kickstart/AROS ROM + Floppy/Hardfile + CIA Kbd + `JOY0`/`JOY1` Mouse/Gamepad |
| **7** | **Sega Genesis / Mega Drive** | `MC68030`, its bus slowed to the speed of the console's 7.67 MHz `68000` + Z80 in the FPGA (emulator: `68000`) | VDP (`320×224`) + YM2612 FM + SN76489 PSG | Cartridge ROM (`JES-DG64` dock or microSD) + Dual 6-Button BT/USB Gamepads |
| **8** | **Win311-030** (our Windows 3.11 for the 68030) | `MC68030` + `MC68882` | `640×480` true-color graphics screen (`0xFF00_A000`) | `ld0` microSD (FAT16 partition), keyboard and mouse through the event queue |
| **9** | **TI-89 / TI-92 Plus CAS** | `MC68030` in place of the calculator's 10–12 MHz `68000` (emulator: `68000`) | `160×100` / `240×128` LCD Framebuffer | Flash ROM + Native TI-68k Key Matrix (Clickable Keypad + BT/USB Kbd) |

---

## 9. Industrial Design & Mechanical Architecture

Both the console and cartridge dock enclosures are designed parametrically in OpenSCAD ([`enclosures/jes68k_console_case.scad`](enclosures/jes68k_console_case.scad), [`enclosures/jes_dg64_dock_case.scad`](enclosures/jes_dg64_dock_case.scad)) following the **1984–1990 Frog Design "Snow White" Mini Macintosh IIci** aesthetic:

| Mechanical Attribute | Model JES-68K Console | JES-DG64 Companion Dock |
|---|---|---|
| **Outer Envelope** | `160.0 × 134.6 × 38.0 mm` (`2.5 mm` corner fillets) | `130.8 × 74.6 × 31.0 mm` (`2.5 mm` corner fillets) |
| **Colorway** | 1987 Mac Platinum (`[0.85, 0.83, 0.79]`) + unbroken 360° Matte Charcoal accent band (`z = 26.2..28.0 mm`) | Matching Mac Platinum + unbroken 360° Matte Charcoal accent band (`z = 16.0..17.6 mm`) |
| **Closure & Serviceability** | 4× M3 bottom counterbored through-bolts (`H1..H4` → top M3 heat-set inserts) + continuous interlocking stepped seam lip (`z = 15.5 mm`) | 4× M3 fasteners (2 rear via `H1/H2` + 2 mid-side perimeter bosses) + interlocking seam lip (`z = 13.8 mm`) |
| **Flush Port Engineering** | Tight `0.7 mm` front/rear PCB clearance + local `1.4 mm` rear fascia (`1.0 mm` microSD bay) so USB-C, HDMI, 3.5 mm audio, and microSD seat flush without recess traps | `0.7 mm` rear clearance + `1.3 mm` USB-C fascia; lowered `z = 12.2 mm` cartridge well floor for deep-skirt EA/Genesis cartridges |
| **Cooling & Tactile UI** | Top pierced `2.0 mm` convection slots on `10 mm` pitch directly over `MC68030`, `MC68882`, `ECP5-85F`, and SDRAM; 5× `3.2 mm` acrylic light pipes + 2× captive tactile plungers | 3× top `3.2 mm` status light pipes + 2× rear captive plungers (`BOOTSEL`, `ACTION`) |

---

## 10. C11 / WebAssembly Emulator & Virtual Verification Stack

To validate every software layer and every physical hardware pin prior to PCB fabrication, the repository maintains a **unified C11/WASM emulator** and a **5-stage automated verification & full-board co-simulation pipeline**.

### 10.1 Unified C11 / WebAssembly Console (`emulator/`)

* **Core Engine:** `Musashi` `MC68030` + full software `PMMU` + `MC68882` FPU (`emulator/third_party/musashi/`), compiled cleanly to both native host binaries and WebAssembly (`emulator/web/jes68k.wasm` via Emscripten `-O3`).
* **Hardware Parity:** [`emulator/src/jes68k_soc.c`](emulator/src/jes68k_soc.c) and [`emulator/src/jes68k_virtio.c`](emulator/src/jes68k_virtio.c) implement the exact physical memory map, 6× Goldfish PICs, 2× RTCs, DMA TTY, and VirtIO-MMIO v2 devices of `rtl/jes68k_ecp5_top.v`, plus dedicated system modules for `Mac IIci`, `Sun-3/80`, `MVME147`, `Amiga 3000`, `Sega Genesis` (with Z80, YM2612, SN76489), and `TI-89/92+`.
* **Live Networking:** Virtual `vioif0`/`vioif1` Ethernet bridges cleanly over a WebSocket frame relay (`emulator/src/jes68k_net.c`) to real TCP/IP networks in the browser console.

### 10.2 5-Stage Verification & Full-Board Co-Simulation (`Makefile`)

```mermaid
flowchart TD
    S1["Stage 1: Firmware Unit Suites (make test-fw) — RP2350B Boot, FAT32, W25Q, HID, BT 5.2, Menu, Bootinfo, JES-DG64 JECD"]
    S2["Stage 2: Native C11 SoC & Multi-OS Tests (make test-emu) — virt68k, Linux/NetBSD Boot, Mac, Sun3x, Amiga, Genesis, TI-68k, MVME147"]
    S3["Stage 3: 14x Icarus Verilog RTL Testbenches + Yosys ECP5 Synthesis (make test-rtl) — Bridge, 2x CDC, BootROM, Modes, Dual Eth, SDRAM, Graphics & Input, SD Block, HDMI, IPC, CPU Clock; Older Machines' Chips: make test-genesis, test-ti, test-mvme, test-mac"]
    S4["Stage 4: Hardware PCB & Pinout Red-Team Audit (make test-hw) — KiCad DRC + 205/205 LPF Parity + Every-IC Net Verification (verify_all_ics.py)"]
    S5["Stage 5: Full-Board 205-Pin Co-Simulation (make test-cosim) — Verilator jes68k_ecp5_top.v + Virtual MC68030, MC68882 and Other Chips + Real ARM Cortex-M33 QEMU"]

    S1 --> S2 --> S3 --> S4 --> S5
```

**Stage 5 (`make test-cosim`) — Near-1:1 Full-Board Virtual Hardware Stack ([`cosim/`](cosim/)):**
1. **Verilator 205-Pin Board Testbench ([`cosim/jes68k_board_tb.v`](cosim/jes68k_board_tb.v) + [`cosim/jes68k_full_cosim.cpp`](cosim/jes68k_full_cosim.cpp)):** Compiles the FPGA's top level `rtl/jes68k_ecp5_top.v` (only its PLL is replaced by the test bench's clocks) and wires all 205 pins to models of the other chips:
   * A virtual MC68030 and a virtual MC68882 ([`cosim/chips/`](cosim/chips/)), written from Motorola's manuals: bus cycles with the data sheet's delays, prefetching, both caches, MMU table searches, the coprocessor's dialogue. They are test equipment only; what they cannot show is listed in [`cosim/README.md`](cosim/README.md)
   * `2× AS4C32M16SB-7TCN` 128 MB 32-bit SDRAM IC model (exact JEDEC init, 4-bank × 8192-row state machine, CL=2 pipeline, active-high DQM checks)
   * Real RP2350B C11 firmware (`jes68k_boot`, `jes68k_fat32`, `jes68k_w25q`, `jes68k_bt`, `jes68k_menu`) driving physical Bank 8 IPC SPI & shared microSD pins
   * Shared Hirose microSD SPI SDHC card IC model (`CMD0/8/55/41/58/17/24`)
   * `W25Q128JVSIQ` 16 MB QSPI Flash IC model
   * Dual `LAN8720A` 100BASE-TX RMII PHY + shared Clause-22 MDIO models
   * Full-duplex `115200 8N1` UART transceiver, live HDMI pixel monitor, and continuous 3.3 V bus-contention assertions — with the FPGA's unmodified RTL, NetBSD goes from the SD card's boot menu to its login (`make test-cosim-netbsd`), Linux 6.12 to its shell (`make test-cosim-linux`) and Win311-030 to its desktop (`make test-cosim-win311`). `make test-cosim-genesis` does the same with the Genesis bitstream's RTL: menu, SD card, cartridge dock, game, joypad, sound at the DAC's pins, battery saves and the way back to the menu; `make test-cosim-ti` with the calculators': menu, software from the SD card, keys, what the user archives, and back; `make test-cosim-mac` with the Macintosh's: menu, ROM from the SD card, picture, keyboard, mouse, disk, saved settings, and back. The Windows run starts from a card image with the real boot menu, compares every pixel sent to HDMI with the picture in memory, and starts a program with mouse and keyboard.
2. **Real ARMv8-M Cortex-M33 Firmware Verification (`QEMU mps2-an505`):** Cross-compiles the actual RP2350B & `JES-DG64` C11 firmware modules with `arm-none-eabi-gcc -mcpu=cortex-m33 -march=armv8-m.main+fp+dsp`, executes them inside QEMU Cortex-M33, and audits the flashable `build/jes68k_sysctrl.uf2` & `build/jes_dg64_dock.uf2` binaries via `picotool`.

---

## 11. Repository Map

| Directory / File | Contents |
|---|---|
| [`hardware/`](hardware/) | Programmatic KiCad 10 6-layer mainboard generator ([`build_jes68k_pcb.py`](hardware/build_jes68k_pcb.py)), [`jes68k_rev01.kicad_pcb`](hardware/jes68k_rev01.kicad_pcb), [`jes68k_rev01.lpf`](hardware/jes68k_rev01.lpf), [`jes68k_rev01_pinout.json`](hardware/jes68k_rev01_pinout.json), [`verify_all_ics.py`](hardware/verify_all_ics.py), Gerber/BOM/CPL fabrication exports, and [`cart_dock_genesis/`](hardware/cart_dock_genesis/) (`JES-DG64` 4-layer PCB) |
| [`rtl/`](rtl/) | Synthesizable Lattice ECP5-85F Verilog RTL ([`jes68k_ecp5_top.v`](rtl/jes68k_ecp5_top.v), [`jes68k_m68030_virt68k_bridge.v`](rtl/jes68k_m68030_virt68k_bridge.v), SDRAM, VirtIO-MMIO block/dual-net, HDMI VT100, graphics screen and input queue, I2S audio, IPC loader, CPU clock output) + 14 Icarus Verilog testbenches |
| [`firmware/rp2350_sysctrl/`](firmware/rp2350_sysctrl/) | RP2350B system controller Pico SDK firmware: FPGA loader, FAT32, W25Q flash, MicroSD Boot Menu, USB HID, CLI, and **RM2 CYW43439 Bluetooth 5.2** stack ([`jes68k_hw.h`](firmware/rp2350_sysctrl/include/jes68k_hw.h), [`jes68k_bt.h`](firmware/rp2350_sysctrl/include/jes68k_bt.h)) |
| [`firmware/cart_dock_genesis/`](firmware/cart_dock_genesis/) | `JES-DG64` RP2350B cartridge reader firmware & [`jecd_protocol.h`](firmware/cart_dock_genesis/include/jecd_protocol.h) framing layer |
| [`boot/m68k_bootrom/`](boot/m68k_bootrom/) | `m68k` bootinfo ABI generator & unit tests (`NetBSD/virt68k` & `Linux m68k` boot records) |
| [`emulator/`](emulator/) | Unified C11 / WebAssembly multi-system emulator (Musashi 68030+68882, 9 target systems, VT100, Z80/YM2612/PSG, WebSocket networking, browser UI) |
| [`cosim/`](cosim/) | Full-board 205-pin Verilator + external IC co-simulation harness ([`jes68k_full_cosim.cpp`](cosim/jes68k_full_cosim.cpp)) & bare-metal ARM Cortex-M33 QEMU verification suite |
| [`enclosures/`](enclosures/) | Parametric OpenSCAD Snow White enclosures for [Model JES-68K](enclosures/jes68k_console_case.scad) and [JES-DG64](enclosures/jes_dg64_dock_case.scad) + STL exports |
| [`docs/`](docs/) | Deep-dive design documents: prior art, modern architectures, industrial design, hardware BOM, bring-up guide, and WASM emulator architecture |
| [`Makefile`](Makefile) | Single-entry build & verification workflow (`bitstream`, `fw`, `wasm`, `test`, `test-cosim`) |
