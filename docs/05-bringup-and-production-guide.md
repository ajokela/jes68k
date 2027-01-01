# 05 — Model JES-68K (`jes68k`) & `JES-DG64` Production, Enclosure Printing & Staged Bring-Up Guide

This manual covers ordering both PCBs from PCBWay, 3D-printing the Frog Design "Snow White" enclosures, building the ECP5 bitstream and `RP2350B` `.uf2` images, preparing the microSD card, and bringing up physical silicon safely stage-by-stage.

---

## 1. PCBWay Ordering Parameters

### A. Model JES-68K Rev 0.1 Motherboard (6-Layer Standard FR4)
- **Gerbers, `F.Fab`, Top Assembly PDF & Drill ZIP:** `hardware/fab/pcbway/jes68k_rev01_pcbway_gerbers.zip` (aligned to bottom-left `(0, 0)` origin, separate `-PTH.drl` and `-NPTH.drl` drills, `F.Fab` Gerber, and crossed-out-DNP Top Assembly Drawing PDF)
- **Turnkey SMT BOM / CPL:** `hardware/fab/pcbway/jes68k_rev01_bom.csv` & `jes68k_rev01_cpl.csv` (`360` BOM parts / `350` POP single-sided Top SMT, SMD-pad centroids & `[0, 360)` rotations, `0` non-EP via-in-SMD-pad, `115/115` hardware audit & `0` DRC errors/warnings)
- **1:1 Printable Fit-Check PDF:** `hardware/fab/jes68k_rev01_1to1_fitcheck.pdf` (print at 100% scale to dry-fit `MC68030RC`, `MC68881RC`/`MC68882RC` FPU, RJ45s, and mounting holes before ordering!)
- **PCB Settings:**
  - Dimensions: `150.0 × 128.0 mm`
  - Layers: **6 Layers** (`F.Cu` / `In1.Cu = GND` / `In2.Cu` / `In3.Cu` / `In4.Cu = +3V3` / `B.Cu`)
  - Thickness: `1.6 mm`, 1 oz outer and inner, FR4 TG150
  - Min Track / Spacing: **`4/4 mil` (`0.10 / 0.10 mm`)**
  - Min Hole Size: **`0.20 mm` drill / `0.40 mm` pad** (no blind/buried microvias required)
  - Surface Finish: **ENIG (Immersion Gold)** — strongly recommended for the `0.80 mm` pitch `caBGA-381` (`LFE5U-85F-8BG381I`) and QFN-80 (`RP2350B`)
  - Solder Mask: **Green** (matte black cannot keep the mask between the fine pins), White Silkscreen
  - The remaining options and the texts to paste into the order form are in section 4 of [`RED_TEAM_PRE_ORDER.md`](../RED_TEAM_PRE_ORDER.md)
- **Parts you solder yourself (marked `DNP` in the BOM), only these two sockets:**
  - `U1`: 128-pin `13×13` `2.54 mm` PGA socket (Mill-Max or machined-pin PGA-128 socket) for physical **Motorola `MC68030RC`** (`25`, `33`, `40`, or `50 MHz` — **verify `A1` beveled corner faces Top-Left!**)
  - `U_FPU`: 68-pin `10×10` `2.54 mm` PGA socket (optional — leaving `U_FPU` empty works automatically via `~SENSE` auto-`~BERR`!) for physical **Motorola `MC68881RC` or `MC68882RC`** FPU, rated for at least `25 MHz`, best `MC68882RC33` (**verify `A1` beveled corner faces Top-Left!**)
- **You also buy one `CR2032` cell** for the clock. It is not part of the order and only clips into `J_BAT`, **plus side up**. The holder sits beside the microSD card and can only be reached with the case open, so put the cell in before you close it (stage 2).
- **Through-hole parts that PCBWay fits (marked `THT`, `POP` in the BOM):** `J_ETH`, `J_ETH1` (`HR911105A` ×2), `J_CON` (`54602-908LF` Cisco RS-232 RJ45), `J_USBA` (`UJ2-ADH-1-TH`), `J_JTAG` (`2×5`), `J_SWD` (`1×4`), `J_UART` (`1×4`), `J_BOOT` (`1×2`)

### B. `JES-DG64` Rev 0.1 Sega Genesis 64-Pin USB-C Dock (4-Layer Standard FR4)
- **Gerbers & Drill ZIP:** `hardware/cart_dock_genesis/fab/pcbway/jes_dg64_cart_dock_pcbway_gerbers.zip` (includes separate `-PTH.drl` and `-NPTH.drl` drills)
- **Turnkey SMT BOM / CPL:** `hardware/cart_dock_genesis/fab/pcbway/jes_dg64_bom.csv` & `jes_dg64_cpl.csv` (`67` BOM parts / `65` POP single-sided Top SMT, `0` via-in-pad)
- **1:1 Printable Fit-Check PDF:** `hardware/cart_dock_genesis/fab/jes_dg64_cart_dock_1to1_fitcheck.pdf`
- **PCB Settings:** `118.0 × 68.0 mm`, **4 Layers** (`F.Cu` / `In1.Cu = GND` / `In2.Cu = +3V3` / `B.Cu`), `1.6 mm`, `4/4 mil` (`0.10 mm`), `0.20 mm` drill, ENIG, **green** solder mask, white silkscreen. Remaining options and texts: section 4 of [`RED_TEAM_PRE_ORDER.md`](../RED_TEAM_PRE_ORDER.md).
- **Hand-Solder Part:** `J_CART` — **EDAC `345-064-520-201`** (true vertical dip-solder 64-pin `2×32`, `2.54 mm` pitch × `5.08 mm` row spacing Sega Genesis card-edge connector).

---

## 2. 3D-Printing the Snow White Enclosures (`enclosures/stl/`)

All 10 STLs are watertight and dimensioned for standard FDM (`0.4 mm` nozzle, `0.16–0.20 mm` layer height, `20%` gyroid infill, no supports required on top/bottom trays when oriented flat):

| STL File | Filament / Color | Purpose |
|---|---|---|
| `jes68k_console_bottom.stl` / `jes_dg64_dock_bottom.stl` | Warm Fog / Platinum PLA or PETG | Lower tray. The dock's tray takes 2 heat-set brass inserts, `M3`, 3 mm long, in its front posts |
| `jes68k_console_top.stl` / `jes_dg64_dock_top.stl` | Warm Fog / Platinum PLA or PETG | Frog Design Snow White slotted shell + rear I/O bezel + molded cart chute. Each takes 4 heat-set brass inserts (`M3 × 5 mm OD × 4 mm`) |
| `jes68k_console_trim.stl` / `jes_dg64_dock_trim.stl` | Accent Gray or Retro Rainbow | Front bezel trim & recessed microSD / badge insert |
| `jes68k_console_lightpipes.stl` / `jes_dg64_dock_lightpipes.stl` | Clear Natural PETG (100% infill) | Optical light pipes for `PWR/68K/Z80/LAN` & `ACT/ERR` LEDs |
| `jes68k_console_buttons.stl` / `jes_dg64_dock_buttons.stl` | Warm Fog / Platinum PLA or PETG | Plungers for the side buttons. Put them in before you close the case |

Fasteners: motherboard `4× M3 × 12 mm`; dock `2× M3 × 12 mm`, `2× M3 × 16 mm` and `2× M3 × 5 mm`, all with a socket head; `10×` M3 heat-set inserts as in the table; `8×` thin adhesive rubber feet.

---

## 3. Building Firmware & FPGA Bitstream

### A. Lattice ECP5-85F Bitstream (`jes68k_virt68k.bit`)
```bash
# Requires yosys, nextpnr-ecp5, and prjtrellis (ecppack)
make bitstream
# Produces: build/jes68k_virt68k.bit (target: LFE5U-85F caBGA-381, timed for speed grade 6, so it also suits the faster -8; 205/205 LPF pins)
```
That design is for NetBSD, Linux and Win311-030. The older machines have one each, all with the same boot menu in it: `make bitstream-genesis`, `bitstream-ti` and `bitstream-mvme` (OpenBSD).

### B. `RP2350B` Firmware Images (`.uf2`)
```bash
# Requires the Pico SDK, cmake, ninja and picotool
export PICO_SDK_PATH=/path/to/pico-sdk
make firmware
# Produces: build/jes68k_sysctrl.uf2 (motherboard, U_RP) and build/jes_dg64_dock.uf2 (dock, U4)
```

### C. Prepare the microSD Card
Write the whole card. It holds the boot menu, the FPGA designs that are built and the systems you name, and **everything that was on the card is lost.**
```bash
make bitstream bitstream-genesis bitstream-ti bitstream-mvme bitstream-mac    # the FPGA designs
make fetch-netbsd netbsd-disk linux-m68k openbsd-disk win311    # the systems, only once
python3 tools/jes68k_sd_builder.py --systems netbsd,linux,openbsd,win311 --image build/jes68k_card.img
# Then write build/jes68k_card.img to the card with Raspberry Pi Imager ("Use custom") or balenaEtcher
```

**NetBSD, Linux and OpenBSD have their disk in a file** (`/NETBSD/ROOT.IMG`, `/LINUX/DISK.IMG`, `/OPENBSD/ROOT.IMG`), named by `disk=` in `/JES68K/MENU.CFG`. The RP2350B tells the FPGA where that file lies, and the system sees only its sectors. The file has to be in one piece on the card; the boot menu says so if it is not. Linux's disk comes empty: `mkfs.ext2 /dev/vda`, then `mount /dev/vda /mnt`.

**A Macintosh** needs your own IIci ROM and System 7 disk in `emulator/web/os` (`mac-iici.rom`, `mac-system753.dsk.gz`; `tools/build_mac_system_disk.py` makes the disk from a plain HFS image, without a partition map, of an English System 7.5.3); then add `mac` to `--systems`. Its disk is `/MAC/MACHD0.IMG`.

**The date** comes from the clock chip, not from the card. Two more lines in `MENU.CFG` belong to it: `clock=local` for a system that expects local time instead of UTC (Windows), and `date_addr=` for one that reads the date from memory (OpenBSD). The card tool writes both.

**Without Windows** you can also copy the files to a card that is already formatted: 32 GB or less, FAT32 with an MBR partition table.
```bash
python3 tools/jes68k_sd_builder.py --systems netbsd,linux,openbsd --out /Volumes/JES68K_SD
```

---

## 4. Staged Hardware Bring-Up Checklist (DO NOT Install `MC68030RC` Until Stage 5!)

**Do stages 1 to 3 before you solder in the two sockets,** stages 1 and 2 within 5 working days after delivery: that is PCBWay's limit for complaints. **If a value is wrong, change nothing on the board.** Send PCBWay the value and photos. You need a multimeter, an oscilloscope and a supply with an adjustable current limit.

Follow this exact sequence with a current-limited bench 5 V supply (`500 mA` limit initially, then `2.0 A`) on `J_PWR`. On such a supply, and on an ordinary PC port, `J_USBA` and `J_ACC` stay off by design: they need a USB-C source of `1.5 A` or more, or the command `usb on`. `J_UART` pin 1 is a `3.3 V` output: leave it open.

### Stage 1 — Cold Resistance & Power Rail Smoke Test (CPU Socket EMPTY)
1. Measure resistance to `GND` on all 5 rails before applying power (`> 100 Ω` on `+5V`/`+3V3`/`+2V5`/`+3V3_ANA`; `+1V1` may read much lower because the FPGA core itself conducts; near `0 Ω` is a short).
2. Apply `5.0 V` via `J_PWR` and verify every rail with a multimeter:
   - `+5V` (at `U1` pin `F2`): **`4.90 – 5.15 V`**
   - `+3V3` (at `J_JTAG` pin 4): **`3.23 – 3.43 V`**
   - `+1V1` (at `C_B11_O1`): **`1.08 – 1.12 V`** (nominal `1.0992 V` from `3.74 kΩ / 10 kΩ`)
   - `+2V5` (at `C_L25_O`): **`2.45 – 2.55 V`**
   - `+3V3_ETH` (at `C_ETH_BULK`): **`3.23 – 3.43 V`**
   - `+3V3_ANA` (at `C_L33A_O`): **`3.25 – 3.35 V`**
   - `RP_DVDD` (at `C_RP_DV`): **`1.07 – 1.13 V`**. Above `1.2 V` switch off at once.
   - `R_LSOE_PU` pad 1 (same net as `U_LS3` pin 25): **below `0.2 V`**. A few milliseconds after `+1V1`, `Q_LSOE` pulls this line low and so switches on the address shifters `U_LS3` and `U_LS4`. If it stays at `3.3 V`, the CPU's addresses do not reach the FPGA.
   - Front green `D_PWR` LED illuminates immediately; `U1` pins `F12` (`~RESET`) and `H2` (`~HALT`) are automatically held LOW by `Q_DONE`/`Q_RST_HOLD`/`Q_HALT_HOLD` until ECP5 configures.
3. **Clock test, with the FPGA still empty and both sockets empty:** `U_CLKBUF` pin 4 and `U_FPU_CLKBUF` pin 4 show **`25.000 MHz`** at `5 V` on an oscilloscope. This clock comes from `Y4`, `U_KEEPCLK` and `R_KEEPCLK` and protects the CPU whenever the FPGA is silent. **If it is missing, do not plug in the CPU or the FPU.**

### Stage 2 — `RP2350B` Enumeration & Flash
1. With only this one board connected, and CPU, FPU and cartridge out, connect `J_PWR` to host USB (short `J_BOOT` jumper if reflashing an already-programmed `U_FL_RP`); verify `RP2350B` enumerates as `RP2350` mass-storage UF2 bootloader (or probe SWD via `J_SWD`).
2. Copy `build/jes68k_sysctrl.uf2`; confirm dual USB-CDC serial ports enumerate cleanly. The first is the console, the second the command line of the system controller. With a source of `1.5 A` or more, or after `usb on` there, the hub `FE1.1s` (`U_HUB`) and the ports `J_USBA` / `J_ACC` come up without tripping `USB_FLG_N`.
3. **Clock and battery.** Do this without the cell first, then with it, on the second serial port:
   - Without a cell type `clock`. **`clock=not set`** is right. `ERR` with "the clock chip does not answer" means a fault at `U_RTC` or its two lines.
   - Switch off, clip the `CR2032` into `J_BAT`, **plus side up**, switch on, and set the clock with the date, the time and your distance from UTC, for example `clock 2026-12-29 21:45 -06:00`. The answer has to end in **`(battery switch on)`**.
   - Unplug `J_PWR` for ten minutes and plug it in again. `clock` must show the right time. If it says `not set`, measure the cell (`3.0 V` or more) and whether it sits the right way up, before you suspect the board.

### Stage 3 — Lattice ECP5-85F JTAG IDCODE & Bitstream Bring-Up
1. Attach a Lattice/FTDI JTAG probe to `J_JTAG` **with single wires as in [`JTAG.md`](../JTAG.md), never with a 2×5 plug: it would short `+3V3`** (`openFPGALoader -c ft2232 --detect`) and verify `LFE5U-85F` IDCODE **`0x41113043`**.
2. Run `make bitstream`, so that the file belongs to the present code. **With both sockets empty** write `build/jes68k_virt68k.bit` into the flash (`openFPGALoader -c ft2232 -f build/jes68k_virt68k.bit`). While the flash of a new board is empty, the FPGA may refuse a bitstream that is loaded straight into its memory; that is no fault of the board.
   **Later, with a CPU or FPU fitted, do not use JTAG:** while it starts, the CPU would run without a reset for a moment. Copy the file to the microSD card as `/JES68K/BIT/VIRT68K.BIT`, type `mode netbsd` on the second serial port of `J_PWR` and wait for `OK loaded`. Copying alone is not enough: once the flash holds a bitstream, the card's file is not taken over by itself.
3. Verify:
   - The `HDMI` monitor locks to **640×480 @ 60 Hz** and shows a nearly black picture with a cursor, or the boot menu. There are no color bars.
   - `LAN8720A` link LED (`J_ETH`) lights up on Ethernet cable plug-in and `led_eth` turns on.
   - `U_CLKBUF` pin 4 / `U1` pin `E1` AND `U_FPU_CLKBUF` pin 4 / `U_FPU` pin `C2` show clean, phase-locked **25.000 MHz 5 V square waves** on an oscilloscope. The clock must keep running at every restart: set the oscilloscope to trigger on LOW pulses longer than `500 ns`, press `SW_RST` several times, then repeat with HIGH pulses. It must never trigger (a single pulse of up to about `200 ns` is normal).
   - `+1V1` at `C_FPGA3` (top side, beside `U2`) with the FPGA running: about `1.09 V` is expected, **`1.055 V`** is the minimum. If it is lower, something is faulty: leave CPU and FPU out, change nothing, and send PCBWay this value, the value at `C_B11_O1` and photos. If `C_B11_O1` still shows about `1.07 V` or more, the loaded FPGA design draws too much current; if it shows less, the regulator is at fault.
   - `U_FPU` pin `B4` (`~SENSE`) reads **`+5.0 V`** when `U_FPU` is empty (pulled up by `10 kΩ` `R_FPU_SENSE`).
   - `U1` pins `F12` (`~RESET`) and `H2` (`~HALT`) sit at clean **`+5.0 V`** once `sdram_init_done` & `pll_locked` assert, **without a microSD card in `J_SD`**: with a card the boot menu holds both at `0 V` until it has started an entry. If they stay low without a card, press `SW_RST` once: it reloads the FPGA.
   - Note the current that the supply shows now. Stage 5 needs it.

### Stage 4 — `JES-DG64` Cart Dock Smoke Test
1. Before `J_CART` is soldered in, connect only the dock to a PC and measure: `C4` **`5 V`**, `J_SWD` pin 1 **`3.3 V`**, `C5` **`0 V`** (the slot is still off), `+1V1` at `C7` **`1.07 – 1.13 V`** (above `1.2 V` switch off at once).
2. Flash `build/jes_dg64_dock.uf2` onto `JES-DG64` (`U4`). Leave the dock plugged directly into the PC, with the motherboard disconnected, and run:
   ```bash
   python3 tools/jes68k_cart_tool.py --port /dev/cu.usbmodem* ping
   ```
   `ping` answers with the firmware version and whether a cartridge is in the slot, without switching the slot on. Dock firmware, tool and the motherboard's side of `J_ACC` are tested only against simulated hardware so far.
3. Unplug the dock, solder in `J_CART`, look for bridges, and repeat the measurements of step 1.
4. Only when the tool works: with the dock unplugged, insert a Genesis cartridge with its label to the front edge. **Never insert it backwards: the dock would put `5 V` on the wrong contacts.** Start with a cheap cartridge without a battery and check `probe`, `dump` and the header checksum. Before you pull a cartridge out, switch the slot off with the tool (`off`) or the ACTION button, then unplug the dock.

### Stage 5 — Install Physical `MC68030RC` (+ Optional `MC68881RC`/`MC68882RC` FPU) & Boot `NetBSD/virt68k`
1. Only if the clock tests of stages 1 and 3 passed: power OFF and solder in the two sockets `U1` and `U_FPU`, with nothing in them. **Then test the empty sockets, before any chip goes in:**
   - Look at every joint for bridges and missed pins. With an ohmmeter check that no contact next to a `+5V` contact is shorted to it, and repeat the resistance test of stage 1.
   - Power ON without a microSD card, with the current limit a little above the current you noted in stage 3, and repeat the voltages of stage 1.
   - Measure inside the socket contacts with a thin wire, not at the solder side, because that also finds a missed joint: **`25 MHz`** at `U1` `E1` and `U_FPU` `C2`, **`+5.0 V`** at `U1` `F12` and `H2`. No clock at `E1`, no CPU.
2. Power OFF completely. Inspect `MC68030RC` PGA-128 pins and align beveled corner **`A1` to Top-Left** (`U1` square gold pad `A1`). Seat gently and evenly into the socket. Leave `U_FPU` empty on the first power-on to verify clean CPU bring-up and auto-`~SENSE` FPU-absent detection.
3. Power ON and plug a standard Cisco RJ45 console cable into **`J_CON`** (or open the `J_PWR` USB-C CDC console) at **`115200 8N1`**, flow control **none** — zero jumpers required. With everything running, `+5V` at `C_CPU_BULK` must be **`4.75 V`** or more.
4. Choose **First power-on test** in the boot menu and confirm that **`JES-68K M68030 OK`** appears, then choose **NetBSD** to watch `ld0` (microSD), `vioif0` (`J_ETH`, `PHYAD=0`), and `vioif1` (`J_ETH1`, `PHYAD=1`) attach cleanly!
5. Power OFF, insert your **`MC68881RC` or `MC68882RC`** into `U_FPU` with beveled corner **`A1` at Top-Left** (square gold pad `A1`), power ON, and measure pad 1 of `R_FPU_SENSE`, the left pad of the resistor to the right of `U_FPU`: **`0 V`** with an FPU, `+5 V` without. Then confirm NetBSD reports **`fpu0: mc68881`** or **`mc68882`** hardware FPU!
