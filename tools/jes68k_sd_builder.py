#!/usr/bin/env python3
"""
JES-68K microSD Card Layout Packager & NetBSD/virt68k Bootinfo Generator.

Creates the canonical microSD filesystem layout expected by RP2350B (`jes68k_boot.c`)
and NetBSD/virt68k (`ld(4)` / `vioif(4)`), without bundling any copyrighted ROMs:
  /jes68k/jes68k.cfg            - Default boot mode, MAC address, kernel cmdline
  /jes68k/bitstreams/          - Drop-in ECP5 .bit files (virt68k, mac_se30, genesis, ti68k)
  /netbsd/bootinfo.bin        - Exact Big-Endian NetBSD/virt68k bootinfo TLV blob (128 MB M68030)
  /netbsd/bringup_68030.bin   - Standalone MC68030 Day-1 Goldfish TTY bring-up ROM
  /mac/README_ROMS.txt        - Clean instructions for user-supplied Mac II/SE/30 ROMs & disk images
  /genesis/README_ROMS.txt    - Clean instructions for JES-DG64 cart dumps & SRAM saves
  /jes68k/tidemo.rom           - Our own demo program for the TI calculator design
  /ti68k/readme.txt           - Which files of your own TI-89 / TI-92 Plus / Voyage 200 go here

Usage:
  python3 tools/jes68k_sd_builder.py --selftest
  python3 tools/jes68k_sd_builder.py --out /Volumes/JES68K_SD [--cmdline "root=ld0a console=tty0"]
"""

import argparse
import gzip
import os
import re
import struct
import tempfile
import time


BI_LAST              = 0x0000
BI_MACHTYPE          = 0x0001
BI_CPUTYPE           = 0x0002
BI_FPUTYPE           = 0x0003
BI_MMUTYPE           = 0x0004
BI_MEMCHUNK          = 0x0005
BI_RAMDISK           = 0x0006
BI_COMMAND_LINE      = 0x0007
BI_RNG_SEED          = 0x0008
BI_VIRT_QEMU_VERSION = 0x8000
BI_VIRT_GF_PIC_BASE  = 0x8001
BI_VIRT_GF_RTC_BASE  = 0x8002
BI_VIRT_GF_TTY_BASE  = 0x8003
BI_VIRT_VIRTIO_BASE  = 0x8004
BI_VIRT_CTRL_BASE    = 0x8005

MACH_VIRT = 14
CPU_68030 = 0x0002
FPU_68882 = 0x0002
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
    sdram_size: int = 128 * 1024 * 1024,
    fpu_type: int = FPU_68882,
    cmdline: str = "root=ld0a console=tty0",
    ramdisk: tuple = (),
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
        _rec_u32x2(BI_RAMDISK, *ramdisk) if ramdisk else b"",
        struct.pack(">HHH34x", BI_RNG_SEED, 40, 32),       # empty: the RP2350B writes new random numbers into it at every start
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
    struct.pack_into(">II", rom, 0x00, 0x07FFFFF0, 0x00000040)
    code_words = [
        0x41FA, 0x001E,
        0x227C, 0xFF00, 0x8000,
        0x7000, 0x1018, 0x6706, 0x2280, 0x60F8,
        0x4E71, 0x4E72, 0x2700, 0x60FA,
    ]
    for i, w in enumerate(code_words):
        struct.pack_into(">H", rom, 0x40 + i * 2, w)
    banner = b"JES-68K M68030 OK\r\n\x00"
    rom[0x60 : 0x60 + len(banner)] = banner
    return bytes(rom)


def menu_cfg(systems: dict, bitstreams=("VIRT68K", "GENESIS", "TI68K")) -> str:
    """
    The boot menu that the RP2350B shows (jes68k_menu.c), with only what is on the card. systems: "netbsd", "linux",
    "win311", "openbsd" and "mac" with the address of their random seed (system_image()) or 0.
    """
    virt = "mode=virt68k\nbitstream=/JES68K/BIT/VIRT68K.BIT\n"
    flags = "overlay=false\nunmap_bootrom=true\n"
    entries = []
    if "netbsd" in systems:
        entries.append("[NetBSD 11 (login: root)]\n" + virt + "kernel=/NETBSD/NETBSD.BIN\ndisk=/NETBSD/ROOT.IMG\n"
                       f"seed_addr=0x{systems['netbsd']:08X}\n" + flags)
    if "linux" in systems:
        entries.append("[Linux 6.12]\n" + virt + "kernel=/LINUX/LINUX.BIN\ndisk=/LINUX/DISK.IMG\n"
                       f"seed_addr=0x{systems['linux']:08X}\n" + flags)
    if "win311" in systems:
        entries.append("[Win311-030 (Windows 3.11, 68030)]\n" + virt + "kernel=/WIN311/WIN311.BIN\nclock=local\n" + flags)
    if "openbsd" in systems and "MVME147" in bitstreams:
        entries.append("[OpenBSD 5.5 (login: root)]\nmode=mvme147\nbitstream=/JES68K/BIT/MVME147.BIT\nkernel=/OPENBSD/OPENBSD.BIN\n"
                       "bootinfo=/OPENBSD/MVMEROM.BIN\nbootinfo_addr=0x02000000\ndate_addr=0x020017F0\ndisk=/OPENBSD/ROOT.IMG\noverlay=false\n")
    if "mac" in systems and "MAC68K" in bitstreams:
        entries.append("[Macintosh IIci]\nmode=mac\nbitstream=/JES68K/BIT/MAC68K.BIT\nrom=/MAC/MACROM.BIN\ndisk=/MAC/MACHD0.IMG\noverlay=false\n")
    if "GENESIS" in bitstreams:
        entries.append("[Sega Genesis / Mega Drive Mode]\nmode=genesis\nbitstream=/JES68K/BIT/GENESIS.BIT\noverlay=false\n")
    if "TI68K" in bitstreams:
        entries.append("[TI calculator: our own demo]\nmode=ti68k\nbitstream=/JES68K/BIT/TI68K.BIT\nrom=/JES68K/TIDEMO.ROM\noverlay=false\n")
    entries.append("[First power-on test: one line of text]\n" + virt + "kernel=/NETBSD/BRINGUP.BIN\n" + flags)
    entries.append("[JES-68K Stage-1 Interactive Monitor]\nmode=virt68k\noverlay=true\nunmap_bootrom=false\n")
    return ("# JES-68K boot menu, read by the RP2350B (jes68k_menu.c). disk= is the file that the system sees as its disk: it has\n"
            "# to be in one piece on the card. Without it the system sees the whole card. clock=local: it keeps local time, not UTC.\n"
            "default=0\ntimeout=5\n\n" + "\n".join(entries))


def ti_demo() -> bytes:
    """Our program for the TI calculator design, as tools/build_ti68k_rom.py has built it."""
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "emulator", "include", "jes68k_ti68k_rom.h")) as f:
        body = f.read().split("{", 1)[1]
    return bytes(int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{2})u?\b", body))


def create_sd_tree(out_dir: str, cmdline: str = "root=ld0a console=tty0", mac: str = "02:4A:45:53:68:01"):
    subdirs = [
        "JES68K/BIT",
        "NETBSD",
        "MAC",
        "GENESIS/SAVES",
        "TI68K/SAVES",
    ]
    for sd in subdirs:
        os.makedirs(os.path.join(out_dir, sd), exist_ok=True)

    with open(os.path.join(out_dir, "JES68K", "JES68K.CFG"), "w") as f:
        f.write(
            "# JES-68K Boot Configuration (8.3 FAT32 paths for RP2350B)\n"
            "default_mode=virt68k\n"
            f"eth_mac={mac}\n"
            f"netbsd_cmdline={cmdline}\n"
            "bitstream_virt68k=/JES68K/BIT/VIRT68K.BIT\n"
            "bitstream_mac=/JES68K/BIT/MAC68K.BIT\n"
            "bitstream_genesis=/JES68K/BIT/GENESIS.BIT\n"
            "bitstream_ti68k=/JES68K/BIT/TI68K.BIT\n"
        )

    with open(os.path.join(out_dir, "JES68K", "MENU.CFG"), "w") as f:
        f.write(menu_cfg({}))

    with open(os.path.join(out_dir, "NETBSD", "BRINGUP.BIN"), "wb") as f:
        f.write(build_68030_bringup_rom())

    with open(os.path.join(out_dir, "JES68K", "TIDEMO.ROM"), "wb") as f:
        f.write(ti_demo())

    readmes = {
        "MAC/README.TXT": (
            "For a Macintosh IIci put two files of your own here:\n"
            "MACROM.BIN  the ROM of a Macintosh IIci, 512 KB (524288 bytes)\n"
            "MACHD0.IMG  its hard disk with System 7, in one piece, as this command on your computer writes it:\n"
            "            python3 tools/jes68k_sd_builder.py --mac-disk YOURS.DSK MACHD0.IMG\n"
            "The boot menu lists the ROM. Choose Special > Shut Down on the Mac before you go back to the menu: only then is\n"
            "everything on its disk. Its settings (volume, colors, startup disk) are kept in SETTINGS.PRM.\n"
        ),
        "GENESIS/README.TXT": "Use JES-DG64 + tools/jes68k_cart_tool.py to dump your physical Genesis cartridges and back up SRAM saves into GENESIS/SAVES/.\n",
        "TI68K/README.TXT": (
            "Put the software of your own TI-89, TI-89 Titanium, TI-92 Plus or Voyage 200 here: a ROM dump (.ROM, .BIN)\n"
            "or one of TI's upgrade files (.89U, .9XU, .V2U, .TIB). The boot menu lists them.\n"
            "What you archive on the calculator is kept in TI68K/SAVES. Its RAM is cleared when you go back to the menu.\n"
            "Single programs (.89Z, .9XZ) cannot be loaded from the card yet.\n"
        ),
    }
    for rel, txt in readmes.items():
        with open(os.path.join(out_dir, rel), "w") as f:
            f.write(txt)


def build_fat32_test_image(files: dict, total_sectors: int = 4096) -> bytes:
    """
    Build a real MBR + FAT32 disk image (512 B/sector, 4 sectors/cluster = 2 KB clusters)
    containing /JES68K/BIT/<FILE> entries for testing and deploying onto microSD cards.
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
    img[vbr + 3 : vbr + 11] = b"JES68K  "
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

    # FAT reserved entries + directories: cl 2 = /, cl 3 = /JES68K, cl 4 = /JES68K/BIT
    set_fat(0, 0x0FFFFFF8)
    set_fat(1, 0x0FFFFFFF)
    set_fat(2, 0x0FFFFFFF)
    set_fat(3, 0x0FFFFFFF)
    set_fat(4, 0x0FFFFFFF)

    write_dirent(2, 0, "JES68K", 0x10, 3, 0)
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


def load_elf(elf: bytes) -> tuple:
    """The memory image of an ELF kernel from address 0 with the MC68030's first two longs, and where its .bss ends."""
    if elf[:4] != b"\x7fELF" or struct.unpack_from(">H", elf, 18)[0] != 4:
        raise ValueError("not an MC68030 ELF file")
    entry, phoff = struct.unpack_from(">II", elf, 24)
    phentsize, phnum = struct.unpack_from(">HH", elf, 42)
    img, end = bytearray(8), 8
    for i in range(phnum):
        kind, off, _, paddr, filesz, memsz = struct.unpack_from(">IIIIII", elf, phoff + i * phentsize)
        if kind == 1 and memsz:
            if paddr < 8 and off:                          # the ELF header itself may be there: nobody needs it any more
                raise ValueError("the kernel covers the reset vectors")
            img.extend(bytes(max(0, paddr + filesz - len(img))))
            img[paddr:paddr + filesz] = elf[off:off + filesz]
            end = max(end, paddr + memsz)
    struct.pack_into(">II", img, 0, 0x07FFFFF0, entry)
    return img, end


def flat_kernel(elf: bytes) -> bytes:
    """An ELF kernel as the RP2350B loads it, without its .bss."""
    img, _ = load_elf(elf)
    return bytes(img) + bytes(-len(img) % 4)


def system_image(elf: bytes, cmdline: str, ramdisk: bytes = b"") -> tuple:
    """
    NetBSD or Linux in one file: the kernel, zeros for its .bss, the bootinfo right behind it, where both look for it, and a
    RAM disk far enough from the page tables that Linux puts there first. Also returns the address for the random seed.
    """
    img, end = load_elf(elf)
    img.extend(bytes(end + (end & 1) - len(img)))
    at = (len(img) + 1024 + 0x40000 + 0x1FFF) & ~0x1FFF
    info = build_virt68k_bootinfo(cmdline=cmdline, ramdisk=(at, len(ramdisk)) if ramdisk else ())
    seed = len(img) + info.rindex(struct.pack(">HHH", BI_RNG_SEED, 40, 32)) + 8
    img += info
    if ramdisk:
        img.extend(bytes(at - len(img)))
        img += ramdisk
    if seed % 4:
        raise ValueError("the RP2350B writes whole longs")
    return bytes(img) + bytes(-len(img) % 4), seed


def openbsd_files(elf: bytes, howto: int = 0, date: time.struct_time = None) -> tuple:
    """
    OpenBSD/mvme68k: its kernel with zeros for its .bss, and the MVME147's ROM and NVRAM (boot/mvme147_rom) with the kernel's
    start address, boothowto (2 = single user) and a date for its clock: the boot menu writes that of the clock chip over it
    (date_addr), so it only counts while nobody has set that one.
    """
    img, end = load_elf(elf)
    img.extend(bytes(end + -end % 4 - len(img)))
    header = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "boot", "mvme147_rom", "jes68k_mvme147_rom.h")
    with open(header, encoding="ascii") as f:
        rom = bytearray(int(b, 16) for b in re.findall(r"0x([0-9A-F]{2})u", f.read()))
    struct.pack_into(">II", rom, 0x100, struct.unpack_from(">I", img, 4)[0], howto)
    d = date or time.gmtime()
    bcd = lambda v: v // 10 << 4 | v % 10
    rom[0x17F0:0x17F7] = bytes((bcd(d.tm_sec), bcd(d.tm_min), bcd(d.tm_hour), (d.tm_wday + 1) % 7 + 1, bcd(d.tm_mday), bcd(d.tm_mon), bcd(d.tm_year % 100)))
    return bytes(img), bytes(rom)


def mac_driver() -> bytes:
    """Our disk driver (boot/mac_scsi_driver), which the Mac's ROM loads from the disk itself."""
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "emulator", "include", "jes68k_mac_scsi_drv.h"), encoding="ascii") as f:
        return bytes(int(b, 16) for b in re.findall(r"0x([0-9A-F]{2})u", f.read()))


def mac_disk(image: bytes) -> bytes:
    """
    A Mac's hard disk as its ROM can start from it. Most disk images are only an HFS volume: they get a partition map and our
    driver in front, 64 sectors, the same as in our emulator (scsi_synth_apm_sector). A whole disk stays as it is.
    """
    image += bytes(-len(image) % 512)
    if image[:2] == b"ER":
        return image
    if image[1024:1026] != b"BD":
        raise ValueError("neither a Mac hard disk nor an HFS volume (an image with a header of its own has to be converted to a raw one first)")
    sectors, driver = len(image) // 512, mac_driver()
    blocks, check = -(-len(driver) // 512), 0
    for b in driver:
        check = (check + b) & 0xFFFF
        check = (check << 1 | check >> 15) & 0xFFFF
    front = bytearray(64 * 512)
    struct.pack_into(">2sHI", front, 0, b"ER", 512, 64 + sectors)
    struct.pack_into(">HIHH", front, 0x10, 1, 32, blocks, 1)                 # one driver, for the 68k's Mac OS
    for n, (at, size, used, name, kind) in enumerate(((1, 31, 31, b"Apple", b"Apple_partition_map"), (32, 32, blocks, b"Macintosh", b"Apple_Driver"),
                                                      (64, sectors, sectors, b"JES-68K System 7", b"Apple_HFS")), 1):
        struct.pack_into(">2sxxIII32s32sIII", front, 512 * n, b"PM", 3, at, size, name, kind, 0, used, 0x37)
    struct.pack_into(">I", front, 1024 + 0x60, len(driver))
    struct.pack_into(">I8s", front, 1024 + 0x74, check or 0xFFFF, b"68000")
    front[32 * 512:32 * 512 + len(driver)] = driver
    return bytes(front) + image


def build_card_image(files: dict, fat16_disk: bytes = b"", fat_mb: int = 0) -> bytes:
    """
    A whole SD card: partition 1 is FAT32 with `files` ({"DIR/NAME.EXT": bytes}, 8.3 names) for the RP2350B's
    boot menu, partition 2 is `fat16_disk` as it is (C: of Win311-030).
    """
    start, spc, reserved = 2048, 1, 32
    fat_mb = fat_mb or max(64, sum(map(len, files.values())) * 21 // 20 // 1048576 + 16)
    sectors = fat_mb * 2048 - start
    while spc < 64 and sectors // (2 * spc) > 65525 + 1100:     # large clusters, but enough of them for FAT32
        spc *= 2
    fat_sec = (sectors - reserved + 2 * 128) // (128 * spc + 2) + 1
    data = start + reserved + 2 * fat_sec
    clusters = (sectors - reserved - 2 * fat_sec) // spc
    if clusters < 65525:
        raise ValueError("too small for FAT32")
    img = bytearray((start + sectors) * 512)
    entry = lambda i, kind, lba, n: struct.pack_into("<B3sB3sII", img, 446 + 16 * i, 0, b"\xfe\xff\xff", kind, b"\xfe\xff\xff", lba, n)
    entry(0, 0x0C, start, sectors)
    if fat16_disk:
        if len(fat16_disk) % 512:
            raise ValueError("the Windows disk is not a whole number of sectors")
        entry(1, 0x06, start + sectors, len(fat16_disk) // 512)
    img[510:512] = b"\x55\xaa"

    boot = bytearray(512)
    boot[:11] = b"\xeb\x58\x90JES68K  "
    struct.pack_into("<HBHBHHBHHHII", boot, 11, 512, spc, reserved, 2, 0, 0, 0xF8, 0, 63, 255, start, sectors)
    struct.pack_into("<IHHIHH", boot, 36, fat_sec, 0, 0, 2, 1, 6)
    boot[64:90] = struct.pack("<BBBI11s8s", 0x80, 0, 0x29, 0x68030882, b"JES-68K    ", b"FAT32   ")
    boot[510:] = b"\x55\xaa"
    info = struct.pack("<4s480s4sII12s4s", b"RRaA", b"", b"rrAa", 0xFFFFFFFF, 0xFFFFFFFF, b"", b"\0\0\x55\xaa")
    for s in (0, 6):
        img[(start + s) * 512:(start + s + 1) * 512] = boot
        img[(start + s + 1) * 512:(start + s + 2) * 512] = info

    fat = [0x0FFFFFF8, 0x0FFFFFFF]

    def store(content: bytes) -> int:
        n, first = max(1, -(-len(content) // (spc * 512))), len(fat)
        if first + n > clusters + 2:
            raise ValueError("the files do not fit on the card's FAT32 partition")
        fat.extend([*range(first + 1, first + n), 0x0FFFFFFF])
        o = (data + (first - 2) * spc) * 512
        img[o:o + len(content)] = content
        return first

    tree: dict = {}
    for path, content in files.items():
        *dirs, name = path.upper().split("/")
        d = tree
        for p in dirs:
            d = d.setdefault(p, {})
        d[name] = content

    def dirent(name: str, attr: int, cl: int, size: int) -> bytes:
        base, _, ext = ("", "", "") if name in (".", "..") else name.partition(".")
        if len(base) > 8 or len(ext) > 3:
            raise ValueError(f"not an 8.3 name: {name}")
        raw = name.ljust(11) if name in (".", "..") else base.ljust(8) + ext.ljust(3)
        return struct.pack("<11sB8xH4xHI", raw.encode("ascii"), attr, cl >> 16, cl & 0xFFFF, size)

    def store_dir(d: dict, parent: int) -> int:
        """Reserves the directory's clusters first, so that its files can lie behind it."""
        first = store(bytes(32 * (len(d) + 3)))
        rows = [] if parent < 0 else [dirent(".", 0x10, first, 0), dirent("..", 0x10, parent, 0)]
        me = 0 if parent < 0 else first
        for name, v in d.items():
            rows.append(dirent(name, 0x10, store_dir(v, me), 0) if isinstance(v, dict) else dirent(name, 0x20, store(v), len(v)))
        o = (data + (first - 2) * spc) * 512
        img[o:o + 32 * len(rows)] = b"".join(rows)
        return first

    if store_dir(tree, -1) != 2:
        raise AssertionError("the root directory must start at cluster 2")
    table = struct.pack(f"<{len(fat)}I", *fat)
    for n in range(2):
        o = (start + reserved + n * fat_sec) * 512
        img[o:o + len(table)] = table
    return bytes(img) + fat16_disk


def read_card_files(img: bytes) -> dict:
    """The files on partition 1, read back through the FAT."""
    start = struct.unpack_from("<I", img, 446 + 8)[0]
    spc, reserved, nfats = img[start * 512 + 13], struct.unpack_from("<H", img, start * 512 + 14)[0], img[start * 512 + 16]
    fat_sec, root = struct.unpack_from("<I", img, start * 512 + 36)[0], struct.unpack_from("<I", img, start * 512 + 44)[0]
    fat, data = (start + reserved) * 512, (start + reserved + nfats * fat_sec) * 512

    def chain(cl: int) -> bytes:
        out = bytearray()
        while 2 <= cl < 0x0FFFFFF8:
            out += img[data + (cl - 2) * spc * 512:data + (cl - 1) * spc * 512]
            cl = struct.unpack_from("<I", img, fat + 4 * cl)[0] & 0x0FFFFFFF
        return bytes(out)

    def walk(cl: int, prefix: str) -> dict:
        found, d = {}, chain(cl)
        for o in range(0, len(d), 32):
            raw, attr, hi, lo, size = struct.unpack_from("<11sB8xH4xHI", d, o)
            if raw[0] == 0:
                break
            if raw[0] in b".\xe5" or attr & 8:
                continue
            name = (raw[:8].decode().rstrip() + "." + raw[8:].decode().rstrip()).rstrip(".")
            first = hi << 16 | lo
            found.update(walk(first, prefix + name + "/") if attr & 0x10 else {prefix + name: chain(first)[:size]})
        return found

    return walk(root, "")


def built_bitstreams(build_dir: str) -> dict:
    """The FPGA designs that exist so far, by their path on the card: `make bitstream`, `make bitstream-genesis`, `make bitstream-ti`,
    `make bitstream-mvme` and `make bitstream-mac`."""
    found = {}
    for name, target in (("jes68k_virt68k.bit", "VIRT68K.BIT"), ("jes68k_genesis.bit", "GENESIS.BIT"), ("jes68k_ti68k.bit", "TI68K.BIT"),
                         ("jes68k_mvme147.bit", "MVME147.BIT"), ("jes68k_mac68k.bit", "MAC68K.BIT")):
        path = os.path.join(build_dir, name)
        if os.path.exists(path):
            with open(path, "rb") as f:
                found["JES68K/BIT/" + target] = f.read()
    return found


SYSTEM_FILES = {                                           # in emulator/web/os, and how to make them
    "netbsd": ("netbsd-GENERIC.gz", "netbsd-root.img.gz", "make fetch-netbsd netbsd-disk"),
    "linux": ("linux-vmlinux.gz", "linux-initrd.cpio.gz", "make linux-m68k"),
    "win311": ("win311.elf.gz", "win311-disk.img.gz", "make win311"),
    "openbsd": ("openbsd55-bsd.gz", "openbsd55-root.img.gz", "make openbsd-disk"),
    "mac": ("mac-iici.rom", "mac-system753.dsk.gz", ""),   # Apple's: everyone needs their own copies
}


def card_files(systems, cmdline: str = "root=ld0a console=tty0") -> tuple:
    """Everything on the card's FAT32 partition by its path, and the Windows disk, which is a partition of its own."""
    here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
    unpack = lambda name: gzip.open(os.path.join(here, "emulator", "web", "os", name)).read()
    files, seeds, windows = {}, {}, b""
    with tempfile.TemporaryDirectory() as td:
        create_sd_tree(td, cmdline=cmdline)
        for folder, _, names in os.walk(td):
            for name in names:
                path = os.path.join(folder, name)
                with open(path, "rb") as f:
                    files[os.path.relpath(path, td).replace(os.sep, "/")] = f.read()
    designs = built_bitstreams(os.path.join(here, "build"))
    if "JES68K/BIT/VIRT68K.BIT" not in designs:
        raise SystemExit("build/jes68k_virt68k.bit is missing: run `make bitstream` first")
    files.update(designs)
    for name in systems:
        kernel, disk, how = SYSTEM_FILES[name]
        if not all(os.path.exists(os.path.join(here, "emulator", "web", "os", f)) for f in (kernel, disk)):
            raise SystemExit(f"{name} is missing: run `{how}` first" if how else
                             f"{name}: put your own {kernel} and {disk} into emulator/web/os first")
        if name == "win311":
            files["WIN311/WIN311.BIN"], seeds[name], windows = flat_kernel(unpack(kernel)), 0, unpack(disk)
        elif name == "openbsd":
            if "JES68K/BIT/MVME147.BIT" not in designs:
                raise SystemExit("build/jes68k_mvme147.bit is missing: run `make bitstream-mvme` first")
            files["OPENBSD/OPENBSD.BIN"], files["OPENBSD/MVMEROM.BIN"] = openbsd_files(unpack(kernel))
            files["OPENBSD/ROOT.IMG"], seeds[name] = unpack(disk), 0
        elif name == "mac":
            if "JES68K/BIT/MAC68K.BIT" not in designs:
                raise SystemExit("build/jes68k_mac68k.bit is missing: run `make bitstream-mac` first")
            with open(os.path.join(here, "emulator", "web", "os", kernel), "rb") as f:
                files["MAC/MACROM.BIN"] = f.read()
            files["MAC/MACHD0.IMG"], seeds[name] = mac_disk(unpack(disk)), 0
        elif name == "netbsd":
            files["NETBSD/NETBSD.BIN"], seeds[name] = system_image(unpack(kernel), cmdline)
            files["NETBSD/ROOT.IMG"] = unpack(disk)
        else:
            files["LINUX/LINUX.BIN"], seeds[name] = system_image(unpack(kernel), "console=ttyGF0 rdinit=/init", unpack(disk))
            files["LINUX/DISK.IMG"] = bytes(32 << 20)       # empty: /dev/vda, for mkfs.ext2
    files["JES68K/MENU.CFG"] = menu_cfg(seeds, {os.path.basename(p)[:-4] for p in designs}).encode()
    return files, windows


def run_selftest():
    bi = build_virt68k_bootinfo()
    parsed = parse_virt68k_bootinfo(bi)
    assert parsed.get("terminated") is True
    assert struct.unpack(">I", parsed[BI_MACHTYPE])[0] == MACH_VIRT
    assert struct.unpack(">I", parsed[BI_CPUTYPE])[0] == CPU_68030
    assert struct.unpack(">II", parsed[BI_MEMCHUNK]) == (0, 128 * 1024 * 1024)
    assert struct.unpack(">II", parsed[BI_VIRT_GF_PIC_BASE]) == (0xFF000000, 1)
    assert struct.unpack(">II", parsed[BI_VIRT_GF_RTC_BASE]) == (0xFF006000, 168)
    assert struct.unpack(">II", parsed[BI_VIRT_GF_TTY_BASE]) == (0xFF008000, 39)
    assert struct.unpack(">II", parsed[BI_VIRT_VIRTIO_BASE]) == (0xFF010000, 40)
    assert struct.unpack(">II", parsed[BI_VIRT_CTRL_BASE]) == (0xFF009000, 8)
    assert parsed[BI_COMMAND_LINE].rstrip(b"\x00") == b"root=ld0a console=tty0"

    rom = build_68030_bringup_rom()
    assert len(rom) == 128
    assert struct.unpack_from(">II", rom, 0) == (0x07FFFFF0, 0x00000040)

    with tempfile.TemporaryDirectory() as td:
        create_sd_tree(td)
        assert os.path.exists(os.path.join(td, "JES68K", "JES68K.CFG"))
        assert os.path.exists(os.path.join(td, "JES68K", "MENU.CFG"))
        assert os.path.exists(os.path.join(td, "NETBSD", "BRINGUP.BIN"))
        with open(os.path.join(td, "JES68K", "TIDEMO.ROM"), "rb") as f:
            demo = f.read()
        assert demo[0xF0:0xF8] == b"JES-68K!" and len(demo) > 0x1000  # the mark that jes68k_ti_boot.h looks for
        with open(os.path.join(td, "JES68K", "MENU.CFG")) as f:
            menu = f.read()
        assert "mode=ti68k\nbitstream=/JES68K/BIT/TI68K.BIT\nrom=/JES68K/TIDEMO.ROM\n" in menu
        assert "NetBSD" not in menu and "Linux" not in menu and "Mac" not in menu   # only what is on the card
        assert os.path.isdir(os.path.join(td, "TI68K", "SAVES"))

    with tempfile.TemporaryDirectory() as td:
        for name, data in (("jes68k_virt68k.bit", b"linux"), ("jes68k_genesis.bit", b"genesis"), ("jes68k_ti68k.bit", b"ti"), ("jes68k_mac68k.bit", b"mac")):
            with open(os.path.join(td, name), "wb") as f:
                f.write(data)
        assert built_bitstreams(td) == {"JES68K/BIT/VIRT68K.BIT": b"linux", "JES68K/BIT/GENESIS.BIT": b"genesis", "JES68K/BIT/TI68K.BIT": b"ti",
                                        "JES68K/BIT/MAC68K.BIT": b"mac"}
        os.remove(os.path.join(td, "jes68k_mac68k.bit"))
        os.remove(os.path.join(td, "jes68k_genesis.bit"))
        os.remove(os.path.join(td, "jes68k_ti68k.bit"))
        assert built_bitstreams(td) == {"JES68K/BIT/VIRT68K.BIT": b"linux"}  # a system that is not built is left out

    fat_img = build_fat32_test_image({"VIRT68K.BIT": b"\xFF\x00\xBD\xB3" + bytes(range(256)) * 40})
    assert len(fat_img) == 4096 * 512 and fat_img[510:512] == b"\x55\xAA"

    # Whole card: FAT32 for the RP2350B, then the Windows disk as a partition of its own
    elf = bytearray(b"\x7fELF\x01\x02\x01" + bytes(9) + struct.pack(">HHIIIIIHHHHHH", 2, 4, 1, 0x4000, 52, 0, 0, 52, 32, 1, 0, 0, 0))
    elf += struct.pack(">IIIIIIII", 1, 84, 0x4000, 0x4000, 6, 0x9000, 7, 4) + b"\x4e\x71\x4e\x72\x27\x00"
    flat = flat_kernel(bytes(elf))
    assert struct.unpack_from(">II", flat) == (0x07FFFFF0, 0x4000)
    assert flat[0x4000:] == b"\x4e\x71\x4e\x72\x27\x00\0\0" and not any(flat[8:0x4000])  # whole longs, no .bss
    disk = bytes(510) + b"\x55\xaa" + b"C" * 1024
    big = bytes(range(251)) * 90
    tree = {"JES68K/MENU.CFG": b"default=0\n", "JES68K/BIT/VIRT68K.BIT": big, "WIN311/WIN311.BIN": flat, "README.TXT": b"hi"}
    img = build_card_image(tree, disk, fat_mb=40)
    parts = [struct.unpack_from("<4xB3xII", img, 446 + 16 * i) for i in range(4)]
    assert parts[0][0] == 0x0C and parts[1][0] == 0x06 and parts[2][0] == 0 and img[510:512] == b"\x55\xaa"
    assert parts[1][1] == parts[0][1] + parts[0][2] and parts[1][2] == 3 and len(img) == (parts[1][1] + 3) * 512
    assert img[parts[1][1] * 512:] == disk
    assert read_card_files(img) == tree
    # A file as a system's disk has to be in one piece, also behind others and with larger clusters
    big_disk = bytes(range(256)) * 2 * 300
    img = build_card_image({"A/ONE.BIN": big, "NETBSD/ROOT.IMG": big_disk, "Z.TXT": b"z"}, fat_mb=300)
    assert img[(2048 * 512) + 13] == 8 and img.find(big_disk) % 512 == 0 and read_card_files(img)["NETBSD/ROOT.IMG"] == big_disk

    # Linux and NetBSD in one file: kernel, zeros for its .bss, bootinfo right behind it (that is where both look), RAM disk
    elf = bytearray(b"\x7fELF\x01\x02\x01" + bytes(9) + struct.pack(">HHIIIIIHHHHHH", 2, 4, 1, 0x2000, 52, 0, 0, 52, 32, 2, 0, 0, 0))
    elf += struct.pack(">IIIIIIII", 1, 0, 0, 0, 116, 0x3001, 7, 4) + struct.pack(">IIIIIIII", 1, 116, 0x4000, 0x4000, 4, 0x103, 7, 4)
    elf += b"\x4e\x71\x4e\x71"                                           # its first segment begins with the ELF header, as Linux's does
    for ramdisk in (b"", b"RAMDISK!" * 100):
        img, seed_at = system_image(bytes(elf), "root=x", ramdisk)
        assert struct.unpack_from(">II", img) == (0x07FFFFF0, 0x2000) and img[0x4000:0x4004] == b"\x4e\x71\x4e\x71"
        assert not any(img[116:0x4000]) and not any(img[0x4004:0x4104]) and len(img) % 4 == 0
        found = parse_virt68k_bootinfo(img[0x4104:])
        assert found["terminated"] and found[BI_COMMAND_LINE].rstrip(b"\0") == b"root=x" and struct.unpack(">I", found[BI_FPUTYPE])[0] == FPU_68882
        assert struct.unpack_from(">H", found[BI_RNG_SEED])[0] == 32 and not any(found[BI_RNG_SEED][2:])   # the RP2350B fills it at every start
        assert seed_at % 4 == 0 and img[seed_at - 8:seed_at - 4] == struct.pack(">HH", BI_RNG_SEED, 40)
        if ramdisk:
            at, size = struct.unpack(">II", found[BI_RAMDISK])
            assert at % 0x2000 == 0 and at >= 0x4104 + 0x40000 and size == len(ramdisk) and img[at:at + size] == ramdisk
        else:
            assert BI_RAMDISK not in found
    # OpenBSD: the kernel with its .bss, and the MVME147's ROM with its start address, boothowto and the date
    elf = bytearray(b"\x7fELF\x01\x02\x01" + bytes(9) + struct.pack(">HHIIIIIHHHHHH", 2, 4, 1, 0x10000, 52, 0, 0, 52, 32, 1, 0, 0, 0))
    elf += struct.pack(">IIIIIIII", 1, 84, 0x10000, 0x10000, 6, 0x1003, 7, 4) + b"\x4e\x71\x4e\x71\x27\x00"
    kernel, rom = openbsd_files(bytes(elf), howto=2, date=time.struct_time((2028, 2, 29, 23, 59, 58, 1, 60, 0)))
    assert kernel[0x10000:0x10006] == b"\x4e\x71\x4e\x71\x27\0" and len(kernel) == 0x11004 and not any(kernel[0x10006:])
    assert len(rom) == 0x1800 and struct.unpack_from(">II", rom)[0] == 0x8000 and struct.unpack_from(">II", rom, 0x100) == (0x10000, 2)
    assert rom[0x400:0x404] == b"BDID" and rom[0x17F0:0x17F7] == bytes([0x58, 0x59, 0x23, 0x03, 0x29, 0x02, 0x28])   # a Tuesday
    everything = menu_cfg({"linux": 0x5B5100, "netbsd": 0x369500, "win311": 0, "openbsd": 0, "mac": 0}, {"VIRT68K", "GENESIS", "TI68K", "MVME147", "MAC68K"})
    assert ("mode=mvme147\nbitstream=/JES68K/BIT/MVME147.BIT\nkernel=/OPENBSD/OPENBSD.BIN\nbootinfo=/OPENBSD/MVMEROM.BIN\n"
            "bootinfo_addr=0x02000000\ndate_addr=0x020017F0\ndisk=/OPENBSD/ROOT.IMG\n") in everything
    assert "OPENBSD" not in menu_cfg({"openbsd": 0}, {"VIRT68K"}), "without its bitstream it cannot start"
    assert "kernel=/NETBSD/NETBSD.BIN\ndisk=/NETBSD/ROOT.IMG\nseed_addr=0x00369500\n" in everything
    assert "kernel=/LINUX/LINUX.BIN\ndisk=/LINUX/DISK.IMG\nseed_addr=0x005B5100\n" in everything and "kernel=/WIN311/WIN311.BIN\nclock=local\n" in everything
    assert everything.count("\nclock=local\n") == 1, "Unix keeps UTC"
    # Mac: a bare HFS volume gets the partition map and our disk driver that the Mac's ROM looks for; a whole disk stays as it is
    volume = bytes(1024) + b"BD" + bytes(range(250)) * 40 + b"end"
    whole = mac_disk(volume)
    blocks = -(-len(volume) // 512)
    assert len(whole) == (64 + blocks) * 512 and whole[64 * 512:].rstrip(b"\0") == volume.rstrip(b"\0")
    assert struct.unpack_from(">2sHI", whole) == (b"ER", 512, 64 + blocks)
    assert [struct.unpack_from(">2sxxIII32s32s", whole, 512 * n) for n in (1, 2, 3)] == [
        (b"PM", 3, *at, name.ljust(32, b"\0"), kind.ljust(32, b"\0")) for at, name, kind in (
            ((1, 31), b"Apple", b"Apple_partition_map"), ((32, 32), b"Macintosh", b"Apple_Driver"), ((64, blocks), b"JES-68K System 7", b"Apple_HFS"))]
    at, size = struct.unpack_from(">IH", whole, 0x12)                     # where the ROM loads the driver from
    assert at == 32 and size * 512 >= len(mac_driver()) > 0 and whole[at * 512:].startswith(mac_driver())
    assert b"JES68KSCSI" in mac_driver() and mac_disk(whole) == whole
    for wrong in (b"", bytes(4096), bytes(84 + 1024) + b"BD" + bytes(2000)):
        try:
            mac_disk(wrong)
            raise AssertionError("not a Mac disk, but accepted")
        except ValueError:
            pass
    assert "mode=mac\nbitstream=/JES68K/BIT/MAC68K.BIT\nrom=/MAC/MACROM.BIN\ndisk=/MAC/MACHD0.IMG\noverlay=false\n" in everything
    assert "MACROM" not in menu_cfg({"mac": 0}, {"VIRT68K"}), "without its bitstream it cannot start"
    assert len(everything) < 4096, "longer than the RP2350B reads (JES68K_MENU_CFG_MAX)"
    assert all(len(l) <= 41 for l in everything.split("\n") if l.startswith("["))
    print("  [PASS] jes68k_sd_builder.py NetBSD/virt68k bootinfo, MC68030 ROM, FAT32 image & SD layout self-tests passed!")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--out", default="", help="Output directory / mounted microSD card path")
    ap.add_argument("--image", default="", help="Write a whole microSD card with the boot menu to this file")
    ap.add_argument("--systems", default="", help="What goes on the card besides our consoles: netbsd,linux,openbsd,win311,mac (win311 only with --image)")
    ap.add_argument("--mac-disk", nargs=2, metavar=("YOURS", "MACHD0.IMG"), help="Make a Mac disk image of yours ready for the console: partition map and disk driver")
    ap.add_argument("--cmdline", default="root=ld0a console=tty0")
    args = ap.parse_args()
    if args.selftest:
        run_selftest()
        return
    if args.mac_disk:
        with open(args.mac_disk[0], "rb") as f:
            image = f.read()
        try:
            whole = mac_disk(gzip.decompress(image) if image[:2] == b"\x1f\x8b" else image)
        except ValueError as e:
            raise SystemExit(f"{args.mac_disk[0]}: {e}")
        with open(args.mac_disk[1], "wb") as f:
            f.write(whole)
        print(f"Wrote {args.mac_disk[1]}: {len(whole) / 1e6:.0f} MB")
        return
    systems = [s for s in args.systems.split(",") if s]
    if set(systems) - set(SYSTEM_FILES):
        ap.error("--systems knows " + ", ".join(SYSTEM_FILES))
    if args.image:
        img = build_card_image(*card_files(systems, args.cmdline))
        with open(args.image, "wb") as f:
            f.write(img)
        print(f"Wrote {args.image}: {len(img) / 1e6:.0f} MB SD card with {', '.join(sorted(read_card_files(img)))}")
    elif args.out:
        if "win311" in systems:
            ap.error("Win311-030 needs a partition of its own: use --image")
        create_sd_tree(args.out, cmdline=args.cmdline)
        for path, content in card_files(systems, args.cmdline)[0].items():
            path = os.path.join(args.out, path)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as f:
                f.write(content)
        print(f"Wrote the JES-68K's files to {args.out}")
    else:
        ap.print_help()


if __name__ == "__main__":
    main()
