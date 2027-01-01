# JES-68K: the whole board in simulation

This directory holds a virtual motherboard, on which the FPGA's real design runs beside models of the other chips, and a suite that runs the controller's real firmware on an emulated Cortex-M33. No board has been built yet: everything here is simulation, and the chapter "What this cannot show" says where it ends.

Run both suites with:

```sh
make test-cosim
```

## 1. Full-Board 205-Pin Verilator Co-Simulation (`jes68k_board_tb.v` + `jes68k_full_cosim.cpp`)

Runs the FPGA's top level (`rtl/jes68k_ecp5_top.v`), the same source as for the bitstream, wired pin by pin to models of the other chips on the motherboard. Only the PLL is replaced: the test bench supplies its 100, 50 and 25 MHz clocks (`JES68K_SIM_CLOCKS`).

- **A virtual MC68030 and a virtual MC68882**, each a chip of its own in its socket (see below), with the level shifters, the FPU's select logic and the backup clock of the motherboard between them and the FPGA
- **2× Alliance AS4C32M16SB-7TCN 128 MB 32-bit SDRAM** (JEDEC `PALL` + `2× REF` + `MRS` `CL=2` init, 4-bank × 8192-row `ACT`/`READ`/`WRITE`, active-high `DQM` byte masks, continuous refresh)
- **Real RP2350B C11 firmware** (`jes68k_boot.c`, `jes68k_fat32.c`, `jes68k_w25q.c`, `jes68k_hid_kbd.c`, `jes68k_menu.c`) driving Bank 8 IPC SPI & shared microSD SPI pins
- **Shared Hirose microSD SPI SDHC card** (`CMD0`/`8`/`55`/`41`/`58`/`17`/`24`) with live contention checks against ECP5 Bank 3
- **Winbond W25Q128JVSIQ QSPI NOR Flash** (programs and CRC-32 verifies the real `build/jes68k_virt68k.bit` bitstream)
- **Dual Microchip LAN8720A 100BASE-TX RMII PHYs + Shared Clause-22 MDIO** (`PHYAD=0` & `PHYAD=1` with Port 0 ↔ Port 1 wire-level loopback)
- **115200 8N1 Full-Duplex UART + HDMI 80×30 VT100 Pixel Monitor**
- **Bus-contention monitors** in every step of 5 ns (`conflict_cpu_d`, `conflict_sdram_dq`, `conflict_sd_bus`)

### 7 End-to-End Verification Phases
1. **POR + JEDEC SDRAM Init**: 65,536-cycle Power-On Reset + `AS4C32M16SB-7TCN` `CL=2` init before `/RESET` & `/HALT` release.
2. **RP2350B Bootloader + Shared microSD + W25Q128 + Boot Menu**: Streams real `build/jes68k_virt68k.bit` (498.5 KB) off microSD SPI into `W25Q128`, parses `/JES68K/MENU.CFG`, renders ANSI Boot Menu over Bank 8 IPC to UART + HDMI VT100, processes USB HID keyboard report.
3. **IPC SDRAM DMA -> Stage-1 Boot ROM -> Stage-2 Monitor**: `jes68k_menu_boot_item()` loads Stage-2 into SDRAM via Bank 8 IPC, verifies word 0, releases `/RESET`, and boots the MC68030 through the real `jes68k_bootrom.v` SDRAM test to the `jes68k>` prompt.
4. **Full-Duplex 115200 UART RX -> Goldfish TTY DMA -> Stage-2 Commands**: Exercises `'i'` (hardware probe), `'m'` (128 MB SDRAM stride verify), and `'q'` (`CTRL_HALT` -> `/HALT=0`).
5. **VirtIO-blk `ld0` DMA <-> Hirose microSD SPI Pins + MC68030 IPL2 `/AVEC` IACK**: Byte-exact `CMD24` write & `CMD17` readback at LBA 4096 plus real Goldfish PIC1 -> `/IPL` -> `/AVEC` interrupt acknowledge.
6. **Dual-NIC 100BASE-TX MDIO + 50 MHz RMII + CRC-32 Loopback**: Both LAN8720A PHYs link up via shared MDIO; `vioif0` transmits a VirtIO-net frame over wire-level RMII to `vioif1` DMA byte-exact.
7. **Linux 6.12.22 starts** and writes its first line. This short test puts the kernel into memory by itself and ends there; `make test-cosim-linux` starts it from the boot menu and goes on to the shell.

Between phases 4 and 5 the 68030 runs small programs of its own: locked cycles (`TAS`, `CAS`), operands at odd addresses, a square root on the 68882, both caches switched on, a device register read twice, and an interrupt out of `STOP`.

`COSIM_CORNER=slow` (default), `fast` or `skewed` chooses where the delays of the 68030 and the 68882 lie within their data sheets; `COSIM_NO_FPU=1` leaves the 68882's socket empty. The long runs of whole systems below use one corner (`slow`, unless told otherwise); the short test runs in all three with the planted faults.

### Linux to the Shell, NetBSD to Its Login (`make test-cosim-linux`, `make test-cosim-netbsd`)

Both start as they will on the real board: from the boot menu of an SD card that `tools/jes68k_sd_builder.py --systems` wrote, loaded by the RP2350B's firmware. Each takes half an hour or more.

**The date** comes from a virtual clock chip (`firmware/rp2350_sysctrl/tests/virtual_rtc.c`), which has been set and has then lived on its battery for three days. Linux, NetBSD, OpenBSD and Win311-030 all have to show its time.

- **Linux** goes to its shell. The test then types commands: random data written to the disk and compared, a new file system with a file that is still there after mounting it again, and ARP requests from one network port to the other.
- **NetBSD** goes to its login, mounts its root file system from the card, reads it and copies a file, which the test then looks for in the card's own bytes.
- **Each system sees one file of the card as its disk.** At the end the test compares the rest of the card with what it was before: not a byte of it may have changed.
- **Old data in the 68030's caches.** The real chip does not notice when the FPGA writes to memory. NetBSD and Linux switch both caches on, and their drivers expect that memory and cache agree. So every value that comes out of the data cache is compared with memory, and every difference is counted and shown.

### OpenBSD to a Shell or to Its Login (`make test-cosim-mvme`, `make test-cosim-mvme-login`)

OpenBSD needs the chips of another computer, Motorola's MVME147, so it is an FPGA design of its own (`docs/07-fpga-systems-plan.md`) and a board of its own in this simulation. The test starts it from the boot menu and types: ping to a machine at the other end of the network wires (`network_peer.h`), a copied file that must then be found in the card's bytes, and `halt`. After that the boot menu has to come back. The first command starts it in single-user mode, the second one with all its services, which takes hours. `make test-mvme` compares the single chips with those of the emulator.

### Win311-030 on the Same Board (`make test-cosim-win311`)

This run takes ten minutes or more, so it has a target of its own. It starts from a card image that `tools/jes68k_sd_builder.py --systems win311 --image` wrote (FAT32 partition with the boot menu, FAT16 partition with C:). Memory holds random values, as after a real power-on. The RP2350B firmware reads the card, loads Windows and releases the 68030. The run then checks:

- the desktop comes up and **every one of the 307,200 pixels sent to the HDMI encoder equals the picture in memory**
- mouse movement, a click and four keys arrive through the RP2350B's link and start the calculator and get the square root of 144 from the 68882
- the screen never ran out of pixels while the CPU was working, and there was no bus error

It needs `make bitstream win311` first and leaves its last picture in `build/win311_on_board.ppm`.

### A Macintosh IIci (`make test-cosim-mac`)

The FPGA with the Macintosh's chips (`docs/07-fpga-systems-plan.md`). The test uses this project's own diagnostic ROM, so it needs nothing of Apple's, and takes about a minute. It goes from the boot menu to the ROM's picture, presses a key and moves the mouse; each time the picture on HDMI has to be the emulator's, pixel for pixel. Then it copies two sectors on the Mac's disk, looks for them in the card's own bytes, changes a setting, goes back to the menu with Ctrl+Alt+Home and starts again. The setting has to come back from the card.

`make test-cosim-mac-card` does it with System 7. It needs your own ROM and disk in `emulator/web/os` and leaves pictures in `/tmp/jes68k_mac/shots`.

### Faults on Purpose (`make test-cosim-faults`)

`planted_faults.py` puts one fault at a time into a copy of the FPGA's design and runs the short test in all three timing corners. Every fault has to be noticed: an answer that stays too long after `/AS`, data that come too late, a missing `/CIIN`, a read that answers only the bytes asked for, a write of three bytes that puts down four, a missing `/AVEC`, an FPGA that answers the FPU's cycles as well, and a mistake between the 100 MHz and the 50 MHz clock. The test bench before this one, in which the processor was only an instruction interpreter, let five of these eight pass.

## 2. The Virtual MC68030 and MC68882 (`chips/`)

`make test-chips` tests the two models by themselves. They are test equipment: nothing of them goes into the FPGA, and the board carries the real chips.

- **`mc68030.h/.cpp`: the bus unit**, written from Motorola's MC68030 User's Manual. It moves the pins half a clock at a time with the data sheet's delays: read, write and read-modify-write cycles, dynamic bus sizing, wait states, retry, bus arbitration, `/HALT`, `/RESET`, interrupt and breakpoint acknowledge, coprocessor cycles. It has the prefetch pipe, the instruction and the data cache (256 bytes each, real tags, `/CIIN`, write allocation) and the MMU's translation cache with table searches on the bus. As on the real chip, the data cache does not notice when somebody else writes to memory. It also writes down when the board breaks the data sheet, for example when an answer stays longer than 40 ns after `/AS`.
- **`mc68882.h/.cpp`: the coprocessor**, written from the MC68881/MC68882 User's Manual: its registers on the bus, the dialogue of primitives with the 68030, busy times, exceptions, state frames.
- **`core_pins.h`** puts the same 68030 directly on the pins of a single FPGA core, for `make test-ti`, `make test-genesis`, `make test-mvme` and `make test-mac`.

What the instructions compute comes from the emulator's processor core (Musashi, `emulator/third_party/musashi`). `test_same_results.cpp` runs random programs on the virtual chips and on that plain core and compares registers and memory. This shows that caches, prefetching and the coprocessor's dialogue change no result. It does not check the arithmetic itself against a second source.

## 3. What This Cannot Show

- **A model written from the manual is not the chip.** Where the manual is silent or wrong, so is the model. Errata of real chips are not in it.
- **Nothing electrical:** no signal edges, reflections, crosstalk, supply noise, heat or level margins. The FPGA's own delays come from the timing report of `make bitstream`, not from this simulation.
- **Simplified in the 68030:** a write's bus error is reported at once, data faults use the short stack frame and run the instruction again, there is no trace and no address error, and prefetches may come a cycle earlier or later than in the chip. Bursts are left out: systems do ask for them, but the FPGA holds `/CBACK` and `/STERM` inactive, so the 68030 never gets one. The time that instructions take inside the chip is approximate.
- **Simplified in the 68882:** one instruction at a time, 80-bit results only (the rounding precision in FPCR is ignored), and transcendental functions and packed decimal numbers with the accuracy of the PC's double format.
- **The radio** of the Bluetooth module and real USB devices.

## 4. Real ARMv8-M Cortex-M33 Firmware Suite (`arm_m33_test/`)

Compiles the real RP2350B firmware sources (`jes68k_boot`, `jes68k_fat32`, `jes68k_w25q`, `jes68k_cli`, `jes68k_hid_kbd`, `jes68k_menu`, `genesis_reader`, `jecd_protocol`, `jes68k_bootinfo`) with the exact RP2350B Cortex-M33 ABI (`-mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp`) and executes them natively on `qemu-system-arm -M mps2-an505 -cpu cortex-m33` with hardware fault traps (`HardFault`/`UsageFault`/`MemManage`/`BusFault`) and RP2350B SRAM heap tracking, followed by `picotool info -a` auditing of the flashable `.uf2` images.
