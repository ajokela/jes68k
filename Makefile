CC         := /usr/bin/clang
CFLAGS     := -O2 -Wall -Wextra -Werror -std=c11
KICAD_PY   := /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/Current/bin/python3
IVERILOG   := iverilog
VVP        := vvp
OSS_CAD    := $(wildcard $(HOME)/tools/oss-cad-suite/bin)
YOSYS      := $(if $(OSS_CAD),$(OSS_CAD)/yosys,yosys)
NEXTPNR    := $(if $(OSS_CAD),$(OSS_CAD)/nextpnr-ecp5,nextpnr-ecp5)
ECPPACK    := $(if $(OSS_CAD),$(OSS_CAD)/ecppack,ecppack)
VERILATOR  := $(if $(OSS_CAD),$(OSS_CAD)/verilator,verilator)
ARM_GCC    := arm-none-eabi-gcc
QEMU_ARM   := qemu-system-arm

.PHONY: test-page all pcb fab enclosures blender blender-6layer blender-anim-720p jev-judge bitstream firmware wasm serve fetch-netbsd fetch-genesis fetch-amiga netbsd-disk linux-m68k win311 sunos-disk openbsd-disk test test-fw test-emu test-rtl test-hw test-cosim test-cosim-win311 test-genesis-local clean

all: test

pcb:
	$(KICAD_PY) hardware/build_jes16_pcb.py --stage finalize --ses hardware/jes16_rev01.ses
	$(KICAD_PY) hardware/cart_dock_genesis/build_genesis_dock_pcb.py --stage finalize --ses hardware/cart_dock_genesis/jes_dg64_cart_dock.ses

fab:
	$(KICAD_PY) hardware/export_fab_and_renders.py
	$(KICAD_PY) hardware/generate_bench_schematic.py

enclosures:
	python3 enclosures/build_enclosures.py

blender:
	python3 blender/build_blender_scene.py

blender-6layer:
	.venv/bin/python tools/export_6layer_textures.py
	/Applications/Blender.app/Contents/MacOS/Blender --background --python blender/build_6layer_exploded.py

blender-anim-720p:
	/Applications/Blender.app/Contents/MacOS/Blender --background --python blender/build_6layer_anim_720p.py
	python3 tools/render_anim_farm.py

jev-judge:
	.venv/bin/python tools/jev_judge.py blender/renders/jes16_6layer_iso_hero.png --mode scene --asset-name "JES-16 6-Layer Exploded Isometric Hero" --brief "6-layer exploded PCB stackup"
	.venv/bin/python tools/jev_judge.py blender/renders/jes16_6layer_detail_closeup.png --mode model --asset-name "JES-16 6-Layer Exploded Rear-IO Showcase" --brief "Rear-IO 6-layer exploded PCB hardware render"

bitstream:
	mkdir -p build
	$(YOSYS) -l build/yosys.log -q -p "read_verilog rtl/jes16_bootrom.v rtl/jes16_sdram_ctrl.v rtl/jes16_sdram_arbiter.v rtl/jes16_video_input.v rtl/jes16_virtio_blk_sd.v rtl/jes16_eth_rmii_mac.v rtl/jes16_virtio_net_mmio.v rtl/jes16_hdmi_vt100.v rtl/jes16_hdmi_audio.v rtl/jes16_ipc_sdram_loader.v rtl/jes16_m68030_virt68k_bridge.v rtl/jes16_cpu_clk_out.v rtl/jes16_ecp5_top.v; synth_ecp5 -top jes16_ecp5_top -json build/jes16_ecp5_top.json"
	$(NEXTPNR) --85k --package CABGA381 --speed 6 --lpf hardware/jes16_rev01.lpf --json build/jes16_ecp5_top.json --textcfg build/jes16_virt68k.config --report build/jes16_pnr_report.json
	$(ECPPACK) --compress --freq 62.0 --spimode qspi build/jes16_virt68k.config build/jes16_virt68k.bit
	python3 -c 'import struct; d=open("build/jes16_virt68k.bit","rb").read(); s=d.find(b"\xbd\xb3"); i=d.find(b"\xe2\x00\x00\x00",s); idc=struct.unpack(">I",d[i+4:i+8])[0]; assert s>=0 and idc==0x41113043, f"Bad ECP5 bitstream: sync={s} id=0x{idc:08X}"; print(f"  [PASS] Flashable LFE5U-85F QSPI 62MHz bitstream: build/jes16_virt68k.bit ({len(d)/1024:.1f} KB, IDCODE=0x{idc:08X})")'

firmware:
	cmake -B build/fw_sysctrl -S firmware/rp2350_sysctrl -G Ninja
	cmake --build build/fw_sysctrl
	cp build/fw_sysctrl/jes16_sysctrl.uf2 build/jes16_sysctrl.uf2
	cmake -B build/fw_dg64 -S firmware/cart_dock_genesis -G Ninja
	cmake --build build/fw_dg64
	cp build/fw_dg64/jes_dg64_dock.uf2 build/jes_dg64_dock.uf2
	picotool info -a build/jes16_sysctrl.uf2
	picotool info -a build/jes_dg64_dock.uf2

MUSASHI_SRCS := \
	emulator/third_party/musashi/m68kcpu.c \
	emulator/third_party/musashi/m68kops.c \
	emulator/third_party/musashi/m68kdasm.c \
	emulator/third_party/musashi/softfloat/softfloat.c

EMU_SRCS := \
	emulator/src/jes16_vt100.c \
	emulator/src/jes16_virtio.c \
	emulator/src/jes16_video_input.c \
	emulator/src/jes16_net.c \
	emulator/src/jes16_z80.c \
	emulator/src/jes16_genesis.c \
	emulator/src/jes16_mac.c \
	emulator/src/jes16_ti68k.c \
	emulator/src/jes16_sun3x.c \
	emulator/src/jes16_amiga.c \
	emulator/src/jes16_mvme147.c \
	emulator/src/jes16_soc.c \
	emulator/src/jes16_stage2_rom.c \
	boot/m68k_bootrom/jes16_bootinfo.c

wasm:
	mkdir -p /tmp/jes16_wasm_obj
	@for f in $(MUSASHI_SRCS); do \
	  emcc -O3 -flto -std=c11 -Iemulator/include -Iemulator/third_party/musashi -DMUSASHI_CNF=\"jes16_m68kconf.h\" -c $$f -o /tmp/jes16_wasm_obj/$$(basename $$f .c).o; \
	done
	emcc -O3 -flto -Wall -Wextra -Werror -std=c11 \
	  -Iemulator/include -Iemulator/third_party/musashi -Iboot/m68k_bootrom -Ifirmware/rp2350_sysctrl/include \
	  -DMUSASHI_CNF=\"jes16_m68kconf.h\" \
	  $(EMU_SRCS) emulator/src/jes16_wasm.c \
	  firmware/rp2350_sysctrl/src/jes16_hid_kbd.c \
	  firmware/rp2350_sysctrl/src/jes16_bt.c \
	  firmware/rp2350_sysctrl/src/jes16_boot.c \
	  firmware/rp2350_sysctrl/src/jes16_fat32.c \
	  firmware/rp2350_sysctrl/src/jes16_menu.c \
	  /tmp/jes16_wasm_obj/*.o \
	  -sWASM=1 -sMODULARIZE=1 -sEXPORT_NAME=JES16Module \
	  -sINITIAL_MEMORY=201326592 -sALLOW_MEMORY_GROWTH=1 \
	  -sEXPORTED_FUNCTIONS='["_malloc","_free"]' \
	  -sEXPORTED_RUNTIME_METHODS='["UTF8ToString","stringToUTF8","lengthBytesUTF8","HEAPU8","HEAPF32"]' \
	  -o emulator/web/jes16.js
	rm -rf /tmp/jes16_wasm_obj

serve:
	python3 tools/jes16_dev_server.py --host 127.0.0.1 --port 8080

fetch-netbsd:
	mkdir -p emulator/web/os
	curl -fsSL https://nycdn.netbsd.org/pub/NetBSD-daily/netbsd-11/latest/virt68k/binary/kernel/netbsd-GENERIC.gz -o emulator/web/os/netbsd-GENERIC.gz
	curl -fsSL https://nycdn.netbsd.org/pub/NetBSD-daily/netbsd-11/latest/virt68k/installation/ramdisks/inst-ramdisk.fs | gzip -9 -c > emulator/web/os/inst-ramdisk.fs.gz
	ls -lh emulator/web/os/

fetch-genesis:
	python3 tools/fetch_genesis_homebrew.py

fetch-amiga:
	python3 tools/fetch_amiga_aros.py

test-genesis-local:
	node tools/test_genesis_rom.mjs --dir roms/local

netbsd-disk:
	python3 tools/build_netbsd_disk.py

# Builds the Windows 3.11 for the 68030 from its own project (default ../m68k-win311)
win311:
	python3 tools/build_win311.py

linux-m68k:
	python3 tools/build_linux_m68k.py

sunos-disk:
	python3 tools/build_sun3x_disk.py

openbsd-disk:
	python3 tools/build_openbsd_disk.py

test-emu:
	@echo "--- [3b/5] JES-16 Full-Speed MC68030 + ECP5 C11 & WebAssembly (WASM) Emulator Tests ---"
	mkdir -p /tmp/jes16_emu_obj
	@for f in $(MUSASHI_SRCS); do \
	  $(CC) -O2 -std=c11 -Iemulator/include -Iemulator/third_party/musashi -DMUSASHI_CNF=\"jes16_m68kconf.h\" -c $$f -o /tmp/jes16_emu_obj/$$(basename $$f .c).o; \
	done
	$(CC) $(CFLAGS) -Iemulator/include -Iemulator/third_party/musashi -Iboot/m68k_bootrom -Ifirmware/rp2350_sysctrl/include \
	  -DMUSASHI_CNF=\"jes16_m68kconf.h\" \
	  $(EMU_SRCS) \
	  firmware/rp2350_sysctrl/src/jes16_hid_kbd.c \
	  firmware/rp2350_sysctrl/src/jes16_bt.c \
	  emulator/tests/test_jes16_emu.c \
	  /tmp/jes16_emu_obj/*.o -lm -o /tmp/jes16_test_emu && /tmp/jes16_test_emu && rm -rf /tmp/jes16_emu_obj /tmp/jes16_test_emu
	node emulator/tests/test_wasm.mjs
	python3 tools/jes16_dev_server.py --selftest

# Needs Python Playwright and Google Chrome, so it is not part of "make test".
# If your python3 has no Playwright: make test-page PAGE_PYTHON=/path/to/python3
PAGE_PYTHON ?= python3
test-page:
	$(PAGE_PYTHON) emulator/tests/test_page_own_copies.py
	$(PAGE_PYTHON) emulator/tests/test_page_win311.py
	$(PAGE_PYTHON) emulator/tests/test_page_win311_own_programs.py

test-fw:
	@echo "--- [1/5] JES-16 RP2350B System Controller (FAT32/W25Q128/CLI/HID), Bootinfo & MC68030 ROM Tests ---"
	$(CC) $(CFLAGS) -Ifirmware/rp2350_sysctrl/include \
	  firmware/rp2350_sysctrl/src/jes16_boot.c \
	  firmware/rp2350_sysctrl/src/jes16_fat32.c \
	  firmware/rp2350_sysctrl/src/jes16_w25q.c \
	  firmware/rp2350_sysctrl/src/jes16_cli.c \
	  firmware/rp2350_sysctrl/src/jes16_hid_kbd.c \
	  firmware/rp2350_sysctrl/src/jes16_bt.c \
	  firmware/rp2350_sysctrl/src/jes16_menu.c \
	  firmware/rp2350_sysctrl/tests/test_sysctrl.c \
	  -o /tmp/jes16_test_sysctrl && /tmp/jes16_test_sysctrl && rm -f /tmp/jes16_test_sysctrl
	$(CC) $(CFLAGS) -Iboot/m68k_bootrom \
	  boot/m68k_bootrom/jes16_bootinfo.c \
	  boot/m68k_bootrom/test_bootinfo.c \
	  -o /tmp/jes16_test_bootinfo && /tmp/jes16_test_bootinfo && rm -f /tmp/jes16_test_bootinfo
	@echo "--- [2/5] JES-DG64 Virtual Sega Genesis Cart Dock + JECD Protocol Unit Tests ---"
	$(CC) $(CFLAGS) -Ifirmware/cart_dock_genesis/include \
	  firmware/cart_dock_genesis/src/genesis_reader.c \
	  firmware/cart_dock_genesis/src/jecd_protocol.c \
	  firmware/cart_dock_genesis/tests/test_genesis_dock.c \
	  -o /tmp/jes16_test_dg64 && /tmp/jes16_test_dg64 && rm -f /tmp/jes16_test_dg64
	@echo "--- [3/5] Python Host Cart CLI & microSD Packager Self-Tests ---"
	python3 tools/jes16_cart_tool.py --selftest
	python3 tools/jes16_sd_builder.py --selftest

test-rtl:
	@echo "--- [4/5] Lattice ECP5 Verilog Simulation (Bridge, Modes, Dual-NIC Ethernet, SDRAM, SD, HDMI/I2S) & 205-Pin ECP5 Synthesis ---"
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_bridge \
	  rtl/jes16_bootrom.v rtl/jes16_m68030_virt68k_bridge.v rtl/tb_jes16_bridge.v \
	  && $(VVP) /tmp/jes16_tb_bridge && rm -f /tmp/jes16_tb_bridge
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_bootrom \
	  rtl/jes16_bootrom.v rtl/jes16_m68030_virt68k_bridge.v rtl/tb_jes16_bootrom.v \
	  && $(VVP) /tmp/jes16_tb_bootrom && rm -f /tmp/jes16_tb_bootrom
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_modes \
	  rtl/jes16_mac_ti_genesis_modes.v rtl/tb_jes16_modes.v \
	  && $(VVP) /tmp/jes16_tb_modes && rm -f /tmp/jes16_tb_modes
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_eth \
	  rtl/jes16_bootrom.v rtl/jes16_eth_rmii_mac.v rtl/jes16_virtio_net_mmio.v \
	  rtl/jes16_m68030_virt68k_bridge.v rtl/jes16_virt68k_eth_soc.v \
	  rtl/tb_jes16_eth_virtio.v \
	  && $(VVP) /tmp/jes16_tb_eth && rm -f /tmp/jes16_tb_eth
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_dual_eth \
	  rtl/jes16_eth_rmii_mac.v rtl/tb_jes16_dual_eth.v \
	  && $(VVP) /tmp/jes16_tb_dual_eth && rm -f /tmp/jes16_tb_dual_eth
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_sdram_blk \
	  rtl/jes16_sdram_ctrl.v rtl/jes16_virtio_blk_sd.v \
	  rtl/tb_jes16_sdram_blk.v \
	  && $(VVP) /tmp/jes16_tb_sdram_blk && rm -f /tmp/jes16_tb_sdram_blk
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_sdram_128m \
	  rtl/jes16_sdram_ctrl.v rtl/tb_jes16_sdram_128m.v \
	  && $(VVP) /tmp/jes16_tb_sdram_128m && rm -f /tmp/jes16_tb_sdram_128m
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_video_input \
	  rtl/jes16_sdram_ctrl.v rtl/jes16_sdram_arbiter.v rtl/jes16_video_input.v rtl/tb_jes16_video_input.v \
	  && $(VVP) /tmp/jes16_tb_video_input && rm -f /tmp/jes16_tb_video_input
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_hdmi \
	  rtl/jes16_hdmi_audio.v rtl/tb_jes16_hdmi_audio.v \
	  && $(VVP) /tmp/jes16_tb_hdmi && rm -f /tmp/jes16_tb_hdmi
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_vt100 \
	  rtl/jes16_bootrom.v rtl/jes16_m68030_virt68k_bridge.v rtl/jes16_hdmi_vt100.v rtl/jes16_hdmi_audio.v rtl/tb_jes16_hdmi_vt100.v \
	  && $(VVP) /tmp/jes16_tb_vt100 && rm -f /tmp/jes16_tb_vt100
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_ipc \
	  rtl/jes16_ipc_sdram_loader.v rtl/tb_jes16_ipc_loader.v \
	  && $(VVP) /tmp/jes16_tb_ipc && rm -f /tmp/jes16_tb_ipc
	$(IVERILOG) -g2012 -Wall -o /tmp/jes16_tb_2x_cdc \
	  rtl/jes16_bootrom.v rtl/jes16_m68030_virt68k_bridge.v rtl/jes16_virtio_net_mmio.v rtl/jes16_hdmi_vt100.v rtl/jes16_hdmi_audio.v rtl/tb_jes16_2x_cdc.v \
	  && $(VVP) /tmp/jes16_tb_2x_cdc && rm -f /tmp/jes16_tb_2x_cdc
	$(IVERILOG) -g2012 -Wall -DSYNTHESIS -o /tmp/jes16_tb_cpu_clk \
	  rtl/jes16_cpu_clk_out.v rtl/tb_jes16_cpu_clk_out.v \
	  && $(VVP) /tmp/jes16_tb_cpu_clk && rm -f /tmp/jes16_tb_cpu_clk
	$(IVERILOG) -g2012 -Wall -DSYNTHESIS -s tb_jes16_ecp5_top_clock -o /tmp/jes16_tb_top_clk \
	  rtl/jes16_bootrom.v rtl/jes16_sdram_ctrl.v rtl/jes16_sdram_arbiter.v rtl/jes16_video_input.v rtl/jes16_virtio_blk_sd.v rtl/jes16_eth_rmii_mac.v rtl/jes16_virtio_net_mmio.v \
	  rtl/jes16_hdmi_vt100.v rtl/jes16_hdmi_audio.v rtl/jes16_ipc_sdram_loader.v rtl/jes16_m68030_virt68k_bridge.v \
	  rtl/jes16_cpu_clk_out.v rtl/jes16_ecp5_top.v rtl/tb_jes16_ecp5_top_clock.v \
	  && $(VVP) /tmp/jes16_tb_top_clk && rm -f /tmp/jes16_tb_top_clk
	$(YOSYS) -q -p "read_verilog rtl/jes16_bootrom.v rtl/jes16_sdram_ctrl.v rtl/jes16_sdram_arbiter.v rtl/jes16_video_input.v rtl/jes16_virtio_blk_sd.v rtl/jes16_eth_rmii_mac.v rtl/jes16_virtio_net_mmio.v rtl/jes16_hdmi_vt100.v rtl/jes16_hdmi_audio.v rtl/jes16_ipc_sdram_loader.v rtl/jes16_m68030_virt68k_bridge.v rtl/jes16_cpu_clk_out.v rtl/jes16_ecp5_top.v; synth_ecp5 -top jes16_ecp5_top -json /tmp/jes16_ecp5_top.json"
	python3 -c 'import json, re; lpf=set(re.findall(r"LOCATE COMP \"([^\"]+)\"", open("hardware/jes16_rev01.lpf").read())); rtl=set(json.load(open("/tmp/jes16_ecp5_top.json"))["modules"]["jes16_ecp5_top"]["ports"].keys()); assert lpf==rtl, f"LPF mismatch: {lpf^rtl}"; print(f"  [PASS] 100% 1:1 LPF <-> jes16_ecp5_top.v synthesized netlist parity ({len(lpf)}/205 pins)")'
	rm -f /tmp/jes16_ecp5_top.json
	$(YOSYS) -q -p "read_verilog rtl/jes16_mac_ti_genesis_modes.v; synth_ecp5 -top jes16_mac_ti_genesis_modes"

test-hw:
	@echo "--- [5/5] KiCad 10 Hardware IC, Pinout, GPIO-Parity, BOM/CPL & DRC Audit ---"
	$(KICAD_PY) hardware/verify_all_ics.py

COSIM_C_SRCS := \
	firmware/rp2350_sysctrl/src/jes16_boot.c \
	firmware/rp2350_sysctrl/src/jes16_fat32.c \
	firmware/rp2350_sysctrl/src/jes16_w25q.c \
	firmware/rp2350_sysctrl/src/jes16_hid_kbd.c \
	firmware/rp2350_sysctrl/src/jes16_bt.c \
	firmware/rp2350_sysctrl/src/jes16_menu.c \
	boot/m68k_bootrom/jes16_bootinfo.c \
	emulator/src/jes16_stage2_rom.c

COSIM_RTL_SRCS := \
	rtl/jes16_bootrom.v \
	rtl/jes16_sdram_ctrl.v \
	rtl/jes16_sdram_arbiter.v \
	rtl/jes16_video_input.v \
	rtl/jes16_virtio_blk_sd.v \
	rtl/jes16_eth_rmii_mac.v \
	rtl/jes16_virtio_net_mmio.v \
	rtl/jes16_hdmi_vt100.v \
	rtl/jes16_hdmi_audio.v \
	rtl/jes16_ipc_sdram_loader.v \
	rtl/jes16_m68030_virt68k_bridge.v \
	rtl/jes16_cpu_clk_out.v \
	rtl/jes16_ecp5_top.v

M33_CFLAGS := -mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp -O2 -std=c11 -Wall -Wextra -Werror -ffunction-sections -fdata-sections

# The whole board in Verilator; $(1) = where to build it
define build_cosim
	mkdir -p $(1)_obj $(1)_vdir
	@for f in $(MUSASHI_SRCS); do \
	  $(CC) -O3 -std=c11 -Iemulator/include -Iemulator/third_party/musashi -DMUSASHI_CNF=\"jes16_m68kconf.h\" -c $$f -o $(1)_obj/$$(basename $$f .c).o; \
	done
	@for f in $(COSIM_C_SRCS); do \
	  $(CC) -O3 -std=c11 -Wall -Wextra -Werror -Iemulator/include -Iemulator/third_party/musashi -Iboot/m68k_bootrom -Ifirmware/rp2350_sysctrl/include -DMUSASHI_CNF=\"jes16_m68kconf.h\" -c $$f -o $(1)_obj/$$(basename $$f .c).o; \
	done
	$(VERILATOR) --cc --exe --build -j 0 -O3 -Wno-lint -Wno-MULTIDRIVEN -Wno-fatal \
	  --top-module jes16_board_tb --Mdir $(1)_vdir \
	  -CFLAGS "-O3 -std=c++17 -I$(CURDIR)/emulator/include -I$(CURDIR)/emulator/third_party/musashi -I$(CURDIR)/boot/m68k_bootrom -I$(CURDIR)/firmware/rp2350_sysctrl/include -DMUSASHI_CNF=\\\"jes16_m68kconf.h\\\"" \
	  -LDFLAGS "$$(echo $(1)_obj/*.o) -lz -lm" \
	  $(COSIM_RTL_SRCS) cosim/jes16_board_tb.v cosim/jes16_full_cosim.cpp >/dev/null
endef

test-cosim:
	@echo "--- [COSIM 1/2] Full-Board 205-Pin Verilator Co-Simulation (Unmodified jes16_ecp5_top.v + External ICs + Linux 6.12) ---"
	$(call build_cosim,/tmp/jes16_cosim)
	/tmp/jes16_cosim_vdir/Vjes16_board_tb
	@echo "--- [COSIM 2/2] Real ARMv8-M Cortex-M33 Firmware Verification (QEMU mps2-an505 + UF2 Audit) ---"
	mkdir -p /tmp/jes16_m33
	$(ARM_GCC) $(M33_CFLAGS) -Ifirmware/rp2350_sysctrl/include -c firmware/rp2350_sysctrl/tests/test_sysctrl.c -Dmain=test_sysctrl_main -o /tmp/jes16_m33/test_sysctrl.o
	$(ARM_GCC) $(M33_CFLAGS) -Iboot/m68k_bootrom -c boot/m68k_bootrom/test_bootinfo.c -Dmain=test_bootinfo_main -o /tmp/jes16_m33/test_bootinfo.o
	$(ARM_GCC) $(M33_CFLAGS) \
	  -Ifirmware/rp2350_sysctrl/include -Ifirmware/cart_dock_genesis/include -Iboot/m68k_bootrom \
	  -T cosim/arm_m33_test/mps2_an505.ld -nostartfiles -Wl,--gc-sections \
	  cosim/arm_m33_test/start_m33.c \
	  cosim/arm_m33_test/test_m33_main.c \
	  firmware/rp2350_sysctrl/src/jes16_boot.c \
	  firmware/rp2350_sysctrl/src/jes16_fat32.c \
	  firmware/rp2350_sysctrl/src/jes16_w25q.c \
	  firmware/rp2350_sysctrl/src/jes16_cli.c \
	  firmware/rp2350_sysctrl/src/jes16_hid_kbd.c \
	  firmware/rp2350_sysctrl/src/jes16_bt.c \
	  firmware/rp2350_sysctrl/src/jes16_menu.c \
	  firmware/cart_dock_genesis/src/genesis_reader.c \
	  firmware/cart_dock_genesis/src/jecd_protocol.c \
	  boot/m68k_bootrom/jes16_bootinfo.c \
	  /tmp/jes16_m33/test_sysctrl.o /tmp/jes16_m33/test_bootinfo.o \
	  -o /tmp/jes16_m33/jes16_m33_test.elf
	$(QEMU_ARM) -M mps2-an505 -cpu cortex-m33 -nographic -monitor none \
	  -semihosting-config enable=on,target=native \
	  -kernel /tmp/jes16_m33/jes16_m33_test.elf
	@if [ -f build/jes16_sysctrl.uf2 ] && [ -f build/jes_dg64_dock.uf2 ] && command -v picotool >/dev/null 2>&1; then \
	  picotool info -a build/jes16_sysctrl.uf2 >/dev/null && \
	  picotool info -a build/jes_dg64_dock.uf2 >/dev/null && \
	  echo "  [PASS] Verified flashable RP2350B UF2 images (build/jes16_sysctrl.uf2 & build/jes_dg64_dock.uf2) via picotool"; \
	fi
	rm -rf /tmp/jes16_cosim_obj /tmp/jes16_cosim_vdir /tmp/jes16_m33

# Win311-030 from a whole SD card on the same simulated board. Takes ten minutes or more, so it is not part of test-cosim.
# Needs `make bitstream win311`. COSIM_VERBOSE=1 shows how far it is.
test-cosim-win311:
	$(call build_cosim,/tmp/jes16_cosim_win)
	python3 tools/jes16_sd_builder.py --image /tmp/jes16_cosim_win_vdir/card.img
	/tmp/jes16_cosim_win_vdir/Vjes16_board_tb --win311 /tmp/jes16_cosim_win_vdir/card.img build/win311_on_board.ppm
	rm -rf /tmp/jes16_cosim_win_obj /tmp/jes16_cosim_win_vdir

test: test-fw test-emu test-rtl test-hw
	@echo ""
	@echo "=================================================================="
	@echo "  ALL JES-16 & JES-DG64 FIRMWARE, RTL, SYNTHESIS & PCB TESTS PASS "
	@echo "=================================================================="

clean:
	rm -f /tmp/jes16_test_sysctrl /tmp/jes16_test_bootinfo /tmp/jes16_test_dg64 /tmp/jes16_tb_bridge /tmp/jes16_tb_bootrom /tmp/jes16_tb_modes /tmp/jes16_tb_eth /tmp/jes16_tb_dual_eth /tmp/jes16_tb_sdram_blk /tmp/jes16_tb_hdmi /tmp/jes16_tb_vt100 /tmp/jes16_ecp5_top.json
