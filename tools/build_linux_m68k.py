#!/usr/bin/env python3
"""
Reproducible MC68030 Linux 6.12 LTS + Static BusyBox 1.36.1 Builder for JES-16 (jes68k)
=======================================================================================
Builds:
  - emulator/web/os/linux-vmlinux.gz      : Pure Motorola MC68030 + PMMU + MC68882 FPU
                                            Linux 6.12.22-jes16 (CONFIG_VIRT + CONFIG_M68030)
                                            with Goldfish PIC/RTC/TTY & VirtIO-blk/net drivers
  - emulator/web/os/linux-initrd.cpio.gz  : Statically linked MC68030 BusyBox 1.36.1 rootfs

Can run either locally with Docker (default, `--local`) or on a remote Linux build host over SSH
(`--ssh user@build-host`).
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT_DIR = ROOT / "emulator" / "web" / "os"

DOCKERFILE = """\
FROM --platform=linux/amd64 debian:bookworm-slim
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \\
    build-essential gcc-m68k-linux-gnu libc6-dev-m68k-cross \\
    bc bison flex libelf-dev libssl-dev cpio e2fsprogs gzip bzip2 xz-utils kmod file python3 ca-certificates curl \\
 && rm -rf /var/lib/apt/lists/*
"""

BUILD_SCRIPT = r"""#!/bin/bash
set -euo pipefail
JOBS=$(nproc)

if [ ! -d /work/linux-6.12 ]; then
    curl -fsSL https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.12.22.tar.xz | tar -xJ -C /work
    mv /work/linux-6.12.22 /work/linux-6.12
fi
if [ ! -d /work/busybox-1.36.1 ]; then
    curl -fsSL https://busybox.net/downloads/busybox-1.36.1.tar.bz2 | tar -xj -C /work
fi

echo "==> Building MC68030 Linux 6.12.22-jes16 kernel ($JOBS cores)..."
cd /work/linux-6.12
sed -i 's/^\tselect M68040/\t# JES-16: allow MC68030 or MC68040/' arch/m68k/Kconfig.machine
make ARCH=m68k CROSS_COMPILE=m68k-linux-gnu- virt_defconfig >/dev/null
cat >> .config <<'KCFG'
CONFIG_LOCALVERSION="-jes16"
CONFIG_M68030=y
# CONFIG_M68040 is not set
# CONFIG_M68060 is not set
# CONFIG_M68020 is not set
CONFIG_M68KFPU_EMU=n
CONFIG_BLK_DEV_INITRD=y
CONFIG_RD_GZIP=y
CONFIG_DEVTMPFS=y
CONFIG_DEVTMPFS_MOUNT=y
CONFIG_EXT4_FS=y
CONFIG_EXT4_USE_FOR_EXT2=y
CONFIG_TMPFS=y
CONFIG_PROC_FS=y
CONFIG_SYSFS=y
CONFIG_BINFMT_ELF=y
CONFIG_BINFMT_SCRIPT=y
CONFIG_VIRTIO_MMIO=y
CONFIG_VIRTIO_BLK=y
CONFIG_VIRTIO_NET=y
CONFIG_GOLDFISH_TTY=y
CONFIG_GOLDFISH_TIMER=y
CONFIG_RTC_DRV_GOLDFISH=y
CONFIG_EARLY_PRINTK=y
CONFIG_PRINTK_TIME=n
# CONFIG_DRM is not set
# CONFIG_SOUND is not set
# CONFIG_SCSI is not set
# CONFIG_NET_9P is not set
# CONFIG_9P_FS is not set
# CONFIG_ISO9660_FS is not set
# CONFIG_UDF_FS is not set
# CONFIG_VIRTIO_INPUT is not set
# CONFIG_VIRTIO_CONSOLE is not set
# CONFIG_HW_RANDOM_VIRTIO is not set
# CONFIG_CGROUPS is not set
# CONFIG_DEBUG_INFO is not set
KCFG
yes "" | make ARCH=m68k CROSS_COMPILE=m68k-linux-gnu- oldconfig >/dev/null
make -j"$JOBS" ARCH=m68k CROSS_COMPILE=m68k-linux-gnu- vmlinux
m68k-linux-gnu-strip --strip-debug vmlinux -o /work/vmlinux-jes16
gzip -9 -c /work/vmlinux-jes16 > /work/linux-vmlinux.gz

echo "==> Building static MC68030 BusyBox 1.36.1 & initramfs..."
cd /work/busybox-1.36.1
make ARCH=m68k CROSS_COMPILE=m68k-linux-gnu- defconfig >/dev/null
sed -i 's/# CONFIG_STATIC is not set/CONFIG_STATIC=y/' .config
sed -i 's/CONFIG_TC=y/# CONFIG_TC is not set/' .config
sed -i 's/CONFIG_SHA1_HWACCEL=y/# CONFIG_SHA1_HWACCEL is not set/' .config
sed -i 's/CONFIG_SHA256_HWACCEL=y/# CONFIG_SHA256_HWACCEL is not set/' .config
yes "" | make ARCH=m68k CROSS_COMPILE=m68k-linux-gnu- oldconfig >/dev/null
make -j"$JOBS" ARCH=m68k CROSS_COMPILE=m68k-linux-gnu- EXTRA_CFLAGS="-m68030 -m68881 -Os" busybox
m68k-linux-gnu-strip busybox

rm -rf /work/initrd_root
mkdir -p /work/initrd_root/{bin,sbin,usr/bin,usr/sbin,usr/share/udhcpc,proc,sys,dev,tmp,etc,root,mnt}
cp busybox /work/initrd_root/bin/busybox
for cmd in sh ash setsid cttyhack ls cat echo mount umount mkdir rmdir rm cp mv ln chmod chown ps top free df du uname hostname dmesg ifconfig ip route ping ping6 arp arping wget udhcpc nslookup telnet ftpget ftpput tftp traceroute netstat httpd brctl whois vi sed awk grep head tail cut sort uniq wc tr hexdump od xxd date uptime clear reset poweroff reboot halt sleep env export printf test expr seq true false find xargs tar gzip gunzip dd mkfs.ext2 fdisk blkid lsblk mdev stty tty whoami id cal bc dc less more watch nc which diff patch cmp rev tac tee touch stat basename dirname readlink realpath; do
    ln -sf busybox /work/initrd_root/bin/"$cmd"
done
echo "jes16" > /work/initrd_root/etc/hostname
echo "root:x:0:0:root:/root:/bin/sh" > /work/initrd_root/etc/passwd
echo "root:x:0:" > /work/initrd_root/etc/group
cat > /work/initrd_root/etc/hosts <<'HOSTS'
127.0.0.1   localhost
10.16.0.1   jes16
10.16.0.254 gw0 gw.jes16.local jes16.local
10.16.1.254 gw1
HOSTS
cat > /work/initrd_root/etc/resolv.conf <<'DNS'
nameserver 10.16.0.254
search jes16.local
DNS
cat > /work/initrd_root/usr/share/udhcpc/default.script <<'DHCP'
#!/bin/sh
case "$1" in
  deconfig)
    ifconfig "$interface" 0.0.0.0
    ;;
  bound|renew)
    ifconfig "$interface" "$ip" ${subnet:+netmask "$subnet"} ${broadcast:+broadcast "$broadcast"} up
    if [ -n "$router" ]; then
      while route del default gw 0.0.0.0 dev "$interface" 2>/dev/null; do :; done
      for r in $router; do
        route add default gw "$r" dev "$interface" 2>/dev/null || true
      done
    fi
    if [ -n "$dns" ]; then
      : > /etc/resolv.conf
      [ -n "$domain" ] && echo "search $domain" >> /etc/resolv.conf
      for d in $dns; do
        echo "nameserver $d" >> /etc/resolv.conf
      done
    fi
    ;;
esac
exit 0
DHCP
chmod +x /work/initrd_root/usr/share/udhcpc/default.script
cat > /work/initrd_root/etc/profile <<'PR'
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
export HOME=/root
export TERM=vt100
export PS1='\u@\h:\w# '
PR
cat > /work/initrd_root/init <<'INIT'
#!/bin/sh
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
export HOME=/root
export TERM=vt100
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
mount -t tmpfs tmpfs /tmp
hostname -F /etc/hostname
ifconfig lo 127.0.0.1 up 2>/dev/null || true
ifconfig eth0 10.16.0.1 netmask 255.255.255.0 up 2>/dev/null || true
ifconfig eth1 10.16.1.1 netmask 255.255.255.0 up 2>/dev/null || true
route add default gw 10.16.0.254 eth0 2>/dev/null || true
printf '\033[1;32m'
echo "========================================================================"
echo "  JES-16 (jes68k) -- Linux 6.12 LTS on Motorola MC68030RC + PMMU + 68882"
echo "========================================================================"
printf '\033[0m'
uname -a
echo "RAM: $(awk '/MemTotal/{printf "%d MB", $2/1024}' /proc/meminfo)  |  Disk: /dev/vda  |  LAN: eth0 (10.16.0.1), eth1 (10.16.1.1), GW 10.16.0.254"
echo "Try: ping -c 2 10.16.0.254 | wget -qO- http://10.16.0.254/ | nslookup example.com | udhcpc -i eth0"
echo ""
cd /root
while true; do
    /bin/setsid /bin/cttyhack /bin/sh -l
done
INIT
chmod +x /work/initrd_root/init
(cd /work/initrd_root && find . | cpio -H newc -o --quiet | gzip -9 > /work/linux-initrd.cpio.gz)
ls -lh /work/linux-vmlinux.gz /work/linux-initrd.cpio.gz
"""


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--ssh", default="", help="Optional remote Linux Docker host (e.g. user@build-host); omit for local Docker")
    ap.add_argument("--local", action="store_true", help="Run Docker locally (default when --ssh is omitted)")
    args = ap.parse_args()
    OUT_DIR.mkdir(parents=True, exist_ok=True)

    if args.local or not args.ssh:
        work = ROOT / "build" / "linux_m68k"
        work.mkdir(parents=True, exist_ok=True)
        (work / "Dockerfile").write_text(DOCKERFILE)
        (work / "build.sh").write_text(BUILD_SCRIPT)
        os.chmod(work / "build.sh", 0o755)
        subprocess.run(["docker", "build", "-q", "-t", "jes16-m68k-builder", str(work)], check=True)
        subprocess.run(["docker", "run", "--rm", "--platform", "linux/amd64", "-v", f"{work}:/work",
                        "jes16-m68k-builder", "/work/build.sh"], check=True)
        for name in ("linux-vmlinux.gz", "linux-initrd.cpio.gz"):
            (OUT_DIR / name).write_bytes((work / name).read_bytes())
    else:
        host = args.ssh
        subprocess.run(["ssh", host, "mkdir -p ~/jes68k_linux"], check=True)
        subprocess.run(["ssh", host, "cat > ~/jes68k_linux/Dockerfile"], input=DOCKERFILE.encode(), check=True)
        subprocess.run(["ssh", host, "cat > ~/jes68k_linux/build.sh && chmod +x ~/jes68k_linux/build.sh"],
                       input=BUILD_SCRIPT.encode(), check=True)
        subprocess.run(["ssh", host,
                        "docker build -q -t jes16-m68k-builder ~/jes68k_linux && "
                        "docker run --rm --platform linux/amd64 -v $HOME/jes68k_linux:/work "
                        "jes16-m68k-builder /work/build.sh"], check=True)
        for name in ("linux-vmlinux.gz", "linux-initrd.cpio.gz"):
            subprocess.run(["scp", "-q", f"{host}:~/jes68k_linux/{name}", str(OUT_DIR / name)], check=True)

    print(f"[PASS] Built MC68030 Linux 6.12 images in {OUT_DIR}:")
    for name in ("linux-vmlinux.gz", "linux-initrd.cpio.gz"):
        p = OUT_DIR / name
        print(f"  - {p} ({p.stat().st_size / 1024:.0f} KB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
