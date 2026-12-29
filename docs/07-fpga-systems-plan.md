# The remaining systems on the real board: scope and plan

Started 2026-12-28. The browser emulator runs nine systems. When this plan was written, the board's FPGA design covered
three of them: Linux, NetBSD and Win311-030. This plan covers the other six. **State:** the Genesis and the TI
calculators run in the full-board simulation (`make test-cosim-genesis`, `make test-cosim-ti`); the other four are not
started.

## Rules

1. **The real MC68030 and MC68882 run the software of every system.** The FPGA is only the rest of the machine:
   picture, sound, timers, disks, the Z80. No copy of the main CPU goes into the FPGA.
2. **Every bitstream contains the way back to the boot menu:** the link to the RP2350B, the CPU hold, the text screen
   and the release of the microSD card. All systems share one top level, `rtl/jes16_ecp5_top.v`; only the part between
   the CPU bus and the picture differs. So a new system cannot leave the menu out.
3. **The board does not change.** Every system is a file on the microSD card (`/JES16/BIT/*.BIT`) that the RP2350B
   loads into the FPGA.
4. **Our own emulator is the reference.** Each chip is written test first and compared with the emulator's version;
   then the whole system runs in the full-board simulation, with a 68030 model on the real pins.
5. **No borrowed cores.** The project is MIT-licensed, the well-known Genesis and Amiga cores are GPL.

## What is missing

| System | Chips for the FPGA | Also needed | Size of the job |
|---|---|---|---|
| **Sega Genesis** | picture chip (VDP), Z80, YM2612, SN76489, joypad ports, cartridge banks and battery RAM | cartridge from the dock or a file into SDRAM, saves back to the card | large, **runs in simulation** |
| **TI-89 / TI-92 Plus** | LCD controller with gray levels, key matrix, timers, flash ROM, beeper | a small helper program, because calculator software was written for a 68000; keyboard mapping; what the user archives back to the card | medium, **runs in simulation** |
| **OpenBSD (MVME147)** | PCC (timers, interrupts, SCSI DMA), WD33C93 SCSI, two Z8530 serial chips, LANCE network, clock with NVRAM | boot ROM code for the 147Bug calls, which the emulator answers in C today | medium |
| **Mac IIci (System 7)** | two VIAs/RBV, color table, NCR 5380 SCSI, Z8530, sound chip, ADB keyboard and mouse, clock | your own IIci ROM from the card; picture memory in SDRAM | large |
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
| Picture chip | `rtl/genesis/jes16_gen_vdp.v` | `cosim/genesis/test_vdp.cpp`: every pixel of every line against the emulator, in games and random scenes |
| Bus of the 68030, shared with the calculators | `rtl/jes16_m68030_port.v` | `cosim/genesis/test_core.cpp`: a 68030 model on the pins |
| Picture timing, colors | `rtl/genesis/jes16_gen_video.v` | same |
| Memory map, joypads, transfers | `rtl/genesis/jes16_genesis_core.v` | same: memory map, then whole games, picture by picture |
| Z80 | `rtl/genesis/jes16_gen_z80.v` | `cosim/genesis/test_z80.cpp` |
| Whole board: menu, SD card, cartridge dock, game, joypad, saves, back to the menu | `rtl/jes16_ecp5_top.v` | `cosim/genesis/board_genesis.h`: the real menu and save code of the RP2350B beside the 68030, and the real dock firmware on a modelled slot |
| YM2612, SN76489, mixer | `rtl/genesis/jes16_gen_ym2612.v`, `jes16_gen_psg.v`, `jes16_gen_sound.v` | `cosim/genesis/test_sound.cpp` |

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
| Memory map, flash memory, timers, clock, keys, beeper, sleep | `rtl/ti/jes16_ti_core.v` | `cosim/ti/test_core.cpp`: random accesses against the emulator on all four models, then whole systems, picture by picture |
| Display with its gray levels | `rtl/ti/jes16_ti_lcd.v` | same |
| Helper program for the 68030 | `boot/ti68k_monitor/ti_monitor.S` | `emulator/tests/test_ti68k.c`: calculator code on a 68000 and on a 68030 with the helper, step by step |
| Loading, keys, saves in the RP2350B | `jes16_ti.c`, `jes16_ti_keys.c`, `jes16_saves.c` in `firmware/rp2350_sysctrl/src/` | `test_ti_system.c`: memory must look as the emulator's loader leaves it |
| Saves with TI's own software | same | `test_ti_software.c`: archive a variable, start again from the card, it is still there |
| Whole board: menu, SD card, picture, keys, archive, back to the menu | `rtl/jes16_ecp5_top.v` | `cosim/ti/board_ti.h` |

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
