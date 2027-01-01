# 04 — Model JES-68K (`jes68k`) Rev 0.1 Hardware Architecture, Pinout & Turnkey BOM

**Target Form Factor:** Form Factor A — Mini **Macintosh IIci** horizontal desktop (`150.0 × 128.0 mm` 6-layer PCB inside `~160 × 138 × 38 mm` Frog Design Snow White shell)  
**Target Compute Architecture:** **Path 1** — Physical socketed **Motorola `MC68030RC` (PGA-128)** + **Motorola `MC68881RC` / `MC68882RC` FPU (PGA-68)** + **Lattice ECP5 `LFE5U-85F-8BG381I`** (`caBGA-381`, 0.8 mm pitch, drop-in compatible with `-8BG381C`/`-6BG381I`/`-6BG381C`) + **128 MB 32-bit SDRAM** + **`RP2350B`** System/USB Host Coprocessor + **Raspberry Pi RM2 (`CYW43439`) Bluetooth 5.2**  
**Primary OS & Retro Modes (Bitstream-Selectable from microSD):**
1. **`NetBSD/virt68k` (NetBSD 11 `M68030`):** Physical `MC68030RC` + real 68030 MMU running Goldfish PIC/TTY/RTC + VirtIO-MMIO (`virtio-blk` microSD, `virtio-net` 100 Mbit RMII Ethernet, `virtio-input` USB HID, HDMI framebuffer).
2. **Classic Macintosh (`System 7.1–7.5.5` / `Mac OS 8.1` + `NetBSD/mac68k`):** Physical `MC68030RC` + real 68030 MMU running a Macintosh II / SE/30 memory map (VIA, SCC, SCSI-over-SD, 256-color `640×480` QuickDraw on HDMI, ASC audio on HDMI + 3.5 mm jack, NuBus/SONIC Ethernet on RJ45).
3. **Sega Genesis / Mega Drive:** the real `MC68030RC` runs the game, slowed to about the pace of the original 7.67 MHz 68000 by wait states; the ECP5 is the rest of the console: VDP, Z80, `YM2612`, `SN76489` and joypad ports, with the `J_ACC` USB-C `JES-DG64` 64-pin Genesis cart dock.
4. **TI-89 / TI-92 Plus / Voyage 200:** `68000` CAS calculator mode (`160×100` 4× or `240×128` 2× HDMI + temporal grayscale + virtual link-port `.89z`/`.92p`/`.9xz` loading + 1-bit PWM audio).

---

## 1. System Block Diagram

```mermaid
flowchart TB
  subgraph CPU["5V Vintage Compute Bay (Left)"]
    M68K["MC68030RC (PGA-128 Socket, DNP/TH)\n25–50 MHz 32-Bit CPU + Real MMU"]
    FPU["MC68881RC / MC68882RC (PGA-68 Socket, DNP/TH)\n32-Bit Floating-Point Coprocessor (CpID=1)\n+ 3x MC74ACT138 Decode/SENSE + MC74ACT08 Combiner"]
    LS["5x SN74LVCH16T245 + 1x SN74LVC16T245 (TSSOP-48)\n5V <-> 3.3V Level Shifters (Ioff)\n+ 2x 74AHCT1G125 CLK + 2x BSS138 RST/HALT"]
    M68K <--> FPU
    M68K <--> LS
  end

  subgraph CORE["3.3V Gate-Level Core (Center + Right)"]
    FPGA["Lattice LFE5U-85F-8BG381I\n(caBGA-381, 0.8mm, 205 User I/Os)"]
    SDRAM["2x AS4C32M16SB-7TCN (TSOP-54)\n128 MB 32-Bit SDRAM, 143 MHz grade"]
    OSC["ASE-50.000MHZ + 553MLFT\n1:4 50 MHz Master / RMII Clock"]
    KEEP["ASE-50.000MHZ + SN74LVC1G80\nCPU clock while the FPGA is silent"]
    FLASH["W25Q128JVSIQ\n16 MB QSPI Config Flash"]
    FPGA <--> SDRAM
    OSC --> FPGA
    KEEP --> LS
    FLASH <--> FPGA
  end

  subgraph REAR["Rear Panel I/O (Top Edge, y = BY0)"]
    HDMI["HDMI Type-A\n(Video, no sound yet:\nuse the 3.5 mm jack\nULX3S LVCMOS33D Pairs)"]
    AUDIO["3.5 mm Stereo Jack\nPCM5102A I2S DAC +\nTPA6132A2 Headphone Amp"]
    ETH["RJ45 100Mbit LAN\nLAN8720A RMII PHY +\nHR911105A MagJack"]
    USBA["Dual Stacked USB-A Host\n(Keyboard, Mouse, Storage)"]
    JACC["USB-C J_ACC Host\n(JES-DG64 Genesis Dock)"]
    USBPWR["USB-C 5V/3A Power + Debug\n(RP2350B Native USB CDC/UF2)"]
  end

  subgraph FRONT["Front Panel & System Management (Bottom Edge, y = BY1)"]
    RP["RP2350B (QFN-80) System Controller\nFPGA Bitstream Loader, PIO-USB Host,\nEDID/DDC, Console UART"]
    RTC["U_RTC RV-3028-C7 Clock\n+ CR2032 in J_BAT"]
    HUB["FE1.1s (SSOP-28)\n4-Port USB 2.0 Hub"]
    SD["Hirose DM3AT microSD\n(4-Bit SDIO directly to FPGA)"]
    LEDS["Front Light-Pipes & Tactile Switches\nPWR / 68K / Z80 / LAN + RST / MODE"]
  end

  LS <--> FPGA
  FPGA --> HDMI
  FPGA --> AUDIO
  OSC --> ETH
  FPGA <--> ETH
  FPGA <--> SD
  FPGA <--> RP
  RP <--> HUB
  HUB --> USBA
  HUB --> JACC
  USBPWR <--> RP
  RP --> LEDS
  RP <--> RTC
```

---

## 2. PCB Stackup & Manufacturing Rules (PCBWay 6-Layer Standard FR4)

Using a **standard PCBWay 6-layer FR4 stackup** (`1.6 mm` total thickness, `0.10 mm` / 4 mil min trace & space, `0.20 mm` drill / `0.40 mm` pad through-vias) completely eliminates expensive blind/buried microvias for the `0.80 mm` pitch `caBGA-381` FPGA:

| Layer | Name | Role |
|---|---|---|
| L1 | `F.Cu` | Top components, BGA outer-row fanout, short ends of the fast pairs (HDMI, USB and Ethernet run mainly on `In2.Cu` and `In3.Cu`) |
| L2 | `In1.Cu` | Solid **GND** reference plane (unbroken under HDMI, Ethernet, USB, BGA, SDRAM) |
| L3 | `In2.Cu` | High-speed horizontal bus routing (`MC68030` `A[31:0]`/`D[31:0]`, SDRAM, BGA inner rows) |
| L4 | `In3.Cu` | High-speed vertical bus routing (BGA inner rows, level-shifter & RP2350B buses) |
| L5 | `In4.Cu` | Solid **+3V3** power plane (`LT_POWER`, unbroken under BGA, SDRAM, RP2350B, level shifters) |
| L6 | `B.Cu` | Bottom signal routing, BGA escape & post-route `1 oz` high-current copper floods (`+1V1` L-flood from `L2` to `U2`, `+5V` flood under `U1`) |

- **Board Dimensions:** `150.0 × 128.0 mm`, `3.0 mm` corner radius, 4× M3 mounting holes (`3.2 mm` drill, `6.0 mm` annular courtyard) at `5.5 mm` corner insets matching the Snow White Form Factor A bottom tray.
- **PCBWay Turnkey Assembly:** 100% SMD components on **Top side (`F.Cu`)** (single-sided turnkey SMT). Only the `MC68030RC` **PGA-128 socket** (`U1`), the `MC68881RC`/`MC68882RC` **PGA-68 FPU socket** (`U_FPU`, both marked `DNP` for SMT / TH hand-solder), TH rear connectors (`J_ETH`, `J_ETH1`, `J_CON`, `J_USBA`) and the four pin headers (`J_JTAG`, `J_SWD`, `J_UART`, `J_BOOT`) are through-hole. PCBWay fits all of them except the two sockets. There are no parts on the bottom side.

---

## 3. Power Distribution Tree (5 V / 3 A USB-C Input)

Power enters through `J_PWR` (Rear USB-C, `5.1 kΩ` CC1/CC2 pull-downs routed to `RP2350B` `GPIO42`/`GPIO43` ADCs for source-current sensing, enforcing strict `5.0 V` up to `3.0 A` = `15 W`) via a `3.5 A` `1812` resettable polyfuse (about `2.4 A` at 50 °C) (`F1`, `1812L350SLPR`), pre-fuse TVS (`D_ESD_PWR`), and continuous 1 oz `B.Cu` `VBUS_RAW`/`+5V` copper pours:

| Rail | Regulator | Package | Target Load | Notes |
|---|---|---|---|---|
| **`+5V`** | Direct USB-C VBUS (`1812L350SLPR` `3.5 A` fused, 1 oz `B.Cu` pour) | — | `MC68030RC` (~1.3 W), `MC68882RC` FPU (~0.75 W), `U_LS6` `VCCB`, FPU 74AHCT glue, `AP2171` (`J_ACC`) + 2× `AP2151` (`500 mA` USB-A), `AP2331SA-7` (`HDMI_5V`) | Continuous 1 oz `B.Cu` pour from `J_PWR` → `F1` → bucks → `U1`/`U_FPU` |
| **`+3V3`** | `AP63300WU-7` (3.0 A Adj. Buck, `31.6 kΩ / 10 kΩ = 3.328 V`, `47 pF` `Cff`) | `TSOT-23-6` | ECP5 `VCCIO0..8`, 2× `AS4C32M16SB-7TCN` SDRAM (240 mA max in bursts, 300 mA max while refreshing), `RP2350B` (`SC1510-A4`), `RM2` BT 5.2, `LAN8720A` digital, `W25Q128`, microSD, `VCCA` of `U_LS1`–`U_LS6` and `VCCB` of `U_LS1`–`U_LS5` | `3.3 µH` Bourns `SRP5030T-3R3M` (`8 A` $I_{\text{sat}}$, 0 vias on `SW_3V3`) |
| **`+1V1`** | `AP63200WU-7` (Adj. 1.10 V / 2 A Buck, `+3V3`-sequenced `EN`, `68 pF` `Cff`) | `TSOT-23-6` | ECP5 `VCC` core (20 balls, `1.045–1.155 V`) | `R_FB_TOP = 3.74 kΩ`, `R_FB_BOT = 10.0 kΩ` → `1.0992 V` (`V_FB = 0.800 V`), `3.3 µH` `SRN4018-3R3M`, `B.Cu` `1 oz` flood |
| **`+2V5`** | `AP2112K-2.5TRG1` (2.5 V / 600 mA LDO) | `SOT-23-5` | ECP5 `VCCAUX` (4 balls, PLLs & config) | Fed from `+3V3` with `1 µF` input/output caps |
| **`+3V3_ETH`** | `FB_ETH` (`BLM18PG121SN1D`, `120 Ω / 2 A`) | `0603` | Dual `LAN8720A` (`VDD1A`/`VDD2A`) + dual `HR911105A` (`TCT`/`RCT` + green LEDs) | Ferrite-filtered from `+3V3` (`10 µF` `C_ETH_BULK`); tracks `VDDIO` ramp for `nINTSEL` and keeps `U_LDO33A` cool |
| **`+3V3_ANA`** | `AP2112K-3.3TRG1` (3.3 V / 600 mA LDO) | `SOT-23-5` | `PCM5102A` (`AVDD`/`CPVDD`), `TPA6132A2` (`VDD`) (~55 mA audio-only) | Fed from `+5V` for clean PSRR isolation from digital buck noise |

---

## 4. Verified `MC68030RC` (PGA-128), `MC68881/68882` FPU (PGA-68) & Level-Shifter Architecture

All 128 `MC68030RC` PGA coordinates (`A1..N13`, omitting `I`, Motorola Case `789C-01`, `2.54 mm` pitch) were transcribed and verified directly from **Motorola `MC68030UM` Section 14.2 (p. 14-2) & Table 12-7 (p. 12-46)**. All 68 `MC68881RC`/`MC68882RC` FPU PGA coordinates (`A1..K10`, omitting `I`, Motorola Case `765A-03`, `2.54 mm` pitch) were transcribed and verified directly from **Motorola/Freescale `MC68881UM` Section 13.2 (p. 13-2), Table 9-2, Table 9-4, & Figure 11-1**. Top-view PCB orientation (`F.Cu`) places beveled index corner **`A1` at Top-Left** on both sockets!

### Physical `MC68881RC` / `MC68882RC` FPU Coprocessor Interface (`U_FPU`, 5 V Bus)
- **32-Bit Mode Strapping (Table 9-2 & Fig. 11-1):** `A0` (`H3`) and `~SIZE` (`F1`) strapped HIGH to `+5V`; full 32-bit `CPU_D[31:0]`, `CPU_A[4:1]`, `~AS`, `~DS`, `R/W`, and `~RESET` connect directly to `U1` on the 5 V side (zero extra FPGA pins!).
- **Combinational CpID=1 Chip Select (`U_FPU_DEC1` + `U_FPU_DEC2`, 2× `MC74ACT138DTR2G`):** Decodes `FC[2:0]=111`, `A[19:16]=0010`, `A[15:13]=001`, `~RESET=1` cleanly into `FPU_CS_N` before `~AS` falls (exact §9.5 timing). Meanwhile the ECP5 bridge tri-states `U_LS1`/`U_LS2` (`FPGA_DATA_OE_N=1`) on CpID=1 cycles so zero 5 V bus contention occurs.
- **Zero-Contention `~DSACK0`/`~DSACK1`/`~BERR` Combiner (`U_FPU_COMB`, `MC74ACT08DTR2G`):** Combines `DSACK0_FPGA_N & FPU_DSACK0_N`, `DSACK1_FPGA_N & FPU_DSACK1_N`, and `BERR_FPGA_N & FPU_ABSENT_BERR_N` with `1.5 kΩ` (`R_AS_PU`) / `10 kΩ` pull-ups paired with non-bus-hold `SN74LVC16T245DGGR` on `U_LS6` so neither `U_LS6` nor `U_FPU` can ever fight.
- **Automatic Empty-Socket Detection (`U_FPU_DEC3`, `MC74ACT138DTR2G`, Motorola Fig. 9-2):** Uses `U_FPU` pin `B4` (`~SENSE`, internally grounded when a chip is inserted, pulled HIGH via `10 kΩ` `R_FPU_SENSE` when empty) to assert `CPU_BERR_N` automatically on FPU probes if `U_FPU` is unpopulated — zero jumpers required!
- **Matched Clock (`U_FPU_CLKBUF`, `SN74AHCT1G125DBVR` + `33 Ω` `R_FPU_CLK`):** Dedicated phase-locked 5 V CMOS clock buffer driven from `FPGA_CPU_CLK`. Always on, like `U_CLKBUF`.

### Level-Shifter Allocation (`5× SN74LVCH16T245DGGR` + `1× SN74LVC16T245DGGR`, TSSOP-48)
Each `SN74LVC(H)16T245DGGR` ties **`VCCA = +3V3`** (FPGA Port A + control pins `1DIR/2DIR/1OE#/2OE#`!) and **`VCCB = +3V3` on `U_LS1`–`U_LS5`, `+5V` on `U_LS6`** (`MC68030RC` Port B!), giving straight-across flow-through routing and `Ioff` partial-power-down isolation (`U_LS6` uses the non-bus-hold `SN74LVC16T245DGGR` variant so 5 V pull-ups never fight `900 µA` bus-hold circuits). The `MC68030` and `MC68882` guarantee only 2.4 V for a high: with `+5V` on `VCCB` these inputs would need 3.5 V, with `+3V3` they need 2.0 V, and they still accept 5 V signals. `U_LS6` only drives the CPU:

| Ref | Direction (`1DIR`/`2DIR`) | `/OE` Control | Signals Translated (`16 channels` each) |
|---|---|---|---|
| **`U_LS1`** | Dynamic (`FPGA_DATA_DIR`) | `FPGA_DATA_OE_N` | Bidirectional **`D[15:0]`** |
| **`U_LS2`** | Dynamic (`FPGA_DATA_DIR`) | `FPGA_DATA_OE_N` | Bidirectional **`D[31:16]`** |
| **`U_LS3`** | Fixed `LOW` (`B→A`, 5V→3.3V) | `LS_ADDR_OE_N` (ON a few ms after `+1V1`) | CPU Out **`A[15:0]`** |
| **`U_LS4`** | Fixed `LOW` (`B→A`, 5V→3.3V) | `LS_ADDR_OE_N` (ON a few ms after `+1V1`) | CPU Out **`A[31:16]`** |
| **`U_LS5`** | Fixed `LOW` (`B→A`, 5V→3.3V) | `GND` (Always ON) | CPU Out ctrl (14): `R/W`, `~AS`, `~DS`, `SIZ0`, `SIZ1`, `FC0`, `FC1`, `FC2`, `~RMC`, `~BG`, `~CBREQ`, `~ECS`, `~CIOUT`, `~IPEND` (2 spare tied GND on B-side) |
| **`U_LS6`** | Fixed `HIGH` (`A→B`, 3.3V→5V) | `FPGA_NOT_DONE` (Hi-Z until FPGA configured) | FPGA→CPU ctrl (12): `~DSACK0`, `~DSACK1`, `~STERM`, `~BERR`, `~IPL0`, `~IPL1`, `~IPL2`, `~BR`, `~BGACK`, `~AVEC`, `~CIIN`, `~CBACK` (4 spare tied GND on A-side) |

- **`CLK` (`E1`):** Driven by dedicated 5 V CMOS buffer **`U_CLKBUF` (`SN74AHCT1G125DBVR`)** from `FPGA_CPU_CLK`. Its `OE#` is tied to `GND`, so it is always on.
- **A clock that never stops (`Y4`, `U_KEEPCLK`, `R_KEEPCLK`):** a `68030` may be damaged if its clock stops while it has power. The FPGA drives `FPGA_CPU_CLK` only after its PLL has locked. While the FPGA is empty, resetting or being reprogrammed, a second `50 MHz` oscillator (`Y4`), halved by `U_KEEPCLK` (`SN74LVC1G80DBVR`, never a `1G79`), supplies `25 MHz` through `330 Ω` (`R_KEEPCLK`). The FPGA overrules the `330 Ω` as soon as it drives. `10 kΩ` `R_CLK_PD` keeps the net low until `Y4` has started.
- **FPGA Power-On Protection (`Q_LSOE`):** `+3V3` comes up about 5 ms before the FPGA's `+1V1`. In that time a driven pin on the FPGA's left side (bank 7) has a low-impedance path to its neighbour, and Lattice warns of possible damage (`FPGA-DS-02012`, section 3.6). TI also wants the shifters off until their supplies are stable (`SCES635B`, section 11). So `R_LSOE_PU` (`10 kΩ` to `+3V3`) keeps `U_LS3` and `U_LS4` off, and `Q_LSOE` (`MMBT3904WT1G`) switches them on 3 to 12 ms after `+1V1`; `R_LSOE_B` (`10 kΩ`) and `C_LSOE` (`1 µF`) make the delay. `U_LS1` and `U_LS2` stay off until the FPGA runs, held by `R_DATA_OE` (`1 kΩ`, because the FPGA pin may draw up to `1 mA` before `+1V1` is there). Calculated and simulated, not yet tried on hardware.
- **Open-Drain Bidirectional `~RESET` (`F12`) & `~HALT` (`H2`) + Unconfigured-FPGA Guard:** Translated with discrete `BSS138LT1G` N-MOSFET open-drain level shifters (`Q1`, `Q2`) with `4.7 kΩ` pull-ups on both sides. While ECP5 `DONE` is LOW, `Q_DONE` drives `FPGA_NOT_DONE` HIGH, activating `Q_RST_HOLD` & `Q_HALT_HOLD` to hold the `MC68030RC` cleanly in `~RESET` + `~HALT` and tri-stating `U_LS6` until configuration succeeds. The clock keeps running all the while.
- **`~CDIS` (`H12`) & `~MMUDIS` (`F13`):** Pulled HIGH to `+5V` via `4.7 kΩ` (on-chip caches & MMU enabled by default for `NetBSD/virt68k` and Mac OS).
- **`NC` pins (`K5`, `F4`, `F10`, `E12`, `D5`):** Left strictly unconnected per Motorola footnote `*NC — Do not connect`.

---

## 5. Lattice ECP5 `LFE5U-85F-8BG381I` Bank & Floorplan Allocation

Total User I/Os on `caBGA-381`: **205** (used: **205 / 205**). Every bus exits the physical side of the BGA facing its destination chips:

| ECP5 Bank | Physical Side | Voltage | I/Os | Assigned Subsystems |
|---|---|---|---|---|
| **Bank 7 (`PL`)** | Left-Top (`A..H, 1..5`) | `+3V3` | 32 / 32 | `MC68030` **`A[31:0]`** (via `U_LS3`/`U_LS4`) |
| **Bank 6 (`PL`)** | Left-Mid (`F..P, 1..5`) | `+3V3` | 33 / 33 | **`G2` (`CLK_50M` PCLK)** + `MC68030` **`D[31:0]`** (via `U_LS1`/`U_LS2`) |
| **Bank 0 (`PT`)** | Top-Left (`A..E, 6..11`) | `+3V3` | 27 / 27 | `MC68030` CPU→FPGA ctrl (14) + FPGA→CPU ctrl (12) + `DATA_DIR` (1) |
| **Bank 1 (`PT`)** | Top-Right (`A..E, 11..20`) | `+3V3` | 33 / 33 | **HDMI TMDS** (`LVCMOS33D`, ULX3S-verified `A16/B16`, `A14/C14`, `A12/A13`, `A17/B18` = 8) + **Dual 100 Mbit Ethernet RMII** (`U_ETH` `PHYAD=0` + shared MDIO/RST = 10; `U_ETH1` `PHYAD=1` RMII = 6) + **Audio I2S** (`PCM5102A`/`TPA6132A2` = 4) + `DATA_OE_N`, `CPU_CLK_OUT`, `CPU_RST_N`, `CPU_HALT_N` (4) + `IPC_UART_RX` (1) |
| **Bank 2 (`PR`)** | Right-Top (`C..K, 16..20`) | `+3V3` | 34 / 34 | **128 MB SDRAM** (`SDRAM_A[12:0]`, `BA[1:0]`, `CLK`, `CKE`, `CS_N`, `RAS_N`, `CAS_N`, `WE_N`, `DQM[3:0]`, `DQ[8:0]`) |
| **Bank 3 (`PR`)** | Right-Bottom (`L..U, 16..20`) | `+3V3` | 33 / 33 | **128 MB SDRAM** (`SDRAM_DQ[31:9]` = 23) + **microSD 4-bit SDIO** (`SD_CLK`, `SD_CMD`, `SD_D[3:0]`, `SD_CD_N` = 7) + **3× Front Status LEDs** (`LED_68K`, `LED_Z80`, `LED_ETH` = 3) |
| **Bank 8 (`PB`)** | Bottom-Left (`R..Y, 1..3`) | `+3V3` | 13 / 13 | **SPI Config Flash `W25Q128`** (`R2` CSSPIN, `W2` MOSI, `V2` MISO, `Y2` WPn, `W1` HOLDn = 5) + **`RP2350B` Fast QSPI IPC** (`IPC_CLK`, `IPC_CS_N`, `IPC_D[3:0]`, `IPC_IRQ_N`, `UART_TX` = 8) |
| **Dedicated** | Bottom-Left (`R4..Y3`) | `+3V3`/`+2V5` | — | `CCLK` (`U3`), `~PROGRAM` (`W3`), `~INIT` (`V3`), `DONE` (`Y3`), `CFG[2:0]` (`R4/T4/U4` = Master SPI `010`), JTAG (`T5/R5/V4/U5`) |

---

### Clock with Battery (`U_RTC`, `J_BAT`)
The `RP2350B` keeps the date in a **Micro Crystal `RV-3028-C7`** on `I2C1` (`GPIO46` = `SDA`, `GPIO47` = `SCL`, address `0x52`). While the board is off, a **`CR2032`** in the holder `J_BAT` (`1060TR`, plus side up) supplies it through `1 kΩ`. `R_RTC_VDD` (`470 Ω`) and `C_RTC_VDD` (`22 µF`) slow the chip's own supply `RTC_VDD` down to about `0.3 V/ms`, because its manual allows at most `1 V/ms` at the first power-on. Both I²C pull-ups (`10 kΩ`) go to `RTC_VDD`, never to `+3V3`. The chip is delivered with its battery switch-over turned off; the firmware turns it on.

---

## 6. Rear & Front Panel Mechanical Layout (150 × 128 mm PCB)

### Rear Panel Edge (`y = BY0`, 8 ports left-to-right viewing from rear / top edge on PCB)
1. **`J_PWR`** — USB-C (`GCT USB4105-GF-A`): 5 V / 3 A Power + `RP2350B` native USB CDC serial console & UF2/bitstream flashing
2. **`J_ACC`** — USB-C (`GCT USB4105-GF-A`): Host port for `JES-DG64` 64-pin Sega Genesis Cart Dock (`AP2171` 5 V switch + `56 kΩ` Default-Current DFP Rp CC pull-ups + `USBLC6-2SC6`)
3. **`J_USBA`** — Dual Stacked USB-A (`CUI UJ2-ADH-TH`): 2× USB Host ports for keyboard and mouse; the firmware has no USB storage yet (`FE1.1s` ports 1 & 2, 2× `AP2151WG-7` `500 mA` switches + `47 µF` `1206` bulk caps + 2× `USBLC6-2SC6`)
4. **`J_ETH`** — RJ45 #1 100 Mbit/s MagJack (`HanRun HR911105A`): Driven by `U_ETH` (`LAN8720A` `PHYAD=0`, **`vioif0`** @ `0xFF01_0200`)
5. **`J_ETH1`** — RJ45 #2 100 Mbit/s MagJack (`HanRun HR911105A`): Driven by `U_ETH1` (`LAN8720A` `PHYAD=1` via `10 kΩ` pull-up on `PHYAD0`, **`vioif1`** @ `0xFF01_0400`, fed by dedicated `553MLFT` 1:4 50 MHz clock fanout outputs with shared `ETH_MDC`/`ETH_MDIO` and `ETH_RST_N`!)
6. **`J_CON`** — Dedicated Cisco-Pinout RJ45 RS-232 Serial Console (`Amphenol 54602-908LF` + **`MAX3232ECSE+`** `±15 kV` ESD @ `+3V3`): Plug-and-play `115200 8N1` Goldfish TTY console (Pin 3=`TXD`, Pins 4/5=`GND`, Pin 6=`RXD`, zero jumpers required even when powered from a wall brick!)
7. **`J_AUDIO`** — 3.5 mm Stereo Audio Jack (`CUI SJ-3523-SMT`): Driven by `PCM5102A` 32-bit I2S DAC → 2:1 resistive attenuator (`10 kΩ / 10 kΩ`, scaling `±2.97 Vpk` to `±1.48 Vpk`) → `TPA6132A2RTE` DirectPath headphone/line amplifier
8. **`J_HDMI`** — HDMI Type-A (`Molex 208658-1001`): Video from ECP5 Bank 1; sound over HDMI and reading the display's data (EDID, CEC) are not programmed yet (`SLEWRATE=FAST`, `270 Ω` TMDS series resistors + 2× 4-channel `1.0 pF` `PRTR5V0U4D` ESD arrays + `AP2331SA-7` `200 mA` `+5V_HDMI` switch + `RP2350B` EDID/DDC)

### Front Panel Edge (`y = BY1`, styled behind the Snow White Mini IIci fascia)
- **`J_SD`** — Hirose `DM3AT-SF-PEJM5` push-push microSD card slot (concealed inside the miniature 3.5" floppy slot recess): full **4-bit SDIO** directly to ECP5 Bank 3 (`SD_CLK`, `SD_CMD`, `SD_D[3:0]`, `SD_CD_N`) with **6× external `4.7 kΩ` pull-ups** (`CMD`, `D0–D3`, `CD_N`, sized cleanly above ECP5's `150 µA` pre-config pull-downs), plus a **parallel `RP2350B` hardware `SPI0` tap** (`GPIO32–36` → pins `40, 42, 43, 44, 45`) so `RP2350B` can load `.bit` FPGA bitstreams straight from microSD while holding `~PROGRAM` low (unbrickable recovery even with blank config flash).
- **`U_BT`** — Raspberry Pi Radio Module 2 (`RM2`, `SC1169` / `RMC20452T`, `CYW43439` Bluetooth 5.2 Classic + BLE) mounted at the front edge with full 6-layer RF copper keepout around the PCB meander antenna and `470 Ω` / `4.7 kΩ` gSPI link to `RP2350B`.
- **5× Front Light-Pipe LEDs (`0603`):** `D_PWR` (Green), `D_68K` (Orange), `D_Z80` (Blue, `+5V` `BSS138` driver), `D_ETH` (Green), `D_BT` (Royal Blue, `+5V` `BSS138` driver)
- **2× Side-Push Tactile Switches (Panasonic `EVQ-P7A01P`):** `SW_RST` (System Reset) & `SW_MODE` (back to the boot menu)
- **Internal Debug Headers (Würth `6130xx11121`):** `J_JTAG` (`2×5`, pin order of the Altera USB-Blaster, not Lattice's: use single wires, see [`JTAG.md`](../JTAG.md)), `J_SWD` (`1×4` RP2350B SWD), `J_UART` (`1×4` TTL console), `J_BOOT` (`1×2` RP2350B BOOTSEL jumper)

---

## 7. Companion Daughter Board: `JES-DG64` Sega Genesis 64-Pin USB-C Cartridge Dock

Following the exact modular `J_ACC` USB-C dock standard established by JES-01's `JES-DN72` (NES) and `JES-DS50` (SMS):

- **Board & Stackup:** `118.0 × 68.0 mm`, **4-layer PCBWay FR4** (`F.Cu`, `In1.Cu = GND`, `In2.Cu = +3V3`, `B.Cu` with `+5V_CART` `1 oz` copper flood), single-sided top-only turnkey SMD + 1 hand-soldered 64-pin (`2×32`, `2.54 mm` pitch, `5.08 mm` row spacing) vertical Sega Genesis card-edge slot (**EDAC `345-064-520-201`**).
- **Verified Slot Orientation (`PlutieDev` / Sega Mega Drive Service Manual):** Cartridge front label faces the user (`y = BY1`, bottom edge), USB-C exits rear (`y = BY0`, top edge); Rear row = **`A1` (Left) → `A32` (Right)**, Front row = **`B1` (Left) → `B32` (Right)**.
- **Full 64-Pin Bus Coverage (`47 / 48` `RP2350B` GPIOs):**
  - **`U_LS_D` (`SN74LVCH16T245DGG`):** Full 16-bit bidirectional data bus `VD[15:0]`.
  - **`U_LS_A` (`SN74LVCH16T245DGG`):** Direct `VA[8:1]` + 8 primary controls (`/CE0`, `/CAS0`, `/AS`, `/LWR`, `/UWR`, `/TIME`, `/VRES`, `/ASEL`).
  - **`U_LS_AUX` (`SN74LVC16T245DGGR`, non-bus-hold split-direction):** Outputs `VCLK`, `/MRES`, `/CAS2`, `LATCH_OE_N` + sense input `/DTACK` (`10 kΩ` pull-up `R_DTACK_PU` to `+5V_CART`). `/CART` (auto-detect) does not pass a shifter: it goes to `GPIO20` through `R_CART_PROT` (`1 kΩ`).
  - **`U_LATCH_M` & `U_LATCH_H` (`2× SN74AHCT574PWR`):** Latches upper bank address `VA[16:9]` and `VA[23:17]` + `/M3` (full 16 MB Genesis space, *Sonic 3* FRAM/SRAM, *SSF2* `/TIME` banking, *Virtua Racing* SVP `VCLK`, and Power Base `/M3`).
- **Battery-Save Safety:** `AP2171WG-7` (`U2`) switches `+5V_CART` (default OFF via `R5 = 10 kΩ` pull-down); all 3 `SN74LVC(H)16T245DGGR` transceivers use dual-rail `Ioff` isolation (`VCCA = +3V3`, `VCCB = +5V_CART`) with `CART_OE_N` pulled HIGH, and both latches default Hi-Z (`R_LOE = 4.7 kΩ` to `+5V_CART`) and are clocked to `0x00` before cutting `+5V_CART`.
- **Files:** [`hardware/cart_dock_genesis/build_genesis_dock_pcb.py`](../hardware/cart_dock_genesis/build_genesis_dock_pcb.py), [`jes_dg64_cart_dock.kicad_pcb`](../hardware/cart_dock_genesis/jes_dg64_cart_dock.kicad_pcb), [`jes_dg64_cart_dock.dsn`](../hardware/cart_dock_genesis/jes_dg64_cart_dock.dsn), and PCBWay BOM/CPL under `hardware/cart_dock_genesis/fab/pcbway/`.
