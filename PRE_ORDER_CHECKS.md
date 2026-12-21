# JES-16 & JES-DG64 — Pre-Order Physical Verification Checklist

Run through these quick physical checks **before clicking "Approve"** on your PCBWay PCB + Turnkey SMT order.

---

## 1. Print Both 1:1 Fit-Check PDFs at 100% Scale

Print both files with printer scaling set strictly to **100% / Actual Size** (disable "Fit to Page" / "Shrink to Printable Area"):

- `JES-16` Motherboard (`150.0 × 128.0 mm`): [`hardware/fab/jes16_rev01_1to1_fitcheck.pdf`](hardware/fab/jes16_rev01_1to1_fitcheck.pdf)
- `JES-DG64` Genesis Cart Dock (`118.0 × 68.0 mm`): [`hardware/cart_dock_genesis/fab/jes_dg64_cart_dock_1to1_fitcheck.pdf`](hardware/cart_dock_genesis/fab/jes_dg64_cart_dock_1to1_fitcheck.pdf)

### Verification Steps
- [ ] **Verify printer scale first:** Measure the board outline on paper with a ruler/caliper (`150.0 × 128.0 mm` for `JES-16`, `118.0 × 68.0 mm` for `JES-DG64`).
- [ ] **`MC68030RC` & PGA-128 socket (`U1`):** Set your physical `MC68030RC50C` (and 128-pin PGA socket) onto `U1` with the gold beveled **`A1`** index corner at **Top-Left** (matching the square gold pad). Confirm every outer/inner pin aligns cleanly on the `2.54 mm` grid (`30.48 × 30.48 mm` pin span).
- [ ] **`MC68881RC`/`MC68882RC` FPU & PGA-68 socket (`U_FPU`):** Set your physical `MC68881RC` / `MC68882RC` (and 68-pin 10×10 PGA socket) onto `U_FPU` with the gold beveled **`A1`** index corner at **Top-Left** (matching the square pad). Confirm all 68 pins align cleanly on the `2.54 mm` grid (`22.86 × 22.86 mm` pin span). Note: leaving `U_FPU` empty is 100% supported via `~SENSE` auto-`~BERR`!
- [ ] **Rear panel connectors (`JES-16`):** Check physical clearance/spacing across `J_PWR` (USB-C), `J_ACC` (USB-C), `J_USBA` (dual stacked USB-A), `J_ETH` (`HR911105A`), `J_ETH1` (`HR911105A`), `J_CON` (`54602-908LF`), `J_AUDIO` (`SJ-3523-SMT`), and `J_HDMI` (`208658-1001`).
- [ ] **Genesis card-edge slot (`J_CART` on `JES-DG64`):** Set the **EDAC `345-064-520-201`** connector (and a real Sega Genesis cartridge) over `J_CART` and confirm the 64 pins (`2×32`, `2.54 mm` pitch × `5.08 mm` row spacing, `78.74 mm` pin span) align with zero lug interference.
- [ ] **Mounting holes (`H1–H4`):** Confirm M3 mounting holes match your 3D-printed Snow White bottom trays (`enclosures/stl/`).

---

## 2. Inspect PCBWay's Free Pre-Production SMT Placement Proof

Before approving PCBWay SMT assembly, inspect the component overlay proof they send for **both** boards:

- [ ] **Pin-1 orientation on leadless / BGA ICs:**
  - `JES-16`: `U2` (`LFE5U-85F-6BG381C` `caBGA-381`), `U_RP` (`SC1510-A4` `RP2350B` `QFN-80`), `U_ETH` & `U_ETH1` (`LAN8720A` `QFN-24`), `U_AMP` (`TPA6132A2RTE` `WQFN-16`).
  - `JES-DG64`: `U4` (`SC1510-A4` `RP2350B` `QFN-80`).
- [ ] **Pin-1 orientation on leaded ICs:**
  - `U_LS1`–`U_LS6` & `U_LS_A`/`U_LS_AUX`/`U_LS_D` (`SN74LVCH16T245DGG`), `U_FPU_DEC1`–`U_FPU_DEC3` (`SN74AHCT138PWR`), `U_FPU_COMB` (`SN74AHCT08PWR`), `U_SDRAM0`/`U_SDRAM1` (`W9825G6KH-6`), `U_HUB` (`FE1.1S-BSOP28BCN`), `U_DAC` (`PCM5102A`), `U_RS232` (`MAX3232CSE+T`), `U_FL_FPGA`/`U_FL_RP`/`U5` (`W25Q128JVSIQ`), `U_LATCH_M`/`U_LATCH_H` (`SN74AHCT574PW`).
- [ ] **Polarized diodes, TVS & LEDs:**
  - `D_HDMI_5V` (`MBR0520LT1G` cathode bar toward `J_HDMI`), `D_UART_OR` (`BAT54A,215` common anode), `D_ESD_H0`/`D_ESD_H1` (`PRTR5V0U4D`), `D_ESD_PWR`/`ACC`/`UA1`/`UA2` & `U3` (`USBLC6-2SC6`), and front/dock LEDs (`D_PWR`, `D_68K`, `D_Z80`, `D_ETH`, `D1–D3`).
- [ ] **Side-push tactile buttons (`EVQ-P7A01P`):** Confirm plunger faces **outward** over the board edge on `SW_RST`/`SW_MODE` (`JES-16` front edge) and `SW1`/`SW2` (`JES-DG64` rear edge).
- [ ] **DNP verification:** Confirm `C_Y3A`, `C_Y3B` (FE1.1s internal load caps), `U1` (PGA-128 socket, hand-solder), and `U_FPU` (PGA-68 socket, hand-solder) are marked **DNP / Do Not Place** in PCBWay's SMT BOM confirmation.

---

## 3. 30-Second Genesis Cartridge Continuity Beep Test (Before Hand-Soldering `J_CART`)

Before soldering `J_CART` (`EDAC 345-064-520-201`) onto `JES-DG64`, confirm cartridge pinout chirality directly on a real Sega Genesis cartridge:

- [ ] Hold a real Genesis cartridge with the **front label facing you** and edge fingers pointing down:
  - **Front row (label side):** `B1` is on the **left**, **`B32` (`/CART`)** is on the **far right**.
  - **Rear row (back side):** **`A1` (`GND`)** is on the **far left**, `A18` (`GND`) is near center, **`A32` (`GND`)** is on the **far right**.
- [ ] Touch a multimeter in continuity mode between **`A1` (`GND`)** and **`B32` (`/CART`)** on the cartridge edge connector:
  - Standard Genesis/Mega Drive carts tie `/CART` (`B32`) directly to `GND` (`A1`/`A18`/`A32`) so it should **beep** (0 Ω).
- [ ] Confirm **`B32` on the `JES-DG64` PCB** sits at the **front-right** corner of `J_CART` (matching silkscreen `CART FRONT LABEL FACING THIS EDGE (B1 LEFT -> B32 RIGHT)`).

---

## PCBWay Fab & Upload Files Reference

| Board | Gerbers + Separate PTH/NPTH Drills | Turnkey BOM | Turnkey CPL | PCBWay Specs |
|---|---|---|---|---|
| **JES-16 Motherboard** | [`hardware/fab/pcbway/jes16_rev01_pcbway_gerbers.zip`](hardware/fab/pcbway/jes16_rev01_pcbway_gerbers.zip) | [`jes16_rev01_bom.csv`](hardware/fab/pcbway/jes16_rev01_bom.csv) | [`jes16_rev01_cpl.csv`](hardware/fab/pcbway/jes16_rev01_cpl.csv) | 6-layer, `150 × 128 mm`, `1.6 mm`, 4/4 mil, `0.20 mm` drill, ENIG, single-sided Top SMT |
| **JES-DG64 Cart Dock** | [`hardware/cart_dock_genesis/fab/pcbway/jes_dg64_cart_dock_pcbway_gerbers.zip`](hardware/cart_dock_genesis/fab/pcbway/jes_dg64_cart_dock_pcbway_gerbers.zip) | [`jes_dg64_bom.csv`](hardware/cart_dock_genesis/fab/pcbway/jes_dg64_bom.csv) | [`jes_dg64_cpl.csv`](hardware/cart_dock_genesis/fab/pcbway/jes_dg64_cpl.csv) | 4-layer, `118 × 68 mm`, `1.6 mm`, 4/4 mil, `0.20 mm` drill, ENIG, single-sided Top SMT |
