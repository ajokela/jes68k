#!/usr/bin/env python3
"""
JES-16 (jes68k) — Open-Source / Freeware Sega Genesis Homebrew Fetcher
Downloads verified free/open-source Mega Drive / Sega Genesis homebrew ROMs
into `emulator/web/os/genesis/` (gzipped for fast web delivery) so visitors
on jes68k.jes.quest can play real 16-bit Genesis games legally in one click!

For private commercial ROM testing (NEVER committed to Git or uploaded to S3),
place your own .md / .bin / .gen / .smd cartridges inside `roms/local/`
(strictly gitignored) and run:
    node tools/test_genesis_rom.mjs --dir roms/local
"""
from __future__ import annotations

import gzip
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT_DIR = ROOT / "emulator" / "web" / "os" / "genesis"

# Verified free / open-source Sega Genesis / Mega Drive homebrew releases
HOMEBREW_ROMS = [
    (
        "miniplanets.gen.gz",
        "Miniplanets (Sik, zlib open-source)",
        "https://raw.githubusercontent.com/retrobrews/md-games/master/miniplanets.bin",
    ),
    (
        "oldtowers.gen.gz",
        "Old Towers (RetroSouls, freeware)",
        "https://raw.githubusercontent.com/retrobrews/md-games/master/oldtowers.bin",
    ),
    (
        "cavestory.gen.gz",
        "Cave Story MD v0.8.8 (andwn / Studio Pixel freeware port)",
        "https://github.com/andwn/cave-story-md/releases/download/v0.8.8/doukutsu-en.gen",
    ),
    (
        "mega-cheril-perils.gen.gz",
        "Mega Cheril Perils (Mojon Twins, open-source)",
        "https://raw.githubusercontent.com/retrobrews/md-games/master/mega-cheril-perils.bin",
    ),
]


def main() -> int:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    for fname, title, url in HOMEBREW_ROMS:
        dst = OUT_DIR / fname
        print(f"Fetching {title} -> {dst.relative_to(ROOT)} ...", flush=True)
        req = urllib.request.Request(url, headers={"User-Agent": "jes68k-homebrew-fetcher/1.0"})
        with urllib.request.urlopen(req, timeout=30) as resp:
            raw = resp.read()
        gz = gzip.compress(raw, compresslevel=9)
        dst.write_bytes(gz)
        print(f"  OK: {len(raw) // 1024} KB raw -> {len(gz) // 1024} KB gzip", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
