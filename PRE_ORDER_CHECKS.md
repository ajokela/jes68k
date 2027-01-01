# Model JES-68K (`jes68k`) & `JES-DG64` — Pre-Order Physical Verification Checklist

Run through these quick physical checks **before clicking "Approve"** on your PCBWay PCB + Turnkey SMT order.

---

## 1. Print Both 1:1 Fit-Check PDFs at 100% Scale

Print both files with printer scaling set strictly to **100% / Actual Size** (disable "Fit to Page" / "Shrink to Printable Area"):

- **`JES-68K` 5-Page Vector Bench Schematic & Pinout Binder:** [`hardware/fab/jes68k_rev01_bench_schematic.pdf`](hardware/fab/jes68k_rev01_bench_schematic.pdf) — keep printed at the soldering/oscilloscope bench for power rail voltages, Day-1 smoke-test steps, Top-View PGA-128/PGA-68 grids, all 205 ECP5 balls, rear I/O pinouts, RP2350B GPIO mux, and numbered probe coordinates.
- `JES-68K` Motherboard (`150.0 × 128.0 mm`): [`hardware/fab/jes68k_rev01_1to1_fitcheck.pdf`](hardware/fab/jes68k_rev01_1to1_fitcheck.pdf)
- `JES-DG64` Genesis Cart Dock (`118.0 × 68.0 mm`): [`hardware/cart_dock_genesis/fab/jes_dg64_cart_dock_1to1_fitcheck.pdf`](hardware/cart_dock_genesis/fab/jes_dg64_cart_dock_1to1_fitcheck.pdf)

### Verification Steps
- [ ] **Verify printer scale first:** Measure the board outline on paper with a ruler/caliper (`150.0 × 128.0 mm` for `JES-68K`, `118.0 × 68.0 mm` for `JES-DG64`).
- [ ] **`MC68030RC` & PGA-128 socket (`U1`):** Set your physical `MC68030RC50C` (and 128-pin PGA socket) onto `U1` with the gold beveled **`A1`** index corner at **Top-Left** (matching the square gold pad). Confirm every outer/inner pin aligns cleanly on the `2.54 mm` grid (`30.48 × 30.48 mm` pin span, precision **`0.90 mm` drill / `1.70 mm` pad**, `0.40 mm` ENIG annular ring).
- [ ] **`MC68881RC`/`MC68882RC` FPU & PGA-68 socket (`U_FPU`):** Set your physical `MC68881RC` / `MC68882RC` (and 68-pin 10×10 PGA socket) onto `U_FPU` with the gold beveled **`A1`** index corner at **Top-Left** (matching the square pad). Confirm all 68 pins align cleanly on the `2.54 mm` grid (`22.86 × 22.86 mm` pin span, **`0.90 mm` drill / `1.70 mm` pad**). Note: leaving `U_FPU` empty is 100% supported via `~SENSE` auto-`~BERR`!
- [ ] **Rear panel connectors (`JES-68K`):** Check physical clearance/spacing across `J_PWR` (USB-C), `J_ACC` (USB-C), `J_USBA` (dual stacked USB-A), `J_ETH` (`HR911105A`), `J_ETH1` (`HR911105A`), `J_CON` (`54602-908LF`), `J_AUDIO` (`SJ-3523-SMT`), and `J_HDMI` (`208658-1001`).
- [ ] **Genesis card-edge slot (`J_CART` on `JES-DG64`):** Set the **EDAC `345-064-520-201`** connector (and a real Sega Genesis cartridge) over `J_CART` and confirm the 64 pins (`2×32`, `2.54 mm` pitch × `5.08 mm` row spacing, `78.74 mm` pin span, **`1.10 mm` drill / `1.80 mm` pad**) align with zero lug interference.
- [ ] **Mounting holes (`H1–H4`) & Snow White Enclosures:** Confirm M3 mounting holes match your 3D-printed Snow White bottom trays (`enclosures/stl/`), press 4× M3 brass heat-set inserts (`OD 4.6–5.0 mm × L 4–5 mm`) into each top-shell boss, and install the printable Snow White button plungers (`jes68k_console_buttons.stl` / `jes_dg64_dock_buttons.stl`) before closing the shells with 4× M3 screws.

---

## 2. Inspect PCBWay's Placement Proof Before Assembly

PCBWay does not promise a proof before assembly. The texts in section 4 of [`RED_TEAM_PRE_ORDER.md`](RED_TEAM_PRE_ORDER.md) ask for one, so paste them into the order form. Then check the proof for **both** boards:

- [ ] **Pin-1 orientation on leadless / BGA / RF modules:**
  - `JES-68K`: `U2` (`LFE5U-85F-8BG381I` `caBGA-381`, drop-in compatible with `-8BG381C`/`-6BG381I`/`-6BG381C`; never an `LFE5UM`), `U_RP` (`SC1510-A4` `RP2350B` `QFN-80`), `U_BT` (Raspberry Pi RM2 `SC1169` / `RMC20452T` — verify against Pin-1 silkscreen triangle and Top Assembly PDF), `U_ETH` & `U_ETH1` (`LAN8720A` `QFN-24`), `U_AMP` (`TPA6132A2RTE` `WQFN-16`), `Y1` (`ASE-50.000MHZ-LC-T`, pin 1 bottom left, white dot to its left), `Y4` (same part turned round: pin 1 **top right**, white dot to its right).
  - `JES-DG64`: `U4` (`SC1510-A4` `RP2350B` `QFN-80`).
- [ ] **Pin-1 orientation on leaded ICs & polarized buck inductors:**
  - `U_LS1`–`U_LS5` & `U_LS_A`/`U_LS_D` (`SN74LVCH16T245DGGR` bus-hold T&R), `U_LS6` & `U_LS_AUX` (**`SN74LVC16T245DGGR` non-bus-hold T&R** so external pull-ups never fight bus-hold), `R_CC_ADC1`/`R_CC_ADC2` (`47 kΩ` USB-C cold-socket ADC isolation), `U_FPU_DEC1`–`U_FPU_DEC3` (`MC74ACT138DTR2G`), `U_FPU_COMB` (`MC74ACT08DTR2G`), `U_FPU_CS_GATE` (`SN74AHCT1G32DBVR`), `U_KEEPCLK` (**`SN74LVC1G80DBVR`, never a `1G79`**; pin 1 bottom right), `Q_LSOE` (**`MMBT3904WT1G`, an NPN, never `MMBT3906WT1G`**: same case, but a PNP), `U_CLK50` (**`553MLFT` — never `NB3U1548C` or `PI6C49X0204C`, their pin order differs**; 1:4 50 MHz buffer), `U_SDRAM0`/`U_SDRAM1` (**`AS4C32M16SB-7TCN`**, 64 MB each; `AS4C32M16SB-7TIN` and `-6TIN` fit as well; **never a 32 MB `16Mx16` part, it fits the pads but leaves half the memory missing, and never `-7BIN`**, a BGA), `U_HUB` (`FE1.1S-BSOP28BCN`), `U_DAC` (`PCM5102APWR` + 2:1 attenuator `R_AUD_SL/SR/GL/GR`), `U_RS232` (`MAX3232ECSE+` ±15 kV), `U_FL_FPGA`/`U_FL_RP` (**`W25Q128JVSIQ` — flag NO-SUBSTITUTE** for factory `QE=1`), `U5` (`W25Q32JVSSIQ`), `U_LATCH_M`/`U_LATCH_H` (`SN74AHCT574PWR` T&R), and polarized `AOTA-B201610S3R3-101-T` (`L_RP` on `JES-68K`, `L1` on `JES-DG64` — **the dot is at pad 2, the `+1V1` end, not at `VREG_LX`**).
- [ ] **Power switches, diodes, MOSFETs, TVS & LEDs:**
  - `U_BUCK33` (`AP63300WU-7` 3 A or `AP63200WU-7` 2 A, **never `AP63203` or `AP63205`: fixed-voltage look-alikes that would destroy the board**; + `SRP5030T-3R3M` `8 A Isat`), `U_BUCK11` (`AP63200WU-7`, **never `AP63203` or `AP63205`** here either), `F1` (`1812L350SLPR` `3.5 A` 1812 PPTC, about `2.4 A` at 50 °C), `U_HDMI_5V` (`AP2331SA-7` `200 mA` reverse-blocking switch), `U_SW_UA1`/`U_SW_UA2` (`AP2151WG-7` `500 mA`), `D_CEC_ISO` (`MBR0520LT1G`), `D_UART_OR` (`BAT54A,215`), `Q_DDC_SCL`/`Q_DDC_SDA`/`Q_HDMI_CEC` & Blue LED drivers `Q_LED_Z80`/`Q_LED_BT`/`Q_D2` (`BSS138LT1G`), `D_ESD_H0`–`D_ESD_H2` (`PRTR5V0U4D,125`), `D_ESD_PWR`/`ACC`/`UA1`/`UA2` & `U3` (`USBLC6-2SC6`), and front/dock LEDs (`D_PWR`, `D_68K`, `D_Z80`, `D_ETH`, `D_BT`, `D1–D3`).
- [ ] **Side-push tactile buttons (`EVQ-P7A01P`):** Confirm plunger faces **outward** over the board edge on `SW_RST`/`SW_MODE` (`JES-68K` front edge) and `SW1`/`SW2` (`JES-DG64` rear edge).
- [ ] **High-Speed Pairs (no impedance control to order):** All 13 high-speed differential pairs (`4×` HDMI 100 Ω TMDS, `4×` 100BASE-TX Ethernet 100 Ω MDI, `5×` USB 2.0 90 Ω) and the symmetric `SDRAM_CLK` T-tree are locked on `In2.Cu`/`In3.Cu` stripline (`< 0.25 mm` intra-pair skew, `< 0.50 mm` HDMI inter-pair spread, `0.00 mm` `SDRAM_CLK` branch skew), and `make test-hw` checks their lengths. The impedances are design values that nobody measures; `SDRAM_CLK` comes out at about 70 Ω.
- [ ] **PCBWay Fab Options & Plugged Vias:** Select **"Plugged vias with solder mask"** (no VIPPO resin fill needed). For Gerber files the form ignores this option, so the text from section 4 of the report is what counts. (Both boards enforce **0 non-EP via drills inside any SMD paste pad**, all QFN EP GND vias sit strictly in solder-paste-free cross channels, and `U2` caBGA-381 uses `0.025 mm` solder-mask expansion for `>= 0.095 mm` diff-net mask dams).
- [ ] **Everything on the top side:** PCBWay fits every small part, and the bottom side stays empty. Confirm that it leaves out only `U1` (PGA-128 socket), `U_FPU` (PGA-68 socket) and, on the dock, `J_CART` (`345-064-520-201`). They are marked `DNP` in the BOM, are not in the CPL, and you solder them yourself: large parts with pins through the board, 2.54 mm apart.
- [ ] **Through-hole parts in PCBWay's sample photos:** they are often only plugged in at that point. Check that they sit straight and the right way round, and ask for a photo of the underside after soldering.

---

## 3. 30-Second Genesis Cartridge Continuity Beep Test (Before You Order the Dock)

Before you order `JES-DG64`, confirm on a real Sega Genesis cartridge which way round its contacts are:

- [ ] Hold a real Genesis cartridge with the **front label facing you** and edge fingers pointing down:
  - **Front row (label side):** **`B1`** is on the **far left**, **`B32` (`/CART`)** is on the **far right** (matching Sega Mega Drive / PlutieDev slot view).
  - **Rear row (back side):** **`A1` (`GND`)** is on the **far left**, `A18` (`GND`) is near center, **`A32` (`GND`)** is on the **far right**.
- [ ] Touch a multimeter in continuity mode between **`A1`/`A18`/`A32` (`GND`)** and **`B32` (`/CART`, rightmost front contact)** on the cartridge edge connector:
  - Standard Genesis/Mega Drive carts tie `/CART` (`B32`) directly to `GND` so it should **beep** (0 Ω).
- [ ] Confirm **`B32` on the `JES-DG64` PCB** sits at the **front-right** corner of `J_CART` (matching silkscreen `CART FRONT LABEL FACING THIS EDGE (B1 LEFT -> B32 RIGHT)`).

---

## PCBWay Fab & Upload Files Reference

| Board | Gerbers + Separate PTH/NPTH Drills | Turnkey BOM | Turnkey CPL | PCBWay Specs |
|---|---|---|---|---|
| **JES-68K Motherboard** | [`jes68k_rev01_pcbway_gerbers.zip`](hardware/fab/pcbway/jes68k_rev01_pcbway_gerbers.zip) (+ `F.Fab` & [`top_assembly.pdf`](hardware/fab/pcbway/jes68k_rev01_top_assembly.pdf)) | [`jes68k_rev01_bom.csv`](hardware/fab/pcbway/jes68k_rev01_bom.csv) | [`jes68k_rev01_cpl.csv`](hardware/fab/pcbway/jes68k_rev01_cpl.csv) | 6-layer, `150 × 128 mm`, `1.6 mm`, 4/4 mil, `0.20 mm` drill, ENIG, Top-Only Stencil (`360` BOM / `350` SMT, `0` via-in-pad, `115/115` audit) |
| **JES-DG64 Cart Dock** | [`jes_dg64_cart_dock_pcbway_gerbers.zip`](hardware/cart_dock_genesis/fab/pcbway/jes_dg64_cart_dock_pcbway_gerbers.zip) (+ `F.Fab` & [`top_assembly.pdf`](hardware/cart_dock_genesis/fab/pcbway/jes_dg64_cart_dock_top_assembly.pdf)) | [`jes_dg64_bom.csv`](hardware/cart_dock_genesis/fab/pcbway/jes_dg64_bom.csv) | [`jes_dg64_cpl.csv`](hardware/cart_dock_genesis/fab/pcbway/jes_dg64_cpl.csv) | 4-layer, `118 × 68 mm`, `1.6 mm`, 4/4 mil, `0.20 mm` drill, ENIG, Top-Only Stencil (`67` BOM / `65` SMT, `0` via-in-pad) |
