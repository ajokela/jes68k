#!/usr/bin/env python3
"""
JES-16 (jes68k) microSD Card Layout Packager & NetBSD/virt68k Bootinfo Generator.

Creates the canonical microSD filesystem layout expected by RP2350B (`jes16_boot.c`)
and NetBSD/virt68k (`ld(4)` / `vioif(4)`), without bundling any copyrighted ROMs:
  /jes16/jes16.cfg            - Default boot mode, MAC address, kernel cmdline
  /jes16/bitstreams/          - Drop-in ECP5 .bit files (virt68k, mac_se30, genesis, ti68k)
  /netbsd/bootinfo.bin        - Exact Big-Endian NetBSD/virt68k bootinfo TLV blob (64 MB M68030)
  /netbsd/bringup_68030.bin   - Standalone MC68030 Day-1 Goldfish TTY bring-up ROM
  /mac/README_ROMS.txt        - Clean instructions for user-supplied Mac II/SE/30 ROMs & disk images
  /genesis/README_ROMS.txt    - Clean instructions for JES-DG64 cart dumps & SRAM saves
  /ti68k/README_ROMS.txt      - Clean instructions for user-supplied TI-89 / TI-92+ AMS images

Usage:
  python3 tools/jes16_sd_builder.py --selftest
  python3 tools/jes16_sd_builder.py --out /Volumes/JES16_SD [--cmdline "root=ld0a console=tty0"]
"""

import argparse
import os
import struct
import tempfile


BI_LAST              = 0x0000
BI_MACHTYPE          = 0x0001
BI_CPUTYPE           = 0x0002
BI_FPUTYPE           = 0x0003
BI_MMUTYPE           = 0x0004
BI_MEMCHUNK          = 0x0005
BI_COMMAND_LINE      = 0x0007
BI_VIRT_QEMU_VERSION = 0x8000
BI_VIRT_GF_PIC_BASE  = 0x8001
BI_VIRT_GF_RTC_BASE  = 0x8002
BI_VIRT_GF_TTY_BASE  = 0x8003
BI_VIRT_VIRTIO_BASE  = 0x8004
BI_VIRT_CTRL_BASE    = 0x8005

MACH_VIRT = 14
CPU_68030 = 0x0002
MMU_68030 = 0x0002


def _rec_u32(tag: int, val: int) -> bytes:
    return struct.pack(">HHI", tag, 8, val)


def _rec_u32x2(tag: int, a: int, b: int) -> bytes:
    return struct.pack(">HHII", tag, 12, a, b)


def _rec_str(tag: int, text: str) -> bytes:
    raw = text.encode("ascii") + b"\x00"
    size = (4 + len(raw) + 3) & ~3
    return struct.pack(">HH", tag, size) + raw + b"\x00" * (size - 4 - len(raw))


def build_virt68k_bootinfo(
    sdram_size: int = 64 * 1024 * 1024,
    fpu_type: int = 0,
    cmdline: str = "root=ld0a console=tty0",
) -> bytes:
    parts = [
        _rec_u32(BI_MACHTYPE, MACH_VIRT),
        _rec_u32(BI_CPUTYPE, CPU_68030),
        _rec_u32(BI_FPUTYPE, fpu_type),
        _rec_u32(BI_MMUTYPE, MMU_68030),
        _rec_u32x2(BI_MEMCHUNK, 0x00000000, sdram_size),
        _rec_str(BI_COMMAND_LINE, cmdline),
        _rec_u32(BI_VIRT_QEMU_VERSION, 0x09000000),
        _rec_u32x2(BI_VIRT_GF_PIC_BASE, 0xFF000000, 1),    # CPU IPL base = 1
        _rec_u32x2(BI_VIRT_GF_RTC_BASE, 0xFF006000, 168),  # PIC #6 (IPL 6), IRQ 1 -> 8 + 5*32 + 0 = 168
        _rec_u32x2(BI_VIRT_GF_TTY_BASE, 0xFF008000, 39),   # PIC #1 (IPL 1), IRQ 32 -> 8 + 0*32 + 31 = 39
        _rec_u32x2(BI_VIRT_VIRTIO_BASE, 0xFF010000, 40),   # PIC #2 (IPL 2), IRQ 1.. -> 8 + 1*32 + 0 = 40
        _rec_u32x2(BI_VIRT_CTRL_BASE, 0xFF009000, 8),      # PIC #1 (IPL 1), IRQ 1 -> 8 + 0*32 + 0 = 8
        struct.pack(">HH", BI_LAST, 0),
    ]
    return b"".join(parts)


def parse_virt68k_bootinfo(blob: bytes) -> dict:
    pos = 0
    out = {}
    while pos + 4 <= len(blob):
        tag, sz = struct.unpack(">HH", blob[pos : pos + 4])
        if tag == BI_LAST:
            out["terminated"] = True
            break
        if sz < 4 or (sz & 3) != 0 or pos + sz > len(blob):
            raise ValueError(f"Malformed bootinfo record at offset {pos}: tag=0x{tag:04x}, sz={sz}")
        out[tag] = blob[pos + 4 : pos + sz]
        pos += sz
    return out


def build_68030_bringup_rom() -> bytes:
    rom = bytearray(128)
    struct.pack_into(">II", rom, 0x00, 0x03FFFFF0, 0x00000040)
    code_words = [
        0x41FA, 0x001E,
        0x227C, 0xFF00, 0x8000,
        0x7000, 0x1018, 0x6706, 0x2280, 0x60F8,
        0x4E71, 0x4E72, 0x2700, 0x60FA,
    ]
    for i, w in enumerate(code_words):
        struct.pack_into(">H", rom, 0x40 + i * 2, w)
    banner = b"JES-16 M68030 OK\r\n\x00"
    rom[0x60 : 0x60 + len(banner)] = banner
    return bytes(rom)


def create_sd_tree(out_dir: str, cmdline: str = "root=ld0a console=tty0", mac: str = "02:4A:45:53:16:01"):
    subdirs = [
        "JES16/BIT",
        "NETBSD",
        "MAC",
        "GENESIS/SAVES",
        "TI68K",
    ]
    for sd in subdirs:
        os.makedirs(os.path.join(out_dir, sd), exist_ok=True)

    with open(os.path.join(out_dir, "JES16", "JES16.CFG"), "w") as f:
        f.write(
            "# JES-16 (jes68k) Boot Configuration (8.3 FAT32 paths for RP2350B)\n"
            "default_mode=virt68k\n"
            f"eth_mac={mac}\n"
            f"netbsd_cmdline={cmdline}\n"
            "bitstream_virt68k=/JES16/BIT/VIRT68K.BIT\n"
            "bitstream_mac=/JES16/BIT/MAC68K.BIT\n"
            "bitstream_genesis=/JES16/BIT/GENESIS.BIT\n"
            "bitstream_ti68k=/JES16/BIT/TI68K.BIT\n"
        )

    with open(os.path.join(out_dir, "JES16", "MENU.CFG"), "w") as f:
        f.write(
            "# JES-16 (jes68k) MicroSD On-Screen Boot Menu Configuration\n"
            "# Read automatically by RP2350B (jes16_menu.c) on power-up & SW_RST!\n"
            "default=0\n"
            "timeout=5\n"
            "\n"
            "[NetBSD/virt68k 11.1 (MC68030 + FPU)]\n"
            "mode=virt68k\n"
            "bitstream=/JES16/BIT/VIRT68K.BIT\n"
            "kernel=/NETBSD/BRINGUP.BIN\n"
            "bootinfo=/NETBSD/BOOTINFO.BIN\n"
            "load_addr=0x00000000\n"
            "overlay=false\n"
            "unmap_bootrom=true\n"
            f"args={cmdline}\n"
            "\n"
            "[Classic Mac II / System 7 (MC68030)]\n"
            "mode=mac\n"
            "bitstream=/JES16/BIT/MAC68K.BIT\n"
            "rom=/MAC/MACROM.BIN\n"
            "load_addr=0x00400000\n"
            "overlay=false\n"
            "unmap_bootrom=false\n"
            "\n"
            "[Sega Genesis / Mega Drive Mode]\n"
            "mode=genesis\n"
            "bitstream=/JES16/BIT/GENESIS.BIT\n"
            "overlay=false\n"
            "\n"
            "[TI-89 / TI-92 Plus CAS Mode]\n"
            "mode=ti68k\n"
            "bitstream=/JES16/BIT/TI68K.BIT\n"
            "overlay=false\n"
            "\n"
            "[JES-16 Stage-1 Interactive Monitor]\n"
            "mode=virt68k\n"
            "overlay=true\n"
            "unmap_bootrom=false\n"
        )

    with open(os.path.join(out_dir, "NETBSD", "BOOTINFO.BIN"), "wb") as f:
        f.write(build_virt68k_bootinfo(cmdline=cmdline))

    with open(os.path.join(out_dir, "NETBSD", "BRINGUP.BIN"), "wb") as f:
        f.write(build_68030_bringup_rom())

    readmes = {
        "MAC/README.TXT": "Place your legally dumped Macintosh IIci / SE/30 ROM (MACROM.BIN) and SCSI disk image (MACHD0.IMG) here.\n",
        "GENESIS/README.TXT": "Use JES-DG64 + tools/jes16_cart_tool.py to dump your physical Genesis cartridges and back up SRAM saves into GENESIS/SAVES/.\n",
        "TI68K/README.TXT": "Place your legally dumped TI-89 / TI-92 Plus / Voyage 200 ROM/AMS image and .89z/.92p/.9xz programs here.\n",
    }
    for rel, txt in readmes.items():
        with open(os.path.join(out_dir, rel), "w") as f:
            f.write(txt)


def build_fat32_test_image(files: dict, total_sectors: int = 4096) -> bytes:
    """
    Build a real MBR + FAT32 disk image (512 B/sector, 4 sectors/cluster = 2 KB clusters)
    containing /JES16/BIT/<FILE> entries for testing and deploying onto microSD cards.
    `files` maps 8.3 uppercase filenames (e.g. 'VIRT68K.BIT') -> bytes payload.
    """
    part_lba = 32
    rsv_sec = 32
    nfats = 2
    fat_sec = 32
    spc = 4  # 2048 B per cluster
    fat0_lba = part_lba + rsv_sec
    fat1_lba = fat0_lba + fat_sec
    data_lba = fat0_lba + nfats * fat_sec

    img = bytearray(total_sectors * 512)

    # 1. MBR @ LBA 0 (Partition 0 = FAT32 LBA 0x0C)
    struct.pack_into("<BBBBBBBBII", img, 446, 0x00, 0, 0, 0, 0x0C, 0, 0, 0, part_lba, total_sectors - part_lba)
    img[510] = 0x55
    img[511] = 0xAA

    # 2. FAT32 VBR @ part_lba
    vbr = part_lba * 512
    img[vbr : vbr + 3] = b"\xEB\x58\x90"
    img[vbr + 3 : vbr + 11] = b"JES16FAT"
    struct.pack_into("<HBHBHHBHHHII", img, vbr + 11, 512, spc, rsv_sec, nfats, 0, 0, 0xF8, 0, 63, 255, part_lba, total_sectors - part_lba)
    struct.pack_into("<IHHIHH", img, vbr + 36, fat_sec, 0, 0, 2, 1, 6)  # root_cluster = 2
    img[vbr + 82 : vbr + 90] = b"FAT32   "
    img[vbr + 510] = 0x55
    img[vbr + 511] = 0xAA

    def set_fat(cl: int, val: int):
        for fbase in (fat0_lba, fat1_lba):
            struct.pack_into("<I", img, fbase * 512 + cl * 4, val)

    def cl_off(cl: int) -> int:
        return (data_lba + (cl - 2) * spc) * 512

    def fmt83(name: str) -> bytes:
        base, _, ext = name.upper().partition(".")
        return (base[:8].ljust(8) + ext[:3].ljust(3)).encode("ascii")

    def write_dirent(dir_cl: int, idx: int, name: str, attr: int, first_cl: int, size: int):
        off = cl_off(dir_cl) + idx * 32
        img[off : off + 11] = fmt83(name)
        img[off + 11] = attr
        struct.pack_into("<H", img, off + 20, (first_cl >> 16) & 0xFFFF)
        struct.pack_into("<H", img, off + 26, first_cl & 0xFFFF)
        struct.pack_into("<I", img, off + 28, size)

    # FAT reserved entries + directories: cl 2 = /, cl 3 = /JES16, cl 4 = /JES16/BIT
    set_fat(0, 0x0FFFFFF8)
    set_fat(1, 0x0FFFFFFF)
    set_fat(2, 0x0FFFFFFF)
    set_fat(3, 0x0FFFFFFF)
    set_fat(4, 0x0FFFFFFF)

    write_dirent(2, 0, "JES16", 0x10, 3, 0)
    write_dirent(3, 0, "BIT",   0x10, 4, 0)

    next_cl = 5
    for idx, (fname, data) in enumerate(files.items()):
        cl_bytes = spc * 512
        n_cl = max(1, (len(data) + cl_bytes - 1) // cl_bytes)
        first_cl = next_cl
        for c in range(n_cl):
            cur = first_cl + c
            set_fat(cur, (cur + 1) if (c + 1 < n_cl) else 0x0FFFFFFF)
            chunk = data[c * cl_bytes : (c + 1) * cl_bytes]
            img[cl_off(cur) : cl_off(cur) + len(chunk)] = chunk
        write_dirent(4, idx, fname, 0x20, first_cl, len(data))
        next_cl += n_cl

    return bytes(img)


def run_selftest():
    bi = build_virt68k_bootinfo()
    parsed = parse_virt68k_bootinfo(bi)
    assert parsed.get("terminated") is True
    assert struct.unpack(">I", parsed[BI_MACHTYPE])[0] == MACH_VIRT
    assert struct.unpack(">I", parsed[BI_CPUTYPE])[0] == CPU_68030
    assert struct.unpack(">II", parsed[BI_MEMCHUNK]) == (0, 64 * 1024 * 1024)
    assert struct.unpack(">II", parsed[BI_VIRT_GF_PIC_BASE]) == (0xFF000000, 1)
    assert struct.unpack(">II", parsed[BI_VIRT_GF_RTC_BASE]) == (0xFF006000, 168)
    assert struct.unpack(">II", parsed[BI_VIRT_GF_TTY_BASE]) == (0xFF008000, 39)
    assert struct.unpack(">II", parsed[BI_VIRT_VIRTIO_BASE]) == (0xFF010000, 40)
    assert struct.unpack(">II", parsed[BI_VIRT_CTRL_BASE]) == (0xFF009000, 8)
    assert parsed[BI_COMMAND_LINE].rstrip(b"\x00") == b"root=ld0a console=tty0"

    rom = build_68030_bringup_rom()
    assert len(rom) == 128
    assert struct.unpack_from(">II", rom, 0) == (0x03FFFFF0, 0x00000040)

    with tempfile.TemporaryDirectory() as td:
        create_sd_tree(td)
        assert os.path.exists(os.path.join(td, "JES16", "JES16.CFG"))
        assert os.path.exists(os.path.join(td, "JES16", "MENU.CFG"))
        assert os.path.exists(os.path.join(td, "NETBSD", "BOOTINFO.BIN"))
        assert os.path.exists(os.path.join(td, "NETBSD", "BRINGUP.BIN"))

    fat_img = build_fat32_test_image({"VIRT68K.BIT": b"\xFF\x00\xBD\xB3" + bytes(range(256)) * 40})
    assert len(fat_img) == 4096 * 512 and fat_img[510:512] == b"\x55\xAA"
    print("  [PASS] jes16_sd_builder.py NetBSD/virt68k bootinfo, MC68030 ROM, FAT32 image & SD layout self-tests passed!")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--out", default="", help="Output directory / mounted microSD card path")
    ap.add_argument("--cmdline", default="root=ld0a console=tty0")
    args = ap.parse_args()
    if args.selftest:
        run_selftest()
    elif args.out:
        create_sd_tree(args.out, cmdline=args.cmdline)
        print(f"Created JES-16 microSD layout in: {args.out}")
    else:
        ap.print_help()


if __name__ == "__main__":
    main()
