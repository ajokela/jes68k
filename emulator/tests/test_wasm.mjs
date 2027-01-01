// End-to-end Node.js test of the compiled emulator/web/jes68k.wasm binary
import assert from "node:assert/strict";
import fs from "node:fs";
import zlib from "node:zlib";
import { createRequire } from "node:module";
import { performance } from "node:perf_hooks";

const require = createRequire(import.meta.url);
const JES68KModule = require("../web/jes68k.js");

const Mod = await JES68KModule();
assert.equal(Mod._jes68k_wasm_init(), 1, "WASM init failed");

// Boot Stage-1 Boot ROM + Stage-2 Monitor across 2 frames & measure speed
// A system started in the browser shows the visitor's date. Its own clock may run ahead: the test runs it faster than real time.
const DATE_CMD = "date -u +JES%sJES";
function checkDate(out, name) {
  const m = out.match(/JES(\d+)JES/);
  assert.ok(m, `${name}: no date`);
  const off = Number(m[1]) - Date.now() / 1000;
  assert.ok(Math.abs(off) < 1800, `${name}: its clock is ${Math.round(off)} s off`);
}

const t0 = performance.now();
Mod._jes68k_wasm_step_frame();
Mod._jes68k_wasm_step_frame();
const dtMs = performance.now() - t0;

// Drain TTY output & confirm Boot ROM + SDRAM OK + Monitor prompt
const outPtr = Mod._malloc(4096);
const n1 = Mod._jes68k_wasm_drain_tty(outPtr, 4095);
const bootTxt = new TextDecoder().decode(Mod.HEAPU8.subarray(outPtr, outPtr + n1));
assert.ok(bootTxt.includes("JES-68K MC68030 Boot ROM v1.0"), "Missing Stage-1 banner");
assert.ok(bootTxt.includes("128MB SDRAM:"), "Missing SDRAM probe");
assert.ok(bootTxt.includes("jes68k>"), "Missing Stage-2 prompt");

// Verify 640x480 RGBA framebuffer has rendered ANSI bright-green 'J' at row 0 col 0
const fbPtr = Mod._jes68k_wasm_fb_ptr();
const fb = Mod.HEAPU8.subarray(fbPtr, fbPtr + 640 * 480 * 4);
assert.equal(fb[0], 0x0C); // Deep slate BG R
assert.equal(fb[1], 0x10); // Deep slate BG G
assert.equal(fb[2], 0x17); // Deep slate BG B
assert.equal(fb[3 * 4 + 0], 0x55); // Bright green 'J' R
assert.equal(fb[3 * 4 + 1], 0xFF); // Bright green 'J' G
assert.equal(fb[3 * 4 + 2], 0x77); // Bright green 'J' B

// Send USB HID key 'i' (usage 0x0C) through real RP2350B HID translator + 'm' & 'q'
Mod._jes68k_wasm_hid_key(0, 0x0C); // HID 'i' -> Probe HW
Mod._jes68k_wasm_key_byte("m".charCodeAt(0));
Mod._jes68k_wasm_key_byte("q".charCodeAt(0));
Mod._jes68k_wasm_step_frame();
const n2 = Mod._jes68k_wasm_drain_tty(outPtr, 4095);
const cmdTxt = new TextDecoder().decode(Mod.HEAPU8.subarray(outPtr, outPtr + n2));
assert.ok(cmdTxt.includes("0x4A160101"), "CTRL probe missing");
assert.ok(cmdTxt.includes("0x76697274"), "VirtIO-blk magic missing");
assert.ok(cmdTxt.includes("0x024A4553"), "vioif0 MAC missing");
assert.ok(cmdTxt.includes("PASS"), "128MB SDRAM stride test did not PASS");
assert.equal(Mod._jes68k_wasm_is_halted(), 1, "CTRL_HALT did not halt CPU");

// Verify live JSON telemetry + 68030 disassembler
const telem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
assert.equal(telem.overlay, 0);
assert.equal(telem.halted, 1);
assert.ok(telem.dasm.length > 0);
assert.ok(telem.cycles > 500000);

// Test standalone Day-1 MC68030 bring-up ROM loader
Mod._jes68k_wasm_load_day1_rom();
Mod._jes68k_wasm_step_cycles(20000);
const n3 = Mod._jes68k_wasm_drain_tty(outPtr, 4095);
const d1Txt = new TextDecoder().decode(Mod.HEAPU8.subarray(outPtr, outPtr + n3));
assert.equal(d1Txt, "JES-68K M68030 OK\r\n");

// Verify 512 MB sparse paged VirtIO-blk ld0 init & high-offset chunk write/telemetry
assert.equal(Mod._jes68k_wasm_disk_init_sparse(512 * 2048), 1, "512 MB sparse ld0 init failed");
const chkPtr = Mod._malloc(512);
Mod.HEAPU8.fill(0x5A, chkPtr, chkPtr + 512);
assert.equal(Mod._jes68k_wasm_disk_write_chunk(0, 0, chkPtr, 512), 1, "sparse write @0 failed");
assert.equal(Mod._jes68k_wasm_disk_write_chunk(256 * 1024 * 1024, 0, chkPtr, 512), 1, "sparse write @256MB failed");
Mod._free(chkPtr);
const spTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
assert.equal(spTelem.disk_sec, 512 * 2048, "ld0 capacity should be 512 MB (1,048,576 sectors)");
assert.equal(spTelem.disk_alloc_kb, 128, "Only 2 touched 64 KB chunks should be allocated in sparse ld0");

// Verify Sega Genesis MC68000 Mode (VDP + Joypad + SN76489 PSG + YM2612 FM + Audio Drain) in WASM!
assert.equal(Mod._jes68k_wasm_boot_genesis_demo(), 1, "WASM Sega Genesis demo boot failed");
for (let f = 0; f < 4; f++) Mod._jes68k_wasm_step_frame();
Mod._jes68k_wasm_genesis_pad(0, 0x48); // Right (bit 3) + Button A (bit 6)
for (let f = 0; f < 4; f++) Mod._jes68k_wasm_step_frame();
const genTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
assert.equal(genTelem.mode, 2, "Expected Genesis mode 2");
assert.equal(genTelem.gen_loaded, 1);
assert.ok(genTelem.gen_title.includes("JES-68K GENESIS DEMO"), "Missing Genesis demo cart title");
assert.ok(genTelem.gen_frames >= 8, "Genesis VDP frames did not advance");
assert.ok(genTelem.gen_psg >= 3, "Genesis SN76489 PSG writes missing");
assert.ok(genTelem.gen_ym >= 20, "Genesis YM2612 FM writes missing");
const aLPtr = Mod._malloc(1024 * 4);
const aRPtr = Mod._malloc(1024 * 4);
const genAudioN = Mod._jes68k_wasm_audio_drain(aLPtr, aRPtr, 1024);
assert.ok(genAudioN > 0, "Genesis audio ring buffer empty");

// If open-source Miniplanets homebrew cart is staged, verify real Z80 + VDP + Echo audio in WASM!
const miniPath = new URL("../web/os/genesis/miniplanets.gen.gz", import.meta.url);
if (fs.existsSync(miniPath)) {
  const mrom = zlib.gunzipSync(fs.readFileSync(miniPath));
  const mp = Mod._malloc(mrom.length);
  Mod.HEAPU8.set(mrom, mp);
  assert.equal(Mod._jes68k_wasm_boot_genesis_rom(mp, mrom.length), 1, "Miniplanets ROM load failed");
  Mod._free(mp);
  for (let f = 0; f < 90; f++) Mod._jes68k_wasm_step_frame();
  const mpTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
  assert.equal(mpTelem.gen_title, "MINIPLANETS");
  assert.ok(mpTelem.gen_z80_cyc > 4000000 && mpTelem.gen_z80_run === 1, "Genesis Z80 Echo sound driver did not run");
  assert.ok(mpTelem.gen_ym > 100 && mpTelem.gen_psg > 50, "Genesis Z80 YM2612/PSG writes missing");
}

// Verify Classic Macintosh IIci / System 7 Mode (MC68030 + RBV 640x480 + VIA1/ADB + NCR5380 SCSI + ASC) in WASM!
assert.equal(Mod._jes68k_wasm_boot_mac_selftest(), 1, "WASM Mac IIci self-test boot failed");
for (let f = 0; f < 16; f++) Mod._jes68k_wasm_step_frame();
Mod._jes68k_wasm_mac_adb_mouse(24, -12, 0);
Mod._jes68k_wasm_mac_adb_key(0x26, 1); // Apple ADB 'J'
for (let f = 0; f < 4; f++) Mod._jes68k_wasm_step_frame();
const macTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
assert.equal(macTelem.mode, 1, "Expected Mac IIci mode 1");
assert.equal(macTelem.mac_loaded, 1);
assert.equal(macTelem.mac_depth, 8, "Expected 8-bit 640x480 QuickDraw depth");
assert.ok(macTelem.mac_scsi_cmds >= 1, "Mac NCR5380 SCSI INQUIRY did not run");
const macAudioN = Mod._jes68k_wasm_audio_drain(aLPtr, aRPtr, 1024);
assert.ok(macAudioN > 0, "Mac ASC audio ring buffer empty");
Mod._free(aLPtr);
Mod._free(aRPtr);

// The calculator: our own program on TI-92 Plus style hardware, typed on through the shared key table
assert.equal(Mod._jes68k_wasm_boot_ti68k_builtin(), 1, "WASM TI-92+ built-in OS boot failed");
for (let f = 0; f < 16; f++) Mod._jes68k_wasm_step_frame();
// Type "2+2" + Enter and verify MC68000 stays responsive (no 68020 libgcc trap!)
const tiPicture = () => { Mod._jes68k_wasm_step_frame(); const at = Mod._jes68k_wasm_fb_ptr(); return Buffer.from(Mod.HEAPU8.slice(at, at + Mod._jes68k_wasm_fb_size())); };
const tiBefore = tiPicture();
for (const key of [0x32, 0x2B, 0x32, 0x0D]) {
  Mod._jes68k_wasm_ti68k_type(1, key, 0, 1);
  for (let f = 0; f < 3; f++) Mod._jes68k_wasm_step_frame();
  Mod._jes68k_wasm_ti68k_type(1, key, 0, 0);
  for (let f = 0; f < 3; f++) Mod._jes68k_wasm_step_frame();
}
assert.ok(!tiBefore.equals(tiPicture()), "typing on the calculator does not change its picture");
for (let f = 0; f < 10; f++) Mod._jes68k_wasm_step_frame();
const tiEnterTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
assert.ok(tiEnterTelem.pc >= 0x400120 && (tiEnterTelem.pc & 1) === 0 && tiEnterTelem.dasm !== "rte",
  `TI-92+ trapped after Enter: pc=0x${tiEnterTelem.pc.toString(16)} dasm=${tiEnterTelem.dasm}`);
Mod._jes68k_wasm_ti68k_type(1, 0x87, 0, 1); // F4 (4-Level Grayscale Demo)
for (let f = 0; f < 4; f++) Mod._jes68k_wasm_step_frame();
Mod._jes68k_wasm_ti68k_type(1, 0x87, 0, 0);
for (let f = 0; f < 16; f++) Mod._jes68k_wasm_step_frame();
const tiTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
assert.equal(tiTelem.mode, 3, "Expected TI-68k mode 3");
assert.equal(tiTelem.ti_loaded, 1);
assert.ok(tiTelem.ti_ai1 >= 40, "TI-68k Auto-Int 1 ticks missing");
assert.ok(tiTelem.ti_swaps >= 40, "the calculator's picture is not refreshed");
assert.ok(tiTelem.ti_lcd >= 0x4C00 && tiTelem.ti_lcd <= 0x7C00 && tiTelem.ti_lcd % 0x1000 === 0xC00, "display window outside the calculator's RAM");

// Verify RP2350B MicroSD On-Screen Boot Menu + Built-In Bluetooth 5.2 (RM2 Classic+BLE) Bridge in jes68k.wasm!
const menuCnt = Mod._jes68k_wasm_menu_enter(0);
assert.equal(menuCnt, 10, "Expected 10 default MicroSD boot menu entries");
const btNamePtr = Mod._malloc(32);
Mod.stringToUTF8("DualShock 4 BT", btNamePtr, 32);
assert.equal(Mod._jes68k_wasm_bt_pair_device(0, 2, 2, btNamePtr, 0xA05A, 0x5A160001), 0, "BT Gamepad pair failed");
Mod.stringToUTF8("Logitech BLE Mouse", btNamePtr, 32);
assert.equal(Mod._jes68k_wasm_bt_pair_device(1, 1, 0, btNamePtr, 0xE511, 0x22334402), 1, "BT Mouse pair failed");
Mod._free(btNamePtr);
// BT Gamepad D-Pad Down -> Up navigates Boot Menu seamlessly (0 -> 1 -> 0)!
assert.equal(Mod._jes68k_wasm_bt_gamepad_mask(0, 0x002), 1, "BT Gamepad Down did not redraw Boot Menu");
assert.equal(Mod._jes68k_wasm_menu_get_selected(), 1, "BT Gamepad Down did not move Boot Menu selection");
Mod._jes68k_wasm_bt_gamepad_mask(0, 0);
assert.equal(Mod._jes68k_wasm_bt_gamepad_mask(0, 0x001), 1, "BT Gamepad Up did not redraw Boot Menu");
assert.equal(Mod._jes68k_wasm_menu_get_selected(), 0, "BT Gamepad Up did not return Boot Menu selection to 0");
Mod._jes68k_wasm_bt_gamepad_mask(0, 0);
Mod._jes68k_wasm_bt_mouse_event(10, -6, 0, 1);
const btStat = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_bt_get_status_json()));
assert.equal(btStat.radio, 1);
assert.equal(btStat.classic, 1);
assert.equal(btStat.ble, 1);
assert.equal(btStat.connected, 2);
assert.equal(btStat.gamepads, 1);
assert.equal(btStat.rx_mouse, 1);
Mod._jes68k_wasm_step_frame();
assert.ok((Mod._jes68k_wasm_get_leds() & 0x10) !== 0, "5th Front-Panel Blue D_BT LED should be ON when BT connected");
Mod._jes68k_wasm_bt_unpair_all();
assert.equal(Mod._jes68k_wasm_menu_is_active(), 1, "Menu should be active");
assert.equal(Mod._jes68k_wasm_menu_get_selected(), 0, "Default menu item should be 0 (NetBSD)");
assert.equal(Mod._jes68k_wasm_menu_key(0x1B), 0);
assert.equal(Mod._jes68k_wasm_menu_key("[".charCodeAt(0)), 0);
assert.equal(Mod._jes68k_wasm_menu_key("B".charCodeAt(0)), 1); // Arrow Down -> REDRAW
assert.equal(Mod._jes68k_wasm_menu_get_selected(), 1, "Arrow Down should select item 1 (Linux)");
assert.equal(Mod._jes68k_wasm_menu_key("4".charCodeAt(0)), 2); // '4' -> BOOT OpenBSD 5.5
assert.equal(Mod._jes68k_wasm_menu_get_selected(), 3, "Key '4' should select item 3 (OpenBSD 5.5)");
Mod._jes68k_wasm_menu_select(4);
assert.equal(Mod._jes68k_wasm_menu_get_selected(), 4, "Direct select should highlight item 4 (Amiga 3000)");
assert.equal(Mod._jes68k_wasm_menu_key("m".charCodeAt(0)), 4); // 'm' -> MONITOR

// Verify Commodore Amiga 3000 Mode (MC68030 + MC68882 + ECS Agnus/Denise/Paula + AROS m68k + Early Startup) in WASM!
const arosRomPath = new URL("../web/os/amiga_aros_rom.bin.gz", import.meta.url);
const arosExtPath = new URL("../web/os/amiga_aros_ext.bin.gz", import.meta.url);
let amigaMsg = "";
if (fs.existsSync(arosRomPath) && fs.existsSync(arosExtPath)) {
  const arom = zlib.gunzipSync(fs.readFileSync(arosRomPath));
  const aext = zlib.gunzipSync(fs.readFileSync(arosExtPath));
  const rp = Mod._malloc(arom.length);
  const ep = Mod._malloc(aext.length);
  Mod.HEAPU8.set(arom, rp);
  Mod.HEAPU8.set(aext, ep);
  Mod._jes68k_wasm_amiga_mouse_abs(320, 240, 0, 0);
  assert.equal(Mod._jes68k_wasm_boot_amiga_rom(rp, arom.length, ep, aext.length), 1, "AROS Amiga 3000 boot failed");
  for (let f = 0; f < 80; f++) Mod._jes68k_wasm_step_frame();
  const amTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
  assert.equal(amTelem.mode, 5, "Expected Amiga 3000 mode 5");
  assert.equal(amTelem.amiga_loaded, 1);
  assert.ok(amTelem.amiga_cop >= 2000, "Amiga Copper did not run");
  assert.ok(amTelem.amiga_blits >= 10, "Amiga Blitter did not draw AROS boot screen");
  const fbAmiga = Mod.HEAPU8.subarray(fbPtr, fbPtr + 640 * 480 * 4);
  let nonBlack = 0;
  for (let i = 0; i < 640 * 480 * 4; i += 4) {
    if (fbAmiga[i] > 16 || fbAmiga[i + 1] > 16 || fbAmiga[i + 2] > 16) nonBlack++;
  }
  assert.ok(nonBlack > 4000, `AROS boot screen framebuffer has only ${nonBlack} non-black pixels`);
  // Also test Early Startup Control (holding LMB+RMB on boot -> Workbench #999 gray background!)
  Mod._jes68k_wasm_amiga_mouse_abs(320, 240, 1, 1);
  assert.equal(Mod._jes68k_wasm_boot_amiga_rom(rp, arom.length, ep, aext.length), 1);
  for (let f = 0; f < 75; f++) {
    if (f === 55) Mod._jes68k_wasm_amiga_mouse_abs(320, 240, 0, 0);
    Mod._jes68k_wasm_step_frame();
  }
  const fbEarly = Mod.HEAPU8.subarray(fbPtr, fbPtr + 640 * 480 * 4);
  assert.equal(fbEarly[100 * 640 * 4 + 20 * 4], 0x99, "AROS Early Startup Workbench #999 gray screen missing");
  // If AROS boot floppy ADF is staged, verify DF0 MFM DMA boots straight into AmigaDOS Intuition Shell!
  const arosAdfPath = new URL("../web/os/amiga_aros_boot.adf.gz", import.meta.url);
  if (fs.existsSync(arosAdfPath)) {
    const adf = zlib.gunzipSync(fs.readFileSync(arosAdfPath));
    const ap = Mod._malloc(adf.length);
    Mod.HEAPU8.set(adf, ap);
    Mod._jes68k_wasm_amiga_mouse_abs(320, 240, 0, 0);
    assert.equal(Mod._jes68k_wasm_boot_amiga_rom(rp, arom.length, ep, aext.length), 1);
    assert.equal(Mod._jes68k_wasm_amiga_insert_adf(ap, adf.length), 1);
    Mod._free(ap);
    for (let f = 0; f < 460; f++) Mod._jes68k_wasm_step_frame();
    const dfTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
    assert.equal(dfTelem.amiga_adf, 1);
    assert.ok(dfTelem.amiga_blits >= 500, `Expected >=500 Blitter ops booting AROS CLI, got ${dfTelem.amiga_blits}`);
    const fbShell = Mod.HEAPU8.subarray(fbPtr, fbPtr + 640 * 480 * 4);
    // Blue Intuition titlebar @ y=44 (#6688BB) + Workbench gray body @ y=200 (#AAAAAA)
    assert.ok(fbShell[200 * 640 * 4 + 20 * 4] >= 0x90, "AROS Intuition shell window did not render");
    Mod._jes68k_wasm_amiga_eject_adf();
    amigaMsg = " + Amiga 3000 ECS (AROS m68k + Early Startup + DF0: AmigaDOS CLI)";
  } else {
    amigaMsg = " + Amiga 3000 ECS (AROS m68k + Early Startup)";
  }
  Mod._free(ep);
  Mod._free(rp);
}

// Reset back to NetBSD/virt68k mode cleanly before OS boot tests
Mod._jes68k_wasm_reset();
assert.equal(Mod._jes68k_wasm_menu_is_active(), 0, "Reset should exit menu mode cleanly");

// If MC68030 Linux 6.12 LTS kernel + BusyBox initramfs are staged, boot real Linux 6.12 to shell in WASM!
const lxKernPath = new URL("../web/os/linux-vmlinux.gz", import.meta.url);
const lxRdPath   = new URL("../web/os/linux-initrd.cpio.gz", import.meta.url);
let lxMsg = "";
if (fs.existsSync(lxKernPath) && fs.existsSync(lxRdPath)) {
  const lk = zlib.gunzipSync(fs.readFileSync(lxKernPath));
  const lr = fs.readFileSync(lxRdPath);
  const lkp = Mod._malloc(lk.length);
  const lrp = Mod._malloc(lr.length);
  Mod.HEAPU8.set(lk, lkp);
  Mod.HEAPU8.set(lr, lrp);
  assert.equal(Mod._jes68k_wasm_load_linux(lkp, lk.length, lrp, lr.length), 1, "load_linux failed");
  Mod._free(lrp);
  Mod._free(lkp);

  const lxT0 = performance.now();
  let lxOut = "";
  let lxStage = 0;
  for (let f = 0; f < 3000; f++) {
    Mod._jes68k_wasm_step_cycles(500000);
    const n = Mod._jes68k_wasm_drain_tty(outPtr, 4095);
    if (n > 0) lxOut += Buffer.from(Mod.HEAPU8.subarray(outPtr, outPtr + n)).toString("latin1");
    if (lxStage === 0 && lxOut.includes("root@jes68k:~# ")) {
      for (const ch of DATE_CMD + " && cat /proc/cpuinfo && ifconfig eth0 && ls -l /dev/vda && ping -c 2 -W 2 10.16.0.254 && ping -c 1 -W 2 10.16.1.254 && wget -qO- http://10.16.0.254/ && udhcpc -n -q -i eth0 && ifconfig eth0 && echo LX_\"\"NET_OK\n") {
        Mod._jes68k_wasm_key_byte(ch.charCodeAt(0));
      }
      lxStage = 1;
    } else if (lxStage === 1 && lxOut.includes("LX_NET_OK")) {
      break;
    }
  }
  const lxDt = ((performance.now() - lxT0) / 1000).toFixed(2);
  const lxTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
  assert.ok(lxOut.includes("Linux version 6.12.22-jes68k"), "Missing Linux 6.12 banner");
  checkDate(lxOut, "Linux");
  assert.ok(lxOut.includes("virtio_blk virtio0: [vda] 1048576"), "Missing 512 MB VirtIO-blk vda");
  assert.ok(lxOut.includes("CPU:\t\t68030"), "Missing MC68030 /proc/cpuinfo");
  assert.ok(lxOut.includes("MMU:\t\t68030"), "Missing MC68030 MMU in /proc/cpuinfo");
  assert.ok(lxOut.includes("FPU:\t\t68882"), "Missing MC68882 FPU in /proc/cpuinfo");
  assert.ok(lxOut.includes("10.16.0.1"), "Missing eth0 10.16.0.1");
  assert.ok(lxOut.includes("brw-"), "Missing /dev/vda block device");
  assert.ok(lxOut.includes("2 packets transmitted, 2 packets received, 0% packet loss"), "Linux eth0 ping 10.16.0.254 failed");
  assert.ok(lxOut.includes("1 packets transmitted, 1 packets received, 0% packet loss"), "Linux eth1 ping 10.16.1.254 failed");
  assert.ok(lxOut.includes("JES-68K Dual-100M Ethernet Virtual Gateway"), "Linux wget http://10.16.0.254/ failed");
  assert.ok(lxOut.includes("10.16.0.10"), "Linux udhcpc DHCP lease 10.16.0.10 failed");
  assert.equal(lxTelem.berr, 0, "Unexpected bus errors during Linux 6.12 boot");
  const lxMhz = (lxTelem.cycles / (parseFloat(lxDt) * 1e6)).toFixed(1);
  lxMsg = ` + real Linux 6.12.22 LTS (MC68030+68882 -> eth0/eth1 ping+HTTP+DHCP in ${lxDt}s @ ${lxMhz} MHz, 0 berr)`;
}

// If NetBSD 11 kernel + pre-installed 512 MB root disk are staged, boot real NetBSD off ld0a in WASM!
const nbKernPath = new URL("../web/os/netbsd-GENERIC.gz", import.meta.url);
const nbDiskPath = new URL("../web/os/netbsd-root.img.gz", import.meta.url);
const nbRdPath   = new URL("../web/os/inst-ramdisk.fs.gz", import.meta.url);
let nbMsg = "";
if (fs.existsSync(nbKernPath) && fs.existsSync(nbDiskPath)) {
  assert.equal(Mod._jes68k_wasm_disk_init_sparse(512 * 2048), 1);
  const cBuf = Mod._malloc(65536);
  let byteOff = 0n;
  await new Promise((resolve, reject) => {
    const rs = fs.createReadStream(nbDiskPath).pipe(zlib.createGunzip());
    rs.on("data", (chunk) => {
      for (let pos = 0; pos < chunk.length; pos += 65536) {
        const n = Math.min(65536, chunk.length - pos);
        Mod.HEAPU8.set(chunk.subarray(pos, pos + n), cBuf);
        Mod._jes68k_wasm_disk_write_chunk(Number(byteOff & 0xFFFFFFFFn), Number(byteOff >> 32n), cBuf, n);
        byteOff += BigInt(n);
      }
    });
    rs.on("end", resolve);
    rs.on("error", reject);
  });
  Mod._free(cBuf);

  const k = zlib.gunzipSync(fs.readFileSync(nbKernPath));
  const kp = Mod._malloc(k.length);
  Mod.HEAPU8.set(k, kp);
  assert.equal(Mod._jes68k_wasm_load_netbsd(kp, k.length, 0, 0), 1, "load_netbsd (ld0a) failed");
  Mod._free(kp);

  const nbT0 = performance.now();
  let nbOut = "";
  let nbStage = 0;
  for (let f = 0; f < 4200; f++) {
    Mod._jes68k_wasm_step_cycles(500000);
    const n = Mod._jes68k_wasm_drain_tty(outPtr, 4095);
    if (n > 0) nbOut += Buffer.from(Mod.HEAPU8.subarray(outPtr, outPtr + n)).toString("latin1");
    if (nbStage === 0 && nbOut.includes("login:")) {
      for (const ch of "root\r") Mod._jes68k_wasm_key_byte(ch.charCodeAt(0));
      nbStage = 1;
    } else if (nbStage === 1 && nbOut.includes("jes68k# ")) {
      for (const ch of DATE_CMD + " && uname -a && df -h / && ifconfig vioif0 && ping -c 2 -w 2 10.16.0.254 && ping -c 1 -w 2 10.16.1.254 && ftp -o - http://10.16.0.254/ && echo NB_\"\"NET_OK\r") {
        Mod._jes68k_wasm_key_byte(ch.charCodeAt(0));
      }
      nbStage = 2;
    } else if (nbStage === 2 && nbOut.includes("NB_NET_OK")) {
      break;
    }
  }
  const nbDt = ((performance.now() - nbT0) / 1000).toFixed(2);
  const nbTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
  assert.ok(nbOut.includes("NetBSD 11."), "Missing NetBSD 11 banner");
  assert.ok(nbOut.includes("MC68030+MMU"), "Missing MC68030+MMU probe");
  assert.ok(nbOut.includes("ld0: 512 MB"), "Missing 512 MB VirtIO-blk ld0");
  checkDate(nbOut, "NetBSD");
  assert.ok(nbOut.includes("vioif0 at virtio1"), "Missing VirtIO-net vioif0");
  assert.ok(nbOut.includes("vioif1 at virtio2"), "Missing VirtIO-net vioif1");
  assert.ok(nbOut.includes("root on ld0a dumps on ld0b"), "Missing ld0a root mount");
  assert.ok(nbOut.includes("/dev/rld0a: file system is clean"), "Did not reach /etc/rc fsck on ld0a");
  assert.ok(nbOut.includes("NetBSD jes68k 11.1_STABLE"), "uname -a failed in root shell");
  assert.ok(nbOut.includes("/dev/ld0a"), "df -h / missing /dev/ld0a");
  assert.ok(nbOut.includes("inet 10.16.0.1"), "ifconfig vioif0 missing 10.16.0.1");
  assert.ok(nbOut.includes("2 packets transmitted, 2 packets received, 0.0% packet loss"), "NetBSD vioif0 ping 10.16.0.254 failed");
  assert.ok(nbOut.includes("1 packets transmitted, 1 packets received, 0.0% packet loss"), "NetBSD vioif1 ping 10.16.1.254 failed");
  assert.ok(nbOut.includes("JES-68K Dual-100M Ethernet Virtual Gateway"), "NetBSD ftp http://10.16.0.254/ failed");
  assert.equal(nbTelem.berr, 0, "Unexpected bus errors during NetBSD boot");
  const nbMhz = (nbTelem.cycles / (parseFloat(nbDt) * 1e6)).toFixed(1);
  nbMsg = ` + real NetBSD 11.1_STABLE (MC68030+PMMU -> vioif0/1 ping+HTTP in ${nbDt}s @ ${nbMhz} MHz, 0 berr)`;
} else if (fs.existsSync(nbKernPath) && fs.existsSync(nbRdPath)) {
  const k = zlib.gunzipSync(fs.readFileSync(nbKernPath));
  const r = zlib.gunzipSync(fs.readFileSync(nbRdPath));
  const kp = Mod._malloc(k.length);
  const rp = Mod._malloc(r.length);
  Mod.HEAPU8.set(k, kp);
  Mod.HEAPU8.set(r, rp);
  assert.equal(Mod._jes68k_wasm_load_netbsd(kp, k.length, rp, r.length), 1, "load_netbsd failed");
  Mod._free(rp);
  Mod._free(kp);

  const nbT0 = performance.now();
  let nbOut = "";
  for (let f = 0; f < 1600; f++) {
    Mod._jes68k_wasm_step_cycles(500000);
    const n = Mod._jes68k_wasm_drain_tty(outPtr, 4095);
    if (n > 0) nbOut += Buffer.from(Mod.HEAPU8.subarray(outPtr, outPtr + n)).toString("latin1");
    if (nbOut.includes("Created tmpfs /dev")) break;
  }
  const nbDt = ((performance.now() - nbT0) / 1000).toFixed(2);
  const nbTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
  assert.ok(nbOut.includes("NetBSD 11."), "Missing NetBSD 11 banner");
  assert.ok(nbOut.includes("root on md0a"), "Missing md0a FFS root mount");
  assert.equal(nbTelem.berr, 0, "Unexpected bus errors during NetBSD boot");
  nbMsg = ` + real NetBSD 11.1_STABLE installer (md0a in ${nbDt}s, 0 berr)`;
}

// If SunOS 4.1.1 (sun3x) kernel + root disk are staged, boot real SunOS 4.1.1 on Sun-3/80 in WASM!
const sunKernPath = new URL("../web/os/sunos411-vmunix.gz", import.meta.url);
const sunDiskPath = new URL("../web/os/sunos411-root.img.gz", import.meta.url);
let sunMsg = "";
if (fs.existsSync(sunKernPath) && fs.existsSync(sunDiskPath)) {
  assert.equal(Mod._jes68k_wasm_disk_init_sparse(274 * 512), 1);
  const cBuf = Mod._malloc(65536);
  let byteOff = 0n;
  await new Promise((resolve, reject) => {
    const rs = fs.createReadStream(sunDiskPath).pipe(zlib.createGunzip());
    rs.on("data", (chunk) => {
      for (let pos = 0; pos < chunk.length; pos += 65536) {
        const n = Math.min(65536, chunk.length - pos);
        Mod.HEAPU8.set(chunk.subarray(pos, pos + n), cBuf);
        Mod._jes68k_wasm_disk_write_chunk(Number(byteOff & 0xFFFFFFFFn), Number(byteOff >> 32n), cBuf, n);
        byteOff += BigInt(n);
      }
    });
    rs.on("end", resolve);
    rs.on("error", reject);
  });
  Mod._free(cBuf);

  const sk = zlib.gunzipSync(fs.readFileSync(sunKernPath));
  const skp = Mod._malloc(sk.length);
  Mod.HEAPU8.set(sk, skp);
  assert.equal(Mod._jes68k_wasm_load_sun3x_kernel(skp, sk.length, 0), 1, "load_sun3x_kernel failed");
  Mod._free(skp);

  const sT0 = performance.now();
  let sOut = "";
  let sStage = 0;
  for (let f = 0; f < 3000; f++) {
    Mod._jes68k_wasm_step_cycles(416667);
    const n = Mod._jes68k_wasm_drain_tty(outPtr, 4095);
    if (n > 0) sOut += Buffer.from(Mod.HEAPU8.subarray(outPtr, outPtr + n)).toString("latin1");
    if (sStage === 0 && sOut.includes("login:")) {
      for (const ch of "root\r") Mod._jes68k_wasm_key_byte(ch.charCodeAt(0));
      sStage = 1;
    } else if (sStage === 1 && sOut.includes("jes68k-sun380# ")) {
      for (const ch of "date -u; uname -a; /usr/etc/ping -s 10.16.0.254 56 2; echo SUN_'OK'\r") {
        Mod._jes68k_wasm_key_byte(ch.charCodeAt(0));
      }
      sStage = 2;
    } else if (sStage === 2 && sOut.includes("SUN_OK")) {
      break;
    }
  }
  const sDt = ((performance.now() - sT0) / 1000).toFixed(2);
  const sTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
  assert.equal(sTelem.mode, 4, "Expected Sun-3/80 mode 4");
  assert.ok(sOut.includes("SunOS Release 4.1.1 (GENERIC)"), "Missing SunOS 4.1.1 banner");
  const sDate = sOut.match(/\w{3} (\w{3} +\d+ \d\d:\d\d:\d\d) GMT (\d{4})/g)?.pop();
  assert.ok(sDate && Math.abs(Date.parse(sDate) - Date.now()) < 1800e3, `SunOS: its date is ${sDate}`);
  assert.ok(sOut.includes("root on sd0a fstype 4.2"), "Missing sd0a 4.2BSD root mount");
  assert.ok(sOut.includes("SunOS") && sOut.includes("4.1.1 1 sun3x"), "SunOS uname -a failed");
  assert.ok(sOut.includes("2 packets transmitted, 2 packets received, 0% packet loss"), "SunOS le0 ping 10.16.0.254 failed");
  assert.ok(sTelem.sun3x_le_tx >= 2 && sTelem.sun3x_le_rx >= 2, "SunOS LANCE le0 TX/RX counters missing");
  const sMhz = (sTelem.cycles / (parseFloat(sDt) * 1e6)).toFixed(1);
  sunMsg = ` + real SunOS 4.1.1 (Sun-3/80 -> sd0a + LANCE le0 ping in ${sDt}s @ ${sMhz} MHz)`;
}

// If OpenBSD 5.5 (mvme68k) GENERIC kernel + 256 MB root disk are staged, boot real OpenBSD 5.5 on MVME147 in WASM!
const obKernPath = new URL("../web/os/openbsd55-bsd.gz", import.meta.url);
const obDiskPath = new URL("../web/os/openbsd55-root.img.gz", import.meta.url);
let obMsg = "";
if (fs.existsSync(obKernPath) && fs.existsSync(obDiskPath)) {
  assert.equal(Mod._jes68k_wasm_disk_init_sparse(524288), 1);
  const cBuf = Mod._malloc(65536);
  let byteOff = 0n;
  await new Promise((resolve, reject) => {
    const rs = fs.createReadStream(obDiskPath).pipe(zlib.createGunzip());
    rs.on("data", (chunk) => {
      for (let pos = 0; pos < chunk.length; pos += 65536) {
        const n = Math.min(65536, chunk.length - pos);
        Mod.HEAPU8.set(chunk.subarray(pos, pos + n), cBuf);
        Mod._jes68k_wasm_disk_write_chunk(Number(byteOff & 0xFFFFFFFFn), Number(byteOff >> 32n), cBuf, n);
        byteOff += BigInt(n);
      }
    });
    rs.on("end", resolve);
    rs.on("error", reject);
  });
  Mod._free(cBuf);

  const ok = zlib.gunzipSync(fs.readFileSync(obKernPath));
  const okp = Mod._malloc(ok.length);
  Mod.HEAPU8.set(ok, okp);
  assert.equal(Mod._jes68k_wasm_load_mvme147_kernel(okp, ok.length, 0), 1, "load_mvme147_kernel failed");
  Mod._free(okp);

  const oT0 = performance.now();
  let oOut = "";
  let oStage = 0;
  for (let f = 0; f < 10000; f++) {
    Mod._jes68k_wasm_step_cycles(600000);
    const n = Mod._jes68k_wasm_drain_tty(outPtr, 4095);
    if (n > 0) oOut += Buffer.from(Mod.HEAPU8.subarray(outPtr, outPtr + n)).toString("latin1");
    if (oStage === 0 && oOut.includes("login:")) {
      for (const ch of "root\r") Mod._jes68k_wasm_key_byte(ch.charCodeAt(0));
      oStage = 1;
    } else if (oStage === 1 && oOut.includes("Password:")) {
      Mod._jes68k_wasm_key_byte("\r".charCodeAt(0));
      oStage = 2;
    } else if (oStage === 2 && oOut.includes("\r# ")) {
      for (const ch of DATE_CMD + " && uname -a && ifconfig le0 && ping -c 2 10.16.0.254 && ftp -o - http://10.16.0.254/ && echo OBSD_\"\"NET_OK\r") {
        Mod._jes68k_wasm_key_byte(ch.charCodeAt(0));
      }
      oStage = 3;
    } else if (oStage === 3 && oOut.includes("OBSD_NET_OK")) {
      break;
    }
  }
  const oDt = ((performance.now() - oT0) / 1000).toFixed(2);
  const oTelem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
  assert.equal(oTelem.mode, 6, "Expected MVME147 mode 6");
  assert.ok(oOut.includes("OpenBSD 5.5 (GENERIC)"), "Missing OpenBSD 5.5 GENERIC banner");
  checkDate(oOut, "OpenBSD");
  assert.ok(oOut.includes("Motorola MVME147: 25MHz MC68030 CPU+MMU, MC68882 FPU"), "Missing MVME147 25MHz MC68030+68882 probe");
  assert.ok(oOut.includes("OpenBSD jes68k.local 5.5") && oOut.includes("mvme68k"), "OpenBSD uname -a failed");
  assert.ok(oOut.includes("2 packets transmitted, 2 packets received, 0.0% packet loss"), "OpenBSD le0 ping 10.16.0.254 failed");
  assert.ok(oOut.includes("JES-68K Dual-100M Ethernet Virtual Gateway"), "OpenBSD ftp http://10.16.0.254/ failed");
  assert.ok(oTelem.mvme_le_tx >= 2 && oTelem.mvme_le_rx >= 2, "OpenBSD LANCE le0 TX/RX counters missing");
  const oMhz = (oTelem.cycles / (parseFloat(oDt) * 1e6)).toFixed(1);
  obMsg = ` + real OpenBSD 5.5 (MVME147 -> sd0a + LANCE le0 ping+HTTP in ${oDt}s @ ${oMhz} MHz)`;
}

// Win311-030: boots to its desktop, clicks and keys arrive, 50 MHz keeps the clock right, Exit Windows stops the 68030
const winElf = new URL("../web/os/win311.elf.gz", import.meta.url);
const winImg = new URL("../web/os/win311-disk.img.gz", import.meta.url);
let winMsg = "";
if (fs.existsSync(winElf) && fs.existsSync(winImg)) {
  const put = (b) => { const p = Mod._malloc(b.length); Mod.HEAPU8.set(b, p); return p; };
  const k = zlib.gunzipSync(fs.readFileSync(winElf)), d = zlib.gunzipSync(fs.readFileSync(winImg));
  const kp = put(k), dp = put(d);
  const start = (disk, len) => {
    log = "";
    assert.equal(Mod._jes68k_wasm_load_disk(disk, len), 1, "Win311 disk rejected");
    assert.equal(Mod._jes68k_wasm_load_win311(kp, k.length, Date.UTC(1992, 3, 6, 12, 0, 0)), 1, "Win311 kernel rejected");
  };
  let log = "";
  const frames = (n) => {
    for (let f = 0; f < n; f++) Mod._jes68k_wasm_step_frame();
    for (let c; (c = Mod._jes68k_wasm_drain_tty(outPtr, 4095)) > 0;) log += new TextDecoder().decode(Mod.HEAPU8.subarray(outPtr, outPtr + c));
  };
  const until = (text, max) => { for (let f = 0; f < max && !log.includes(text); f += 10) frames(10); assert.ok(log.includes(text), `Win311: no "${text}"`); };
  const px = (x, y) => [...Mod.HEAPU8.subarray(fbPtr + (y * 640 + x) * 4, fbPtr + (y * 640 + x) * 4 + 3)].join();
  const click = (x, y) => { for (const b of [0, 1, 0]) { Mod._jes68k_wasm_win311_mouse(x, y, b); frames(4); } frames(40); };
  const key = (code) => { Mod._jes68k_wasm_win311_key(code, 1); frames(3); Mod._jes68k_wasm_win311_key(code, 0); frames(3); };
  const telem = () => JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
  // The board's SD card: the files for the boot menu first, Windows' disk in a partition behind them
  const gap = 2048 * 512, card = new Uint8Array(gap + d.length), mbr = new DataView(card.buffer);
  card.set(d, gap); card[446 + 4] = 0x0C; mbr.setUint32(446 + 8, 32, true); mbr.setUint32(446 + 12, 2016, true);
  card[462 + 4] = 0x06; mbr.setUint32(462 + 8, 2048, true); mbr.setUint32(462 + 12, d.length / 512, true); card.set([0x55, 0xAA], 510);
  const cp = put(card);
  start(cp, card.length);
  until("DESKTOP_READY", 600);
  assert.ok(log.includes("Mounted C:") && log.includes("SYSTEM.INI"), "Win311 does not find its partition on the board's SD card");
  Mod._free(cp);
  start(dp, d.length);
  Mod._free(kp); Mod._free(dp);
  const wT0 = performance.now();
  until("DESKTOP_READY", 600);
  frames(30);
  const wMhz = (telem().cycles / ((performance.now() - wT0) * 1000)).toFixed(0);
  assert.equal(px(10, 470), "0,128,128", "Win311 desktop is not teal");
  Mod._jes68k_wasm_render_vt100();
  assert.equal(px(10, 470), "0,128,128", "the text console covers the Win311 desktop");
  click(271, 173);                                       // FPU Calc
  until("Loaded EXE CALC", 240);
  frames(90);
  for (const c of [2, 5, 5, 28]) key(c);                 // 1 4 4 Enter
  click(544, 289);                                       // sqrt
  until("FSQRT.X = 12", 120);
  const a = telem();
  Mod._jes68k_wasm_win311_double_speed(1);
  frames(60);
  const b = telem();
  assert.ok(b.cycles - a.cycles > 49e6 && b.cycles - a.cycles < 51e6, "50 MHz: wrong number of cycles");
  assert.ok(b.rtc_ns - a.rtc_ns > 0.99e9 && b.rtc_ns - a.rtc_ns < 1.01e9, "50 MHz: the clock races");
  click(140, 28); click(42, 49); click(80, 209);         // File, Exit Windows
  until("User requested Exit Windows", 240);
  frames(30);
  assert.equal(Mod._jes68k_wasm_is_halted(), 1, "Exit Windows did not stop the 68030");
  winMsg = ` + Win311-030 (desktop, mouse, keyboard, 68882 calculator, exit @ ${wMhz} MHz)`;
}

Mod._free(outPtr);
const wasmKb = Math.round(fs.statSync(new URL("../web/jes68k.wasm", import.meta.url)).size / 1024);
const effMhz = ((2 * 25000000 / 60) / (dtMs * 1000)).toFixed(1);
console.log(`  [PASS] Compiled jes68k.wasm (${wasmKb} KB) verified live in Node.js (~${effMhz} MHz MC68030, HDMI RGBA, HID->TTY, VirtIO/SDRAM, Day-1 ROM, Sega Genesis VDP+PSG+YM2612, Mac IIci RBV+ADB+SCSI+ASC, TI-92+/89 4-Gray LCD${amigaMsg}${lxMsg}${nbMsg}${sunMsg}${obMsg}${winMsg})`);
