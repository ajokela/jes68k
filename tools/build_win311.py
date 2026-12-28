#!/usr/bin/env python3
"""Builds Win311-030 (the clean-room Windows 3.11 for the 68030) for the browser emulator.

    python3 tools/build_win311.py [PROJECT]      default: ../m68k-win311, or $WIN311

Writes emulator/web/os/win311.elf.gz and emulator/web/os/win311-disk.img.gz.

It builds in a temporary copy that holds only the files git knows or would accept, so programs of other makers in the
project's ignored folder local_win16/ never get onto the disk image that the page hands out.
Needs m68k-elf-gcc and nasm (brew install m68k-elf-gcc nasm).
"""
import gzip
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "emulator/web/os"


def fat16_files(img):
    """Every file name in the FAT16 image, with folders."""
    b = img.read_bytes()
    p = int.from_bytes(b[454:458], "little") * 512 if b[510:512] == b"\x55\xaa" and b[450] in (4, 6, 14) else 0
    le = lambda o, n: int.from_bytes(b[p + o:p + o + n], "little")
    bps, spc, res, fats, roots, spf = le(11, 2), b[p + 13], le(14, 2), b[p + 16], le(17, 2), le(22, 2)
    fat, root = p + res * bps, p + (res + fats * spf) * bps
    data = root + roots * 32
    names = []

    def walk(blocks, path):
        for start, size in blocks:
            for o in range(start, start + size, 32):
                e = b[o:o + 32]
                if e[0] == 0:
                    return
                if e[0] in (0xE5, 0x2E) or e[11] & 8:
                    continue
                name = e[:8].decode("latin1").strip() + ("." + e[8:11].decode("latin1").strip()).rstrip(".")
                if e[11] & 16:
                    c, chain = int.from_bytes(e[26:28], "little"), []
                    while 2 <= c < 0xFFF0:
                        chain.append((data + (c - 2) * spc * bps, spc * bps))
                        c = int.from_bytes(b[fat + 2 * c:fat + 2 * c + 2], "little")
                    walk(chain, path + name + "/")
                else:
                    names.append(path + name)

    walk([(root, roots * 32)], "")
    return names


def main():
    src = Path(sys.argv[1] if len(sys.argv) > 1 else os.environ.get("WIN311", ROOT.parent / "m68k-win311")).resolve()
    if not (src / "vmm").is_dir():
        sys.exit(f"No Win311-030 project in {src}")
    files = subprocess.run(["git", "-C", str(src), "ls-files", "-co", "--exclude-standard", "-z"],
                           check=True, capture_output=True, text=True).stdout.split("\0")
    with tempfile.TemporaryDirectory() as d:
        work = Path(d) / "win311"
        for f in filter(None, files):
            if (src / f).is_file():
                (work / f).parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src / f, work / f)
        assert not (work / "local_win16").exists(), "local_win16/ must stay out of the public files"
        r = subprocess.run(["make", "-C", str(work), f"-j{os.cpu_count()}", "all"], capture_output=True, text=True)
        if r.returncode:
            sys.exit(r.stdout[-2000:] + r.stderr[-4000:])
        elf = Path(d) / "win311.elf"
        subprocess.run(["m68k-elf-objcopy", "--strip-all", str(work / "build/win311-030.elf"), str(elf)], check=True)
        img = work / "disk/win311.img"
        for f in (elf, img):
            if re.search(rb"/(Users|home)/[a-z]", f.read_bytes()):
                sys.exit(f"{f.name} contains a path of this computer")
        names = fat16_files(img)
        OUT.mkdir(parents=True, exist_ok=True)
        for f, name in ((elf, "win311.elf.gz"), (img, "win311-disk.img.gz")):
            (OUT / name).write_bytes(gzip.compress(f.read_bytes(), 9, mtime=0))
            print(f"  {OUT / name}  {(OUT / name).stat().st_size // 1024} KB")
        print(f"  on the disk ({len(names)} files): {' '.join(sorted(names))}")


if __name__ == "__main__":
    main()
