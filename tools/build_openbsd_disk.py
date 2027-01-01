#!/usr/bin/env python3
"""
Build a genuine, pre-installed OpenBSD 5.5 (mvme68k / Motorola MVME147) SCSI
root disk image and GENERIC kernel for the JES-68K emulator:

  - emulator/web/os/openbsd55-bsd.gz       (~1.1 MB, official OpenBSD 5.5 GENERIC)
  - emulator/web/os/openbsd55-root.img.gz  (~55 MB, 256 MB sparse-friendly FFS)

Uses our own native C11 JES-68K MVME147 emulator to boot official OpenBSD 5.5
`bsd.rd`, partition `sd0` with OpenBSD's native `disklabel`, run `newfs`,
extract authentic `base55.tgz`, `etc55.tgz`, `game55.tgz` + `/bsd` via WD33C93B
SCSI DMA from a staging `sd1` target, build `/dev`, configure fast multi-user
startup + Am7990 LANCE `le0` Ethernet (10.16.0.10/24 -> GW 10.16.0.254), `fsck`
cleanly, and verify full multi-user boot + `ping` + HTTP fetch!

NOTE: Resulting binary images under emulator/web/os/*.gz are gitignored.
"""

import gzip
import os
import shutil
import subprocess
import sys
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CACHE = ROOT / "build" / "openbsd_cache"
OUT_DIR = ROOT / "emulator" / "web" / "os"

MIRRORS = [
    "https://mirror.math.princeton.edu/pub/OpenBSD/5.5/mvme68k",
    "https://ftp.lysator.liu.se/pub/OpenBSD/5.5/mvme68k",
    "https://ftp.yandex.ru/pub/OpenBSD/5.5/mvme68k",
]

FILES = ["bsd", "bsd.rd", "base55.tgz", "etc55.tgz", "game55.tgz"]

DISK_MB = 256
DISK_SECTORS = DISK_MB * 2048        # 524,288 sectors (512 B)
PART_A_OFF = 64                      # Leave sector 0..63 for MVME disklabel/bootxx
PART_A_SECS = 224 * 2048 - 64        # 458,688 sectors (~224 MB root FFS)
PART_B_OFF = 224 * 2048              # 458,752
PART_B_SECS = 32 * 2048              # 65,536 sectors (32 MB swap)

CHUNK_ALIGN = 65536                  # 64 KB alignment for fast dd bs=65536


def fetch_file(name: str) -> Path:
    CACHE.mkdir(parents=True, exist_ok=True)
    dst = CACHE / name
    if dst.exists() and dst.stat().st_size > 0:
        print(f"  [cache] {name} ({dst.stat().st_size / 1048576:.2f} MB)")
        return dst
    part = dst.with_suffix(dst.suffix + ".part")
    last_err = None
    for base in MIRRORS:
        url = f"{base}/{name}"
        print(f"  [fetch] {url}")
        try:
            urllib.request.urlretrieve(url, part)
            part.rename(dst)
            print(f"  [saved] {name} ({dst.stat().st_size / 1048576:.2f} MB)")
            return dst
        except Exception as e:
            last_err = e
            if part.exists():
                part.unlink()
    raise RuntimeError(f"Failed to download {name}: {last_err}")


def build_staging_sd1() -> tuple[Path, dict[str, tuple[int, int, int]]]:
    """Decompress base55/etc55/game55 + bsd into a single 64KB-aligned staging sd1 image."""
    stage_path = CACHE / "stage_sd1.img"
    layout: dict[str, tuple[int, int, int]] = {}
    items = [
        ("base55.tar", CACHE / "base55.tgz", True),
        ("etc55.tar",  CACHE / "etc55.tgz",  True),
        ("game55.tar", CACHE / "game55.tgz", True),
        ("bsd",        CACHE / "bsd",        False),
    ]
    print("  [stage] Building uncompressed staging image stage_sd1.img ...")
    offset = 0
    with open(stage_path, "wb") as out:
        for key, src, is_gz in items:
            assert offset % CHUNK_ALIGN == 0
            start_off = offset
            written = 0
            if is_gz:
                with gzip.open(src, "rb") as fi:
                    while True:
                        chunk = fi.read(1 << 20)
                        if not chunk:
                            break
                        out.write(chunk)
                        written += len(chunk)
            else:
                data = src.read_bytes()
                out.write(data)
                written = len(data)
            rem = written % CHUNK_ALIGN
            pad = (CHUNK_ALIGN - rem) if rem else 0
            if pad:
                out.write(b"\x00" * pad)
            offset += written + pad
            layout[key] = (start_off, written, (written + CHUNK_ALIGN - 1) // CHUNK_ALIGN)
            print(f"    {key:12s}: off=0x{start_off:08X}  exact={written:10d} B  blocks64k={layout[key][2]}")
    print(f"  [stage] stage_sd1.img ready ({offset / 1048576:.1f} MB)")
    return stage_path, layout


def compile_runner() -> Path:
    runner_c = CACHE / "mvme147_runner.c"
    runner_bin = CACHE / "mvme147_runner"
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

    runner_c.write_text(r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include "jes68k_emu.h"
#include "m68k.h"

static uint8_t *slurp(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(buf); return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

static bool save_sparse_disk(const jes68k_emu_t *emu, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return false; }
    static uint8_t zero_chunk[JES68K_DISK_CHUNK_SIZE];
    uint64_t total_bytes = emu->blk.disk_sectors * 512ull;
    uint64_t pos = 0ull;
    for (uint32_t i = 0u; i < emu->blk.disk_num_chunks && pos < total_bytes; i++) {
        uint64_t rem = total_bytes - pos;
        size_t n = (rem < JES68K_DISK_CHUNK_SIZE) ? (size_t)rem : JES68K_DISK_CHUNK_SIZE;
        const uint8_t *src = (emu->blk.disk_chunks && emu->blk.disk_chunks[i])
                             ? emu->blk.disk_chunks[i] : zero_chunk;
        if (fwrite(src, 1, n, f) != n) { fclose(f); return false; }
        pos += n;
    }
    fclose(f);
    return true;
}

static bool load_disk_into_sparse(jes68k_emu_t *emu, const char *path, uint64_t sectors) {
    if (!jes68k_emu_attach_sparse_disk(emu, sectors)) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return true; /* Fresh blank disk */
    uint8_t buf[65536];
    uint64_t off = 0ull;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        bool nonzero = false;
        for (size_t i = 0; i < n; i++) { if (buf[i]) { nonzero = true; break; } }
        if (nonzero) jes68k_emu_disk_write_bytes(emu, off, buf, n);
        off += n;
    }
    fclose(f);
    return true;
}

static char g_acc[65536];
static size_t g_acc_len = 0;

static void drain_tty(jes68k_emu_t *emu) {
    uint8_t out[4096];
    size_t n;
    while ((n = jes68k_emu_tty_drain_tx(emu, out, sizeof(out))) > 0) {
        fwrite(out, 1, n, stdout);
        fflush(stdout);
        if (g_acc_len + n >= sizeof(g_acc) - 1) {
            size_t keep = sizeof(g_acc) / 2;
            memmove(g_acc, g_acc + g_acc_len - keep, keep);
            g_acc_len = keep;
        }
        memcpy(g_acc + g_acc_len, out, n);
        g_acc_len += n;
        g_acc[g_acc_len] = '\0';
    }
}

static bool wait_for(jes68k_emu_t *emu, const char *marker, int max_steps) {
    for (int s = 0; s < max_steps; s++) {
        if (marker && strstr(g_acc, marker)) return true;
        if (emu->sys_halted) return (marker == NULL);
        jes68k_emu_step_cycles(emu, 3000000u); /* 0.1s simulated */
        drain_tty(emu);
    }
    return marker ? (strstr(g_acc, marker) != NULL) : emu->sys_halted;
}

static void push_paced(jes68k_emu_t *emu, const char *s) {
    /* Pace input in 128-byte chunks so Z8530 512-byte RX FIFO & OpenBSD tty input buffer never overflow */
    size_t len = strlen(s);
    size_t pos = 0;
    while (pos < len) {
        size_t chunk = len - pos;
        if (chunk > 64) chunk = 64;
        for (size_t i = 0; i < chunk; i++) {
            jes68k_emu_tty_push_rx(emu, (uint8_t)s[pos + i]);
        }
        pos += chunk;
        jes68k_emu_step_cycles(emu, 300000u);
        drain_tty(emu);
    }
}

int main(int argc, char **argv) {
    const char *kernel_path = NULL;
    const char *sd0_in = NULL;
    const char *sd0_out = NULL;
    const char *sd1_path = NULL;
    const char *script_path = NULL;
    uint64_t sd0_sectors = 524288ull;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--kernel") && i + 1 < argc) kernel_path = argv[++i];
        else if (!strcmp(argv[i], "--sd0-in") && i + 1 < argc) sd0_in = argv[++i];
        else if (!strcmp(argv[i], "--sd0-out") && i + 1 < argc) sd0_out = argv[++i];
        else if (!strcmp(argv[i], "--sd1") && i + 1 < argc) sd1_path = argv[++i];
        else if (!strcmp(argv[i], "--script") && i + 1 < argc) script_path = argv[++i];
        else if (!strcmp(argv[i], "--sectors") && i + 1 < argc) sd0_sectors = strtoull(argv[++i], NULL, 10);
    }
    if (!kernel_path || !script_path) {
        fprintf(stderr, "Usage: %s --kernel <elf> --script <file> [--sd0-in f] [--sd0-out f] [--sd1 f]\n", argv[0]);
        return 2;
    }

    size_t klen = 0;
    uint8_t *kbuf = slurp(kernel_path, &klen);
    if (!kbuf) return 1;

    jes68k_emu_t *emu = (jes68k_emu_t *)calloc(1, sizeof(*emu));
    if (!emu || !jes68k_emu_init(emu)) return 1;

    if (sd0_in) {
        if (!load_disk_into_sparse(emu, sd0_in, sd0_sectors)) return 1;
    } else {
        if (!jes68k_emu_attach_sparse_disk(emu, sd0_sectors)) return 1;
    }

    int sd1_fd = -1;
    void *sd1_map = MAP_FAILED;
    size_t sd1_sz = 0;
    if (sd1_path) {
        sd1_fd = open(sd1_path, O_RDONLY);
        if (sd1_fd < 0) { perror(sd1_path); return 1; }
        struct stat st;
        fstat(sd1_fd, &st);
        sd1_sz = (size_t)st.st_size;
        sd1_map = mmap(NULL, sd1_sz, PROT_READ, MAP_PRIVATE, sd1_fd, 0);
        if (sd1_map == MAP_FAILED) { perror("mmap sd1"); return 1; }
        emu->mvme.sd1_data    = (const uint8_t *)sd1_map;
        emu->mvme.sd1_sectors = (uint64_t)(sd1_sz / 512u);
    }

    if (!jes68k_mvme147_boot_elf(emu, kbuf, klen, 0u)) {
        fprintf(stderr, "jes68k_mvme147_boot_elf failed\n");
        return 1;
    }

    /* Script format: lines starting with
     *   WAIT <max_steps> <marker>
     *   SEND <text with \n>
     *   HALT <max_steps>
     */
    FILE *sf = fopen(script_path, "r");
    if (!sf) { perror(script_path); return 1; }
    char line[8192];
    int rc = 0;
    while (fgets(line, sizeof(line), sf)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l-1] == '\n' || line[l-1] == '\r')) line[--l] = '\0';
        if (l == 0 || line[0] == '#') continue;

        if (!strncmp(line, "WAIT ", 5)) {
            int steps = 200;
            char *p = line + 5;
            steps = (int)strtol(p, &p, 10);
            while (*p == ' ') p++;
            if (!wait_for(emu, p, steps)) {
                fprintf(stderr, "\n[ERROR] Timeout waiting for '%s' (PC=0x%08X cyc=%llu)\n",
                        p, m68k_get_reg(NULL, M68K_REG_PC), (unsigned long long)emu->total_cycles);
                rc = 1;
                break;
            }
            g_acc_len = 0;
            g_acc[0] = '\0';
        } else if (!strncmp(line, "SEND ", 5)) {
            char decoded[8192];
            size_t di = 0;
            for (const char *p = line + 5; *p && di < sizeof(decoded) - 2; p++) {
                if (p[0] == '\\' && p[1] == 'n') { decoded[di++] = '\n'; p++; }
                else if (p[0] == '\\' && p[1] == 'r') { decoded[di++] = '\r'; p++; }
                else decoded[di++] = *p;
            }
            decoded[di] = '\0';
            push_paced(emu, decoded);
        } else if (!strncmp(line, "HALT ", 5)) {
            int steps = atoi(line + 5);
            if (!wait_for(emu, NULL, steps)) {
                fprintf(stderr, "\n[WARN] Did not halt within %d steps (PC=0x%08X)\n",
                        steps, m68k_get_reg(NULL, M68K_REG_PC));
            }
        }
    }
    fclose(sf);

    fprintf(stderr, "\n[RUNNER] rc=%d cyc=%llu irqs=%u le_tx=%u le_rx=%u blk_r=%u blk_w=%u alloc_chunks=%u\n",
            rc, (unsigned long long)emu->total_cycles, emu->irqs_taken,
            emu->mvme.lance.tx_packets, emu->mvme.lance.rx_packets,
            emu->blk.sectors_read, emu->blk.sectors_written, emu->blk.disk_alloc_chunks);

    if (rc == 0 && sd0_out) {
        if (!save_sparse_disk(emu, sd0_out)) {
            fprintf(stderr, "[ERROR] Failed to write %s\n", sd0_out);
            rc = 1;
        }
    }

    if (sd1_map != MAP_FAILED) munmap(sd1_map, sd1_sz);
    if (sd1_fd >= 0) close(sd1_fd);
    jes68k_emu_destroy(emu);
    free(emu);
    free(kbuf);
    return rc;
}
''')

    # the processor's files include each other, so one change concerns all of them
    newest = max(p.stat().st_mtime for p in (ROOT / "emulator/third_party/musashi").rglob("*.[ch]"))
    objs = []
    for src in musashi_srcs:
        obj = obj_dir / (Path(src).stem + ".o")
        objs.append(str(obj))
        if not obj.exists() or obj.stat().st_mtime < newest:
            subprocess.check_call([
                cc, "-O3", "-std=c11",
                f"-I{ROOT}/emulator/include",
                f"-I{ROOT}/emulator/third_party/musashi",
                '-DMUSASHI_CNF="jes68k_m68kconf.h"',
                "-c", str(ROOT / src), "-o", str(obj),
            ])

    cmd = [
        cc, "-O3", "-Wall", "-Wextra", "-Werror", "-std=c11",
        f"-I{ROOT}/emulator/include",
        f"-I{ROOT}/emulator/third_party/musashi",
        f"-I{ROOT}/boot/m68k_bootrom",
        f"-I{ROOT}/firmware/rp2350_sysctrl/include",
        '-DMUSASHI_CNF="jes68k_m68kconf.h"',
        *[str(ROOT / s) for s in emu_srcs],
        str(runner_c),
        *objs,
        "-lm", "-o", str(runner_bin),
    ]
    subprocess.check_call(cmd)
    return runner_bin


def build_install_script(layout: dict[str, tuple[int, int, int]]) -> Path:
    base_skip = layout["base55.tar"][0] // CHUNK_ALIGN
    base_cnt  = layout["base55.tar"][2]
    etc_skip  = layout["etc55.tar"][0] // CHUNK_ALIGN
    etc_cnt   = layout["etc55.tar"][2]
    game_skip = layout["game55.tar"][0] // CHUNK_ALIGN
    game_cnt  = layout["game55.tar"][2]
    bsd_skip512 = layout["bsd"][0] // 512
    bsd_cnt512  = (layout["bsd"][1] + 511) // 512

    lines = [
        "WAIT 400 (S)hell?",
        "SEND s\\n",
        "WAIT 200 # ",
        # 1. Partition sd0 with OpenBSD's native Motorola MVME disklabel ('z' clears spoofed parts first)
        f"SEND disklabel -E sd0 << 'EOD'\\nz\\na a\\n{PART_A_OFF}\\n{PART_A_SECS}\\n4.2BSD\\na b\\n{PART_B_OFF}\\n{PART_B_SECS}\\nswap\\np\\nw\\nq\\nEOD\\n",
        "WAIT 200 # ",
        "SEND echo STEP1\"_\"LABEL\"_\"OK\\n",
        "WAIT 50 STEP1_LABEL_OK",
        # 2. Format sd0a with FFS and mount async for fast extraction
        "SEND newfs -O 1 /dev/rsd0a && mount -o async,noatime /dev/sd0a /mnt && echo STEP2\"_\"FS\"_\"OK\\n",
        "WAIT 400 STEP2_FS_OK",
        # 3. Create /dev/sd1 device node inside ramdisk
        "SEND (cd /dev && sh MAKEDEV sd1) && ls -l /dev/rsd1c && echo STEP3\"_\"DEV\"_\"OK\\n",
        "WAIT 100 STEP3_DEV_OK",
        # 4. Extract base55.tar, etc55.tar, game55.tar via 64KB DMA transfers
        f"SEND dd if=/dev/rsd1c bs=65536 skip={base_skip} count={base_cnt} | tar -xpf - -C /mnt && echo STEP4\"_\"BASE\"_\"OK\\n",
        "WAIT 6000 STEP4_BASE_OK",
        f"SEND dd if=/dev/rsd1c bs=65536 skip={etc_skip} count={etc_cnt} | tar -xpf - -C /mnt && echo STEP5\"_\"ETC\"_\"OK\\n",
        "WAIT 600 STEP5_ETC_OK",
        f"SEND dd if=/dev/rsd1c bs=65536 skip={game_skip} count={game_cnt} | tar -xpf - -C /mnt && echo STEP6\"_\"GAME\"_\"OK\\n",
        "WAIT 600 STEP6_GAME_OK",
        # 5. Copy GENERIC /bsd kernel onto /mnt/bsd
        f"SEND dd if=/dev/rsd1c bs=512 skip={bsd_skip512} count={bsd_cnt512} of=/mnt/bsd && chmod 644 /mnt/bsd && echo STEP7\"_\"BSD\"_\"OK\\n",
        "WAIT 400 STEP7_BSD_OK",
        # 6. Build /mnt/dev device nodes
        "SEND (cd /mnt/dev && sh MAKEDEV std sd0 rd0 pty0 bpf pf random) && echo STEP8\"_\"MAKEDEV\"_\"OK\\n",
        "WAIT 600 STEP8_MAKEDEV_OK",
        # 7. Configure OpenBSD 5.5 networking, fstab, console, fast rc.conf.local, motd
        "SEND cat > /mnt/etc/fstab << 'EOF'\\n/dev/sd0a / ffs rw 1 1\\n/dev/sd0b none swap sw 0 0\\nEOF\\n",
        "WAIT 50 # ",
        "SEND echo jes68k.local > /mnt/etc/myname\\n",
        "WAIT 50 # ",
        "SEND echo 'inet 10.16.0.10 255.255.255.0 NONE' > /mnt/etc/hostname.le0 && chmod 640 /mnt/etc/hostname.le0\\n",
        "WAIT 50 # ",
        "SEND echo 10.16.0.254 > /mnt/etc/mygate\\n",
        "WAIT 50 # ",
        "SEND cat > /mnt/etc/resolv.conf << 'EOF'\\nnameserver 10.16.0.254\\nlookup file bind\\nEOF\\n",
        "WAIT 50 # ",
        "SEND cat > /mnt/etc/hosts << 'EOF'\\n127.0.0.1 localhost\\n::1 localhost\\n10.16.0.10 jes68k.local jes68k\\n10.16.0.254 gateway gw.jes68k.local\\nEOF\\n",
        "WAIT 50 # ",
        "SEND cat > /mnt/etc/rc.conf.local << 'EOF'\\nsshd_flags=NO\\nsendmail_flags=NO\\nsmtpd_flags=NO\\nntpd_flags=NO\\nsndiod_flags=NO\\npf=NO\\npflogd_flags=NO\\nspamlogd_flags=NO\\nsavecore_flags=NO\\ncheck_quotas=NO\\naccounting=NO\\ncron_flags=NO\\nsyslogd_flags=NO\\nEOF\\n",
        "WAIT 50 # ",
        # OpenBSD 5.5 mvme68k/dev/zs.c checks exact real_bps == bps against 5 MHz PCLK (156250/16 = 9765 bps)!
        "SEND cat >> /mnt/etc/gettytab << 'EOF'\\n\\nmvme147|MVME147-console:sp#9765:\\nEOF\\n",
        "WAIT 50 # ",
        "SEND cat > /mnt/etc/ttys << 'EOF'\\nconsole \"/usr/libexec/getty mvme147\" vt100 on secure\\nttya \"/usr/libexec/getty mvme147\" unknown off secure\\nttyb \"/usr/libexec/getty mvme147\" unknown off\\nEOF\\n",
        "WAIT 50 # ",
        "SEND cat > /mnt/etc/motd << 'EOF'\\nOpenBSD 5.5 (GENERIC) on JES-68K / Motorola MVME147 (MC68030 + MC68882)\\n\\n  Ethernet le0: 10.16.0.10/24  GW: 10.16.0.254 (Am7990 LANCE)\\n  Try: uname -a | dmesg | ping -c 3 10.16.0.254 | ftp -o - http://10.16.0.254/\\n       fortune | tetris | mg | ksh\\nEOF\\n",
        "WAIT 50 # ",
        # Pre-populate host key placeholders so /etc/rc make_keys() skips slow 2048-bit RSA/SSH keygen on 25MHz 68030
        "SEND mkdir -p /mnt/etc/isakmpd/private /mnt/etc/iked/private /mnt/etc/ssh && for f in /mnt/etc/isakmpd/private/local.key /mnt/etc/iked/private/local.key /mnt/etc/ssh/ssh_host_key /mnt/etc/ssh/ssh_host_rsa_key /mnt/etc/ssh/ssh_host_dsa_key /mnt/etc/ssh/ssh_host_ecdsa_key /mnt/etc/ssh/ssh_host_ed25519_key; do : > $f; chmod 600 $f; done && echo 'PATH=$PATH:/usr/games; export PATH' >> /mnt/root/.profile\\n",
        "WAIT 100 # ",
        # Ensure clean tmp permissions & no slow rc.firsttime
        "SEND chmod 1777 /mnt/tmp /mnt/var/tmp && rm -f /mnt/etc/rc.firsttime && echo STEP9\"_\"CFG\"_\"OK\\n",
        "WAIT 100 STEP9_CFG_OK",
        # 8. Unmount cleanly & fsck so first real boot skips fsck!
        "SEND /mnt/bin/sync && umount /mnt && fsck_ffs -fy /dev/rsd0a && echo STEP10\"_\"INSTALL\"_\"DONE\\n",
        "WAIT 800 STEP10_INSTALL_DONE",
        "SEND halt\\n",
        "WAIT 200 System halted.",
    ]
    script_path = CACHE / "install_script.txt"
    script_path.write_text("\n".join(lines) + "\n")
    return script_path


def build_verify_script() -> Path:
    lines = [
        "WAIT 2000 login:",
        "SEND root\\n",
        "WAIT 200 Password:",
        "SEND \\n",
        "WAIT 400 # ",
        "SEND uname -a && df -h && ifconfig le0 && echo VERIFY\"_\"SYS\"_\"OK\\n",
        "WAIT 400 VERIFY_SYS_OK",
        "SEND ping -c 3 10.16.0.254 && ftp -o - http://10.16.0.254/ && echo VERIFY\"_\"NET\"_\"OK\\n",
        "WAIT 400 VERIFY_NET_OK",
        "SEND halt\\n",
        "WAIT 200 System halted.",
    ]
    script_path = CACHE / "verify_script.txt"
    script_path.write_text("\n".join(lines) + "\n")
    return script_path


def main() -> int:
    print("=== JES-68K OpenBSD 5.5 (mvme68k / MVME147) Pre-Installed Disk Builder ===")
    for name in FILES:
        fetch_file(name)

    stage_sd1, layout = build_staging_sd1()
    runner = compile_runner()

    raw_img = CACHE / "openbsd55-root.img"
    if raw_img.exists():
        raw_img.unlink()

    print("\n=== Phase 1: Booting OpenBSD 5.5 bsd.rd and Installing onto 256 MB sd0 ===")
    install_script = build_install_script(layout)
    subprocess.check_call([
        str(runner),
        "--kernel", str(CACHE / "bsd.rd"),
        "--sd1", str(stage_sd1),
        "--sd0-out", str(raw_img),
        "--sectors", str(DISK_SECTORS),
        "--script", str(install_script),
    ])

    print("\n=== Phase 2: Verifying Multi-User OpenBSD 5.5 GENERIC Boot + LANCE Networking ===")
    verify_script = build_verify_script()
    subprocess.check_call([
        str(runner),
        "--kernel", str(CACHE / "bsd"),
        "--sd0-in", str(raw_img),
        "--sd0-out", str(raw_img),
        "--sectors", str(DISK_SECTORS),
        "--script", str(verify_script),
    ])

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    out_bsd = OUT_DIR / "openbsd55-bsd.gz"
    out_img = OUT_DIR / "openbsd55-root.img.gz"

    print(f"\n=== Phase 3: Compressing Output Images to {OUT_DIR} ===")
    with open(CACHE / "bsd", "rb") as fi, gzip.open(out_bsd, "wb", compresslevel=9) as fo:
        shutil.copyfileobj(fi, fo)
    with open(raw_img, "rb") as fi, gzip.open(out_img, "wb", compresslevel=6) as fo:
        shutil.copyfileobj(fi, fo)

    print(f"  [PASS] {out_bsd} ({out_bsd.stat().st_size / 1048576:.2f} MB)")
    print(f"  [PASS] {out_img} ({out_img.stat().st_size / 1048576:.2f} MB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
