# 06 — JES-68K Browser WebAssembly (WASM) Emulator Plan

*Status: **Mode 2 Implemented & Verified — Real Upstream `NetBSD/virt68k 11.1_STABLE`, Native MC68030 `Linux 6.12.22 LTS` + BusyBox, Playable Sega Genesis (MC68000 + VDP + PSG/YM2612 + Gamepad), Classic Macintosh IIci / System 7 Core (MC68030 + RBV 640×480 + VIA1/ADB + NCR5380 SCSI + ASC), AND Bootable TI-89 / TI-92 Plus / Voyage 200 (MC68000 + 4-Level Grayscale LCD + 10×8 Keypad + `.tib`/`.89u`/`.9xu` Loader) All Running Live in Chrome WebAssembly (`emulator/web/jes68k.wasm`)!** Mode 1 (Verilator RTL-in-browser) remains an optional future verification mode.*

### Quick Start (Run in Browser: NetBSD 11, Linux 6.12, Sega Genesis & Mac IIci)
```bash
# Fetch official upstream NetBSD/virt68k 11 kernel + inst-ramdisk.fs (2.7 MB gz, gitignored)
make fetch-netbsd

# Build pre-installed 512 MB NetBSD/virt68k 11.1_STABLE FFSv2 root disk image (emulator/web/os/netbsd-root.img.gz)
make netbsd-disk

# Build pure-MC68030 Linux 6.12.22 LTS kernel + static BusyBox 1.36.1 initramfs (emulator/web/os/linux-*.gz)
make linux-m68k

# Rebuild LTO WebAssembly binary (requires Emscripten `emcc`)
make wasm

# Run native MC68030/68000 C11 + live Node.js WASM (Linux 6.12 + NetBSD 11 + Genesis + Mac IIci) tests
make test-emu

# Launch interactive Snow White browser console at http://localhost:8080/
#   - "Boot NetBSD 11": pre-installed 512 MB ld0a root filesystem (login: root)
#   - "Boot Linux 6.12": native MC68030 Linux 6.12.22 LTS + BusyBox shell (/dev/vda + eth0/eth1)
#   - "Sega Genesis": instant built-in 68000 demo cart or drag-and-drop .md/.bin/.gen/.smd + Gamepad/Audio
#   - "Mac IIci": interactive 640x480 Snow White desktop (ADB mouse/kbd + NCR5380 SCSI) or drop 512 KB .rom + Sys 7 .hda/.dsk
#   - "TI-89 / TI-92+": bootable MC68000 Calc/Graph/CAS/4-Grayscale OS or drop PedroM (.tib) / TI (.89u/.9xu/.v2u/.rom)
python3 -m http.server 8080 --directory emulator/web
```

JES-68K can be compiled into a full browser WebAssembly emulator in two complementary modes that share the exact same physical memory map, NetBSD/virt68k `bootinfo` format, and unit test vectors as the real PCB + ECP5 RTL.

---

## Mode 1 — True-RTL Verification WASM (`Verilator` → C++ → `Emscripten`)

- **Core:** Compile the actual synthesizable Verilog in `rtl/` (`jes68k_m68030_virt68k_bridge.v`, `jes68k_hdmi_vt100.v`, `jes68k_virtio_blk_sd.v`, `jes68k_virtio_net_mmio.v`, `jes68k_eth_rmii_mac.v`, `jes68k_mac_ti_genesis_modes.v`) with **Verilator** into C++, then compile to `.wasm` via **Emscripten (`emcc`)**.
- **CPU & Firmware:** Pair the Verilated FPGA fabric with **Musashi** (`MC68030` + `PMMU` in C) and our existing C11 firmware (`boot/m68k_bootrom/`, `firmware/rp2350_sysctrl/src/jes68k_hid_kbd.c`, `firmware/cart_dock_genesis/`).
- **Performance Optimization for Browser:**
  - Bypass the `250 MHz` TMDS bit-shifter (read `jes68k_hdmi_vt100` VRAM / RGB888 directly into an HTML5 `<canvas>` `ImageData`).
  - Back `128 MB` SDRAM with a flat `uint32_t sdram[32 * 1024 * 1024]` array instead of simulating every `50 MHz` SDRAM refresh tick.
  - Expected speed: **`~1–5 MHz`** effective — ideal for interactive Day-1 ROM debugging, ANSI/VT100 inspection, and VirtIO/Ethernet RTL validation directly in the browser.

---

## Mode 2 — Full-Speed 60 fps Behavioral C11 WASM (`Musashi 68030` + C11 JES-68K SoC)

- **Core:** **Musashi** (`MC68030` + full 68030 `PMMU` in C) + a fast C11 behavioral model of the exact JES-68K address map:
  - `0x0000_0000 – 0x07FF_FFFF`: 128 MB Big-Endian RAM + reset Boot ROM overlay
  - `0xFF00_0000`: Goldfish PIC (`gfpic`) → MC68030 `/IPL[2:0]`
  - `0xFF00_6000`: Goldfish RTC (`gfrtc`)
  - `0xFF00_8000`: Goldfish TTY (`gftty` v1 + DMA `WRITE_BUFFER`/`READ_BUFFER`) → 80×30 VT100 `<canvas>` + browser keyboard (`jes68k_hid_kbd.c`)
  - `0xFF00_A000`: `640×480` graphics screen + keyboard and mouse event queue
  - `0xFF01_0000`: VirtIO-MMIO v2 `virtio-blk` (`ld0`) backed by drag-and-drop browser disk image (`ArrayBuffer` / IndexedDB)
  - `0xFF01_0200` & `0xFF01_0400`: Dual VirtIO-MMIO v2 `vioif0` / `vioif1` (optional WebSocket/SLiRP networking bridge)
  - Audio: `PCM5102A` PCM ring buffer → WebAudio `AudioWorklet`
  - Alternate modes: Classic Mac II (`macfb`/VIA/SCSI), TI-89/TI-92+ (`$600000` LCD/keypad), and Sega Genesis (`JES-DG64` drag-and-drop `.md`/`.bin` cart ROMs).
- **Expected Speed:** Full real-time **`25+ MHz` / `60 fps`** in Chrome/Safari/Firefox, capable of running interactive `NetBSD/virt68k`, Classic Mac System 7/8, TI-89, and Sega Genesis smoothly.
- **Lock-Step Verification:** Share the same C test vectors (`test_bootinfo.c`, `test_sysctrl.c`, `test_genesis_dock.c`, and VirtIO/gftty register tests) between the C11 WASM core and the Verilog testbenches so hardware and emulator never diverge.
