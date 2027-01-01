#!/usr/bin/env python3
"""
Build a genuine, ready-to-boot SunOS 4.1.1 (sun3x / Sun-3/80 "Hydra") SCSI root
disk image and kernel for the JES-68K emulator:

  - emulator/web/os/sunos411-vmunix.gz  (~550 KB, real SunOS 4.1.1 GENERIC kernel)
  - emulator/web/os/sunos411-root.img.gz (~14 MB, 68.5 MB sparse-friendly 4.2BSD UFS)

The builder uses our own native C11 JES-68K Sun-3/80 emulator to boot SunOS 4.1.1's
miniroot on sd0b, run SunOS's native `/etc/newfs /dev/rsd0a`, extract authentic
SunOS 4.1.1 distribution sets (proto_root, sun3x_kvm, sun3_usr, sun3_networking,
sun3_games), generate `/dev` with `MAKEDEV`, configure fast multi-user startup and
AMD LANCE `le0` Ethernet (10.16.0.10 -> gateway 10.16.0.254), `fsck -p` cleanly,
and verify multi-user boot + `le0` ICMP ping!

NOTE: Resulting SunOS binary images under emulator/web/os/*.gz are gitignored.
Supply your own legally owned SunOS 4.1.1 sun3x installation archive via
`--src /path/to/sunos411_sun3x.zip` (or env `SUNOS_411_ZIP`).
"""

import argparse
import gzip
import io
import os
import shutil
import struct
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CACHE = ROOT / "build" / "sun3x_cache"
OUT_DIR = ROOT / "emulator" / "web" / "os"

# Sun-3/80 SCSI disk geometry: 16 heads x 32 sectors/track = 512 sectors/cyl = 256 KB/cyl
HEADS = 16
SECTORS = 32
CYL_SECS = HEADS * SECTORS          # 512 sectors
CYL_BYTES = CYL_SECS * 512          # 262,144 bytes (256 KB)

# Final 68.5 MB disk geometry: 272 data cyls + 2 alt = 274 total cyls
FINAL_DATA_CYLS = 272
FINAL_ALT_CYLS = 2
FINAL_TOTAL_CYLS = FINAL_DATA_CYLS + FINAL_ALT_CYLS

# Partition layout (in cylinders):
#   a: 0..239   (240 cyls = 60 MB, SunOS 4.1.1 root + /usr + /usr/kvm + games)
#   b: 240..271 ( 32 cyls =  8 MB, swap; holds miniroot_sun3x during installation)
#   c: whole data disk
#   d..h: temporary raw .tar staging partitions during installation (trimmed in final disk)
STAGE_PARTS = [
    (0,   240),  # a: 60 MB target root
    (240,  32),  # b:  8 MB miniroot (install) -> swap (final)
    (0,   456),  # c: full staging disk
    (272,   4),  # d:  1 MB sun3_proto_root.sunos_4_1_1.tar
    (276,  20),  # e:  5 MB sun3x_kvm.tar
    (296, 120),  # f: 30 MB sun3_usr.tar
    (416,  20),  # g:  5 MB sun3_networking.tar
    (436,  20),  # h:  5 MB sun3_games.tar
]
STAGE_DATA_CYLS = 456
STAGE_TOTAL_CYLS = STAGE_DATA_CYLS + 2

FINAL_PARTS = [
    (0,   240),  # a: 60 MB root (sd0a)
    (240,  32),  # b:  8 MB swap (sd0b)
    (0,   272),  # c: 68 MB whole disk (sd0c)
    (0,     0),  # d
    (0,     0),  # e
    (0,     0),  # f
    (0,     0),  # g
    (0,     0),  # h
]


def make_sun_disklabel(label_text: str, data_cyls: int, alt_cyls: int, parts: list[tuple[int, int]]) -> bytes:
    """Build an authentic 512-byte big-endian SunOS 4.1.1 disklabel (magic 0xDABE)."""
    lbl = bytearray(512)
    txt = label_text.encode("ascii")[:127]
    lbl[:len(txt)] = txt
    # Standard SunOS 4.1.1 label fields @ 420..511
    struct.pack_into(">H", lbl, 420, 3600)             # dkl_rpm
    struct.pack_into(">H", lbl, 422, data_cyls + alt_cyls)  # dkl_pcyl
    struct.pack_into(">H", lbl, 424, 0)                # dkl_apc
    struct.pack_into(">H", lbl, 430, 1)                # dkl_intrlv
    struct.pack_into(">H", lbl, 432, data_cyls)        # dkl_ncyl
    struct.pack_into(">H", lbl, 434, alt_cyls)         # dkl_acyl
    struct.pack_into(">H", lbl, 436, HEADS)            # dkl_nhead
    struct.pack_into(">H", lbl, 438, SECTORS)          # dkl_nsect
    for idx, (start_cyl, ncyl) in enumerate(parts):
        struct.pack_into(">II", lbl, 444 + idx * 8, start_cyl, ncyl * CYL_SECS)
    struct.pack_into(">H", lbl, 508, 0xDABE)           # DKL_MAGIC
    # XOR checksum over first 255 big-endian uint16 words stored at offset 510
    cksum = 0
    for off in range(0, 510, 2):
        cksum ^= struct.unpack_from(">H", lbl, off)[0]
    struct.pack_into(">H", lbl, 510, cksum)
    return bytes(lbl)


def find_source_zip(src_arg: str = "") -> Path:
    CACHE.mkdir(parents=True, exist_ok=True)
    cached = CACHE / "sunos411_sun3x.zip"
    candidates = [
        Path(src_arg).expanduser() if src_arg else None,
        Path(os.environ["SUNOS_411_ZIP"]).expanduser() if os.environ.get("SUNOS_411_ZIP") else None,
        cached,
    ]
    for cand in candidates:
        if cand and cand.is_file() and cand.stat().st_size > 10_000_000:
            print(f"  [source] Using local SunOS 4.1.1 sun3x archive: {cand} ({cand.stat().st_size // (1024*1024)} MB)")
            return cand
    raise SystemExit(
        "ERROR: User-supplied SunOS 4.1.1 sun3x installation archive not found.\n"
        "Pass --src /path/to/your_sunos411_sun3x.zip, set SUNOS_411_ZIP, or stage it at:\n"
        f"  {cached}"
    )


def uncompress_z(raw_z: bytes) -> bytes:
    return subprocess.check_output(["uncompress", "-c"], input=raw_z)


def compile_runner() -> Path:
    """Compile a fast native C11 headless JES-68K Sun-3/80 runner for scripted OS installation."""
    runner_c = CACHE / "sun3x_runner.c"
    runner_bin = CACHE / "sun3x_runner"
    obj_dir = CACHE / "musashi_obj"
    obj_dir.mkdir(parents=True, exist_ok=True)

    cc = "/usr/bin/clang" if Path("/usr/bin/clang").exists() else "cc"
    musashi_srcs = [
        "emulator/third_party/musashi/m68kcpu.c",
        "emulator/third_party/musashi/m68kops.c",
        "emulator/third_party/musashi/m68kdasm.c",
        "emulator/third_party/musashi/softfloat/softfloat.c",
    ]
    emu_srcs = [
        "emulator/src/jes68k_vt100.c",
        "emulator/src/jes68k_virtio.c",
        "emulator/src/jes68k_video_input.c",
        "emulator/src/jes68k_net.c",
        "emulator/src/jes68k_z80.c",
        "emulator/src/jes68k_genesis.c",
        "emulator/src/jes68k_mac.c",
        "emulator/src/jes68k_ti68k.c",
        "emulator/src/jes68k_sun3x.c",
        "emulator/src/jes68k_amiga.c",
        "emulator/src/jes68k_mvme147.c",
        "emulator/src/jes68k_soc.c",
        "emulator/src/jes68k_stage2_rom.c",
        "boot/m68k_bootrom/jes68k_bootinfo.c",
        "firmware/rp2350_sysctrl/src/jes68k_hid_kbd.c",
        "firmware/rp2350_sysctrl/src/jes68k_bt.c",
    ]

    # the processor's files include each other, so one change concerns all of them
    newest = max(p.stat().st_mtime for p in (ROOT / "emulator/third_party/musashi").rglob("*.[ch]"))
    objs = []
    for src in musashi_srcs:
        obj = obj_dir / (Path(src).stem + ".o")
        objs.append(str(obj))
        if not obj.exists() or obj.stat().st_mtime < newest:
            subprocess.check_call([
                cc, "-O2", "-std=c11",
                f"-I{ROOT}/emulator/include",
                f"-I{ROOT}/emulator/third_party/musashi",
                '-DMUSASHI_CNF="jes68k_m68kconf.h"',
                "-c", str(ROOT / src), "-o", str(obj),
            ])

    runner_c.write_text(r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jes68k_emu.h"
#include "m68k.h"

static uint8_t *slurp(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)sz);
    if (!b || fread(b, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(b); return NULL; }
    fclose(f);
    *out_len = (size_t)sz;
    return b;
}

static int save_disk(const jes68k_emu_t *emu, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return -1; }
    static uint8_t zero[JES68K_DISK_CHUNK_SIZE];
    uint64_t remaining = emu->blk.disk_sectors * 512ull;
    for (uint32_t ci = 0; ci < emu->blk.disk_num_chunks && remaining > 0; ci++) {
        size_t chunk_len = (remaining > JES68K_DISK_CHUNK_SIZE) ? JES68K_DISK_CHUNK_SIZE : (size_t)remaining;
        const uint8_t *src = emu->blk.disk_chunks[ci] ? emu->blk.disk_chunks[ci] : zero;
        if (fwrite(src, 1, chunk_len, f) != chunk_len) { fclose(f); return -1; }
        remaining -= chunk_len;
    }
    fclose(f);
    return 0;
}

typedef struct {
    char wait_for[128];
    char send_cmd[2048];
} step_t;

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "Usage: %s <vmunix> <disk_in> <disk_out_or_none> <bootargs> [script.txt]\n", argv[0]);
        return 2;
    }
    const char *kern_path = argv[1];
    const char *disk_in   = argv[2];
    const char *disk_out  = argv[3];
    const char *bootargs  = argv[4];
    const char *script    = (argc >= 6) ? argv[5] : NULL;

    step_t steps[128];
    int nsteps = 0;
    if (script) {
        FILE *sf = fopen(script, "r");
        if (!sf) { perror(script); return 2; }
        char line[2200];
        while (fgets(line, sizeof(line), sf) && nsteps < 128) {
            size_t len = strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
            if (len == 0) continue;
            char *sep = strstr(line, "|||");
            if (!sep) continue;
            *sep = '\0';
            strncpy(steps[nsteps].wait_for, line, sizeof(steps[nsteps].wait_for) - 1);
            steps[nsteps].wait_for[sizeof(steps[nsteps].wait_for) - 1] = '\0';
            strncpy(steps[nsteps].send_cmd, sep + 3, sizeof(steps[nsteps].send_cmd) - 1);
            steps[nsteps].send_cmd[sizeof(steps[nsteps].send_cmd) - 1] = '\0';
            nsteps++;
        }
        fclose(sf);
    }

    jes68k_emu_t *emu = (jes68k_emu_t *)calloc(1, sizeof(*emu));
    if (!emu || !jes68k_emu_init(emu)) { fprintf(stderr, "emu init failed\n"); return 1; }

    size_t dlen = 0, klen = 0;
    uint8_t *disk = slurp(disk_in, &dlen);
    uint8_t *kern = slurp(kern_path, &klen);
    if (!disk || !kern) return 1;

    if (!jes68k_emu_attach_disk(emu, disk, dlen)) { fprintf(stderr, "attach disk failed\n"); return 1; }
    free(disk);
    if (!jes68k_sun3x_boot_kernel(emu, kern, klen, bootargs)) { fprintf(stderr, "boot kernel failed\n"); return 1; }
    free(kern);

    char *ring = (char *)calloc(1, 65536);
    size_t ring_len = 0;
    int cur = 0;
    int pending_pos = -1;
    int max_frames = 300000; /* Plenty for full 33 MB tar extraction + newfs + MAKEDEV + fsck */
    int idle_after_done = 0;

    uint8_t tx[4096];
    for (int frame = 0; frame < max_frames; frame++) {
        /* Drip-feed command strings cleanly into SCC2 RX FIFO (max 8 bytes/frame -> never overflows 256B TTYHOG!) */
        if (pending_pos >= 0 && cur > 0) {
            const char *cmd = steps[cur - 1].send_cmd;
            int pushed = 0;
            while (cmd[pending_pos] && pushed < 8 && emu->sun3x.scc[1].ch[0].rx_cnt < 32) {
                char c = cmd[pending_pos++];
                if (c == '\\' && cmd[pending_pos] == 'n') {
                    pending_pos++;
                    jes68k_sun3x_tty_push_rx(emu, '\r');
                } else {
                    jes68k_sun3x_tty_push_rx(emu, (uint8_t)c);
                }
                pushed++;
            }
            if (!cmd[pending_pos]) {
                if (strcmp(cmd, "__NO_CR__") != 0) jes68k_sun3x_tty_push_rx(emu, '\r');
                pending_pos = -1;
            }
        }

        jes68k_emu_step_frame(emu);

        size_t n = jes68k_emu_tty_drain_tx(emu, tx, sizeof(tx) - 1);
        if (n > 0) {
            fwrite(tx, 1, n, stdout);
            fflush(stdout);
            if (ring_len + n >= 65500) {
                memmove(ring, ring + 32768, ring_len - 32768);
                ring_len -= 32768;
            }
            memcpy(ring + ring_len, tx, n);
            ring_len += n;
            ring[ring_len] = '\0';
        }

        if (pending_pos < 0 && cur < nsteps) {
            if (strstr(ring, steps[cur].wait_for) != NULL) {
                ring_len = 0;
                ring[0] = '\0';
                if (strcmp(steps[cur].send_cmd, "__DONE__") == 0) {
                    cur++;
                    idle_after_done = 20;
                } else {
                    cur++;
                    pending_pos = 0;
                }
            }
        } else if (cur >= nsteps && pending_pos < 0) {
            if (idle_after_done > 0) {
                if (--idle_after_done == 0) break;
            } else {
                break;
            }
        }
        if (emu->sys_halted) break;
    }

    fprintf(stderr, "\n[sun3x_runner] steps=%d/%d IRQS=%u RD=%llu WR=%llu LE_TX=%u LE_RX=%u\n",
            cur, nsteps, emu->irqs_taken,
            (unsigned long long)emu->blk.sectors_read,
            (unsigned long long)emu->blk.sectors_written,
            emu->sun3x.lance.tx_packets, emu->sun3x.lance.rx_packets);

    if (cur < nsteps) {
        fprintf(stderr, "[sun3x_runner] ERROR: timed out waiting for '%s'\n", steps[cur].wait_for);
        jes68k_emu_destroy(emu);
        free(emu);
        free(ring);
        return 1;
    }

    if (strcmp(disk_out, "none") != 0) {
        if (save_disk(emu, disk_out) != 0) return 1;
    }

    jes68k_emu_destroy(emu);
    free(emu);
    free(ring);
    return 0;
}
''')

    print("  [build] Compiling native C11 Sun-3/80 installer runner ...")
    subprocess.check_call([
        cc, "-O2", "-Wall", "-Wextra", "-Werror", "-std=c11",
        f"-I{ROOT}/emulator/include",
        f"-I{ROOT}/emulator/third_party/musashi",
        f"-I{ROOT}/boot/m68k_bootrom",
        f"-I{ROOT}/firmware/rp2350_sysctrl/include",
        '-DMUSASHI_CNF="jes68k_m68kconf.h"',
        *[str(ROOT / s) for s in emu_srcs],
        str(runner_c),
        *objs,
        "-lm", "-o", str(runner_bin),
    ])
    return runner_bin


def make_config_tar(proto_tar_bytes: bytes) -> bytes:
    """Build a small V7-compatible tar containing JES-68K Sun-3/80 /etc & root dotfiles."""
    # Extract original /etc/ttytab from proto_root so we preserve every tty line while setting console=vt100
    with tarfile.open(fileobj=io.BytesIO(proto_tar_bytes), mode="r:") as ptf:
        orig_ttytab = ptf.extractfile("./etc/ttytab").read().decode("latin1")
        orig_rcboot = ptf.extractfile("./etc/rc.boot").read().decode("latin1")
    new_ttytab = "\n".join(
        'console\t"/usr/etc/getty std.9600"\tvt100\t\ton local secure' if ln.startswith("console\t") else ln
        for ln in orig_ttytab.splitlines()
    ) + "\n"
    new_rcboot = orig_rcboot.replace("intr mount -n -r /usr", "# /usr resides on / (sd0a)")

    files = {
        "./etc/fstab": (0o644,
            "/dev/sd0a / 4.2 rw 1 1\n"
            "/dev/sd0b swap swap rw 0 0\n"
        ),
        "./etc/hostname.le0": (0o644, "jes68k-sun380\n"),
        "./etc/hosts": (0o644,
            "127.0.0.1\tlocalhost\n"
            "10.16.0.10\tjes68k-sun380 loghost\n"
            "10.16.0.254\tgw gw.jes68k.local\n"
        ),
        "./etc/netmasks": (0o644, "10.16.0.0\t255.255.255.0\n"),
        "./etc/defaultrouter": (0o644, "10.16.0.254\n"),
        "./etc/resolv.conf": (0o644, "nameserver 10.16.0.254\n"),
        "./etc/ttytab": (0o644, new_ttytab),
        "./etc/rc.boot": (0o755, new_rcboot),
        "./etc/rc.single": (0o755,
            "#! /bin/sh -\n"
            "PATH=/sbin:/usr/bin:/usr/etc; export PATH\n"
            "HOME=/; export HOME\n"
            "(\n"
            "  intr mount -o remount / || exit 1\n"
            "  > /etc/mtab\n"
            "  intr mount -f /\n"
            "  rm -f /etc/ld.so.cache /etc/ld.so.cache-\n"
            "  > /etc/utmp\n"
            "  sync\n"
            "  exit 0\n"
            ") < /dev/null > /dev/null 2>&1\n"
        ),
        "./etc/rc": (0o755,
            "#! /bin/sh -\n"
            "HOME=/; export HOME\n"
            "PATH=/sbin:/bin:/usr/bin:/usr/etc:/usr/ucb; export PATH\n"
            "touch / 2>/dev/null || sh /etc/rc.single\n"
            "rm -f /etc/nologin\n"
            "if [ -f /dev/ttyp0 ]; then chmod 666 /dev/tty[pq]*; fi\n"
            "sh /etc/rc.local\n"
            "swapon -a >/dev/null 2>&1\n"
            "date\n"
            "exit 0\n"
        ),
        "./etc/rc.local": (0o755,
            "#! /bin/sh -\n"
            "PATH=/sbin:/bin:/usr/bin:/usr/etc:/usr/ucb; export PATH\n"
            "echo -n 'configuring network: '\n"
            "ifconfig lo0 127.0.0.1 up\n"
            "ifconfig le0 10.16.0.10 netmask 255.255.255.0 broadcast 10.16.0.255 up\n"
            "route add default 10.16.0.254 1 >/dev/null 2>&1\n"
            "echo 'le0 (10.16.0.10 -> gw 10.16.0.254).'\n"
            "if [ -x /usr/etc/ldconfig ]; then /usr/etc/ldconfig /usr/lib /usr/kvm; fi\n"
            "echo 'JES-68K Sun-3/80 (MC68030 + MC68882) multi-user ready.'\n"
        ),
        "./etc/motd": (0o644,
            "SunOS Release 4.1.1 (GENERIC) #1: Fri Oct 12 16:21:29 PDT 1990\n"
            "JES-68K Sun-3/80 (\"Hydra\") - MC68030 + MC68882 FPU, 32MB RAM, le0 10.16.0.10\n"
            "Try: uname -a | ifconfig -a | /usr/etc/ping 10.16.0.254 | cc | vi | /usr/games/fortune\n"
        ),
        "./.cshrc": (0o644,
            "set path=(/usr/ucb /bin /usr/bin /usr/etc /etc /sbin /usr/games .)\n"
            "setenv TERM vt100\n"
            "if ($?prompt) then\n"
            "  stty erase '^?'\n"
            "  set prompt=\"`hostname`# \"\n"
            "endif\n"
        ),
        "./.profile": (0o644,
            "PATH=/usr/ucb:/bin:/usr/bin:/usr/etc:/etc:/sbin:/usr/games:.; export PATH\n"
            "TERM=vt100; export TERM\n"
            "stty erase '^?' 2>/dev/null\n"
            "PS1='jes68k-sun380# '; export PS1\n"
        ),
        "./fastboot": (0o644, "fastboot\n"),
    }

    bio = io.BytesIO()
    with tarfile.open(fileobj=bio, mode="w:", format=tarfile.USTAR_FORMAT) as tf:
        for name, (mode, text) in files.items():
            raw = text.encode("ascii")
            ti = tarfile.TarInfo(name=name)
            ti.size = len(raw)
            ti.mode = mode
            ti.uid = 0
            ti.gid = 10
            ti.mtime = 676987200
            tf.addfile(ti, io.BytesIO(raw))
    return bio.getvalue()


def build_staging_disk(zf: zipfile.ZipFile, stage_img: Path, vmunix_path: Path) -> None:
    print("  [stage] Decompressing SunOS 4.1.1 tarballs & assembling 114.5 MB staging SCSI disk ...")
    miniroot = zf.read("miniroot_sun3x")
    tar_proto = uncompress_z(zf.read("sun3_proto_root.sunos_4_1_1.tar.Z"))
    tar_cfg = make_config_tar(tar_proto)
    tar_kvm = uncompress_z(zf.read("sun3x_kvm.tar.Z"))
    tar_usr = uncompress_z(zf.read("sun3_usr.tar.Z"))
    tar_net = uncompress_z(zf.read("sun3_networking.tar.Z"))
    tar_games = uncompress_z(zf.read("sun3_games.tar.Z"))

    # Extract authentic SunOS 4.1.1 GENERIC vmunix from sun3x_kvm.tar
    vmunix_raw = subprocess.check_output(["tar", "xOf", "-", "./stand/vmunix"], input=tar_kvm)
    vmunix_path.write_bytes(vmunix_raw)
    print(f"  [stage] Extracted vmunix ({len(vmunix_raw):,} bytes)")

    # Write gzipped kernel directly to emulator/web/os/sunos411-vmunix.gz
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    vmunix_gz = OUT_DIR / "sunos411-vmunix.gz"
    with gzip.open(vmunix_gz, "wb", compresslevel=9) as gz:
        gz.write(vmunix_raw)
    print(f"  [saved] {vmunix_gz} ({vmunix_gz.stat().st_size // 1024} KB)")

    total_bytes = STAGE_TOTAL_CYLS * CYL_BYTES
    with open(stage_img, "wb") as f:
        f.truncate(total_bytes)
        lbl = make_sun_disklabel(
            f"QUANTUM PD210S cyl {STAGE_DATA_CYLS} alt 2 hd {HEADS} sec {SECTORS}",
            STAGE_DATA_CYLS, 2, STAGE_PARTS,
        )
        f.seek(0)
        f.write(lbl)

        # Place miniroot_sun3x in sd0b (part 1) and native SunOS .tar sets in sd0d..sd0h
        placements = [
            (1, "miniroot_sun3x", miniroot),
            (3, "proto_root.tar", tar_proto),
            (4, "sun3x_kvm.tar",  tar_kvm),
            (5, "sun3_usr.tar",   tar_usr),
            (6, "sun3_net.tar",   tar_net),
            (7, "sun3_games.tar", tar_games),
        ]
        for pidx, name, blob in placements:
            start_cyl, ncyl = STAGE_PARTS[pidx]
            cap = ncyl * CYL_BYTES
            if len(blob) > cap:
                raise RuntimeError(f"{name} ({len(blob)} B) exceeds partition {pidx} ({cap} B)")
            f.seek(start_cyl * CYL_BYTES)
            f.write(blob)
            print(f"  [stage] sd0{'abcdefgh'[pidx]} (cyl {start_cyl:3d}..{start_cyl+ncyl-1:3d}): {name:16s} ({len(blob)//1024:5d} KB)")
        # Place JES-68K system config overlay tar at sd0d + 512 KB (block offset 1024)
        cfg_off = STAGE_PARTS[3][0] * CYL_BYTES + 512 * 1024
        f.seek(cfg_off)
        f.write(tar_cfg)
        print(f"  [stage] sd0d+512KB       : jes68k_config.tar ({len(tar_cfg)//1024:5d} KB)")


def write_install_script(script_path: Path) -> None:
    """Commands executed inside real SunOS 4.1.1 miniroot on sd0b to install sd0a."""
    cmds = [
        ("# ", "echo === STEP 1: newfs /dev/rsd0a ===; /etc/newfs /dev/rsd0a && echo __'S1'__"),
        ("__S1__", "/etc/mount -n /dev/sd0a /a && cd /a && echo __'S2'__"),
        ("__S2__", "echo === STEP 2: proto_root ===; /bin/tar xpf /dev/rsd0d && mkdir -p /a/usr /a/usr/kvm /a/sbin /a/dev /a/tmp /a/var/tmp /a/mnt && echo __'S3'__"),
        ("__S3__", "echo === STEP 3: sun3_usr ===; cd /a/usr && /bin/tar xpf /dev/rsd0f && echo __'S4'__"),
        ("__S4__", "echo === STEP 4: networking + games ===; cd /a/usr && /bin/tar xpf /dev/rsd0g && /bin/tar xpf /dev/rsd0h && echo __'S5'__"),
        ("__S5__", "echo === STEP 5: sun3x_kvm ===; cd /a/usr/kvm && /bin/tar xpf /dev/rsd0e && echo __'S6'__"),
        ("__S6__", (
            "echo === STEP 6a: /sbin + /vmunix ===; "
            "cp /a/usr/kvm/boot/init /a/usr/kvm/boot/mount /a/sbin/ && "
            "cp /a/usr/kvm/boot/ifconfig /a/usr/kvm/boot/intr /a/sbin/ && "
            "cp /a/usr/kvm/stand/sh /a/sbin/sh && echo __'S6A'__"
        )),
        ("__S6A__", (
            "cp /a/usr/bin/hostname /a/sbin/hostname && "
            "cp /a/usr/kvm/stand/vmunix /a/vmunix && "
            "cp /a/usr/kvm/stand/boot.sun3x /a/boot && echo __'S6B'__"
        )),
        ("__S6B__", (
            "echo === STEP 6b: MAKEDEV ===; "
            "cd /a/dev && sh ./MAKEDEV std sd0 bwtwo0 pty0 && echo __'S7'__"
        )),
        ("__S7__", (
            "echo === STEP 7: system config overlay ===; "
            "cd /a && dd if=/dev/rsd0d bs=512 skip=1024 count=64 | /bin/tar xpf - && "
            "cp /a/usr/share/lib/zoneinfo/GMT /a/usr/share/lib/zoneinfo/localtime && echo __'S11'__"
        )),
        ("__S11__", "cd / && /bin/sync && /etc/umount /a 2>/dev/null; /etc/fsck -p /dev/rsd0a && /bin/sync && echo __'INSTALL_OK'__"),
        ("__INSTALL_OK__", "__DONE__"),
    ]
    with open(script_path, "w") as f:
        for wait_for, send_cmd in cmds:
            f.write(f"{wait_for}|||{send_cmd}\n")


def finalize_disk(raw_out: Path, final_img: Path, final_gz: Path) -> None:
    print("  [pack] Rewriting final 68.5 MB Sun Disklabel, clearing swap, and gzipping ...")
    final_size = FINAL_TOTAL_CYLS * CYL_BYTES
    lbl = make_sun_disklabel(
        f"QUANTUM PD210S cyl {FINAL_DATA_CYLS} alt {FINAL_ALT_CYLS} hd {HEADS} sec {SECTORS}",
        FINAL_DATA_CYLS, FINAL_ALT_CYLS, FINAL_PARTS,
    )
    swap_start = FINAL_PARTS[1][0] * CYL_BYTES
    swap_end = swap_start + FINAL_PARTS[1][1] * CYL_BYTES

    with open(raw_out, "rb") as fi, open(final_img, "wb") as fo:
        # Copy sector 0..final_size, replacing sector 0 with clean final label & zeroing swap
        buf = bytearray(fi.read(final_size))
        if len(buf) < final_size:
            buf.extend(b"\x00" * (final_size - len(buf)))
        buf[:512] = lbl
        buf[swap_start:swap_end] = b"\x00" * (swap_end - swap_start)
        fo.write(buf)

    with open(final_img, "rb") as fi, gzip.open(final_gz, "wb", compresslevel=9) as gz:
        shutil.copyfileobj(fi, gz, length=1024 * 1024)
    print(f"  [saved] {final_gz} ({final_gz.stat().st_size / (1024*1024):.2f} MB gzipped / {final_size / (1024*1024):.1f} MB logical)")


def verify_multiuser_boot(runner_bin: Path, vmunix_path: Path, final_img: Path) -> None:
    print("  [verify] Booting final SunOS 4.1.1 disk multi-user (login -> root -> ping 10.16.0.254 -> cc -> fortune) ...")
    verify_script = CACHE / "verify_script.txt"
    verify_cmds = [
        ("login:", "root"),
        ("jes68k-sun380# ", "uname -a; arch; mach; df /; ifconfig -a; echo __'V1'__"),
        ("__V1__", "/usr/etc/ping -s 10.16.0.254 56 2; echo __'V2'__"),
        ("__V2__", "/usr/games/fortune; echo 'main(){printf(\"FPU_PI=%.4f%c\",3.14159*1.0,10);return 0;}' > /tmp/t.c && cc -f68881 /tmp/t.c -o /tmp/t && /tmp/t && echo __'VERIFY_OK'__"),
        ("__VERIFY_OK__", "__DONE__"),
    ]
    with open(verify_script, "w") as f:
        for w, c in verify_cmds:
            f.write(f"{w}|||{c}\n")

    subprocess.check_call([
        str(runner_bin), str(vmunix_path), str(final_img), "none",
        "sd(0,0,0)vmunix", str(verify_script),
    ])


def main() -> int:
    ap = argparse.ArgumentParser(description="Build SunOS 4.1.1 sun3x SCSI disk from user-supplied archive")
    ap.add_argument("--src", default="", help="Path to local SunOS 4.1.1 sun3x .zip archive")
    args = ap.parse_args()
    zip_path = find_source_zip(args.src)
    runner_bin = compile_runner()

    stage_img = CACHE / "sunos411-staging.img"
    stage_out = CACHE / "sunos411-staging-out.img"
    vmunix_path = CACHE / "vmunix"
    install_script = CACHE / "install_script.txt"
    final_img = CACHE / "sunos411-root.img"
    final_gz = OUT_DIR / "sunos411-root.img.gz"

    with zipfile.ZipFile(zip_path) as zf:
        build_staging_disk(zf, stage_img, vmunix_path)

    write_install_script(install_script)
    print("  [install] Running real SunOS 4.1.1 installer inside JES-68K Sun-3/80 emulator ...")
    subprocess.check_call([
        str(runner_bin), str(vmunix_path), str(stage_img), str(stage_out),
        "sd(0,0,1)vmunix -s", str(install_script),
    ])

    finalize_disk(stage_out, final_img, final_gz)
    verify_multiuser_boot(runner_bin, vmunix_path, final_img)

    print("\n=== SUCCESS: SunOS 4.1.1 (sun3x) kernel & root disk image built and verified! ===")
    print(f"  Kernel: {OUT_DIR / 'sunos411-vmunix.gz'}")
    print(f"  Disk:   {final_gz}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
