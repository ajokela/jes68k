# Model JES-68K (`jes68k`) — JTAG & SWD Programming Reference

## Compatible JTAG Programmer

- **Tested / Recommended:** FT2232H-based Lattice **`HW-USBN-2B`** USB JTAG/SPI programmer (`30 Mb/s`, e.g., Amazon ASIN [`B0BKPZNGNW`](https://www.amazon.com/dp/B0BKPZNGNW), Tigard, or Sipeed FT2232D).
- **Target FPGA:** Lattice ECP5 **`LFE5U-85F-8BG381I`** (pin-compatible with `-8BG381C`/`-6BG381I`/`-6BG381C`, expected JTAG IDCODE: **`0x41113043`**).
- **Configuration Flash:** Winbond **`W25Q128JVSIQ`** (`U_FL_FPGA`, 16 MB QSPI).

> **Note:** JTAG is only needed for Day-1 bring-up and RTL debugging. Once `RP2350B` (`U_RP`) is flashed with `jes68k_sysctrl.uf2`, new ECP5 bitstreams come from the front microSD card (`J_SD`), as described below the `openFPGALoader` commands.

---

## `J_JTAG` Header Pinout (2×5, 2.54 mm Pitch)

> **WARNING:** Do **NOT** plug a 2×5 Lattice ribbon cable straight onto `J_JTAG`.
> `J_JTAG` on [jes68k_rev01.kicad_pcb](hardware/jes68k_rev01.kicad_pcb) uses the standard 2×5 Altera/ARM JTAG pinout, which differs from Lattice's 2×5 ribbon. **Use the 6 individual flying Dupont leads** shipped with the programmer.

### Flying-Lead Wiring Table

| Programmer Lead | `J_JTAG` Pin | JES-68K Net | Notes |
|---|---|---|---|
| `TCK` | **Pin 1** | `JTAG_TCK` | Square pad = Pin 1 |
| `GND` | **Pin 2** *(or **10**)* | `GND` | Common ground reference |
| `TDO` | **Pin 3** | `JTAG_TDO` | Data out from ECP5 |
| `VCC` / `VREF` | **Pin 4** | `+3V3` | **Voltage reference only — keep programmer 5 V/3.3 V power output OFF** (power board via `J_PWR`) |
| `TMS` | **Pin 5** | `JTAG_TMS` | Mode select |
| `TDI` | **Pin 9** | `JTAG_TDI` | Data in to ECP5 |

Pins `6`, `7`, and `8` are `NC` (unconnected).

```text
  J_JTAG (Top View, 2x5 2.54mm)
  +------------------+
  | [1] TCK   GND  2 |
  |  3  TDO  +3V3  4 |
  |  5  TMS    NC  6 |
  |  7   NC    NC  8 |
  |  9  TDI   GND 10 |
  +------------------+
```

---

## `openFPGALoader` Commands (macOS / Linux)

Install on macOS via Homebrew:

```bash
brew install openfpgaloader
```

1. **Detect ECP5-85F on the JTAG chain** (should report `LFE5U-85F`, IDCODE `0x41113043`):
   ```bash
   openFPGALoader -c ft2232 --detect
   ```
2. **Load bitstream directly to ECP5 SRAM** (volatile — fast iteration). **Only with empty CPU and FPU sockets:** the CPU would run without a reset for about a second. On a new board do step 3 first, because the FPGA may refuse this way while its flash is empty:
   ```bash
   openFPGALoader -c ft2232 build/jes68k_virt68k.bit
   ```
3. **Burn bitstream into onboard `W25Q128JVSIQ` QSPI flash** (non-volatile). **Also only with empty CPU and FPU sockets:** before the flash is written, the CPU would run without a reset for some milliseconds:
   ```bash
   openFPGALoader -c ft2232 -f build/jes68k_virt68k.bit
   ```

**With a CPU or FPU fitted, use the microSD card instead of JTAG:** copy `build/jes68k_virt68k.bit` to the card as `/JES68K/BIT/VIRT68K.BIT`, type `mode netbsd` on the second serial port of `J_PWR` (`JES-68K System Controller CLI`) and wait for `OK loaded`. The `crc32` in the answer must match the output of `crc32 build/jes68k_virt68k.bit` on the Mac. Copying alone is not enough: once the flash holds a bitstream, the card's file is not taken over by itself, and `SW_RST` only restarts from the flash.

*(If your FT2232H cable maps JTAG to Channel B instead of Channel A, pass `--ftdi-channel 1`.)*

---

## `J_SWD` Pinout (`RP2350B` on Both Boards)

Both `JES-68K` (`U_RP`) and `JES-DG64` (`U4`) share the exact same 1×4 2.54 mm `J_SWD` header (only needed for GDB debugging; normal `.uf2` flashing uses USB mass-storage over `J_PWR` / `J_USB`):

| `J_SWD` Pin | Net |
|---|---|
| **Pin 1** *(square pad)* | `+3V3` |
| **Pin 2** | `SWD_CLK` |
| **Pin 3** | `GND` |
| **Pin 4** | `SWD_DIO` |
