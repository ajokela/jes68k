# The remaining systems on the real board: scope and plan

Started 2026-12-28. The browser emulator runs nine systems. When this plan was written, the board's FPGA design covered
three of them: Linux, NetBSD and Win311-030. This plan covers the other six. **State:** the Genesis and the TI
calculators run in the full-board simulation (`make test-cosim-genesis`, `make test-cosim-ti`), and so does OpenBSD, up to its
login (`make test-cosim-mvme`, `make test-cosim-mvme-login`). The Mac IIci runs there with our own test ROM (`make test-cosim-mac`), and
System 7 starts there up to its desktop (`make test-cosim-mac-card`, with your own ROM and disk). SunOS and the Amiga are not started.

## Rules

1. **The real MC68030 and MC68882 run the software of every system.** The FPGA is only the rest of the machine:
   picture, sound, timers, disks, the Z80. No copy of the main CPU goes into the FPGA.
2. **Every bitstream contains the way back to the boot menu:** the link to the RP2350B, the CPU hold, the text screen
   and the release of the microSD card. All systems share one top level, `rtl/jes68k_ecp5_top.v`; only the part between
   the CPU bus and the picture differs. So a new system cannot leave the menu out.
3. **The board does not change.** Every system is a file on the microSD card (`/JES68K/BIT/*.BIT`) that the RP2350B
   loads into the FPGA.
4. **Our own emulator is the reference.** Each chip is written test first and compared with the emulator's version;
   then the whole system runs in the full-board simulation, with a virtual MC68030 and MC68882
   (`cosim/chips`, test equipment only) in their sockets.
5. **No borrowed cores.** The project is MIT-licensed, the well-known Genesis and Amiga cores are GPL.

## What is missing

| System | Chips for the FPGA | Also needed | Size of the job |
|---|---|---|---|
| **Sega Genesis** | picture chip (VDP), Z80, YM2612, SN76489, joypad ports, cartridge banks and battery RAM | cartridge from the dock or a file into SDRAM, saves back to the card | large, **runs in simulation** |
| **TI-89 / TI-92 Plus** | LCD controller with gray levels, key matrix, timers, flash ROM, beeper | a small helper program, because calculator software was written for a 68000; keyboard mapping; what the user archives back to the card | medium, **runs in simulation** |
| **OpenBSD (MVME147)** | PCC (timers, interrupts, SCSI DMA), WD33C93 SCSI, two Z8530 serial chips, LANCE network, clock with NVRAM | boot ROM code for the 147Bug calls, which the emulator answers in C | medium, **runs in simulation** |
| **Mac IIci (System 7)** | VIA, RBV, color table, NCR 5380 SCSI, sound chip, ADB keyboard and mouse, clock with settings memory | your own IIci ROM and System disk from the card; picture memory in SDRAM | large, **runs in simulation** |
| **SunOS (Sun-3/80)** | I/O MMU, ESP SCSI with DMA, two Z8530, LANCE network, clock with NVRAM, black and white picture | boot PROM code for the calls that the emulator answers in C today; 1152x900 has to fit a 640x480 screen | large |
| **Amiga 3000** | Agnus (copper, blitter, DMA), Denise, Paula, two CIAs, floppy, clock | Kickstart or AROS from the card; exact timing between copper, blitter and CPU | largest |

SCSI disks become images on the microSD card, through the SD engine that Linux and NetBSD already use. The two LANCE
chips can sit on the existing Ethernet parts, the serial consoles on the existing text screen and serial port.

The browser emulator still runs Genesis games and calculator software on an emulated 68000. The board uses the 68030 for
them. The emulator can run calculator software in that way too, with the same helper program; that is how it was tested.

## Order

1. **Genesis**, because the cartridge dock depends on it.
2. **TI calculators:** few chips.
3. **OpenBSD:** its SCSI, serial and network chips come back in SunOS and, in part, in the Mac.
4. **Mac IIci**
5. **SunOS**
6. **Amiga**

## Genesis: how it is built

| Part | File | Test |
|---|---|---|
| Picture chip | `rtl/genesis/jes68k_gen_vdp.v` | `cosim/genesis/test_vdp.cpp`: every pixel of every line against the emulator, in games and random scenes |
| Bus of the 68030, shared with the calculators | `rtl/jes68k_m68030_port.v` | `cosim/genesis/test_core.cpp`: the virtual 68030 on the pins |
| Picture timing, colors | `rtl/genesis/jes68k_gen_video.v` | same |
| Memory map, joypads, transfers | `rtl/genesis/jes68k_genesis_core.v` | same: memory map, then whole games, picture by picture |
| Z80 | `rtl/genesis/jes68k_gen_z80.v` | `cosim/genesis/test_z80.cpp` |
| Whole board: menu, SD card, cartridge dock, game, joypad, saves, back to the menu | `rtl/jes68k_ecp5_top.v` | `cosim/genesis/board_genesis.h`: the real menu and save code of the RP2350B beside the 68030, and the real dock firmware on a modelled slot |
| YM2612, SN76489, mixer | `rtl/genesis/jes68k_gen_ym2612.v`, `jes68k_gen_psg.v`, `jes68k_gen_sound.v` | `cosim/genesis/test_sound.cpp` |

**Size.** The whole Genesis bitstream, with menu, SD card and picture output, uses about a sixth of the FPGA's logic and
half of its block RAM, and meets its clock speeds (`make bitstream-genesis`).

**Sound** follows the documents of the real chips, not our emulator, which simplifies them: there the FM envelopes run too
fast, the square waves are an octave too low, and vibrato (LFO) and the looping envelopes (SSG-EG) are missing. It comes out
of the 3.5 mm jack; the HDMI signal carries the picture only.

**Speed.** The 68030 is faster than the console's 7.67 MHz 68000. The FPGA answers each access only after the time that
the old CPU would have needed (four clocks a word) and keeps the caches off. A game that spends most of its time on
fetching instructions therefore runs at about its old speed.

**What can differ from a real console**

- Multiplications, divisions and shifts are quicker inside the 68030. Games that count CPU clocks for picture effects
  within a line may show them in the wrong place.
- The 68030 stores one more word on the stack for each interrupt. A game that builds its own return address for `RTE`
  would fail. Our demo and the two free games tried so far do not do that.
- `TAS` on work RAM does not write, as on the real console.
- The balance between the FM chip and the square waves is the emulator's; it was not measured on a real console.
- 60 Hz only. A PAL cartridge sees a PAL console, but runs at 60 Hz.

**Battery saves.** While a game with battery RAM runs, the RP2350B looks at that RAM all the time and writes it to the
microSD card once the game has changed it and then left it alone for a second. So a save survives the power switch.

- The file is `/GENESIS/SAVES/` + four letters of the title + the checksum + `.SRM`, the same for the cartridge and for a
  ROM file of the same game. Byte N of the file is cartridge address `0x200000 + N`.
- A cartridge's own battery RAM is read at the start, but never written. Once there is a file on the card, the file counts.
- A file that the console has neither read nor written, for example on another card, is never replaced. The new save then
  goes beside it (`.NW1` to `.NW9`), and the menu says so.
- The new contents are written and checked first, and only then does the folder point to them. A power cut leaves the old
  save or the new one, never half of one.
- Not supported: cartridges that keep their saves in a serial EEPROM instead of RAM.

## TI calculators: how they are built

One bitstream (`make bitstream-ti`) is a TI-89, TI-89 Titanium, TI-92 Plus or Voyage 200; the software from the card decides
which. TI's software is not included. Bring a ROM dump of your own calculator or one of TI's upgrade files.

| Part | File | Test |
|---|---|---|
| Memory map, flash memory, timers, clock, keys, beeper, sleep | `rtl/ti/jes68k_ti_core.v` | `cosim/ti/test_core.cpp`: random accesses against the emulator on all four models, then whole systems, picture by picture |
| Display with its gray levels | `rtl/ti/jes68k_ti_lcd.v` | same |
| Helper program for the 68030 | `boot/ti68k_monitor/ti_monitor.S` | `emulator/tests/test_ti68k.c`: calculator code on a 68000 and on a 68030 with the helper, step by step |
| Loading, keys, saves in the RP2350B | `jes68k_ti.c`, `jes68k_ti_keys.c`, `jes68k_saves.c` in `firmware/rp2350_sysctrl/src/` | `test_ti_system.c`: memory must look as the emulator's loader leaves it |
| Saves with TI's own software | same | `test_ti_software.c`: archive a variable, start again from the card, it is still there |
| Whole board: menu, SD card, picture, keys, archive, back to the menu | `rtl/jes68k_ecp5_top.v` | `cosim/ti/board_ti.h` |

Tests with TI's software need your own dump: `make test-ti-software ROM=file` and `make test-ti-rom ROM=file` (whole board,
up to half an hour). With version 3.10 for the TI-89 Titanium, 1,064 of the first 1,100 pictures on the simulated board are exactly
the emulator's, up to the screen with its apps, and what it formats at its first start gets to the card.

**Size.** The bitstream, with menu, SD card and picture output, uses about 6 percent of the FPGA's logic and 27 of its 208
block RAMs. Its 50 MHz part would run at 61 MHz.

**The helper program.** Calculator software expects a 68000: a shorter stack frame for interrupts, `MOVE from SR` allowed
everywhere, addresses of 24 bits. So all of it runs in the 68030's user mode, and 2 KB of our own code in the FPGA's block
RAM do for it what only supervisor mode can: interrupts, `STOP`, access to the status register. The software sees the
stack frames and the status register of a 68000. The 68030 does the work; nothing imitates a CPU in the FPGA.

**Speed.** As with the Genesis, the FPGA answers each access only after the time that the calculator would have needed.
Interrupts and `STOP` take a little longer, because the helper program comes in between.

**Files.** `/TI68K` on the card takes ROM dumps (`.ROM`, `.BIN`) and TI's upgrade files (`.89U`, `.9XU`, `.V2U`, `.TIB`).
Single programs (`.89Z`, `.9XZ`) cannot be loaded from the card yet. The card also has a small demo of our own.

**Keys.** The calculator's keys are on the keyboard: `Ctrl` = 2nd, `Alt` = diamond, `F1` to `F8`, `F9` = APPS, `F10` = MODE,
`F11` = CATALOG, `F12` = ON. On a gamepad: arrows, `A` = ENTER, `B` = ESC, `C` = 2nd, `X` = diamond, `Start` = ON.

**What is kept.** The calculator stores archived variables in its flash memory. While it runs, the RP2350B sees every change
there and writes what the changed 64 KB blocks hold to `/TI68K/SAVES/` once nothing has changed for a second. Empty parts
are left out: TI's software formats 2.6 MB at its first start, and that makes a file of about 25 KB. The rules are those of the Genesis saves: contents first, then the folder entry, and files of others are never replaced. **The calculator's RAM is
not kept.** Going back to the menu is like taking out all its batteries: whatever was not archived is gone.

**What can differ from a real calculator**

- The math chip MC68882 is hidden from the calculator's software, as no calculator had one.
- Trace mode (single steps for debuggers) and results that the 68000's manual calls undefined were not compared.
- No link cable: nothing is connected to the calculator's port, except the beeper that games play through it. Its sound comes
  out of the 3.5 mm jack.

## OpenBSD: how it is built

OpenBSD 5.5 for the MVME147, a VMEbus computer by Motorola with a 68030, a 68882 and 32 MB. The FPGA plays that board's other
chips (`make bitstream-mvme`), and the unchanged kernel runs on the real processor.

| Part | File | Test (`make test-mvme`) |
|---|---|---|
| Timers, interrupts, SCSI DMA (PCC) | `rtl/mvme/jes68k_mvme_pcc.v` | `cosim/mvme/test_chips.cpp`: random accesses against the emulator |
| Serial chips (Z8530) | `rtl/jes68k_z8530.v` | same |
| SCSI chip (WD33C93) and the disk behind it | `rtl/mvme/jes68k_wd33c93.v`, `rtl/jes68k_sd_spi.v` | `cosim/mvme/test_scsi.cpp`: random commands against the emulator |
| Network chip (LANCE) | `rtl/mvme/jes68k_lance.v` | `cosim/mvme/test_lance.cpp`: frames both ways against the emulator |
| Memory map, clock with NVRAM, reset | `rtl/mvme/jes68k_mvme_core.v`, `jes68k_mvme_clock.v` | `cosim/mvme/test_core.cpp`: the virtual 68030 on the pins |
| Boot ROM: the few 147Bug calls that the kernel needs | `boot/mvme147_rom/mvme147_rom.S` | `test_core.cpp boot`: the real kernel to its shell |
| Whole board: menu, SD card, kernel, network, back to the menu | `rtl/jes68k_ecp5_top.v` | `cosim/unix_on_board.h` (`make test-cosim-mvme`) |

- **Its disk** is the file `/OPENBSD/ROOT.IMG` on the card. The chip cannot reach anything else on the card.
- **Its console** is the text screen, the keyboard and the serial port, like that of Linux.
- **Its network** is the first Ethernet port. The second one is not used, as the MVME147 had only one.
- **Its clock** starts at the date of the clock chip `U_RTC`, which the boot menu puts into memory for the start-up program
  (`date_addr=`). While nobody has set that chip, it starts at the date on which the card was written.
- **Its start** takes a while: the old SCSI driver waits about 2.6 seconds for each of the seven addresses without a disk. The
  emulator shows the same.
- **The disk is slowed down on purpose.** It takes 100 microseconds to think about a command. When it answered at once, the
  driver had the whole command behind it before it began to wait, and then waited 2.6 seconds each time for an answer that it
  had already read. No real disk is that quick.
- **What the bare chip comparison could not show**, because the emulator's console and disk are quicker than any real ones, and
  what the whole kernel on the simulated board did show: the serial chip has to report "empty" when the line has taken a byte,
  not when the byte is written; the disk's bit in the interrupt chip follows the disk chip's pin; and typed characters need a
  buffer of their own (1024), because the kernel prints a line with its interrupts off. Each has a test of its own now. That the
  disk's bit follows the pin is a conclusion, not a quotation: Linux's driver for this board never takes the interrupt back in
  the PCC, so the bit has to go away by itself. The PCC's own manual was not at hand.

## Mac IIci: how it is built

System 7.5.3 with Apple's own IIci ROM, both brought by the owner of the machine and never part of this repository. Before any
chip was written, the ROM and the system ran in the emulator with every access to a chip recorded, and with keyboard and mouse
used only as the board can do it: through the desktop bus. That showed what the software really needs:

| What | What the FPGA does |
|---|---|
| **Memory** | 8 MB at 0 (its first 300 KB hold the picture) and 8 MB at `0x04000000`. The ROM tests all of it at every start, warm or cold: 10 s for 16 MB in the emulator, 34 s for 64 MB. The size is a parameter. |
| **ROM** | 512 KB at `0x40000000`, repeated up to `0x4FFFFFFF`; after a reset also at 0, until the first access to the VIA |
| **Chips** | `0x50000000` to `0x50FFFFFF`, repeated every 256 KB |
| **Nobody there** | reads all ones and never ends in a bus error: the ROM looks for expansion cards that way |
| **Caches** | memory and ROM are cached, chips are not; nothing is cached while the ROM lies at 0. The processor itself moves every byte between disk and memory, so no DMA can leave the caches out of date. |
| **Interrupts** | level 1 VIA, level 2 RBV, without vectors |
| **Picture** | 640x480 with 1, 2, 4 or 8 bits per pixel through a color table |
| **Disk** | NCR 5380 with one disk (ID 0), an image on the microSD card. The software reads and writes long words without asking whether the disk is ready, so the FPGA lets the processor wait until a sector is there. |
| **Serial chip, floppy** | only the answers of an empty port. With them System 7 looks for a network for some seconds and goes on. |
| **Sound** | the sound chip with its two 1024-byte buffers and its four wave tables |

| Part | File | Test (`make test-mac`) |
|---|---|---|
| Timers and interrupts (VIA), clock with settings memory, desktop bus | `rtl/mac/jes68k_mac_via.v`, `jes68k_mac_rtc.v`, `jes68k_mac_adb.v` | `cosim/mac/test_chips.cpp`: random accesses against the emulator |
| SCSI chip (NCR 5380) and the disk behind it | `rtl/mac/jes68k_mac_scsi.v`, `rtl/jes68k_sd_spi.v` | `cosim/mac/test_scsi.cpp`: random commands against the emulator, and the disk of the card builder byte for byte |
| Sound chip | `rtl/mac/jes68k_mac_asc.v` | `cosim/mac/test_asc.cpp`: sample by sample against the emulator |
| Keyboard and mouse of the RP2350B | `rtl/mac/jes68k_mac_keys.v` | `cosim/mac/test_keys.cpp` |
| Memory map, picture, color table, second interrupt chip (RBV) | `rtl/mac/jes68k_mac_core.v`, `jes68k_mac_video.v` | `cosim/mac/test_core.cpp`: the virtual 68030 on the pins |
| ROM, settings and disk from the card | `jes68k_mac_boot.c` in `firmware/rp2350_sysctrl/src/` | `test_mac_system.c` |
| Whole board: menu, SD card, picture, key, mouse, disk, settings, back to the menu | `rtl/jes68k_ecp5_top.v` | `cosim/mac/board_mac.h` (`make test-cosim-mac`) |

**Size.** The bitstream (`make bitstream-mac`), with menu, SD card and picture output, uses about 9 percent of the FPGA's logic and
16 of its 208 block RAMs. Its 50 MHz part would run at 64 MHz.

**A test for everybody:** Apple's ROM is not in this repository, so the public tests use this project's own diagnostic ROM. With your
own ROM and disk in `emulator/web/os`, `make test-cosim-mac-card` starts System 7 on the simulated board and leaves pictures of it.

**System 7** went from the boot menu to its desktop on the simulated board (4,200 pictures, about 70 seconds of board time), with the
date and time of the clock chip, and wrote only to its own disk. Apple's memory test takes the first 24 seconds of that. In this run
nobody typed or moved the mouse, and no program was started; in the emulator System 7 was used through the same desktop bus.

**Files.** `/MAC/MACROM.BIN` is the ROM of a IIci (512 KB); the boot menu checks its sum. `/MAC/MACHD0.IMG` is the hard disk.
`python3 tools/jes68k_sd_builder.py --systems mac` writes both. A disk image that holds only a volume, as Mini vMac uses it, needs a
partition map and a driver in front; `--mac-disk YOURS MACHD0.IMG` adds them.

**What is kept.** What the Mac writes to its disk goes to the file on the card at once. The settings in its clock chip (sound volume,
mouse speed and the like) are saved to `/MAC/SETTINGS.PRM` when somebody goes back to the menu, not when the power goes off.

**What differs from a real Mac IIci**

- 16 MB of memory, no expansion cards, no floppy drive, nothing on the serial ports, no network.
- One hard disk, at SCSI address 0.
- No bursts: the 68030 fetches each long word by itself, so it is slower than in Apple's machine. By how much, only a built board will show.

**Found in the emulator on the way:** keyboard and mouse answered for each other on the desktop bus. After the first key, System 7
no longer saw the mouse move, and the first key after each movement was lost. The web page hid the first fault by writing the
position of the pointer into the memory of the Mac.
Our own diagnostic ROM left the desktop bus idle between its questions. The keyboard chip then asks by itself, 60 times a second,
and a key it had fetched was lost. Only the simulated board showed that: in the emulator, keys arrive at one fixed moment.
The clock chip ignores bit 4 of a command. The ROM reads the seconds once with and once without that bit and believes them
only if both agree; the emulator knew only one way, so the Mac always started in 1904.

## Back to the menu from a running system

Three ways, all handled by the RP2350B, so they work whatever the running system does:

- `Ctrl`+`Alt`+`Home` on a keyboard, held for one second
- `Home` on a gamepad, held for two seconds
- the front `MODE` button

The RP2350B then holds the 68030 in reset, takes the microSD card back and shows the menu. If the next system needs
another bitstream, loading it takes about seven seconds.

## Ordering

- **Motherboard:** nothing in this plan changes it.
- **Genesis cartridge dock:** games from a cartridge now run in the full-board simulation, from the pins of the dock's
  slot to the picture and the sound output: two free games, their first four seconds, 239 of 240 pictures each exactly
  the emulator's (`make test-cosim-genesis-game GAME=file`). The dock is of no use without the motherboard, and no board has been built
  yet, so it can also wait until the motherboard works.
