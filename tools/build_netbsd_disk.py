#!/usr/bin/env python3
"""
Build a real, pre-installed 512 MB NetBSD/virt68k 11.1_STABLE FFSv2 root disk image
(emulator/web/os/netbsd-root.img.gz) using official NetBSD 11 binary sets
(base.tgz, etc.tgz, games.tgz, kern-GENERIC.tgz) and qemu-system-m68k -M virt.

The resulting sparse-friendly 512 MB disk image contains:
  - ld0a (448 MB, FFSv2): Full NetBSD 11.1_STABLE userland + /netbsd + /usr/games + pre-built /dev
  - ld0b (64 MB, swap):   Swap partition
  - Clean fast-boot /etc/rc.conf (hostname=jes68k, vioif0/vioif1 configured, vt100 console)
  - Cleanly fsck'd and unmounted so JES-68K MC68030 boots straight to login: in seconds!
"""

import gzip
import os
import pty
import select
import shutil
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CACHE = ROOT / "build" / "netbsd_cache"
OUT_DIR = ROOT / "emulator" / "web" / "os"
BASE_URL = "https://nycdn.netbsd.org/pub/NetBSD-daily/netbsd-11/latest/virt68k"

DISK_MB = 512
DISK_SECTORS = DISK_MB * 2048  # 1,048,576 sectors (512B)

FILES = {
    "netbsd-GENERIC.gz": f"{BASE_URL}/binary/kernel/netbsd-GENERIC.gz",
    "inst-ramdisk.fs":   f"{BASE_URL}/installation/ramdisks/inst-ramdisk.fs",
    "base.tgz":          f"{BASE_URL}/binary/sets/base.tgz",
    "etc.tgz":           f"{BASE_URL}/binary/sets/etc.tgz",
    "games.tgz":         f"{BASE_URL}/binary/sets/games.tgz",
    "kern-GENERIC.tgz":  f"{BASE_URL}/binary/sets/kern-GENERIC.tgz",
}


def download_file(name: str, url: str) -> Path:
    CACHE.mkdir(parents=True, exist_ok=True)
    dst = CACHE / name
    # Reuse already-staged kernel/ramdisk from emulator/web/os if present
    if name == "netbsd-GENERIC.gz" and not dst.exists() and (OUT_DIR / name).exists():
        shutil.copy2(OUT_DIR / name, dst)
    if name == "inst-ramdisk.fs" and not dst.exists() and (OUT_DIR / "inst-ramdisk.fs.gz").exists():
        print(f"  [cache] Decompressing {OUT_DIR / 'inst-ramdisk.fs.gz'} -> {dst}")
        with gzip.open(OUT_DIR / "inst-ramdisk.fs.gz", "rb") as fi, open(dst, "wb") as fo:
            shutil.copyfileobj(fi, fo)
    if dst.exists() and dst.stat().st_size > 0:
        print(f"  [cache] {name} ({dst.stat().st_size // 1024} KB)")
        return dst
    print(f"  [fetch] {url}")
    tmp = dst.with_suffix(dst.suffix + ".part")
    urllib.request.urlretrieve(url, tmp)
    tmp.rename(dst)
    print(f"  [saved] {name} ({dst.stat().st_size // 1024} KB)")
    return dst


def make_padded_raw(src: Path, dst: Path) -> int:
    """Copy file and zero-pad to 512-byte sector boundary; return exact original byte size."""
    sz = src.stat().st_size
    shutil.copy2(src, dst)
    rem = sz % 512
    if rem:
        with open(dst, "ab") as f:
            f.write(b"\x00" * (512 - rem))
    return sz


def run_qemu_install(kernel: Path, ramdisk: Path, target_img: Path, set_drives: list[tuple[str, Path, int]]) -> None:
    # NOTE: qemu-system-m68k -M virt assigns VirtIO-MMIO slots in reverse CLI order
    # (last -device lands on lowest MMIO address = ld0!). Put set drives first in reverse,
    # and target_img LAST so target_img is guaranteed to attach as ld0 (512 MB)!
    cmd = [
        "qemu-system-m68k",
        "-M", "virt",
        "-cpu", "m68040",
        "-m", "256M",
        "-nographic",
        "-no-reboot",
        # The emulator's clock always starts at 2026-12-21 10:46 UTC (jes68k_soc.c). Build the disk just
        # before that, or NetBSD boots with "clock lost N days ... CHECK AND RESET THE DATE!".
        "-rtc", "base=2026-12-21T09:00:00",
        "-kernel", str(kernel),
        "-initrd", str(ramdisk),
        "-append", "root=md0a console=tty0",
    ]
    for rev_i, (_name, path, _sz) in enumerate(reversed(set_drives), start=1):
        cmd += [
            "-drive", f"file={path},format=raw,readonly=on,if=none,id=s{rev_i}",
            "-device", f"virtio-blk-device,drive=s{rev_i}",
        ]
    cmd += [
        "-drive", f"file={target_img},format=raw,if=none,id=tgt",
        "-device", "virtio-blk-device,drive=tgt",
    ]

    master_fd, slave_fd = pty.openpty()
    proc = subprocess.Popen(cmd, stdin=slave_fd, stdout=slave_fd, stderr=slave_fd, close_fds=True)
    os.close(slave_fd)

    buf = b""

    def read_until(marker: bytes, timeout: float = 180.0) -> bytes:
        nonlocal buf
        t0 = time.time()
        while True:
            if marker in buf:
                return buf
            if time.time() - t0 > timeout:
                raise TimeoutError(f"Timed out waiting for {marker!r}; tail={buf[-800:]!r}")
            r, _, _ = select.select([master_fd], [], [], 0.2)
            if r:
                try:
                    chunk = os.read(master_fd, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                buf += chunk
                sys.stdout.buffer.write(chunk)
                sys.stdout.buffer.flush()
            elif proc.poll() is not None:
                break
        if marker not in buf:
            raise RuntimeError(f"QEMU exited before {marker!r}; tail={buf[-800:]!r}")
        return buf

    cmd_seq = 0

    def send_cmd(s: str, timeout: float = 240.0) -> None:
        nonlocal buf, cmd_seq
        cmd_seq += 1
        tag_ok = f"STEP_{cmd_seq}_PASS"
        tag_fail = f"STEP_{cmd_seq}_FAIL"
        # Break token in command text so terminal echo never false-triggers read_until()
        quoted_ok = f'"STEP"_"${{K}}"_"PASS"'
        quoted_fail = f'"STEP"_"${{K}}"_"FAIL"'
        buf = b""
        script = (
            f"K={cmd_seq}\n"
            f"(\nset -e\n{s}\n) && echo {quoted_ok} || echo {quoted_fail}\n"
        )
        # Feed the guest in small paced chunks: one big write overruns the 1 KB guest tty input
        # queue on long here-documents, and the shell then waits forever for a lost EOF line.
        data = script.encode("ascii")
        for off in range(0, len(data), 128):
            os.write(master_fd, data[off:off + 128])
            time.sleep(0.03)
        t0 = time.time()
        while True:
            if tag_ok.encode("ascii") in buf:
                return
            if tag_fail.encode("ascii") in buf:
                raise RuntimeError(f"Command step {cmd_seq} failed! tail={buf[-800:]!r}")
            if time.time() - t0 > timeout:
                raise TimeoutError(f"Timed out in step {cmd_seq}; tail={buf[-800:]!r}")
            r, _, _ = select.select([master_fd], [], [], 0.2)
            if r:
                chunk = os.read(master_fd, 4096)
                if not chunk:
                    break
                buf += chunk
                sys.stdout.buffer.write(chunk)
                sys.stdout.buffer.flush()
            elif proc.poll() is not None:
                raise RuntimeError(f"QEMU exited unexpectedly in step {cmd_seq}")

    try:
        print("  [qemu] Booting NetBSD/virt68k 11.1_STABLE installer ramdisk...")
        read_until(b"Activate the current selection", timeout=180.0)
        time.sleep(0.5)
        # Drop straight from sysinst into root /bin/sh
        os.write(master_fd, b"\x03\r")
        read_until(b"# ", timeout=30.0)
        os.write(master_fd, b"stty -echo\n")
        time.sleep(0.2)
        print("\n  [qemu] Dropped into NetBSD root shell — partitioning & formatting 512 MB ld0...")

        # Ensure /dev/ld0..ld4 device nodes exist and verify ld0 is 512 MB (1,048,576 sectors)
        a_off = 64
        b_size = 64 * 2048  # 64 MB swap = 131,072 sectors
        a_size = DISK_SECTORS - a_off - b_size  # 917,440 sectors (~448 MB)
        b_off = a_off + a_size

        send_cmd(f"""
cd /dev && sh ./MAKEDEV ld0 ld1 ld2 ld3 ld4 && cd /
disklabel ld0 | grep "total sectors: {DISK_SECTORS}"
cat > /tmp/dl.proto << 'EOF'
type: unknown
disk: JES68K-SDHC-512
label: JES68K-NETBSD11
flags:
bytes/sector: 512
sectors/track: 63
tracks/cylinder: 16
sectors/cylinder: 1008
cylinders: {DISK_SECTORS // 1008}
total sectors: {DISK_SECTORS}
rpm: 3600
interleave: 1
trackskew: 0
cylinderskew: 0
headswitch: 0
track-to-track seek: 0
drivedata: 0

8 partitions:
#        size    offset     fstype [fsize bsize cpg/sgs]
 a:   {a_size}        {a_off}     4.2BSD   2048 16384     0
 b:   {b_size}    {b_off}       swap
 c:   {DISK_SECTORS}         0     unused      0     0
EOF
disklabel -R -r ld0 /tmp/dl.proto
disklabel ld0
newfs -O 2 -b 16384 -f 2048 /dev/rld0a
mount -o async,noatime /dev/ld0a /mnt
""", timeout=120.0)

        # 2. Extract official NetBSD 11 binary sets directly from /dev/rld1c..rld4c into /mnt
        for idx, (name, _path, sz) in enumerate(set_drives, start=1):
            print(f"\n  [qemu] Extracting {name} ({sz // 1024} KB) from /dev/rld{idx}c -> /mnt ...")
            send_cmd(f"tar -xzpf /dev/rld{idx}c -C /mnt", timeout=300.0)

        # 3. Populate /mnt/dev ONCE so browser boots skip 60s MAKEDEV completely!
        print("\n  [qemu] Running /mnt/dev/MAKEDEV all ...")
        send_cmd("cd /mnt/dev && sh ./MAKEDEV all && cd /", timeout=180.0)

        # 4. Configure JES-68K /etc/fstab, /etc/rc.conf, /etc/ttys, /etc/motd, /root/.profile
        print("\n  [qemu] Configuring /etc/fstab, /etc/rc.conf, /etc/ttys, /etc/motd...")
        send_cmd(r"""
cat > /mnt/etc/fstab << 'EOF'
/dev/ld0a   /        ffs   rw,noatime     1 1
/dev/ld0b   none     swap  sw             0 0
tmpfs       /tmp     tmpfs rw,-m=1777     0 0
ptyfs       /dev/pts ptyfs rw             0 0
EOF

cat > /mnt/etc/rc.conf << 'EOF'
# JES-68K MC68030 + ECP5-85F NetBSD/virt68k 11.1_STABLE
if [ -r /etc/defaults/rc.conf ]; then
    . /etc/defaults/rc.conf
fi
rc_configured=YES
hostname="jes68k"
no_swap=NO
savecore=NO
clear_tmp=NO
virecover=NO
update_motd=NO
newsyslog=NO
postfix=NO
makemandb=NO
sshd=NO
cron=NO
syslogd=NO
inetd=NO
wscons=NO
random_seed=NO
certctl=NO
mdnsd=NO
dhcpcd=NO
cgd=NO
ccd=NO
raidframe=NO
lvm=NO
quota=NO
envsys=NO
powerd=NO
ip6mode=host
ifconfig_vioif0="10.16.0.1/24 up"
ifconfig_vioif1="10.16.1.1/24 up"
EOF

# Save stock /etc/rc to /etc/rc.full and install a lean fast-boot /etc/rc so MC68030
# reaches multi-user login: in ~8 seconds in Chrome WASM (instead of parsing 160 unused rc.d scripts!)
cp /mnt/etc/rc /mnt/etc/rc.full
cat > /mnt/etc/rc << 'EOF'
#!/bin/sh
# JES-68K Fast Multi-User NetBSD 11.1_STABLE startup (stock rc saved at /etc/rc.full)
export PATH=/sbin:/bin:/usr/sbin:/usr/bin
umask 022
echo "Checking root filesystem..."
fsck -p /dev/rld0a
mount -u -o rw,noatime /
mount -a -t nonfs
swapon -a
hostname jes68k
ifconfig lo0 inet 127.0.0.1 up
ifconfig vioif0 inet 10.16.0.1/24 up
ifconfig vioif1 inet 10.16.1.1/24 up
route add default 10.16.0.254 >/dev/null 2>&1 || true
sysctl -w ddb.onpanic=0 >/dev/null 2>&1 || true
date
exit 0
EOF
chmod 644 /mnt/etc/rc

# Pre-build services.cdb and dev.cdb ONCE so /etc/rc.full (if ever used) is also fast
chroot /mnt /usr/sbin/services_mkdb -q -o /var/db/services.cdb /etc/services
chroot /mnt /usr/sbin/dev_mkdb -o /var/run/dev.cdb
chroot /mnt /usr/sbin/dev_mkdb -c -o /var/run/dev.db 2>/dev/null || true
ls -lh /mnt/etc/rc /mnt/etc/rc.full /mnt/var/db/services.cdb /mnt/var/run/dev.cdb

cat > /mnt/etc/hosts << 'EOF'
::1             localhost localhost.
127.0.0.1       localhost localhost.
10.16.0.1       jes68k
10.16.0.254     gw0 gw.jes68k.local jes68k.local
10.16.1.254     gw1
EOF

cat > /mnt/etc/mygate << 'EOF'
10.16.0.254
EOF

cat > /mnt/etc/resolv.conf << 'EOF'
nameserver 10.16.0.254
search jes68k.local
EOF

cat > /mnt/etc/ttys << 'EOF'
console "/usr/libexec/getty Pc"         vt100   on secure
constty "/usr/libexec/getty Pc"         vt100   off secure
ttyE0   "/usr/libexec/getty Pc"         wsvt25  off secure
EOF

cat > /mnt/etc/motd << 'EOF'

  ========================================================================
   MODEL JES-68K    |  Motorola MC68030 + PMMU + MC68882 FPU  |  128MB RAM
   NetBSD/virt68k 11.1_STABLE  |  512MB VirtIO ld0  |  Dual 100M vioif0/1
  ========================================================================

  Try: uname -a | df -h | ifconfig -a | ping -c 2 10.16.0.254 | ftp -o - http://10.16.0.254/
       dhcpcd vioif0 | /usr/games/fortune | /usr/games/worms -d 50 | /usr/games/tetris

EOF

cat > /mnt/root/.profile << 'EOF'
export PATH=/sbin:/usr/sbin:/bin:/usr/bin:/usr/pkg/sbin:/usr/pkg/bin:/usr/local/sbin:/usr/local/bin:/usr/games
export TERM=vt100
export BLOCKSIZE=1k
export PS1='jes68k# '
export EDITOR=vi
export PAGER=more
EOF

ls -lh /mnt /mnt/netbsd /mnt/dev/console /mnt/usr/games/fortune
df -h /mnt
""", timeout=60.0)

        # 5. Clean unmount + fsck so boot is 100% clean and instant!
        print("\n  [qemu] Unmounting & running fsck_ffs -fy /dev/rld0a ...")
        send_cmd("""
sync
umount /mnt
fsck_ffs -fy /dev/rld0a
sync
""", timeout=120.0)

        # Clean halt
        os.write(master_fd, b"halt -p\n")
        try:
            proc.wait(timeout=30.0)
        except subprocess.TimeoutExpired:
            proc.terminate()
            proc.wait(timeout=10.0)
    finally:
        os.close(master_fd)
        if proc.poll() is None:
            proc.kill()
            proc.wait()


def main() -> None:
    print("=== Building Pre-Installed 512 MB NetBSD/virt68k 11.1_STABLE Root Disk Image ===")
    paths = {name: download_file(name, url) for name, url in FILES.items()}

    # Decompress kernel for QEMU
    kernel_raw = CACHE / "netbsd-GENERIC"
    if not kernel_raw.exists():
        with gzip.open(paths["netbsd-GENERIC.gz"], "rb") as fi, open(kernel_raw, "wb") as fo:
            shutil.copyfileobj(fi, fo)

    # Create padded raw carrier disks for each official NetBSD set
    set_names = ["base.tgz", "etc.tgz", "games.tgz", "kern-GENERIC.tgz"]
    set_drives = []
    for name in set_names:
        padded = CACHE / (name + ".raw")
        sz = make_padded_raw(paths[name], padded)
        set_drives.append((name, padded, sz))

    # Create fresh 512 MB sparse target image
    raw_img = CACHE / "netbsd-root.img"
    if raw_img.exists():
        raw_img.unlink()
    with open(raw_img, "wb") as f:
        f.truncate(DISK_SECTORS * 512)

    run_qemu_install(kernel_raw, paths["inst-ramdisk.fs"], raw_img, set_drives)

    # Compress to emulator/web/os/netbsd-root.img.gz
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    out_gz = OUT_DIR / "netbsd-root.img.gz"
    print(f"\n  [pack] Compressing 512 MB sparse FFSv2 image -> {out_gz} ...")
    subprocess.run(["gzip", "-6", "-c", str(raw_img)], stdout=open(out_gz, "wb"), check=True)
    sz_mb = out_gz.stat().st_size / (1024 * 1024)
    print(f"  [DONE] Built {out_gz} ({sz_mb:.1f} MB gzipped -> 512 MB virtual ld0 microSD!)")

    # Clean up temporary padded carriers and uncompressed 512 MB raw image
    for _, p, _ in set_drives:
        p.unlink(missing_ok=True)
    raw_img.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
