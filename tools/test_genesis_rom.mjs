#!/usr/bin/env node
/**
 * JES-68K — Headless Sega Genesis / Mega Drive ROM Verification Harness
 * Runs any .md/.bin/.gen/.smd/.gz ROM on compiled emulator/web/jes68k.wasm,
 * checks video rendering, 68k + Z80 + YM2612 + PSG execution, and optionally
 * writes a 640x480 PNG screenshot for visual inspection.
 *
 * Usage:
 *   node tools/test_genesis_rom.mjs <rom_path> [--frames 240] [--png out.png] [--start-at 90]
 *   node tools/test_genesis_rom.mjs --dir roms/local
 */
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import zlib from "node:zlib";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const JES68KModule = require("../emulator/web/jes68k.js");

function crc32(buf) {
  let c = 0xFFFFFFFF;
  for (let i = 0; i < buf.length; i++) {
    c ^= buf[i];
    for (let k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320 ^ (c >>> 1)) : (c >>> 1);
  }
  return (c ^ 0xFFFFFFFF) >>> 0;
}

function writeRgbaPng(filePath, w, h, rgba) {
  const raw = Buffer.alloc((w * 4 + 1) * h);
  for (let y = 0; y < h; y++) {
    raw[y * (w * 4 + 1)] = 0;
    Buffer.from(rgba.buffer, rgba.byteOffset + y * w * 4, w * 4).copy(raw, y * (w * 4 + 1) + 1);
  }
  const chunk = (type, data) => {
    const t = Buffer.from(type, "ascii");
    const len = Buffer.alloc(4); len.writeUInt32BE(data.length, 0);
    const body = Buffer.concat([t, data]);
    const crc = Buffer.alloc(4); crc.writeUInt32BE(crc32(body), 0);
    return Buffer.concat([len, body, crc]);
  };
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(w, 0); ihdr.writeUInt32BE(h, 4);
  ihdr[8] = 8; ihdr[9] = 6; // 8-bit RGBA
  const png = Buffer.concat([
    Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]),
    chunk("IHDR", ihdr),
    chunk("IDAT", zlib.deflateSync(raw, { level: 6 })),
    chunk("IEND", Buffer.alloc(0)),
  ]);
  fs.writeFileSync(filePath, png);
}

async function testOneRom(Mod, romPath, opts) {
  let data = fs.readFileSync(romPath);
  if (romPath.endsWith(".gz")) data = zlib.gunzipSync(data);
  const ptr = Mod._malloc(data.length);
  Mod.HEAPU8.set(data, ptr);
  const ok = Mod._jes68k_wasm_boot_genesis_rom(ptr, data.length);
  Mod._free(ptr);
  assert.equal(ok, 1, `Failed to load Genesis ROM: ${romPath}`);

  const aLPtr = Mod._malloc(4096 * 4);
  const aRPtr = Mod._malloc(4096 * 4);
  let audioPeak = 0.0;
  let audioSamples = 0;

  const frames = opts.frames || 240;
  const startAt = opts.startAt || 120;
  for (let f = 0; f < frames; f++) {
    let pad = 0;
    if (f >= startAt && f < startAt + 10) pad = 0x80;          // Press Start
    else if (f >= startAt + 30 && f < startAt + 40) pad = 0x20; // Press C
    else if (f >= startAt + 60 && f < startAt + 80) pad = 0x08; // Hold Right
    Mod._jes68k_wasm_genesis_pad(0, pad);
    Mod._jes68k_wasm_step_frame();
    const n = Mod._jes68k_wasm_audio_drain(aLPtr, aRPtr, 4096);
    if (n > 0) {
      audioSamples += n;
      const base = aLPtr >> 2;
      for (let i = 0; i < n; i++) {
        const v = Math.abs(Mod.HEAPF32[base + i]);
        if (v > audioPeak) audioPeak = v;
      }
    }
  }
  Mod._jes68k_wasm_genesis_pad(0, 0);
  Mod._free(aLPtr);
  Mod._free(aRPtr);

  const telem = JSON.parse(Mod.UTF8ToString(Mod._jes68k_wasm_get_telemetry_json()));
  const fbPtr = Mod._jes68k_wasm_fb_ptr();
  const fb = Mod.HEAPU8.subarray(fbPtr, fbPtr + 640 * 480 * 4);
  const colors = new Set();
  for (let y = 16; y < 464; y += 4) {
    for (let x = 0; x < 640; x += 4) {
      const o = (y * 640 + x) * 4;
      colors.add((fb[o] << 16) | (fb[o + 1] << 8) | fb[o + 2]);
    }
  }
  if (opts.png) {
    writeRgbaPng(opts.png, 640, 480, fb);
  }
  console.log(
    `  [${colors.size >= 4 ? "PASS" : "WARN"}] ${path.basename(romPath)} ("${telem.gen_title}") | ` +
    `frames=${telem.gen_frames} colors=${colors.size} | Z80=${(telem.gen_z80_cyc / 1e6).toFixed(2)}M (${telem.gen_z80_run ? "RUN" : "HOLD"}) | ` +
    `YM=${telem.gen_ym} PSG=${telem.gen_psg} audioPeak=${audioPeak.toFixed(3)} (${audioSamples} smp)`
  );
  return { telem, colors: colors.size, audioPeak };
}

const args = process.argv.slice(2);
if (args.length === 0) {
  console.log("Usage: node tools/test_genesis_rom.mjs <rom_path> [--frames 240] [--png out.png] | --dir <folder>");
  process.exit(1);
}

const Mod = await JES68KModule();
assert.equal(Mod._jes68k_wasm_init(), 1);

if (args[0] === "--dir") {
  const dir = args[1] || "roms/local";
  if (!fs.existsSync(dir)) {
    console.log(`Directory not found: ${dir} (drop commercial .md/.bin/.gen/.smd ROMs here for local-only testing)`);
    process.exit(0);
  }
  const files = fs.readdirSync(dir).filter((f) => /\.(md|bin|gen|smd|gz)$/i.test(f)).sort();
  if (files.length === 0) {
    console.log(`No Genesis ROMs in ${dir}`);
    process.exit(0);
  }
  const outDir = args.includes("--png-dir") ? args[args.indexOf("--png-dir") + 1] : null;
  if (outDir) fs.mkdirSync(outDir, { recursive: true });
  for (const f of files) {
    const p = path.join(dir, f);
    const png = outDir ? path.join(outDir, f.replace(/(\.(md|bin|gen|smd|gz))+$/i, "") + ".png") : null;
    await testOneRom(Mod, p, { frames: 240, startAt: 110, png });
  }
} else {
  const romPath = args[0];
  const frames = args.includes("--frames") ? parseInt(args[args.indexOf("--frames") + 1], 10) : 240;
  const startAt = args.includes("--start-at") ? parseInt(args[args.indexOf("--start-at") + 1], 10) : 110;
  const png = args.includes("--png") ? args[args.indexOf("--png") + 1] : null;
  await testOneRom(Mod, romPath, { frames, startAt, png });
}
