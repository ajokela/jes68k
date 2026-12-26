# JES-16 (jes68k) Near-1:1 Full-Board Hardware Co-Simulation Suite

This directory provides a cycle-accurate, physical-pin-level virtual motherboard testbench and an ARMv8-M Cortex-M33 firmware execution suite, keeping the browser emulator (`emulator/web/jes16.wasm`) lean while rigorously verifying the real hardware stack end-to-end before PCB fabrication.

Run both suites with:

```sh
make test-cosim
```

## 1. Full-Board 205-Pin Verilator Co-Simulation (`jes16_board_tb.v` + `jes16_full_cosim.cpp`)

Instantiates the **100% unmodified** synthesized Lattice ECP5-85F top-level SoC (`rtl/jes16_ecp5_top.v`) wired at the physical pin level to behavioral IC models of every external motherboard component:

- **MC68030RC + PMMU + MC68882** (Musashi driving real `/AS`, `/DS`, `R/W`, `SIZ`, `FC`, `A[31:0]`, `D[31:0]`, `/DSACK[1:0]`, `/BERR`, `/IPL[2:0]`, `/AVEC`, `/RESET`, `/HALT`, and verifying `SN74LVCH16T245` `DIR`/`/OE`)
- **2× Winbond W9825G6KH-6 64 MB 32-bit SDRAM** (JEDEC `PALL` + `2× REF` + `MRS` `CL=2` init, 4-bank × 8192-row `ACT`/`READ`/`WRITE`, active-high `DQM` byte masks, continuous refresh)
- **Real RP2350B C11 firmware** (`jes16_boot.c`, `jes16_fat32.c`, `jes16_w25q.c`, `jes16_hid_kbd.c`, `jes16_menu.c`) driving Bank 8 IPC SPI & shared microSD SPI pins
- **Shared Hirose microSD SPI SDHC card** (`CMD0`/`8`/`55`/`41`/`58`/`17`/`24`) with live contention checks against ECP5 Bank 3
- **Winbond W25Q128JVSIQ QSPI NOR Flash** (programs and CRC-32 verifies the real `build/jes16_virt68k.bit` bitstream)
- **Dual Microchip LAN8720A 100BASE-TX RMII PHYs + Shared Clause-22 MDIO** (`PHYAD=0` & `PHYAD=1` with Port 0 ↔ Port 1 wire-level loopback)
- **115200 8N1 Full-Duplex UART + HDMI 80×30 VT100 Pixel Monitor**
- **Continuous Bus-Contention Monitors** on every 50 MHz clock edge (`conflict_cpu_d`, `conflict_sdram_dq`, `conflict_sd_bus`)

### 7 End-to-End Verification Phases
1. **POR + JEDEC SDRAM Init**: 65,536-cycle Power-On Reset + `W9825G6KH-6` `CL=2` init before `/RESET` & `/HALT` release.
2. **RP2350B Bootloader + Shared microSD + W25Q128 + Boot Menu**: Streams real `build/jes16_virt68k.bit` (498.5 KB) off microSD SPI into `W25Q128`, parses `/JES16/MENU.CFG`, renders ANSI Boot Menu over Bank 8 IPC to UART + HDMI VT100, processes USB HID keyboard report.
3. **IPC SDRAM DMA -> Stage-1 Boot ROM -> Stage-2 Monitor**: `jes16_menu_boot_item()` loads Stage-2 into SDRAM via Bank 8 IPC, verifies word 0, releases `/RESET`, and boots the MC68030 through the real `jes16_bootrom.v` SDRAM test to the `jes68k>` prompt.
4. **Full-Duplex 115200 UART RX -> Goldfish TTY DMA -> Stage-2 Commands**: Exercises `'i'` (hardware probe), `'m'` (64 MB SDRAM stride verify), and `'q'` (`CTRL_HALT` -> `/HALT=0`).
5. **VirtIO-blk `ld0` DMA <-> Hirose microSD SPI Pins + MC68030 IPL2 `/AVEC` IACK**: Byte-exact `CMD24` write & `CMD17` readback at LBA 4096 plus real Goldfish PIC1 -> `/IPL` -> `/AVEC` interrupt acknowledge.
6. **Dual-NIC 100BASE-TX MDIO + 50 MHz RMII + CRC-32 Loopback**: Both LAN8720A PHYs link up via shared MDIO; `vioif0` transmits a VirtIO-net frame over wire-level RMII to `vioif1` DMA byte-exact.
7. **Real Linux 6.12.22-jes68k Kernel Boot**: Boots the actual MC68030 Linux 6.12.22 ELF kernel across physical MC68030 pins -> Verilated `jes16_ecp5_top.v` -> `W9825G6KH-6` SDRAM -> `115200` `ipc_uart_tx` banner.

## 2. Real ARMv8-M Cortex-M33 Firmware Suite (`arm_m33_test/`)

Compiles the real RP2350B firmware sources (`jes16_boot`, `jes16_fat32`, `jes16_w25q`, `jes16_cli`, `jes16_hid_kbd`, `jes16_menu`, `genesis_reader`, `jecd_protocol`, `jes16_bootinfo`) with the exact RP2350B Cortex-M33 ABI (`-mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp`) and executes them natively on `qemu-system-arm -M mps2-an505 -cpu cortex-m33` with hardware fault traps (`HardFault`/`UsageFault`/`MemManage`/`BusFault`) and RP2350B SRAM heap tracking, followed by `picotool info -a` auditing of the flashable `.uf2` images.
