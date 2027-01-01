#!/usr/bin/env python3
"""
Fetch & stage open-source APL-licensed AROS m68k Kickstart ROM + Boot Floppy (.adf)
for JES-68K Commodore Amiga 3000 (MC68030 + MC68882 + ECS) emulation.

Outputs (gzipped into emulator/web/os/):
  - amiga_aros_rom.bin.gz   (512 KB main Kickstart ROM @ 0x00F80000)
  - amiga_aros_ext.bin.gz   (512 KB extended ROM @ 0x00E00000)
  - amiga_aros_boot.adf.gz  (880 KB bootable AmigaDOS OFS floppy -> DF0:)
"""
from __future__ import annotations

import gzip
import io
import re
import shutil
import struct
import subprocess
import tempfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OS_DIR = ROOT / "emulator" / "web" / "os"

ROM_URL = "https://raw.githubusercontent.com/Midwan/amiberry/master/roms/aros-amiga-m68k-rom.bin"
EXT_URL = "https://raw.githubusercontent.com/Midwan/amiberry/master/roms/aros-amiga-m68k-ext.bin"
SF_RSS_URL = "https://sourceforge.net/projects/aros/rss?path=/nightly2"

STARTUP_SEQ = (
    b"MakeDir RAM:ENV\n"
    b"MakeDir RAM:T\n"
    b"MakeDir RAM:Clipboards\n"
    b"Assign ENV: RAM:ENV\n"
    b"Assign T: RAM:T\n"
    b"Assign CLIPS: RAM:Clipboards\n"
    b'Echo "JES-68K Commodore Amiga 3000 (MC68030 + MC68882 + ECS)"\n'
    b"C:Version\n"
    b"C:Avail\n"
    b'Echo "Type Dir C: for AmigaDOS commands (Avail, List, Date, Type, Eval...)"\n'
)


def fetch_bytes(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "jes68k-fetch-amiga/1.0"})
    with urllib.request.urlopen(req, timeout=30) as resp:
        return resp.read()


def write_gz(path: Path, data: bytes) -> None:
    buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", compresslevel=9, fileobj=buf, mtime=0) as gz:
        gz.write(data)
    path.write_bytes(buf.getvalue())


def patch_startup_sequence(adf: bytearray) -> None:
    """Update S/Startup-Sequence on an AmigaDOS OFS floppy so it boots directly to CLI without CD requester."""
    def get_blk(n: int) -> bytes:
        return bytes(adf[n * 512 : (n + 1) * 512])

    def set_blk(n: int, blk: bytearray) -> None:
        blk[20:24] = b"\x00\x00\x00\x00"
        chk = (-sum(struct.unpack(">128I", blk))) & 0xFFFFFFFF
        blk[20:24] = struct.pack(">I", chk)
        adf[n * 512 : (n + 1) * 512] = blk

    def name_of(b: bytes) -> str:
        return b[433 : 433 + b[432]].decode("latin1", "replace")

    def find_file(bnum: int, parts: list[str]) -> int | None:
        b = get_blk(bnum)
        for i in range(72):
            ptr = struct.unpack(">I", b[24 + i * 4 : 28 + i * 4])[0]
            while ptr:
                eb = get_blk(ptr)
                if name_of(eb) == parts[0]:
                    return ptr if len(parts) == 1 else find_file(ptr, parts[1:])
                ptr = struct.unpack(">I", eb[496:500])[0]
        return None

    hdr_n = find_file(880, ["S", "Startup-Sequence"])
    if hdr_n is None:
        raise RuntimeError("S/Startup-Sequence not found in AROS boot floppy")
    hdr = bytearray(get_blk(hdr_n))
    first_data = struct.unpack(">I", hdr[16:20])[0]
    hdr[324:328] = struct.pack(">I", len(STARTUP_SEQ))
    hdr[8:12] = struct.pack(">I", 1)
    for i in range(71):
        hdr[24 + i * 4 : 28 + i * 4] = b"\x00\x00\x00\x00"
    hdr[308:312] = struct.pack(">I", first_data)
    set_blk(hdr_n, hdr)

    db = bytearray(get_blk(first_data))
    db[12:16] = struct.pack(">I", len(STARTUP_SEQ))
    db[16:20] = b"\x00\x00\x00\x00"
    db[24:512] = STARTUP_SEQ + b"\x00" * (488 - len(STARTUP_SEQ))
    set_blk(first_data, db)


def main() -> None:
    OS_DIR.mkdir(parents=True, exist_ok=True)
    print("Fetching AROS m68k Kickstart ROM + Ext ROM (APL open-source)...")
    rom = fetch_bytes(ROM_URL)
    ext = fetch_bytes(EXT_URL)
    assert len(rom) == 524288 and len(ext) == 524288
    write_gz(OS_DIR / "amiga_aros_rom.bin.gz", rom)
    write_gz(OS_DIR / "amiga_aros_ext.bin.gz", ext)

    print("Discovering latest official AROS m68k boot floppy on SourceForge...")
    rss = fetch_bytes(SF_RSS_URL).decode("utf-8", "ignore")
    dates = sorted(set(re.findall(r"/nightly2/(\d{8})/", rss)), reverse=True)
    lha_url = None
    for d in dates[:5]:
        drss = fetch_bytes(f"https://sourceforge.net/projects/aros/rss?path=/nightly2/{d}/Binaries").decode("utf-8", "ignore")
        m = re.search(r"https://sourceforge\.net/projects/aros/files/nightly2/\d{8}/Binaries/AROS-\d{8}-amiga-m68k-boot-floppy\.lha/download", drss)
        if m:
            lha_url = m.group(0)
            break
    if not lha_url:
        raise RuntimeError("Could not locate AROS amiga-m68k-boot-floppy.lha in SourceForge nightlies")

    print(f"Downloading {lha_url} ...")
    lha_bytes = fetch_bytes(lha_url)
    with tempfile.TemporaryDirectory() as td:
        lha_path = Path(td) / "aros-floppy.lha"
        lha_path.write_bytes(lha_bytes)
        tar_bin = shutil.which("bsdtar") or shutil.which("tar")
        subprocess.run([tar_bin, "-xf", str(lha_path), "-C", td], check=True)
        adfs = list(Path(td).rglob("bootdisk-amiga-m68k.adf"))
        if not adfs:
            raise RuntimeError("bootdisk-amiga-m68k.adf missing from AROS archive")
        adf = bytearray(adfs[0].read_bytes())
        patch_startup_sequence(adf)
        write_gz(OS_DIR / "amiga_aros_boot.adf.gz", bytes(adf))

    for name in ("amiga_aros_rom.bin.gz", "amiga_aros_ext.bin.gz", "amiga_aros_boot.adf.gz"):
        p = OS_DIR / name
        print(f"  staged {p.relative_to(ROOT)} ({p.stat().st_size // 1024} KB)")


if __name__ == "__main__":
    main()
