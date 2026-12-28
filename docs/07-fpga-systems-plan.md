# The remaining systems on the real board: scope and plan

Started 2026-12-28. The browser emulator runs nine systems. When this plan was written, the board's FPGA design covered
three of them: Linux, NetBSD and Win311-030. This plan covers the other six. **State:** the Genesis runs in the
full-board simulation (`make test-cosim-genesis`); the other five are not started.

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
| **TI-89 / TI-92 Plus** | LCD controller with gray levels, key matrix, timers, flash ROM, beeper | first a better model in our own emulator: so far it only runs our demo screen, a real TI-89 Titanium ROM stops during its start, also on a 68000; then test whether the calculator software accepts a 68030; keyboard mapping | medium |
| **OpenBSD (MVME147)** | PCC (timers, interrupts, SCSI DMA), WD33C93 SCSI, two Z8530 serial chips, LANCE network, clock with NVRAM | boot ROM code for the 147Bug calls, which the emulator answers in C today | medium |
| **Mac IIci (System 7)** | two VIAs/RBV, color table, NCR 5380 SCSI, Z8530, sound chip, ADB keyboard and mouse, clock | your own IIci ROM from the card; picture memory in SDRAM | large |
| **SunOS (Sun-3/80)** | I/O MMU, ESP SCSI with DMA, two Z8530, LANCE network, clock with NVRAM, black and white picture | boot PROM code for the calls that the emulator answers in C today; 1152x900 has to fit a 640x480 screen | large |
| **Amiga 3000** | Agnus (copper, blitter, DMA), Denise, Paula, two CIAs, floppy, clock | Kickstart or AROS from the card; exact timing between copper, blitter and CPU | largest |

SCSI disks become images on the microSD card, through the SD engine that Linux and NetBSD already use. The two LANCE
chips can sit on the existing Ethernet parts, the serial consoles on the existing text screen and serial port.

The browser emulator still runs Genesis games and calculator software on an emulated 68000. The board uses the 68030 for
them, so the emulator should follow once the timing below has proved itself.

## Order

1. **Genesis**, because the cartridge dock depends on it.
2. **TI calculators:** few chips, once the emulator runs real calculator software.
3. **OpenBSD:** its SCSI, serial and network chips come back in SunOS and, in part, in the Mac.
4. **Mac IIci**
5. **SunOS**
6. **Amiga**

## Genesis: how it is built

| Part | File | Test |
|---|---|---|
| Picture chip | `rtl/genesis/jes16_gen_vdp.v` | `cosim/genesis/test_vdp.cpp`: every pixel of every line against the emulator, in games and random scenes |
| Bus of the 68030 | `rtl/genesis/jes16_gen_bus.v` | `cosim/genesis/test_core.cpp`: a 68030 model on the pins |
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
