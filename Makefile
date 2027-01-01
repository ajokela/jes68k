CC         := /usr/bin/clang
CXX        := /usr/bin/clang++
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

.PHONY: test-chips test-cosim-linux test-cosim-netbsd test-cosim-faults cosim-board ti-core ti-board test-ti test-cosim-ti bitstream-ti genesis-board test-cosim-genesis-game test-page all pcb fab enclosures blender blender-6layer blender-anim-720p jev-judge bitstream bitstream-genesis firmware wasm serve fetch-netbsd fetch-genesis fetch-amiga netbsd-disk linux-m68k win311 sunos-disk openbsd-disk test test-fw test-emu test-rtl test-hw test-cosim test-cosim-win311 genesis-core genesis-sound test-genesis test-cosim-genesis test-genesis-local clean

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
	$(YOSYS) -l build/yosys.log -q -p "read_verilog rtl/jes16_bootrom.v rtl/jes16_sdram_ctrl.v rtl/jes16_sdram_arbiter.v rtl/jes16_video_input.v rtl/jes16_virtio_blk_sd.v rtl/jes16_sd_spi.v rtl/jes16_eth_rmii_mac.v rtl/jes16_virtio_net_mmio.v rtl/jes16_hdmi_vt100.v rtl/jes16_hdmi_audio.v rtl/jes16_ipc_sdram_loader.v rtl/jes16_m68030_virt68k_bridge.v rtl/jes16_cpu_clk_out.v rtl/jes16_ecp5_top.v; synth_ecp5 -top jes16_ecp5_top -json build/jes16_ecp5_top.json"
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

# The core's instruction handlers are generated from m68k_in.c
emulator/third_party/musashi/m68kops.c: emulator/third_party/musashi/m68k_in.c emulator/third_party/musashi/m68kmake.c
	$(CC) -O1 -w -o $(@D)/m68kmake $(@D)/m68kmake.c
	cd $(@D) && ./m68kmake

# The boot menu's list, its clock page and the driver of the clock chip
MENU_SRCS := $(addprefix firmware/rp2350_sysctrl/src/jes16_,menu.c rtc.c clock_edit.c mac_boot.c)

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
	  $(MENU_SRCS) \
	  firmware/rp2350_sysctrl/src/jes16_ti_keys.c \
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
	  /tmp/jes16_emu_obj/*.o -lm -o /tmp/jes16_test_emu && /tmp/jes16_test_emu
	$(CC) $(CFLAGS) -Iemulator/include -Iemulator/third_party/musashi -Iboot/m68k_bootrom -Ifirmware/rp2350_sysctrl/include \
	  -DMUSASHI_CNF=\"jes16_m68kconf.h\" \
	  $(EMU_SRCS) \
	  firmware/rp2350_sysctrl/src/jes16_hid_kbd.c \
	  firmware/rp2350_sysctrl/src/jes16_bt.c \
	  emulator/tests/test_ti68k.c \
	  /tmp/jes16_emu_obj/*.o -lm -o /tmp/jes16_test_ti68k && /tmp/jes16_test_ti68k && rm -rf /tmp/jes16_emu_obj /tmp/jes16_test_emu /tmp/jes16_test_ti68k
	node emulator/tests/test_wasm.mjs
	python3 tools/jes16_dev_server.py --selftest
	python3 tools/test_net_relay.py

# Needs Python Playwright and Google Chrome, so it is not part of "make test".
# If your python3 has no Playwright: make test-page PAGE_PYTHON=/path/to/python3
PAGE_PYTHON ?= python3
# The Genesis: the same top level, with the console's chips between the 68030 and the picture
GENESIS_RTL := \
	rtl/genesis/jes16_genesis_core.v \
	rtl/jes16_m68030_port.v \
	rtl/jes16_tdpram8.v \
	rtl/genesis/jes16_gen_video.v \
	rtl/genesis/jes16_gen_vdp.v \
	rtl/genesis/jes16_gen_z80.v \
	rtl/genesis/jes16_gen_ym2612.v \
	rtl/genesis/jes16_gen_psg.v \
	rtl/genesis/jes16_gen_sound.v

TI_RTL := \
	rtl/ti/jes16_ti_core.v \
	rtl/ti/jes16_ti_lcd.v \
	rtl/ti/jes16_ti_monitor_ram.v \
	rtl/ti/jes16_ti_label_rom.v \
	rtl/jes16_m68030_port.v \
	rtl/jes16_tdpram8.v

# What every console's bitstream has around its own chips
CONSOLE_TOP_RTL := \
	rtl/jes16_sdram_ctrl.v \
	rtl/jes16_sdram_arbiter.v \
	rtl/jes16_hdmi_vt100.v \
	rtl/jes16_hdmi_audio.v \
	rtl/jes16_ipc_sdram_loader.v \
	rtl/jes16_cpu_clk_out.v \
	rtl/jes16_ecp5_top.v

# $(1) = file name, $(2) = what the top level is told to build, $(3) = its own chips
define console_bitstream
	mkdir -p build
	$(YOSYS) -l build/yosys_$(1).log -q -p "read_verilog -D$(2) $(3) $(CONSOLE_TOP_RTL); synth_ecp5 -top jes16_ecp5_top -json build/jes16_$(1)_top.json"
	$(NEXTPNR) --85k --package CABGA381 --speed 6 --lpf hardware/jes16_rev01.lpf --json build/jes16_$(1)_top.json --textcfg build/jes16_$(1).config --report build/jes16_$(1)_pnr_report.json
	$(ECPPACK) --compress --freq 62.0 --spimode qspi build/jes16_$(1).config build/jes16_$(1).bit
	python3 -c 'import struct; f="build/jes16_$(1).bit"; d=open(f,"rb").read(); s=d.find(b"\xbd\xb3"); i=d.find(b"\xe2\x00\x00\x00",s); idc=struct.unpack(">I",d[i+4:i+8])[0]; assert s>=0 and idc==0x41113043, f"Bad ECP5 bitstream: sync={s} id=0x{idc:08X}"; print(f"  [PASS] $(1) bitstream: {f} ({len(d)/1024:.1f} KB)")'
endef

bitstream-genesis:
	$(call console_bitstream,genesis,JES16_GENESIS,$(GENESIS_RTL))

bitstream-ti:
	$(call console_bitstream,ti68k,JES16_TI68K,$(TI_RTL))

# The chips of a Motorola MVME147 for OpenBSD, its SCSI disk on the SD card and its network
MVME_RTL := \
	rtl/mvme/jes16_mvme_core.v \
	rtl/mvme/jes16_mvme_pcc.v \
	rtl/mvme/jes16_mvme_clock.v \
	rtl/mvme/jes16_wd33c93.v \
	rtl/mvme/jes16_lance.v \
	rtl/jes16_z8530.v \
	rtl/jes16_m68030_port.v
MVME_TOP_RTL := $(MVME_RTL) rtl/jes16_sd_spi.v rtl/jes16_eth_rmii_mac.v

.PHONY: bitstream-mvme
bitstream-mvme:
	$(call console_bitstream,mvme147,JES16_MVME147,$(MVME_TOP_RTL))

# The chips of a Macintosh IIci, its SCSI disk on the SD card
MAC_RTL := $(addprefix rtl/mac/jes16_mac_,core.v via.v rtc.v adb.v keys.v video.v scsi.v asc.v) rtl/jes16_m68030_port.v
.PHONY: bitstream-mac
bitstream-mac:
	$(call console_bitstream,mac68k,JES16_MAC,$(MAC_RTL) rtl/jes16_sd_spi.v)

test-page:
	$(PAGE_PYTHON) emulator/tests/test_page_own_copies.py
	$(PAGE_PYTHON) emulator/tests/test_page_win311.py
	$(PAGE_PYTHON) emulator/tests/test_page_win311_own_programs.py
	$(PAGE_PYTHON) emulator/tests/test_page_ti.py $(if $(TI_ROM),--rom $(TI_ROM))

# Cartridge dock and boot menu: the console's client runs against the dock's own command handler
DOCK_AND_MENU_SRCS := \
	firmware/rp2350_sysctrl/src/jes16_hotkey.c \
	firmware/rp2350_sysctrl/src/jes16_dock.c \
	firmware/rp2350_sysctrl/src/jes16_bootmenu.c \
	firmware/rp2350_sysctrl/src/jes16_saves.c \
	firmware/rp2350_sysctrl/src/jes16_fat32_write.c \
	firmware/rp2350_sysctrl/src/jes16_ti.c \
	firmware/rp2350_sysctrl/src/jes16_ti_keys.c \
	firmware/cart_dock_genesis/src/dg64_dock.c \
	firmware/rp2350_sysctrl/tests/virtual_board.c \
	firmware/rp2350_sysctrl/tests/virtual_rtc.c \
	firmware/rp2350_sysctrl/tests/test_dock_client.c \
	firmware/rp2350_sysctrl/tests/test_boot_menu.c \
	firmware/rp2350_sysctrl/tests/test_clock_menu.c

test-fw:
	@echo "--- [1/5] JES-16 RP2350B System Controller (FAT32/W25Q128/CLI/HID/Dock/Boot Menu), Bootinfo & MC68030 ROM Tests ---"
	$(CC) $(CFLAGS) -Ifirmware/rp2350_sysctrl/include -Ifirmware/cart_dock_genesis/include \
	  firmware/rp2350_sysctrl/src/jes16_boot.c \
	  firmware/rp2350_sysctrl/src/jes16_fat32.c \
	  firmware/rp2350_sysctrl/src/jes16_w25q.c \
	  firmware/rp2350_sysctrl/src/jes16_cli.c \
	  firmware/rp2350_sysctrl/src/jes16_hid_kbd.c \
	  firmware/rp2350_sysctrl/src/jes16_bt.c \
	  $(MENU_SRCS) \
	  $(DOCK_AND_MENU_SRCS) \
	  firmware/cart_dock_genesis/src/genesis_reader.c \
	  firmware/cart_dock_genesis/src/jecd_protocol.c \
	  firmware/rp2350_sysctrl/tests/test_sysctrl.c \
	  -o /tmp/jes16_test_sysctrl && /tmp/jes16_test_sysctrl && rm -f /tmp/jes16_test_sysctrl
	$(CC) $(CFLAGS) -Ifirmware/rp2350_sysctrl/include \
	  firmware/rp2350_sysctrl/src/jes16_fat32.c \
	  firmware/rp2350_sysctrl/src/jes16_fat32_write.c \
	  firmware/rp2350_sysctrl/tests/test_fat32_write.c \
	  -o /tmp/jes16_test_fatw && /tmp/jes16_test_fatw && rm -f /tmp/jes16_test_fatw
	$(CC) $(CFLAGS) -Ifirmware/rp2350_sysctrl/include \
	  firmware/rp2350_sysctrl/src/jes16_sdspi.c \
	  firmware/rp2350_sysctrl/tests/test_sdspi.c \
	  -o /tmp/jes16_test_sdspi && /tmp/jes16_test_sdspi && rm -f /tmp/jes16_test_sdspi
	$(CC) $(CFLAGS) -Ifirmware/rp2350_sysctrl/include \
	  firmware/rp2350_sysctrl/src/jes16_rtc.c \
	  firmware/rp2350_sysctrl/tests/virtual_rtc.c \
	  firmware/rp2350_sysctrl/tests/test_rtc.c \
	  -o /tmp/jes16_test_rtc && /tmp/jes16_test_rtc && rm -f /tmp/jes16_test_rtc
	$(CC) $(CFLAGS) -Ifirmware/rp2350_sysctrl/include \
	  firmware/rp2350_sysctrl/src/jes16_ti_keys.c \
	  firmware/rp2350_sysctrl/tests/test_ti_keys.c \
	  -o /tmp/jes16_test_ti_keys && /tmp/jes16_test_ti_keys && rm -f /tmp/jes16_test_ti_keys
	$(CC) $(CFLAGS) -DVB_LARGE -Ifirmware/rp2350_sysctrl/include -Ifirmware/cart_dock_genesis/include -Iemulator/include \
	  $(addprefix firmware/rp2350_sysctrl/src/jes16_,boot.c fat32.c fat32_write.c w25q.c cli.c hid_kbd.c bt.c menu.c rtc.c clock_edit.c hotkey.c dock.c bootmenu.c saves.c ti.c ti_keys.c mac_boot.c) \
	  firmware/cart_dock_genesis/src/genesis_reader.c firmware/cart_dock_genesis/src/jecd_protocol.c emulator/src/jes16_ti68k.c \
	  firmware/rp2350_sysctrl/tests/virtual_board.c firmware/rp2350_sysctrl/tests/virtual_rtc.c firmware/rp2350_sysctrl/tests/test_ti_system.c \
	  -o /tmp/jes16_test_ti_system && /tmp/jes16_test_ti_system && rm -f /tmp/jes16_test_ti_system
	$(CC) $(CFLAGS) -DVB_LARGE -Ifirmware/rp2350_sysctrl/include -Ifirmware/cart_dock_genesis/include \
	  $(addprefix firmware/rp2350_sysctrl/src/jes16_,boot.c fat32.c fat32_write.c w25q.c cli.c hid_kbd.c bt.c menu.c rtc.c clock_edit.c hotkey.c dock.c bootmenu.c saves.c ti.c ti_keys.c mac_boot.c) \
	  firmware/cart_dock_genesis/src/genesis_reader.c firmware/cart_dock_genesis/src/jecd_protocol.c \
	  firmware/rp2350_sysctrl/tests/virtual_board.c firmware/rp2350_sysctrl/tests/virtual_rtc.c firmware/rp2350_sysctrl/tests/test_mac_system.c \
	  -o /tmp/jes16_test_mac_system && /tmp/jes16_test_mac_system && rm -f /tmp/jes16_test_mac_system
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
	$(CC) $(CFLAGS) -Ifirmware/cart_dock_genesis/include \
	  firmware/cart_dock_genesis/src/dg64_bus.c \
	  firmware/cart_dock_genesis/src/genesis_reader.c \
	  firmware/cart_dock_genesis/tests/test_dock_bus.c \
	  -o /tmp/jes16_test_dg64_bus && /tmp/jes16_test_dg64_bus && rm -f /tmp/jes16_test_dg64_bus
	$(CC) $(CFLAGS) -Ifirmware/cart_dock_genesis/include \
	  firmware/cart_dock_genesis/src/dg64_dock.c \
	  firmware/cart_dock_genesis/src/genesis_reader.c \
	  firmware/cart_dock_genesis/src/jecd_protocol.c \
	  firmware/cart_dock_genesis/tests/test_dock_commands.c \
	  -o /tmp/jes16_test_dg64_cmd && /tmp/jes16_test_dg64_cmd && rm -f /tmp/jes16_test_dg64_cmd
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
	  rtl/jes16_sdram_ctrl.v rtl/jes16_virtio_blk_sd.v rtl/jes16_sd_spi.v \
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
	  rtl/jes16_bootrom.v rtl/jes16_sdram_ctrl.v rtl/jes16_sdram_arbiter.v rtl/jes16_video_input.v rtl/jes16_virtio_blk_sd.v rtl/jes16_sd_spi.v rtl/jes16_eth_rmii_mac.v rtl/jes16_virtio_net_mmio.v \
	  rtl/jes16_hdmi_vt100.v rtl/jes16_hdmi_audio.v rtl/jes16_ipc_sdram_loader.v rtl/jes16_m68030_virt68k_bridge.v \
	  rtl/jes16_cpu_clk_out.v rtl/jes16_ecp5_top.v rtl/tb_jes16_ecp5_top_clock.v \
	  && $(VVP) /tmp/jes16_tb_top_clk && rm -f /tmp/jes16_tb_top_clk
	$(YOSYS) -q -p "read_verilog rtl/jes16_bootrom.v rtl/jes16_sdram_ctrl.v rtl/jes16_sdram_arbiter.v rtl/jes16_video_input.v rtl/jes16_virtio_blk_sd.v rtl/jes16_sd_spi.v rtl/jes16_eth_rmii_mac.v rtl/jes16_virtio_net_mmio.v rtl/jes16_hdmi_vt100.v rtl/jes16_hdmi_audio.v rtl/jes16_ipc_sdram_loader.v rtl/jes16_m68030_virt68k_bridge.v rtl/jes16_cpu_clk_out.v rtl/jes16_ecp5_top.v; synth_ecp5 -top jes16_ecp5_top -json /tmp/jes16_ecp5_top.json"
	python3 -c 'import json, re; lpf=set(re.findall(r"LOCATE COMP \"([^\"]+)\"", open("hardware/jes16_rev01.lpf").read())); rtl=set(json.load(open("/tmp/jes16_ecp5_top.json"))["modules"]["jes16_ecp5_top"]["ports"].keys()); assert lpf==rtl, f"LPF mismatch: {lpf^rtl}"; print(f"  [PASS] 100% 1:1 LPF <-> jes16_ecp5_top.v synthesized netlist parity ({len(lpf)}/205 pins)")'
	rm -f /tmp/jes16_ecp5_top.json
	$(YOSYS) -q -p "read_verilog rtl/jes16_mac_ti_genesis_modes.v; synth_ecp5 -top jes16_mac_ti_genesis_modes"

test-hw:
	@echo "--- [5/5] KiCad 10 Hardware IC, Pinout, GPIO-Parity, BOM/CPL & DRC Audit ---"
	$(KICAD_PY) hardware/verify_all_ics.py

COSIM_C_SRCS := \
	firmware/rp2350_sysctrl/src/jes16_boot.c \
	firmware/rp2350_sysctrl/src/jes16_sdspi.c \
	firmware/rp2350_sysctrl/src/jes16_fat32.c \
	firmware/rp2350_sysctrl/src/jes16_w25q.c \
	firmware/rp2350_sysctrl/src/jes16_hid_kbd.c \
	firmware/rp2350_sysctrl/src/jes16_bt.c \
	$(MENU_SRCS) \
	firmware/rp2350_sysctrl/src/jes16_ti.c \
	firmware/rp2350_sysctrl/src/jes16_ti_keys.c \
	boot/m68k_bootrom/jes16_bootinfo.c \
	firmware/rp2350_sysctrl/tests/virtual_rtc.c \
	emulator/src/jes16_stage2_rom.c

COSIM_RTL_SRCS := \
	rtl/jes16_bootrom.v \
	rtl/jes16_sdram_ctrl.v \
	rtl/jes16_sdram_arbiter.v \
	rtl/jes16_video_input.v \
	rtl/jes16_virtio_blk_sd.v rtl/jes16_sd_spi.v \
	rtl/jes16_eth_rmii_mac.v \
	rtl/jes16_virtio_net_mmio.v \
	rtl/jes16_hdmi_vt100.v \
	rtl/jes16_hdmi_audio.v \
	rtl/jes16_ipc_sdram_loader.v \
	rtl/jes16_m68030_virt68k_bridge.v \
	rtl/jes16_cpu_clk_out.v \
	rtl/jes16_ecp5_top.v

M33_CFLAGS := -mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp -O2 -std=c11 -Wall -Wextra -Werror -ffunction-sections -fdata-sections

# The virtual MC68030 and MC68882 of the simulated board, tested by themselves (cosim/chips)
CHIP_FLAGS := -Iemulator/include -Iemulator/third_party/musashi -DMUSASHI_CNF=\"jes16_m68kconf.h\" -DM68K_EXTERNAL_BUS=1
CHIP_SRCS  := emulator/third_party/musashi/m68kcpu.c emulator/third_party/musashi/m68kops.c emulator/third_party/musashi/softfloat/softfloat.c \
	cosim/chips/mc68030_core.c cosim/chips/mc68882_math.c
CHIP_CXX_SRCS := cosim/chips/mc68030.cpp cosim/chips/mc68882.cpp

# $(1) = where the object files go
define build_chips
	mkdir -p $(1)
	@p=""; for f in $(CHIP_SRCS); do $(CC) -O2 -std=c11 -w $(CHIP_FLAGS) -c $$f -o $(1)/$$(basename $$f .c).o & p="$$p $$!"; done; \
	for f in $(CHIP_CXX_SRCS); do $(CXX) -O2 -std=c++17 -Wall -Wextra -Werror $(CHIP_FLAGS) -c $$f -o $(1)/$$(basename $$f .cpp).o & p="$$p $$!"; done; \
	for i in $$p; do wait $$i || exit 1; done
endef

test-chips:
	@echo "--- Virtual MC68030 and MC68882 (Bus Cycles, Caches, MMU, Coprocessor Dialog; 2000 Random Programs Against the Emulator's Core) ---"
	rm -rf /tmp/jes16_chips
	$(call build_chips,/tmp/jes16_chips/o)
	@set -e; cd cosim/chips; for f in test_mc68030 test_mc68882 test_same_results; do $(CXX) -O2 -std=c++17 -Wall -Wextra -Werror $$f.cpp /tmp/jes16_chips/o/*.o -lm -Wl,-w -o /tmp/jes16_chips/$$f; done
	/tmp/jes16_chips/test_mc68030
	/tmp/jes16_chips/test_mc68882
	@mkdir -p /tmp/jes16_chips/plain
	@set -e; for f in $(filter-out %m68kdasm.c,$(MUSASHI_SRCS)); do $(CC) -O2 -std=c11 -w -Iemulator/include -Iemulator/third_party/musashi -DMUSASHI_CNF=\"jes16_m68kconf.h\" -c $$f -o /tmp/jes16_chips/plain/$$(basename $$f .c).o; done
	$(CXX) -O2 -std=c++17 -Wall -Iemulator/third_party/musashi -DPLAIN_CORE cosim/chips/test_same_results.cpp /tmp/jes16_chips/plain/*.o -lm -Wl,-w -o /tmp/jes16_chips/plain_core
	/tmp/jes16_chips/plain_core /tmp/jes16_chips/results.bin 0 2000
	/tmp/jes16_chips/test_same_results /tmp/jes16_chips/results.bin 0 2000

# The whole board in Verilator; $(1) = where to build it
define build_cosim
	mkdir -p $(1)_obj $(1)_vdir
	$(call build_chips,$(1)_obj)
	@for f in $(COSIM_C_SRCS); do \
	  $(CC) -O3 -std=c11 -Wall -Wextra -Werror -Iemulator/include -Iemulator/third_party/musashi -Iboot/m68k_bootrom -Ifirmware/rp2350_sysctrl/include -DMUSASHI_CNF=\"jes16_m68kconf.h\" -c $$f -o $(1)_obj/$$(basename $$f .c).o; \
	done
	$(VERILATOR) --cc --exe --build -j 0 -O3 --x-assign fast --x-initial fast --noassert -MAKEFLAGS "OPT_FAST=-O3 OPT_GLOBAL=-O3" -DJES16_SIM_CLOCKS -Wno-lint -Wno-MULTIDRIVEN -Wno-fatal \
	  --top-module jes16_board_tb --Mdir $(1)_vdir \
	  -CFLAGS "-O3 -std=c++17 -I$(CURDIR)/emulator/include -I$(CURDIR)/emulator/third_party/musashi -I$(CURDIR)/boot/m68k_bootrom -I$(CURDIR)/firmware/rp2350_sysctrl/include -DMUSASHI_CNF=\\\"jes16_m68kconf.h\\\"" \
	  -LDFLAGS "$$(echo $(1)_obj/*.o) -lz -lm" \
	  $(COSIM_RTL_SRCS) cosim/jes16_board_tb.v cosim/jes16_full_cosim.cpp >/dev/null
endef

test-cosim:
	@echo "--- [COSIM 1/2] Full-Board 205-Pin Verilator Co-Simulation (the FPGA's Design + Virtual MC68030, MC68882 and Other Chips; All Timing Corners) ---"
	$(call build_cosim,/tmp/jes16_cosim)
	@d=/tmp/jes16_cosim_vdir; p=""; for c in slow fast skewed; do COSIM_CORNER=$$c $$d/Vjes16_board_tb > $$d/$$c.log 2>&1 & p="$$p $$!"; done; \
	COSIM_NO_FPU=1 $$d/Vjes16_board_tb > $$d/no_fpu.log 2>&1 & p="$$p $$!"; ok=1; for i in $$p; do wait $$i || ok=0; done; \
	cat $$d/slow.log; for c in fast skewed no_fpu; do echo "  --- $$c ---"; grep -E 'PASS|FAIL|SKIP|Assert' $$d/$$c.log; done; [ $$ok = 1 ]
	@echo "--- [COSIM 2/2] Real ARMv8-M Cortex-M33 Firmware Verification (QEMU mps2-an505 + UF2 Audit) ---"
	mkdir -p /tmp/jes16_m33
	$(ARM_GCC) $(M33_CFLAGS) -Ifirmware/rp2350_sysctrl/include -c firmware/rp2350_sysctrl/tests/test_sysctrl.c -Dmain=test_sysctrl_main -DWITH_DOCK_TESTS -o /tmp/jes16_m33/test_sysctrl.o
	$(ARM_GCC) $(M33_CFLAGS) -Ifirmware/cart_dock_genesis/include -c firmware/cart_dock_genesis/tests/test_dock_bus.c -Dmain=test_dock_bus_main -o /tmp/jes16_m33/test_dock_bus.o
	$(ARM_GCC) $(M33_CFLAGS) -Ifirmware/cart_dock_genesis/include -c firmware/cart_dock_genesis/tests/test_dock_commands.c -Dmain=test_dock_commands_main -o /tmp/jes16_m33/test_dock_commands.o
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
	  $(MENU_SRCS) \
	  $(DOCK_AND_MENU_SRCS) \
	  firmware/cart_dock_genesis/src/dg64_bus.c \
	  firmware/cart_dock_genesis/src/genesis_reader.c \
	  firmware/cart_dock_genesis/src/jecd_protocol.c \
	  boot/m68k_bootrom/jes16_bootinfo.c \
	  /tmp/jes16_m33/test_sysctrl.o /tmp/jes16_m33/test_bootinfo.o \
	  /tmp/jes16_m33/test_dock_bus.o /tmp/jes16_m33/test_dock_commands.o \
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

# Linux and NetBSD from the boot menu of an SD card: Linux to its shell, with its disk and both network ports, NetBSD to its
# login, with a file copied on its disk. Half an hour or more each; COSIM_VERBOSE=1 shows how far it is.
test-cosim-linux:
	$(call build_cosim,/tmp/jes16_cosim_linux)
	python3 tools/jes16_sd_builder.py --systems linux --image /tmp/jes16_cosim_linux_vdir/card.img
	/tmp/jes16_cosim_linux_vdir/Vjes16_board_tb --linux /tmp/jes16_cosim_linux_vdir/card.img

test-cosim-netbsd:
	$(call build_cosim,/tmp/jes16_cosim_netbsd)
	python3 tools/jes16_sd_builder.py --systems netbsd --image /tmp/jes16_cosim_netbsd_vdir/card.img
	/tmp/jes16_cosim_netbsd_vdir/Vjes16_board_tb --netbsd /tmp/jes16_cosim_netbsd_vdir/card.img

# Only builds the board: make cosim-board OUT=/tmp/somewhere
cosim-board:
	$(call build_cosim,$(OUT))

# Faults put into a copy of the FPGA's design on purpose: the simulated board has to notice every one of them
test-cosim-faults:
	PYTHONDONTWRITEBYTECODE=1 python3 cosim/planted_faults.py

# Win311-030 from a whole SD card on the same simulated board. Takes ten minutes or more, so it is not part of test-cosim.
# Needs `make bitstream win311`. COSIM_VERBOSE=1 shows how far it is.
test-cosim-win311:
	$(call build_cosim,/tmp/jes16_cosim_win)
	python3 tools/jes16_sd_builder.py --systems win311 --image /tmp/jes16_cosim_win_vdir/card.img
	/tmp/jes16_cosim_win_vdir/Vjes16_board_tb --win311 /tmp/jes16_cosim_win_vdir/card.img build/win311_on_board.ppm
	rm -rf /tmp/jes16_cosim_win_obj /tmp/jes16_cosim_win_vdir

# The Genesis chips one by one against our emulator, then the whole core with the virtual 68030 on its pins. The demo
# cartridge and its pictures come out of the emulator, so no game file is needed.
GENESIS_TMP := /tmp/jes16_genesis
GENESIS_C_SRCS := $(MUSASHI_SRCS) $(EMU_SRCS) firmware/rp2350_sysctrl/src/jes16_bt.c firmware/rp2350_sysctrl/src/jes16_hid_kbd.c
GENESIS_C_INC := -Iemulator/include -Iemulator/third_party/musashi -Iboot/m68k_bootrom -Ifirmware/rp2350_sysctrl/include -DMUSASHI_CNF=\"jes16_m68kconf.h\"
GENESIS_CXXFLAGS := -O2 -std=c++17 -I$(CURDIR)/cosim -I$(CURDIR)/emulator/include -I$(CURDIR)/emulator/third_party/musashi -I$(CURDIR)/boot/m68k_bootrom -I$(CURDIR)/firmware/rp2350_sysctrl/include -DMUSASHI_CNF=\\\"jes16_m68kconf.h\\\"
GENESIS_WARN := -Wall -Wno-DECLFILENAME -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM -Wno-BLKSEQ -Wno-PINCONNECTEMPTY -Wno-SYNCASYNCNET -Wno-MULTIDRIVEN

# The emulator with its own processor, which writes down what the pictures have to be: $(1) = folder, $(2) = source file
define reference
	mkdir -p $(1)/reference_obj
	@p=""; for f in $(GENESIS_C_SRCS); do $(CC) -O2 -std=c11 -w $(GENESIS_C_INC) -c $$f -o $(1)/reference_obj/$$(basename $$f .c).o & p="$$p $$!"; done; for i in $$p; do wait $$i || exit 1; done
	$(CXX) -O2 -std=c++17 -Wall $(GENESIS_C_INC) $(2) $(1)/reference_obj/*.o -lm -o $(1)/reference
endef

# The emulator with some of its functions renamed, so that a test can stand in between: $(1) = C flags for jes16_soc.c, $(2) = folder
define genesis_c_objs
	mkdir -p $(2)
	@p=""; for f in $(GENESIS_C_SRCS); do \
	  x=""; [ $$(basename $$f) = jes16_soc.c ] && x="$(1)"; \
	  $(CC) -O2 -std=c11 -w $(GENESIS_C_INC) $$x -c $$f -o $(2)/$$(basename $$f .c).o & p="$$p $$!"; \
	done; for i in $$p; do wait $$i || exit 1; done
endef

genesis-core:
	$(call reference,$(GENESIS_TMP),cosim/genesis/reference.cpp)
	$(call build_chips,$(GENESIS_TMP)/chip_obj)
	$(VERILATOR) --cc --exe --build -j 0 -O3 --x-assign fast $(GENESIS_WARN) --top-module jes16_genesis_core --Mdir $(GENESIS_TMP)/core \
	  -CFLAGS "$(GENESIS_CXXFLAGS)" -LDFLAGS "$$(echo $(GENESIS_TMP)/chip_obj/*.o) -lm" $(GENESIS_RTL) $(CURDIR)/cosim/genesis/test_core.cpp >/dev/null

# Sound: formulas from the chips' documents, a second model of the whole FM chip, and the emulator with its known
# simplifications. The emulator's own sound writes are tapped, so it is compiled from a copy with two functions renamed.
SND := $(GENESIS_TMP)/sound
genesis-sound:
	rm -rf $(SND) && mkdir -p $(SND)/obj
	sed -e 's/^void jes16_ym2612_write(/void own_ym2612_write(/' -e 's/^void jes16_psg_write(/void own_psg_write(/' emulator/src/jes16_genesis.c > $(SND)/jes16_genesis.c
	@for f in $(filter-out emulator/src/jes16_genesis.c,$(GENESIS_C_SRCS)) $(SND)/jes16_genesis.c; do \
	  x=""; [ $$(basename $$f) = jes16_soc.c ] && x="-Djes16_ym2612_tick_us=tap_ym2612_tick_us"; \
	  $(CC) -O2 -std=c11 -w $(GENESIS_C_INC) $$x -c $$f -o $(SND)/obj/$$(basename $$f .c).o || exit 1; \
	done
	@for t in ym2612 psg sound; do \
	  $(VERILATOR) --cc --build -j 0 -O3 --x-assign fast $(GENESIS_WARN) --top-module jes16_gen_$$t --Mdir $(SND)/$$t -CFLAGS -O3 -MAKEFLAGS "CXX=/usr/bin/c++ LINK=/usr/bin/c++" \
	    rtl/genesis/jes16_gen_ym2612.v rtl/genesis/jes16_gen_psg.v rtl/genesis/jes16_gen_sound.v >/dev/null || exit 1; \
	done
	V=$$($(VERILATOR) --getenv VERILATOR_ROOT); /usr/bin/c++ -O3 -std=c++17 -I$(SND)/ym2612 -I$(SND)/psg -I$(SND)/sound -I$$V/include -I$$V/include/vltstd $(GENESIS_C_INC) \
	  cosim/genesis/test_sound.cpp $(SND)/ym2612/libVjes16_gen_ym2612.a $(SND)/psg/libVjes16_gen_psg.a $(SND)/sound/libVjes16_gen_sound.a $(SND)/sound/libverilated.a $(SND)/obj/*.o -lz -o $(SND)/test_sound

test-genesis: genesis-core genesis-sound
	@echo "--- Genesis chips for the FPGA against our emulator ---"
	$(call genesis_c_objs,$(foreach f,read8 read16 read32 write8 write16 write32 render_scanline,-Djes16_genesis_$(f)=tap_genesis_$(f)),$(GENESIS_TMP)/vdp_obj)
	$(VERILATOR) --cc --exe --build -j 0 -O3 $(GENESIS_WARN) --top-module jes16_gen_vdp --Mdir $(GENESIS_TMP)/vdp \
	  -CFLAGS "$(GENESIS_CXXFLAGS)" -LDFLAGS "$$(echo $(GENESIS_TMP)/vdp_obj/*.o) -lz -lm" rtl/genesis/jes16_gen_vdp.v $(CURDIR)/cosim/genesis/test_vdp.cpp >/dev/null
	$(GENESIS_TMP)/vdp/Vjes16_gen_vdp random 20
	$(VERILATOR) --cc --exe --build -j 0 -O3 $(GENESIS_WARN) --public-flat-rw --top-module jes16_gen_z80 --Mdir $(GENESIS_TMP)/z80 \
	  -CFLAGS "$(GENESIS_CXXFLAGS)" -LDFLAGS "$(GENESIS_TMP)/vdp_obj/jes16_z80.o" rtl/genesis/jes16_gen_z80.v $(CURDIR)/cosim/genesis/test_z80.cpp >/dev/null
	$(GENESIS_TMP)/z80/Vjes16_gen_z80 400
	$(GENESIS_TMP)/core/Vjes16_genesis_core map
	cd $(GENESIS_TMP) && ./reference demo 60 play.bin play.txt buttons && core/Vjes16_genesis_core play.bin 60 play.txt
	@set -e; p=""; for g in "reset pitch level envelope" "ssg algorithms lfo channel3 dac" "timers keys psg mix" paper; do $(SND)/test_sound $$g & p="$$p $$!"; done; for i in $$p; do wait $$i; done

# The whole board with the Genesis bitstream's design: menu, SD card, 68030, joypad, saves, cartridge dock. The parts run side by side.
# The TI calculators' chips against our emulator, with the virtual 68030 on their pins. Our own demo program comes out of the
# emulator; TI_ROM=file also starts your own calculator software (stays out of the project)
TI_TMP := /tmp/jes16_ti
ti-core:
	$(call reference,$(TI_TMP),cosim/ti/reference.cpp)
	$(call build_chips,$(TI_TMP)/chip_obj)
	$(VERILATOR) --cc --exe --build -j 0 -O3 --x-assign fast --public-flat-rw $(GENESIS_WARN) --top-module jes16_ti_core --Mdir $(TI_TMP)/core \
	  -CFLAGS "$(GENESIS_CXXFLAGS)" -LDFLAGS "$$(echo $(TI_TMP)/chip_obj/*.o) $(TI_TMP)/reference_obj/jes16_ti68k.o -lm" $(TI_RTL) $(CURDIR)/cosim/ti/test_core.cpp >/dev/null

GENESIS_BOARD_C_SRCS := $(COSIM_C_SRCS) \
	firmware/rp2350_sysctrl/src/jes16_bootmenu.c \
	firmware/rp2350_sysctrl/src/jes16_dock.c \
	firmware/rp2350_sysctrl/src/jes16_hotkey.c \
	firmware/rp2350_sysctrl/src/jes16_saves.c \
	firmware/rp2350_sysctrl/src/jes16_fat32_write.c \
	firmware/cart_dock_genesis/src/jecd_protocol.c \
	firmware/cart_dock_genesis/src/genesis_reader.c \
	firmware/cart_dock_genesis/src/dg64_bus.c \
	firmware/cart_dock_genesis/src/dg64_dock.c

# $(call console_board,folder,define,its Verilog,C files it does not need)
define console_board
	mkdir -p $(1)/board_obj
	rm -f $(1)/board_obj/*.o
	$(call build_chips,$(1)/board_obj)
	@for f in $(filter-out $(4),$(GENESIS_BOARD_C_SRCS)); do \
	  $(CC) -O2 -std=c11 -w $(GENESIS_C_INC) -Ifirmware/cart_dock_genesis/include -c $$f -o $(1)/board_obj/$$(basename $$f .c).o || exit 1; \
	done
	$(VERILATOR) --cc --exe --build -j 0 -O3 --x-assign fast --x-initial fast --noassert -MAKEFLAGS "OPT_FAST=-O3 OPT_GLOBAL=-O3" -DJES16_SIM_CLOCKS -D$(2) -Wno-lint -Wno-MULTIDRIVEN -Wno-fatal --top-module jes16_board_tb --Mdir $(1)/board \
	  -CFLAGS "$(GENESIS_CXXFLAGS) -I$(CURDIR)/firmware/cart_dock_genesis/include -D$(2)" -LDFLAGS "$$(echo $(1)/board_obj/*.o) -lz -lm" \
	  $(COSIM_RTL_SRCS) $(3) cosim/jes16_board_tb.v cosim/jes16_full_cosim.cpp >/dev/null
endef

genesis-board: genesis-core
	$(call console_board,$(GENESIS_TMP),JES16_GENESIS,$(GENESIS_RTL))

ti-board: ti-core
	$(call console_board,$(TI_TMP),JES16_TI68K,$(TI_RTL),%/dg64_bus.c %/dg64_dock.c)

# The calculator's chips in the FPGA against the emulator: random accesses on all four models, sleep, speed and sound, our program
test-ti: ti-core
	PYTHONDONTWRITEBYTECODE=1 python3 tools/build_ti_monitor.py --check
	cd $(TI_TMP) && { SEED=1 core/Vjes16_ti_core random 20000 & a=$$!; SEED=2 core/Vjes16_ti_core random 20000 & b=$$!; core/Vjes16_ti_core own & c=$$!; \
	  ./reference demo 90 demo.txt 40:1:5 && core/Vjes16_ti_core play demo 90 demo.txt demo.ppm 40:1:5; d=$$?; wait $$a; a=$$?; wait $$b; b=$$?; wait $$c; c=$$?; [ $$a$$b$$c$$d = 0000 ]; }

# OpenBSD's machine (MVME147): its chips against the emulator, then the whole of it with the virtual 68030 and 68882
MVME_TMP := /tmp/jes16_mvme
MVME_VERILATE = $(VERILATOR) --cc --exe --build -j 4 -O3 --x-assign fast --public-flat-rw $(GENESIS_WARN) -MAKEFLAGS "CXX=$(CXX)"
.PHONY: mvme-core mvme-board test-mvme test-cosim-mvme test-cosim-mvme-login
mvme-core:
	$(call reference,$(MVME_TMP),cosim/ti/reference.cpp)
	$(call build_chips,$(MVME_TMP)/chip_obj)
	rm -f $(MVME_TMP)/*/Vmvme_chips_tb $(MVME_TMP)/*/Vmvme_scsi_tb $(MVME_TMP)/*/Vjes16_lance $(MVME_TMP)/*/Vjes16_mvme_core
	@set -e; o="$$(echo $(MVME_TMP)/reference_obj/*.o) -lm"; r=$(CURDIR)/rtl/mvme; c=$(CURDIR)/cosim/mvme; p=""; \
	  $(MVME_VERILATE) --top-module mvme_chips_tb --Mdir $(MVME_TMP)/chips -CFLAGS "$(GENESIS_CXXFLAGS)" -LDFLAGS "$$o" $$c/mvme_chips_tb.v $(CURDIR)/rtl/jes16_z8530.v $$r/jes16_mvme_pcc.v $$c/test_chips.cpp >/dev/null & p="$$p $$!"; \
	  $(MVME_VERILATE) --top-module mvme_scsi_tb --Mdir $(MVME_TMP)/scsi -CFLAGS "$(GENESIS_CXXFLAGS)" -LDFLAGS "$$o" $$c/mvme_scsi_tb.v $$r/jes16_wd33c93.v $$r/jes16_mvme_pcc.v $$c/test_scsi.cpp >/dev/null & p="$$p $$!"; \
	  $(MVME_VERILATE) --top-module jes16_lance --Mdir $(MVME_TMP)/lance -CFLAGS "$(GENESIS_CXXFLAGS)" -LDFLAGS "$$o" $$r/jes16_lance.v $$c/test_lance.cpp >/dev/null & p="$$p $$!"; \
	  $(MVME_VERILATE) -GSECOND=26\'d20000 --top-module jes16_mvme_core --Mdir $(MVME_TMP)/core -CFLAGS "$(GENESIS_CXXFLAGS)" -LDFLAGS "$$(echo $(MVME_TMP)/chip_obj/*.o) -lm" $(addprefix $(CURDIR)/,$(MVME_RTL)) $$c/test_core.cpp >/dev/null & p="$$p $$!"; \
	  for i in $$p; do wait $$i || exit 1; done

test-mvme: mvme-core
	@echo "--- OpenBSD's machine (MVME147) for the FPGA against our emulator ---"
	python3 tools/build_mvme147_rom.py --check
	@cd $(MVME_TMP) && p=""; for s in 1 2 3; do chips/Vmvme_chips_tb 200000 $$s & p="$$p $$!"; scsi/Vmvme_scsi_tb 1500 $$s & p="$$p $$!"; lance/Vjes16_lance 40 $$s & p="$$p $$!"; SEED=$$s core/Vjes16_mvme_core bus 20000 & p="$$p $$!"; done; \
	  for i in $$p; do wait $$i || exit 1; done

mvme-board:
	$(call console_board,$(MVME_TMP),JES16_MVME147,$(MVME_RTL),%/dg64_bus.c %/dg64_dock.c)

$(MVME_TMP)/card.img: build/jes16_virt68k.bit build/jes16_mvme147.bit tools/jes16_sd_builder.py boot/mvme147_rom/jes16_mvme147_rom.h emulator/web/os/openbsd55-bsd.gz emulator/web/os/openbsd55-root.img.gz
	mkdir -p $(MVME_TMP)
	PYTHONDONTWRITEBYTECODE=1 python3 tools/jes16_sd_builder.py --systems openbsd --image $@

# OpenBSD from the boot menu on the whole board, to a single user shell; its normal start, up to the login, takes hours
test-cosim-mvme: mvme-board $(MVME_TMP)/card.img
	$(MVME_TMP)/board/Vjes16_board_tb single $(MVME_TMP)/card.img
test-cosim-mvme-login: mvme-board $(MVME_TMP)/card.img
	$(MVME_TMP)/board/Vjes16_board_tb login $(MVME_TMP)/card.img

# What TI's own software archives, through the controller's code to the card and back: make test-ti-software ROM=/path/to/dump.rom
.PHONY: test-ti-software
test-ti-software:
	mkdir -p $(TI_TMP)/software
	@for f in $(MUSASHI_SRCS); do \
	  $(CC) -O2 -std=c11 -w -Iemulator/include -Iemulator/third_party/musashi -DMUSASHI_CNF=\"jes16_m68kconf.h\" -c $$f -o $(TI_TMP)/software/$$(basename $$f .c).o || exit 1; \
	done
	$(CC) $(CFLAGS) -DVB_LARGE -Ifirmware/rp2350_sysctrl/include -Ifirmware/cart_dock_genesis/include -Iemulator/include -Iemulator/third_party/musashi \
	  -Iboot/m68k_bootrom -DMUSASHI_CNF=\"jes16_m68kconf.h\" $(EMU_SRCS) $(TI_TMP)/software/*.o \
	  $(addprefix firmware/rp2350_sysctrl/src/jes16_,boot.c fat32.c fat32_write.c w25q.c cli.c hid_kbd.c bt.c menu.c rtc.c clock_edit.c hotkey.c dock.c bootmenu.c saves.c ti.c ti_keys.c mac_boot.c) \
	  firmware/cart_dock_genesis/src/genesis_reader.c firmware/cart_dock_genesis/src/jecd_protocol.c \
	  firmware/rp2350_sysctrl/tests/virtual_board.c firmware/rp2350_sysctrl/tests/virtual_rtc.c firmware/rp2350_sysctrl/tests/test_ti_software.c -lm -o $(TI_TMP)/software/test
	$(TI_TMP)/software/test "$(ROM)" $(TI_TMP)/software

# The same with TI's own software, if you have a ROM dump: make test-ti-rom ROM=/path/to/dump.rom (stays out of the project)
.PHONY: test-ti-rom
test-ti-rom: ti-board
	cd $(TI_TMP) && ./reference "$(ROM)" 1100 rom.txt && { core/Vjes16_ti_core play "$(ROM)" 1100 rom.txt rom.ppm & a=$$!; \
	  board/Vjes16_board_tb rom rom.txt "$(ROM)" rom_board.ppm; b=$$?; wait $$a; a=$$?; [ $$a$$b = 00 ]; }

test-cosim-ti: ti-board
	cd $(TI_TMP) && board/Vjes16_board_tb write archive.89u && ./reference demo 60 own.txt && ./reference demo 60 own1.txt 40:1:5 && \
	  ./reference archive.89u 260 archive.txt 100:4:1,200:4:1 && \
	  { board/Vjes16_board_tb archive own.txt archive.txt archive.ppm & a=$$!; board/Vjes16_board_tb own own.txt own1.txt own.ppm; b=$$?; wait $$a; a=$$?; [ $$a$$b = 00 ]; }

# Any cartridge file through the dock: make test-cosim-genesis-game GAME=/path/to/game.gen (stays out of the project)
test-cosim-genesis-game: genesis-board
	$(GENESIS_TMP)/reference "$(GAME)" 300 $(GENESIS_TMP)/game.bin $(GENESIS_TMP)/game.txt
	cd $(GENESIS_TMP) && board/Vjes16_board_tb game.bin game.txt game

test-cosim-genesis: genesis-board
	$(GENESIS_TMP)/reference demo 300 $(GENESIS_TMP)/demo.bin $(GENESIS_TMP)/demo.txt
	cd $(GENESIS_TMP) && { board/Vjes16_board_tb demo.bin demo.txt saves & s=$$!; board/Vjes16_board_tb demo.bin demo.txt dock & d=$$!; \
	  board/Vjes16_board_tb demo.bin demo.txt; a=$$?; wait $$s; b=$$?; wait $$d; c=$$?; [ $$a$$b$$c = 000 ]; }

test: test-fw test-emu test-rtl test-hw
	@echo ""
	@echo "=================================================================="
	@echo "  ALL JES-16 & JES-DG64 FIRMWARE, RTL, SYNTHESIS & PCB TESTS PASS "
	@echo "=================================================================="

clean:
	rm -f /tmp/jes16_test_sysctrl /tmp/jes16_test_bootinfo /tmp/jes16_test_dg64 /tmp/jes16_tb_bridge /tmp/jes16_tb_bootrom /tmp/jes16_tb_modes /tmp/jes16_tb_eth /tmp/jes16_tb_dual_eth /tmp/jes16_tb_sdram_blk /tmp/jes16_tb_hdmi /tmp/jes16_tb_vt100 /tmp/jes16_ecp5_top.json
