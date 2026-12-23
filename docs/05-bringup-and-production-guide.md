# 05 — Model JES-68K (`jes68k`) & `JES-DG64` Production, Enclosure Printing & Staged Bring-Up Guide

This manual covers ordering both PCBs from PCBWay, 3D-printing the Frog Design "Snow White" enclosures, building the ECP5 bitstream and `RP2350B` `.uf2` images, preparing the microSD card, and bringing up physical silicon safely stage-by-stage.

---

## 1. PCBWay Ordering Parameters

### A. Model JES-68K Rev 0.1 Motherboard (6-Layer Standard FR4)
- **Gerbers, `F.Fab`, Top Assembly PDF & Drill ZIP:** `hardware/fab/pcbway/jes16_rev01_pcbway_gerbers.zip` (aligned to bottom-left `(0, 0)` origin, separate `-PTH.drl` and `-NPTH.drl` drills, `F.Fab` Gerber, and crossed-out-DNP Top Assembly Drawing PDF)
- **Turnkey SMT BOM / CPL:** `hardware/fab/pcbway/jes16_rev01_bom.csv` & `jes16_rev01_cpl.csv` (`336` BOM parts / `326` POP single-sided Top SMT, SMD-pad centroids & `[0, 360)` rotations, `0` non-EP via-in-SMD-pad, `99/99` hardware audit & `0` DRC errors/warnings)
- **1:1 Printable Fit-Check PDF:** `hardware/fab/jes16_rev01_1to1_fitcheck.pdf` (print at 100% scale to dry-fit `MC68030RC`, `MC68881RC`/`MC68882RC` FPU, RJ45s, and mounting holes before ordering!)
- **PCB Settings:**
  - Dimensions: `150.0 × 128.0 mm`
  - Layers: **6 Layers** (`F.Cu` / `In1.Cu = GND` / `In2.Cu` / `In3.Cu` / `In4.Cu = +3V3` / `B.Cu`)
  - Thickness: `1.6 mm`, 1 oz outer / 0.5 oz inner, FR4 TG150–170
  - Min Track / Spacing: **`4/4 mil` (`0.10 / 0.10 mm`)**
  - Min Hole Size: **`0.20 mm` drill / `0.40 mm` pad** (no blind/buried microvias required)
  - Surface Finish: **ENIG (Immersion Gold)** — strongly recommended for the `0.80 mm` pitch `caBGA-381` (`LFE5U-85F-6BG381I`) and QFN-80 (`RP2350B`)
  - Solder Mask: Classic Mac/SGI Dark Green or Matte Black, White Silkscreen
- **Through-Hole / Hand-Solder Parts (after SMT):**
  - `U1`: 128-pin `13×13` `2.54 mm` PGA socket (Mill-Max or machined-pin PGA-128 socket) for physical **Motorola `MC68030RC`** (`25`, `33`, `40`, or `50 MHz` — **verify `A1` beveled corner faces Top-Left!**)
  - `U_FPU`: 68-pin `10×10` `2.54 mm` PGA socket (optional — leaving `U_FPU` empty works automatically via `~SENSE` auto-`~BERR`!) for physical **Motorola `MC68881RC` or `MC68882RC`** FPU (**verify `A1` beveled corner faces Top-Left!**)
  - `J_ETH`, `J_ETH1` (`HR911105A` ×2), `J_CON` (`54602-908LF` Cisco RS-232 RJ45), `J_USBA` (`UJ2-ADH-1-TH`), `J_JTAG` (`2×5`), `J_SWD` (`1×4`), `J_UART` (`1×4`)

### B. `JES-DG64` Rev 0.1 Sega Genesis 64-Pin USB-C Dock (4-Layer Standard FR4)
- **Gerbers & Drill ZIP:** `hardware/cart_dock_genesis/fab/pcbway/jes_dg64_cart_dock_pcbway_gerbers.zip` (includes separate `-PTH.drl` and `-NPTH.drl` drills)
- **Turnkey SMT BOM / CPL:** `hardware/cart_dock_genesis/fab/pcbway/jes_dg64_bom.csv` & `jes_dg64_cpl.csv` (`67` BOM parts / `65` POP single-sided Top SMT, `0` via-in-pad)
- **1:1 Printable Fit-Check PDF:** `hardware/cart_dock_genesis/fab/jes_dg64_cart_dock_1to1_fitcheck.pdf`
- **PCB Settings:** `118.0 × 68.0 mm`, **4 Layers** (`F.Cu` / `In1.Cu = GND` / `In2.Cu = +3V3` / `B.Cu`), `1.6 mm`, `4/4 mil` (`0.10 mm`), `0.20 mm` drill, ENIG.
- **Hand-Solder Part:** `J_CART` — **EDAC `345-064-520-201`** (true vertical dip-solder 64-pin `2×32`, `2.54 mm` pitch × `5.08 mm` row spacing Sega Genesis card-edge connector).

---

## 2. 3D-Printing the Snow White Enclosures (`enclosures/stl/`)

All 8 STLs are watertight and dimensioned for standard FDM (`0.4 mm` nozzle, `0.16–0.20 mm` layer height, `20%` gyroid infill, no supports required on top/bottom trays when oriented flat):

| STL File | Filament / Color | Purpose |
|---|---|---|
| `jes16_console_bottom.stl` / `jes_dg64_dock_bottom.stl` | Warm Fog / Platinum PLA or PETG | Lower tray with 4× M3 heat-set brass inserts (`M3 × 5 mm OD × 4 mm`) |
| `jes16_console_top.stl` / `jes_dg64_dock_top.stl` | Warm Fog / Platinum PLA or PETG | Frog Design Snow White slotted shell + rear I/O bezel + molded cart chute |
| `jes16_console_trim.stl` / `jes_dg64_dock_trim.stl` | Accent Gray or Retro Rainbow | Front bezel trim & recessed microSD / badge insert |
| `jes16_console_lightpipes.stl` / `jes_dg64_dock_lightpipes.stl` | Clear Natural PETG (100% infill) | Optical light pipes for `PWR/68K/Z80/LAN` & `ACT/ERR` LEDs |

Hardware fasteners: `8× M3 × 8 mm` countersunk or pan-head machine screws + `8× M3` heat-set inserts + `8×` thin adhesive rubber feet.

---

## 3. Building Firmware & FPGA Bitstream

### A. Lattice ECP5-85F Bitstream (`jes16_virt68k.bit`)
```bash
# Requires yosys, nextpnr-ecp5, and prjtrellis (ecppack)
make bitstream
# Produces: build/jes16_virt68k.bit (target: LFE5U-85F-6BG381I, 205/205 LPF pins)
```

### B. `RP2350B` Firmware Images (`.uf2`)
```bash
export PICO_SDK_PATH=/path/to/pico-sdk

# 1. JES-16 Motherboard System Controller -> jes16_sysctrl.uf2
cmake -S firmware/rp2350_sysctrl -B build/rp2350_sysctrl -DPICO_BOARD=pico2 -DPICO_PLATFORM=rp2350
cmake --build build/rp2350_sysctrl

# 2. JES-DG64 Genesis Cart Dock -> jes_dg64_dock.uf2
cmake -S firmware/cart_dock_genesis -B build/cart_dock_genesis -DPICO_BOARD=pico2 -DPICO_PLATFORM=rp2350
cmake --build build/cart_dock_genesis
```

### C. Prepare the microSD Card
```bash
python3 tools/jes16_sd_builder.py --out /Volumes/JES16_SD --cmdline "root=ld0a console=tty0"
cp build/jes16_virt68k.bit /Volumes/JES16_SD/jes16/bitstreams/jes16_virt68k.bit
```

---

## 4. Staged Hardware Bring-Up Checklist (DO NOT Install `MC68030RC` Until Stage 5!)

Follow this exact sequence with a current-limited bench 5 V supply (`500 mA` limit initially, then `2.0 A`) on `J_PWR`:

### Stage 1 — Cold Resistance & Power Rail Smoke Test (CPU Socket EMPTY)
1. Measure resistance to `GND` on all 5 rails before applying power (`> 100 Ω` on `+5V`/`+3V3`/`+2V5`/`+3V3_ANA`, `> 20 Ω` on `+1V1` ECP5 core).
2. Apply `5.0 V` via `J_PWR` and verify every rail with a multimeter:
   - `+5V` (at `U1` pin `F2`): **`4.90 – 5.15 V`**
   - `+3V3` (at `J_JTAG` pin 4): **`3.25 – 3.35 V`**
   - `+1V1` (at `C_B11_O1`): **`1.08 – 1.12 V`** (nominal `1.0992 V` from `3.74 kΩ / 10 kΩ`)
   - `+2V5` (at `C_L25_O`): **`2.45 – 2.55 V`**
   - `+3V3_ETH` (at `C_ETH_BULK`): **`3.25 – 3.35 V`**
   - `+3V3_ANA` (at `C_L33A_O`): **`3.25 – 3.35 V`**
   - Front green `D_PWR` LED illuminates immediately; `U1` pins `F12` (`~RESET`) and `H2` (`~HALT`) are automatically held LOW by `Q_DONE`/`Q_RST_HOLD`/`Q_HALT_HOLD` until ECP5 configures.

### Stage 2 — `RP2350B` Enumeration & Flash
1. Connect `J_PWR` to host USB (short `J_BOOT` jumper if reflashing an already-programmed `U_FL_RP`); verify `RP2350B` enumerates as `RP2350` mass-storage UF2 bootloader (or probe SWD via `J_SWD`).
2. Copy `jes16_sysctrl.uf2`; confirm dual USB-CDC serial ports enumerate cleanly and `FE1.1s` (`U_HUB`) enumerates downstream USB-A / `J_ACC` ports without tripping `USB_FLG_N`.

### Stage 3 — Lattice ECP5-85F JTAG IDCODE & Bitstream Bring-Up
1. Attach a Lattice/FTDI JTAG probe to `J_JTAG` (`openFPGALoader --detect`) and verify `LFE5U-85F` IDCODE **`0x41113043`**.
2. Load `build/jes16_virt68k.bit` via JTAG or `W25Q128` (`openFPGALoader -f build/jes16_virt68k.bit`).
3. Verify:
   - `HDMI` monitor locks immediately to **640×480 @ 60 Hz SMPTE 8-color bars**.
   - `LAN8720A` link LED (`J_ETH`) lights up on Ethernet cable plug-in and `led_eth` turns on.
   - `U_CLKBUF` pin 4 / `U1` pin `E1` AND `U_FPU_CLKBUF` pin 4 / `U_FPU` pin `C2` show clean, phase-locked **25.000 MHz 5 V square waves** on an oscilloscope.
   - `U_FPU` pin `B4` (`~SENSE`) reads **`+5.0 V`** when `U_FPU` is empty (pulled up by `10 kΩ` `R_FPU_SENSE`).
   - `U1` pins `F12` (`~RESET`) and `H2` (`~HALT`) sit at clean **`+5.0 V`** once `sdram_init_done` & `pll_locked` assert.

### Stage 4 — `JES-DG64` Cart Dock Smoke Test
1. Flash `jes_dg64_dock.uf2` onto `JES-DG64` (`U4`), plug into `J_ACC` (or host PC), and run:
   ```bash
   python3 tools/jes16_cart_tool.py --port /dev/cu.usbmodem* ping
   ```
2. Insert a Genesis cartridge (label facing front edge) and verify `probe` + `dump` + header checksum match!

### Stage 5 — Install Physical `MC68030RC` (+ Optional `MC68881RC`/`MC68882RC` FPU) & Boot `NetBSD/virt68k`
1. Power OFF completely. Inspect `MC68030RC` PGA-128 pins and align beveled corner **`A1` to Top-Left** (`U1` square gold pad `A1`). Seat gently and evenly into the socket. Leave `U_FPU` empty on the first power-on to verify clean CPU bring-up and auto-`~SENSE` FPU-absent detection.
2. Power ON and plug a standard Cisco RJ45 console cable into **`J_CON`** (or open the `J_PWR` USB-C CDC console) at **`115200 8N1`** — zero jumpers required.
3. Run `/netbsd/bringup_68030.bin` first and confirm **`JES-16 M68030 OK`** prints over Goldfish TTY, then boot your `NetBSD/virt68k` `GENERIC` kernel + `/netbsd/bootinfo.bin` to watch `ld0` (microSD), `vioif0` (`J_ETH`, `PHYAD=0`), and `vioif1` (`J_ETH1`, `PHYAD=1`) attach cleanly!
4. Power OFF, insert your **`MC68881RC` or `MC68882RC`** into `U_FPU` with beveled corner **`A1` at Top-Left** (square gold pad `A1`), verify `U_FPU` pin `B4` (`~SENSE`) drops to `0.0 V`, power ON, and confirm NetBSD reports **`fpu0: mc68881`** or **`mc68882`** hardware FPU!
