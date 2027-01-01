#!/usr/bin/env python3
"""
JES-68K Zero-Dependency HTTP + WebSocket Ethernet NAT Dev Server
========================================================================
Serves `emulator/web/` over HTTP AND upgrades `/net` to an RFC 6455 binary
WebSocket carrying raw guest Ethernet frames (`[1-byte nic_idx][Eth frame]`)
from Linux 6.12 (`eth0`/`eth1`) and NetBSD 11 (`vioif0`/`vioif1`) to the live
host network / Internet:

  - Real Host DNS Proxy    (IPv4 UDP/53 -> host getaddrinfo A + empty AAAA)
  - Real Host ICMP Proxy   (IPv4 ICMP Echo -> native SOCK_DGRAM IPPROTO_ICMP)
  - Real Host TCP NAT      (sliding-window paced IPv4 TCP -> asyncio sockets)
  - Real Host UDP Proxy    (ephemeral host UDP sockets -> guest replies)

Pure Python 3 standard library — zero external dependencies.
"""
from __future__ import annotations

import argparse
import asyncio
import base64
import hashlib
import hmac
import ipaddress
import json
import mimetypes
import os
import socket
import struct
import sys
import time
import urllib.parse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Coroutine, Optional

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_WEB_DIR = ROOT / "emulator" / "web"
WS_MAGIC = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

# Public mode: web pages from anywhere, telnet only to the hosts of RelayLimits.telnet_hosts, nothing else
PUBLIC_WEB_PORTS = frozenset({80, 443})
TELNET_PORT = 23

_NON_PUBLIC_NETS = (
    ipaddress.IPv4Network("0.0.0.0/8"),
    ipaddress.IPv4Network("10.0.0.0/8"),
    ipaddress.IPv4Network("100.64.0.0/10"),   # CGNAT
    ipaddress.IPv4Network("127.0.0.0/8"),
    ipaddress.IPv4Network("169.254.0.0/16"),  # Link-local / AWS IMDS
    ipaddress.IPv4Network("172.16.0.0/12"),
    ipaddress.IPv4Network("192.0.0.0/24"),
    ipaddress.IPv4Network("192.0.2.0/24"),
    ipaddress.IPv4Network("192.168.0.0/16"),
    ipaddress.IPv4Network("198.18.0.0/15"),
    ipaddress.IPv4Network("198.51.100.0/24"),
    ipaddress.IPv4Network("203.0.113.0/24"),
    ipaddress.IPv4Network("224.0.0.0/4"),     # Multicast
    ipaddress.IPv4Network("240.0.0.0/4"),     # Reserved / Broadcast
)

PUBLIC_DNS_SERVERS = ("1.1.1.1", "8.8.8.8")
WS_MAX_MESSAGE = 65536     # the largest real message is one Ethernet frame
# Public mode: the other side may take this long to read what it was sent, and a closed connection to deliver the rest
DRAIN_SECONDS, LINGER_SECONDS = 30.0, 20.0


@dataclass(frozen=True)
class RelayLimits:
    """What one visitor, and all visitors together, may use in public mode."""

    telnet_hosts: tuple[str, ...] = ()
    blocked_dests: tuple[str, ...] = ()          # public addresses of the operator's own servers
    opens_burst: float = 12.0                    # opening the relay itself; the page tries again every 4 s
    opens_per_second: float = 0.25
    connects_burst: float = 30.0                 # connections to web sites
    connects_per_second: float = 2.0
    lookups_burst: float = 40.0
    lookups_per_second: float = 4.0
    pings_burst: float = 10.0
    pings_per_second: float = 2.0
    bytes_per_second: int = 262144               # both directions together
    visitor_bytes_per_day: int = 100_000_000
    total_bytes_per_day: int = 1_000_000_000
    visitor_connects_per_day: int = 1000
    total_connects_per_day: int = 10000
    state_file: Optional[Path] = None            # today's totals, so that a restart does not reset them


def is_public_ipv4(ip_u32: int) -> bool:
    """Return True iff ip_u32 is a globally routable public unicast IPv4 address."""
    try:
        addr = ipaddress.IPv4Address(ip_u32 & 0xFFFFFFFF)
    except ValueError:
        return False
    if not addr.is_global:
        return False
    return not any(addr in net for net in _NON_PUBLIC_NETS)


def _utc_day() -> str:
    return time.strftime("%Y-%m-%d", time.gmtime())


def visitor_key(address: str) -> str:
    """One visitor: an IPv4 address, or the /56 that a home usually gets with IPv6."""
    try:
        ip = ipaddress.ip_address(address.strip().strip("[]"))
    except ValueError:
        return "unknown"
    if isinstance(ip, ipaddress.IPv6Address):
        if ip.ipv4_mapped is not None:
            return str(ip.ipv4_mapped)
        return str(ipaddress.IPv6Network((ip, 56), strict=False))
    return str(ip)


class TokenBucket:
    def __init__(self, burst: float, per_second: float) -> None:
        self.burst, self.per_second = burst, per_second
        self.tokens, self.at = burst, time.monotonic()

    def _refill(self) -> None:
        now = time.monotonic()
        self.tokens = min(self.burst, self.tokens + (now - self.at) * self.per_second)
        self.at = now

    def take(self) -> bool:
        self._refill()
        if self.tokens < 1.0:
            return False
        self.tokens -= 1.0
        return True

    def debt(self, amount: float) -> float:
        """Takes the amount in any case; returns the seconds until it is paid off."""
        self._refill()
        self.tokens -= amount
        return 0.0 if self.tokens >= 0 or self.per_second <= 0 else -self.tokens / self.per_second


class Visitor:
    """Everything counted per visitor. It outlives the connection, so reconnecting does not reset it."""

    def __init__(self, lim: RelayLimits) -> None:
        self.opens = TokenBucket(lim.opens_burst, lim.opens_per_second)
        self.connects = TokenBucket(lim.connects_burst, lim.connects_per_second)
        self.lookups = TokenBucket(lim.lookups_burst, lim.lookups_per_second)
        self.pings = TokenBucket(lim.pings_burst, lim.pings_per_second)
        self.speed = TokenBucket(2.0 * lim.bytes_per_second, lim.bytes_per_second)
        self.lookups_open = asyncio.Semaphore(3)     # of the 12 threads that all visitors share
        self.pings_open = asyncio.Semaphore(2)       # of 6
        self.frames = TokenBucket(1000.0, 500.0)     # tiny frames cost time, not bytes
        self.waiting = 0                             # lookups and pings that are not finished
        self.bytes_today = 0
        self.connects_today = 0


class RelayGuard:
    """Keeps the limits of the public relay."""

    SAVE_EVERY = 5_000_000        # bytes that a sudden stop may forget
    MAX_WAITING = 64              # unfinished lookups and pings per visitor
    OVER_LIMIT_SPEED = 2048       # bytes per second that are still read from a visitor whose day is used up
    MAX_VISITORS = 20000

    def __init__(self, lim: RelayLimits) -> None:
        self.lim = lim
        self.day = _utc_day()
        self.total_bytes = 0
        self.total_connects = 0
        self.visitors: dict[str, Visitor] = {}
        self.blocked = {str_to_ip(x) for x in lim.blocked_dests}
        self.telnet_ips: set[int] = set()
        self.named_checked = -1e9
        self.named_lock = asyncio.Lock()
        self.saved = (self.day, 0, 0)
        self.dns_pool = ThreadPoolExecutor(12, "dns")
        self.ping_pool = ThreadPoolExecutor(6, "ping")
        self._load()

    # ---- today's amounts ----
    def _load(self) -> None:
        if self.lim.state_file is None:
            return
        try:
            d = json.loads(self.lim.state_file.read_text())
            if d["day"] == self.day:
                self.total_bytes, self.total_connects = int(d["bytes"]), int(d["connects"])
                self.saved = (self.day, self.total_bytes, self.total_connects)
        except (OSError, ValueError, KeyError, TypeError):
            pass

    def save(self) -> None:
        now = (self.day, self.total_bytes, self.total_connects)
        if self.lim.state_file is None or now == self.saved:
            return
        self.saved = now                  # also if it fails: the next try comes later, not with every frame
        tmp = self.lim.state_file.with_suffix(".new")
        try:
            tmp.write_text(json.dumps({"day": now[0], "bytes": now[1], "connects": now[2]}))
            tmp.replace(self.lim.state_file)
        except OSError as e:
            print(f"  [limit] today's totals not saved: {e}", flush=True)

    def _today(self) -> None:
        day = _utc_day()
        if day != self.day:
            self.day, self.total_bytes, self.total_connects = day, 0, 0
            self.visitors = {
                k: v for k, v in self.visitors.items() if time.monotonic() - v.speed.at < 3600.0
            }
            for v in self.visitors.values():
                v.bytes_today = v.connects_today = 0

    def visitor(self, key: str) -> Visitor:
        self._today()
        v = self.visitors.get(key)
        if v is None:
            if len(self.visitors) >= self.MAX_VISITORS:
                key = "everyone else"
                v = self.visitors.get(key)
            if v is None:
                v = self.visitors[key] = Visitor(self.lim)
        return v

    def day_used_up(self, v: Visitor) -> bool:
        self._today()
        return (
            v.bytes_today >= self.lim.visitor_bytes_per_day or self.total_bytes >= self.lim.total_bytes_per_day
        )

    async def count(self, v: Visitor, nbytes: int, frames: int = 0) -> bool:
        """Counts what a visitor sends or gets, and slows down to the set speed. False: the day is used up."""
        self._today()
        before = self.day_used_up(v)
        v.bytes_today += nbytes
        if not before:
            self.total_bytes += nbytes
        if self.day != self.saved[0] or self.total_bytes - self.saved[1] > self.SAVE_EVERY:
            self.save()
        used_up = self.day_used_up(v)
        if used_up and not before:
            who = "all visitors" if self.total_bytes >= self.lim.total_bytes_per_day else "one visitor"
            print(f"  [limit] today's data is used up for {who}", flush=True)
        wait = max(v.speed.debt(nbytes), v.frames.debt(frames))
        if used_up:
            wait = max(wait, nbytes / self.OVER_LIMIT_SPEED)
        if wait > 0.002:
            await asyncio.sleep(min(wait, 40.0))
        return not used_up

    def may_connect(self, v: Visitor) -> Optional[bool]:
        """None: too fast. The guest asks again by itself."""
        if (
            self.day_used_up(v)
            or v.connects_today >= self.lim.visitor_connects_per_day
            or self.total_connects >= self.lim.total_connects_per_day
        ):
            return False
        if not v.connects.take():
            return None
        v.connects_today += 1
        self.total_connects += 1
        return True

    # ---- where to ----
    async def dest_allowed(self, dst_ip: int, dport: int) -> bool:
        if not is_public_ipv4(dst_ip) or dst_ip in self.blocked:
            return False
        if dport in PUBLIC_WEB_PORTS:
            return True
        return dport == TELNET_PORT and await self._is_telnet_host(dst_ip)

    async def _is_telnet_host(self, dst_ip: int) -> bool:
        async with self.named_lock:
            if dst_ip not in self.telnet_ips and time.monotonic() - self.named_checked > 60.0:
                self.named_checked = time.monotonic()
                loop = asyncio.get_running_loop()
                found: set[int] = set()
                for host in self.lim.telnet_hosts:
                    try:       # everything else of this visitor waits here as well, so not for long
                        found.update(
                            await asyncio.wait_for(
                                loop.run_in_executor(self.dns_pool, _sync_public_dns_a, host, 1.0), 2.0
                            )
                        )
                    except asyncio.TimeoutError:
                        pass
                if found:
                    self.telnet_ips = found
                else:
                    self.named_checked -= 50.0          # try again in 10 s
        return dst_ip in self.telnet_ips


def _skip_dns_name(buf: bytes, pos: int) -> int:
    """Advance past a DNS name (handling RFC 1035 compression pointers)."""
    n = len(buf)
    steps = 0
    while pos < n and steps < 128:
        steps += 1
        lab = buf[pos]
        if lab == 0:
            return pos + 1
        if (lab & 0xC0) == 0xC0:
            return pos + 2 if pos + 2 <= n else n
        pos += 1 + lab
    return n


def _sync_public_dns_a(qname: str, timeout: float = 2.0) -> list[int]:
    """Query public DNS (1.1.1.1 / 8.8.8.8) directly over UDP/53 so VPC resolver is never touched."""
    labels = [p for p in qname.strip(".").split(".") if p]
    if not labels or any(len(p) > 63 for p in labels):
        return []
    txid = os.urandom(2)
    qwire = b"".join(bytes([len(p)]) + p.encode("ascii", errors="ignore") for p in labels) + b"\x00"
    pkt = txid + b"\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00" + qwire + struct.pack("!HH", 1, 1)

    for srv in PUBLIC_DNS_SERVERS:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            sock.settimeout(timeout)
            sock.sendto(pkt, (srv, 53))
            rep, _ = sock.recvfrom(1500)
        except OSError:
            continue
        finally:
            sock.close()
        if len(rep) < 12 or rep[:2] != txid:
            continue
        qdcount, ancount = struct.unpack("!HH", rep[4:8])
        pos = 12
        for _ in range(qdcount):
            pos = _skip_dns_name(rep, pos) + 4
        ips: list[int] = []
        seen: set[int] = set()
        for _ in range(ancount):
            if pos >= len(rep):
                break
            pos = _skip_dns_name(rep, pos)
            if pos + 10 > len(rep):
                break
            rtype, rclass, _ttl, rdlen = struct.unpack("!HHIH", rep[pos : pos + 10])
            pos += 10
            if pos + rdlen > len(rep):
                break
            if rtype == 1 and rclass == 1 and rdlen == 4:
                ip_u32 = struct.unpack("!I", rep[pos : pos + 4])[0]
                if is_public_ipv4(ip_u32) and ip_u32 not in seen:
                    seen.add(ip_u32)
                    ips.append(ip_u32)
                    if len(ips) >= 4:
                        break
            pos += rdlen
        return ips
    return []

GW_MACS = (
    b"\x02\x4A\x45\x53\x00\xFE",
    b"\x02\x4A\x45\x53\x01\xFE",
)

MIME_OVERRIDES = {
    ".html": "text/html; charset=utf-8",
    ".js":   "application/javascript; charset=utf-8",
    ".mjs":  "application/javascript; charset=utf-8",
    ".css":  "text/css; charset=utf-8",
    ".wasm": "application/wasm",
    ".json": "application/json; charset=utf-8",
    ".svg":  "image/svg+xml",
    ".png":  "image/png",
    ".gz":   "application/octet-stream",
    ".rom":  "application/octet-stream",
    ".dsk":  "application/octet-stream",
    ".img":  "application/octet-stream",
}


def _drop(writer: asyncio.StreamWriter) -> None:
    """Closes a socket at once, with whatever is still unsent."""
    try:
        writer.transport.abort()
    except Exception:         # Python 3.9 raises if the last data went out after close()
        pass


def inet_csum(data: bytes) -> int:
    if len(data) & 1:
        data = data + b"\x00"
    total = sum(struct.unpack(f"!{len(data) // 2}H", data))
    total = (total >> 16) + (total & 0xFFFF)
    total += total >> 16
    return (~total) & 0xFFFF


def l4_csum(src_ip: int, dst_ip: int, proto: int, seg: bytes) -> int:
    pseudo = struct.pack("!IIBBH", src_ip, dst_ip, 0, proto, len(seg))
    return inet_csum(pseudo + seg)


def ip_to_str(ip_u32: int) -> str:
    return socket.inet_ntoa(struct.pack("!I", ip_u32))


def str_to_ip(s: str) -> int:
    return struct.unpack("!I", socket.inet_aton(s))[0]


def seq_lt(a: int, b: int) -> bool:
    return ((a - b) & 0xFFFFFFFF) >= 0x80000000


def seq_le(a: int, b: int) -> bool:
    return a == b or seq_lt(a, b)


# ============================================================================
# RFC 6455 Binary WebSocket Framing Helpers
# ============================================================================
async def ws_read_message(reader: asyncio.StreamReader, count: Any = None) -> Optional[tuple[int, bytes]]:
    """Read one full WebSocket message (handling fragmentation & 7/16/64-bit lengths)."""
    try:
        return await _ws_read_message(reader, count)
    except (asyncio.IncompleteReadError, ConnectionError, OSError):
        return None


async def _ws_read_message(reader: asyncio.StreamReader, count: Any = None) -> Optional[tuple[int, bytes]]:
    chunks: list[bytes] = []
    total = 0
    msg_op = 0
    while True:
        hdr = await reader.readexactly(2)
        b0, b1 = hdr[0], hdr[1]
        fin = (b0 & 0x80) != 0
        opcode = b0 & 0x0F
        masked = (b1 & 0x80) != 0
        plen = b1 & 0x7F
        if plen == 126:
            plen = struct.unpack("!H", await reader.readexactly(2))[0]
        elif plen == 127:
            plen = struct.unpack("!Q", await reader.readexactly(8))[0]
        total += plen
        if total > WS_MAX_MESSAGE or len(chunks) > 64 or (opcode >= 0x8 and plen > 125):
            return None
        mask_key = await reader.readexactly(4) if masked else None
        payload = await reader.readexactly(plen) if plen else b""
        if count is not None:
            await count(plen + 8, 1)
        if mask_key is not None and payload:
            payload = bytes(b ^ mask_key[i & 3] for i, b in enumerate(payload))
        if opcode in (0x8, 0x9, 0xA):
            return (opcode, payload)
        if opcode != 0:
            msg_op = opcode
        chunks.append(payload)
        if fin:
            return (msg_op, b"".join(chunks))


def ws_encode_frame(opcode: int, payload: bytes) -> bytes:
    plen = len(payload)
    if plen < 126:
        hdr = bytes([0x80 | opcode, plen])
    elif plen < 65536:
        hdr = struct.pack("!BBH", 0x80 | opcode, 126, plen)
    else:
        hdr = struct.pack("!BBQ", 0x80 | opcode, 127, plen)
    return hdr + payload


# ============================================================================
# User-Space IPv4 NAT Bridge (DNS + ICMP + Sliding-Window TCP + UDP)
# ============================================================================
class TcpFlow:
    def __init__(
        self,
        bridge: "GuestNetBridge",
        key: tuple[int, int, int, int, int],
        nic: int,
        guest_mac: bytes,
        gw_mac: bytes,
        guest_ip: int,
        guest_port: int,
        dst_ip: int,
        dst_port: int,
        guest_isn: int,
        guest_win: int,
    ) -> None:
        self.bridge = bridge
        self.key = key
        self.nic = nic
        self.guest_mac = guest_mac
        self.gw_mac = gw_mac
        self.guest_ip = guest_ip
        self.guest_port = guest_port
        self.dst_ip = dst_ip
        self.dst_port = dst_port

        self.srv_seq = (int(time.monotonic() * 100000) & 0x7FFFFFFF) | 0x10000000
        self.srv_acked = self.srv_seq
        self.guest_seq = (guest_isn + 1) & 0xFFFFFFFF
        self.guest_win = max(guest_win, 1400)
        self.connected = False
        self.closed = False
        self.fin_sent = False
        self.guest_fin = False
        self.last_active = time.monotonic()

        self.reader: Optional[asyncio.StreamReader] = None
        self.writer: Optional[asyncio.StreamWriter] = None
        self.unacked: list[tuple[int, bytes, float]] = []
        self.ack_event = asyncio.Event()
        self.task: Optional[asyncio.Task] = None

    async def start(self) -> None:
        dst_str = ip_to_str(self.dst_ip)
        try:
            self.reader, self.writer = await asyncio.wait_for(
                asyncio.open_connection(dst_str, self.dst_port), timeout=8.0
            )
        except Exception:
            if not self.closed:
                await self.send_tcp(0x14, b"")  # RST|ACK
                self.close()
            return

        if self.closed:
            self._close_socket()
            return

        self.connected = True
        # SYN|ACK with MSS = 1400 (no Window Scale -> guest_win is exact bytes)
        await self.send_tcp(0x12, b"", opts=b"\x02\x04\x05\x78")
        self.srv_seq = (self.srv_seq + 1) & 0xFFFFFFFF
        self.task = asyncio.create_task(self._pump_host_to_guest())

    async def send_tcp(
        self,
        flags: int,
        data: bytes,
        seq_override: Optional[int] = None,
        opts: bytes = b"",
    ) -> None:
        seq = self.srv_seq if seq_override is None else seq_override
        hdr_len = 20 + len(opts)
        tcp_hdr = struct.pack(
            "!HHIIBBHHH",
            self.dst_port,
            self.guest_port,
            seq & 0xFFFFFFFF,
            self.guest_seq & 0xFFFFFFFF,
            (hdr_len // 4) << 4,
            flags,
            16384,
            0,
            0,
        ) + opts
        seg = tcp_hdr + data
        csum = l4_csum(self.dst_ip, self.guest_ip, 6, seg)
        seg = seg[:16] + struct.pack("!H", csum) + seg[18:]
        await self.bridge.send_ipv4(
            self.nic, self.guest_mac, self.gw_mac, self.dst_ip, self.guest_ip, 6, seg, ttl=56
        )

    async def handle_guest_seg(self, seq: int, ack: int, flags: int, win: int, data: bytes) -> None:
        self.last_active = time.monotonic()
        if flags & 0x04:  # RST
            self.close()
            return

        if flags & 0x10:  # ACK
            self.guest_win = max(win, 0)
            if seq_lt(self.srv_acked, ack) and seq_le(ack, self.srv_seq):
                self.srv_acked = ack
                self.unacked = [
                    (s, d, t)
                    for (s, d, t) in self.unacked
                    if seq_lt(ack, (s + len(d)) & 0xFFFFFFFF)
                ]
            self.ack_event.set()

        if not self.connected or self.closed:
            return

        if data:
            if seq == self.guest_seq:
                self.guest_seq = (self.guest_seq + len(data)) & 0xFFFFFFFF
                try:
                    assert self.writer is not None
                    self.writer.write(data)
                    await asyncio.wait_for(
                        self.writer.drain(), DRAIN_SECONDS if self.bridge.guard is not None else None
                    )
                except Exception:
                    await self.send_tcp(0x14, b"")
                    self.close()
                    return
                await self.send_tcp(0x10, b"")  # ACK payload
            else:
                # Out-of-order / duplicate -> send ACK with expected guest_seq
                await self.send_tcp(0x10, b"")

        if (flags & 0x01) and not self.guest_fin:  # FIN
            if seq == self.guest_seq or ((seq + len(data)) & 0xFFFFFFFF) == self.guest_seq:
                self.guest_fin = True
                self.guest_seq = (self.guest_seq + 1) & 0xFFFFFFFF
                await self.send_tcp(0x10, b"")
                try:
                    if self.writer is not None and self.writer.can_write_eof():
                        self.writer.write_eof()
                except Exception:
                    pass
                if self.fin_sent:
                    self.close()

    async def _wait_window(self, max_in_flight: int) -> bool:
        retries = 0
        while not self.closed:
            in_flight = (self.srv_seq - self.srv_acked) & 0xFFFFFFFF
            eff_win = min(max(self.guest_win, 1400), max_in_flight)
            if in_flight < eff_win:
                return True
            self.ack_event.clear()
            try:
                await asyncio.wait_for(self.ack_event.wait(), timeout=0.35)
            except asyncio.TimeoutError:
                retries += 1
                if retries > 8 or not self.unacked:
                    return False
                # Retransmit oldest unacked segment
                s0, d0, _ = self.unacked[0]
                self.unacked[0] = (s0, d0, time.monotonic())
                await self.send_tcp(0x18, d0, seq_override=s0)
        return False

    async def _pump_host_to_guest(self) -> None:
        assert self.reader is not None
        try:
            # Wait briefly for guest's handshake ACK before blasting data
            for _ in range(20):
                if self.closed or self.srv_acked == self.srv_seq:
                    break
                self.ack_event.clear()
                try:
                    await asyncio.wait_for(self.ack_event.wait(), timeout=0.15)
                except asyncio.TimeoutError:
                    pass

            while not self.closed:
                chunk = await self.reader.read(4096)
                if not chunk:
                    break
                self.last_active = time.monotonic()
                pos = 0
                while pos < len(chunk) and not self.closed:
                    if not await self._wait_window(12600):  # <= 9 MSS in flight (safe for 64-slot RX ring)
                        self.close()
                        return
                    seg = chunk[pos : pos + 1400]
                    pos += len(seg)
                    seg_seq = self.srv_seq
                    self.srv_seq = (self.srv_seq + len(seg)) & 0xFFFFFFFF
                    self.unacked.append((seg_seq, seg, time.monotonic()))
                    await self.send_tcp(0x18, seg, seq_override=seg_seq)  # PSH|ACK

            # Wait for remaining data ACKs before sending FIN
            retries = 0
            while self.unacked and not self.closed and retries < 8:
                self.ack_event.clear()
                try:
                    await asyncio.wait_for(self.ack_event.wait(), timeout=0.35)
                except asyncio.TimeoutError:
                    retries += 1
                    if self.unacked:
                        s0, d0, _ = self.unacked[0]
                        await self.send_tcp(0x18, d0, seq_override=s0)

            if not self.closed:
                self.fin_sent = True
                await self.send_tcp(0x11, b"")  # FIN|ACK
                self.srv_seq = (self.srv_seq + 1) & 0xFFFFFFFF
                # Give guest up to 5s to ACK/FIN cleanly, then clean up
                for _ in range(15):
                    if self.closed or (self.guest_fin and self.srv_acked == self.srv_seq):
                        break
                    self.ack_event.clear()
                    try:
                        await asyncio.wait_for(self.ack_event.wait(), timeout=0.3)
                    except asyncio.TimeoutError:
                        pass
        except asyncio.CancelledError:
            pass
        except Exception:
            pass
        finally:
            self.close()

    def _close_socket(self, at_once: bool = False) -> None:
        if self.writer is not None:
            try:
                self.writer.close()
                if at_once:
                    _drop(self.writer)
                elif self.bridge.guard is not None:
                    asyncio.get_running_loop().call_later(LINGER_SECONDS, _drop, self.writer)
            except Exception:
                pass
            self.writer = None

    def abort(self) -> None:
        """End the connection at once and tell the guest."""
        if not self.closed:
            self._close_socket(at_once=True)
            self.close()
            asyncio.create_task(self.send_tcp(0x14, b""))  # RST|ACK

    def close(self) -> None:
        if self.closed:
            return
        self.closed = True
        self.ack_event.set()
        self._close_socket()
        self.bridge.tcp_flows.pop(self.key, None)


class UdpProxyProtocol(asyncio.DatagramProtocol):
    def __init__(
        self,
        bridge: "GuestNetBridge",
        nic: int,
        guest_mac: bytes,
        gw_mac: bytes,
        guest_ip: int,
        guest_port: int,
        dst_ip: int,
        dst_port: int,
    ) -> None:
        self.bridge = bridge
        self.nic = nic
        self.guest_mac = guest_mac
        self.gw_mac = gw_mac
        self.guest_ip = guest_ip
        self.guest_port = guest_port
        self.dst_ip = dst_ip
        self.dst_port = dst_port
        self.last_active = time.monotonic()
        self.transport: Optional[asyncio.DatagramTransport] = None

    def connection_made(self, transport: asyncio.BaseTransport) -> None:
        self.transport = transport  # type: ignore[assignment]

    def datagram_received(self, data: bytes, addr: tuple[str, int]) -> None:
        self.last_active = time.monotonic()
        if len(data) > 1472:
            data = data[:1472]
        asyncio.create_task(
            self.bridge.send_udp(
                self.nic,
                self.guest_mac,
                self.gw_mac,
                self.dst_ip,
                self.guest_ip,
                self.dst_port,
                self.guest_port,
                data,
            )
        )


def _sync_icmp_echo(dst_ip_str: str, icmp_req: bytes, timeout: float = 1.8) -> Optional[tuple[int, bytes]]:
    """Send a genuine unprivileged ICMP Echo Request (works natively on macOS & Linux)."""
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_ICMP)
    except OSError:
        return None
    try:
        s.settimeout(timeout)
        s.sendto(icmp_req, (dst_ip_str, 0))
        rep, _addr = s.recvfrom(2048)
        if len(rep) >= 28 and (rep[0] >> 4) == 4:
            ihl = (rep[0] & 0x0F) * 4
            ttl = rep[8]
            icmp_rep = rep[ihl:]
        else:
            ttl = 56
            icmp_rep = rep
        if len(icmp_rep) >= 8 and icmp_rep[0] == 0:
            # Restore guest's original ICMP identifier & recompute checksum
            orig_id = icmp_req[4:6]
            fixed = b"\x00\x00\x00\x00" + orig_id + icmp_rep[6:]
            csum = inet_csum(fixed)
            fixed = b"\x00\x00" + struct.pack("!H", csum) + fixed[4:]
            return (ttl, fixed)
        return None
    except OSError:
        return None
    finally:
        s.close()


class GuestNetBridge:
    def __init__(
        self,
        writer: asyncio.StreamWriter,
        verbose: bool = False,
        public_relay: bool = False,
        max_flows: int = 64,
        guard: Optional[RelayGuard] = None,
        visitor: Optional[Visitor] = None,
    ) -> None:
        self.writer = writer
        self.verbose = verbose
        self.public_relay = public_relay
        self.max_flows = max_flows
        self.guard = guard
        self.visitor = visitor
        self.write_lock = asyncio.Lock()
        self.ip_id = 0x2000
        self.closed = False
        self.last_guest_rx = time.monotonic()
        self.last_heard = time.monotonic()
        self.tcp_flows: dict[tuple[int, int, int, int, int], TcpFlow] = {}
        self.udp_flows: dict[tuple[int, int, int, int, int], UdpProxyProtocol] = {}

    async def _count(self, nbytes: int, frames: int = 0) -> None:
        """Public mode: count and slow down. Once the day is used up, end what is still running."""
        if self.guard is None or self.visitor is None:
            return
        if not await self.guard.count(self.visitor, nbytes, frames):
            for flow in list(self.tcp_flows.values()):
                flow.abort()

    async def heard(self, nbytes: int, frames: int = 0) -> None:
        """Something came from the browser, if only the answer to a ping."""
        self.last_heard = time.monotonic()
        await self._count(nbytes, frames)
        self.last_heard = time.monotonic()               # slowing the visitor down is not the browser's silence

    async def send_ws_frame(self, opcode: int, payload: bytes) -> None:
        if self.closed:
            return
        async with self.write_lock:
            if self.closed:
                return
            try:
                self.writer.write(ws_encode_frame(opcode, payload))
                await self.writer.drain()
            except Exception:
                self.closed = True
        if opcode == 0x2:
            await self._count(len(payload))

    async def send_eth(self, nic: int, eth_frame: bytes) -> None:
        if len(eth_frame) < 60:
            eth_frame = eth_frame + b"\x00" * (60 - len(eth_frame))
        await self.send_ws_frame(0x2, bytes([nic & 1]) + eth_frame)

    async def send_ipv4(
        self,
        nic: int,
        dst_mac: bytes,
        src_mac: bytes,
        src_ip: int,
        dst_ip: int,
        proto: int,
        payload: bytes,
        ttl: int = 56,
    ) -> None:
        self.ip_id = (self.ip_id + 1) & 0xFFFF
        total_len = 20 + len(payload)
        ip_hdr = struct.pack(
            "!BBHHHBBHII",
            0x45,
            0,
            total_len,
            self.ip_id,
            0x4000,
            ttl,
            proto,
            0,
            src_ip,
            dst_ip,
        )
        csum = inet_csum(ip_hdr)
        ip_hdr = ip_hdr[:10] + struct.pack("!H", csum) + ip_hdr[12:]
        eth = dst_mac + src_mac + b"\x08\x00" + ip_hdr + payload
        await self.send_eth(nic, eth)

    async def send_udp(
        self,
        nic: int,
        dst_mac: bytes,
        src_mac: bytes,
        src_ip: int,
        dst_ip: int,
        src_port: int,
        dst_port: int,
        data: bytes,
    ) -> None:
        ulen = 8 + len(data)
        udp = struct.pack("!HHHH", src_port, dst_port, ulen, 0) + data
        csum = l4_csum(src_ip, dst_ip, 17, udp)
        if csum == 0:
            csum = 0xFFFF
        udp = udp[:6] + struct.pack("!H", csum) + udp[8:]
        await self.send_ipv4(nic, dst_mac, src_mac, src_ip, dst_ip, 17, udp)

    async def handle_guest_frame(self, nic: int, frame: bytes) -> None:
        if len(frame) < 34:
            return
        ethertype = struct.unpack("!H", frame[12:14])[0]
        if ethertype != 0x0800:
            return
        ip = frame[14:]
        if (ip[0] >> 4) != 4:
            return
        ihl = (ip[0] & 0x0F) * 4
        ip_total = struct.unpack("!H", ip[2:4])[0]
        if ihl < 20 or ip_total < ihl or ip_total > len(ip):
            return

        proto = ip[9]
        src_ip, dst_ip = struct.unpack("!II", ip[12:20])
        guest_mac = frame[6:12]
        gw_mac = GW_MACS[nic & 1]
        l4 = ip[ihl:ip_total]

        if proto == 17 and len(l4) >= 8:  # UDP
            sport, dport, ulen, _ = struct.unpack("!HHHH", l4[:8])
            if ulen < 8 or ulen > len(l4):
                return
            udata = l4[8:ulen]
            if dport == 53:
                if self.guard is not None and len(udata) > 512:
                    return
                self._in_background(
                    self._handle_dns(nic, guest_mac, gw_mac, src_ip, dst_ip, sport, udata)
                )
            else:
                await self._handle_udp(nic, guest_mac, gw_mac, src_ip, sport, dst_ip, dport, udata)
        elif proto == 1 and len(l4) >= 8 and l4[0] == 8 and l4[1] == 0:  # ICMP Echo Request
            if self.guard is not None and len(l4) > 1480:
                return
            self._in_background(
                self._handle_icmp(nic, guest_mac, gw_mac, src_ip, dst_ip, bytes(l4))
            )
        elif proto == 6 and len(l4) >= 20:  # TCP
            sport, dport, seq, ack, doff_b, flags, win = struct.unpack("!HHIIBBH", l4[:16])
            doff = (doff_b >> 4) * 4
            if doff < 20 or doff > len(l4):
                return
            tdata = l4[doff:]
            await self._handle_tcp(
                nic, guest_mac, gw_mac, src_ip, sport, dst_ip, dport, seq, ack, flags, win, tdata
            )

    def _in_background(self, job: Coroutine[Any, Any, None]) -> None:
        """Lookups and pings run beside the rest. Public mode: only so many unfinished ones per visitor."""
        v = self.visitor
        if v is None or self.guard is None:
            asyncio.create_task(job)
            return
        if v.waiting >= self.guard.MAX_WAITING:
            job.close()
            return
        v.waiting += 1

        async def run() -> None:
            try:
                await job
            finally:
                v.waiting -= 1

        asyncio.create_task(run())

    async def _handle_dns(
        self,
        nic: int,
        guest_mac: bytes,
        gw_mac: bytes,
        src_ip: int,
        dst_ip: int,
        sport: int,
        dns: bytes,
    ) -> None:
        if len(dns) < 17:
            return
        # Parse QNAME
        pos = 12
        labels: list[str] = []
        while pos < len(dns):
            lab = dns[pos]
            pos += 1
            if lab == 0:
                break
            if (lab & 0xC0) or pos + lab > len(dns):
                return
            labels.append(dns[pos : pos + lab].decode("ascii", errors="replace"))
            pos += lab
        if pos + 4 > len(dns):
            return
        qtype, qclass = struct.unpack("!HH", dns[pos : pos + 4])
        q_end = pos + 4
        qname = ".".join(labels)

        rd_bit = dns[2] & 0x01
        if self.guard is not None and self.visitor is not None and self.guard.day_used_up(self.visitor):
            rep = dns[:2] + bytes([0x80 | rd_bit, 0x82]) + struct.pack("!HHHH", 1, 0, 0, 0) + dns[12:q_end]
            await self.send_udp(nic, guest_mac, gw_mac, dst_ip, src_ip, 53, sport, rep)
            return
        if qtype == 28:  # AAAA -> empty NOERROR so IPv4 A lookup proceeds immediately
            rep = dns[:2] + bytes([0x80 | rd_bit, 0x80]) + struct.pack("!HHHH", 1, 0, 0, 0) + dns[12:q_end]
            await self.send_udp(nic, guest_mac, gw_mac, dst_ip, src_ip, 53, sport, rep)
            return
        if self.visitor is not None and not self.visitor.lookups.take():
            return

        ips: list[int] = []
        if qtype == 1 and qclass == 1 and qname:
            try:
                loop = asyncio.get_running_loop()
                if self.guard is not None:
                    assert self.visitor is not None
                    async with self.visitor.lookups_open:
                        if self.closed:
                            return
                        ips = await loop.run_in_executor(self.guard.dns_pool, _sync_public_dns_a, qname, 2.0)
                else:
                    infos = await asyncio.wait_for(
                        loop.getaddrinfo(qname, None, family=socket.AF_INET, type=socket.SOCK_STREAM),
                        timeout=3.0,
                    )
                    seen: set[str] = set()
                    for info in infos:
                        ip_s = info[4][0]
                        if ip_s not in seen:
                            seen.add(ip_s)
                            ips.append(str_to_ip(ip_s))
                            if len(ips) >= 4:
                                break
            except Exception:
                ips = []

        if self.verbose:
            print(f"  [net/dns] nic{nic} {qname!r} (qtype={qtype}) -> {[ip_to_str(x) for x in ips]}")

        if ips:
            ans = b"".join(
                struct.pack("!HHHIHI", 0xC00C, 1, 1, 120, 4, ip_u32) for ip_u32 in ips
            )
            hdr = dns[:2] + bytes([0x80 | rd_bit, 0x80]) + struct.pack("!HHHH", 1, len(ips), 0, 0)
            rep = hdr + dns[12:q_end] + ans
        else:
            rcode = 3 if qtype == 1 else 0  # NXDOMAIN for missing A, NOERROR for other types
            hdr = dns[:2] + bytes([0x80 | rd_bit, 0x80 | rcode]) + struct.pack("!HHHH", 1, 0, 0, 0)
            rep = hdr + dns[12:q_end]

        await self.send_udp(nic, guest_mac, gw_mac, dst_ip, src_ip, 53, sport, rep)

    async def _handle_icmp(
        self,
        nic: int,
        guest_mac: bytes,
        gw_mac: bytes,
        src_ip: int,
        dst_ip: int,
        icmp_req: bytes,
    ) -> None:
        if self.guard is not None and self.visitor is not None:
            if (
                not is_public_ipv4(dst_ip)
                or dst_ip in self.guard.blocked
                or not self.visitor.pings.take()
                or self.guard.day_used_up(self.visitor)
            ):
                return
        dst_str = ip_to_str(dst_ip)
        loop = asyncio.get_running_loop()
        if self.guard is not None and self.visitor is not None:
            async with self.visitor.pings_open:
                if self.closed:
                    return
                res = await loop.run_in_executor(self.guard.ping_pool, _sync_icmp_echo, dst_str, icmp_req)
        else:
            res = await loop.run_in_executor(None, _sync_icmp_echo, dst_str, icmp_req)
        if res is not None:
            ttl, icmp_rep = res
            if self.verbose:
                print(f"  [net/icmp] nic{nic} ping {dst_str} -> reply ttl={ttl}")
            await self.send_ipv4(nic, guest_mac, gw_mac, dst_ip, src_ip, 1, icmp_rep, ttl=ttl)

    async def _handle_tcp(
        self,
        nic: int,
        guest_mac: bytes,
        gw_mac: bytes,
        src_ip: int,
        sport: int,
        dst_ip: int,
        dport: int,
        seq: int,
        ack: int,
        flags: int,
        win: int,
        data: bytes,
    ) -> None:
        key = (nic, src_ip, sport, dst_ip, dport)
        flow = self.tcp_flows.get(key)
        if flow is None:
            if (flags & 0x02) and not (flags & 0x10):  # Pure SYN
                ok: Optional[bool] = True
                if self.guard is not None and self.visitor is not None:
                    ok = await self.guard.dest_allowed(dst_ip, dport) and self.guard.may_connect(self.visitor)
                if ok is None:
                    return
                if not ok:
                    # Fail fast with RST|ACK: not a web page, one of our own networks, or over the limit
                    seg = struct.pack("!HHIIBBHHH", dport, sport, 0, (seq + 1) & 0xFFFFFFFF, 0x50, 0x14, 0, 0, 0)
                    csum = l4_csum(dst_ip, src_ip, 6, seg)
                    seg = seg[:16] + struct.pack("!H", csum) + seg[18:]
                    await self.send_ipv4(nic, guest_mac, gw_mac, dst_ip, src_ip, 6, seg)
                    return
                # Evict stale flows if at limit
                if len(self.tcp_flows) >= self.max_flows:
                    oldest_k = min(self.tcp_flows, key=lambda k: self.tcp_flows[k].last_active)
                    self.tcp_flows[oldest_k].close()
                flow = TcpFlow(
                    self, key, nic, guest_mac, gw_mac, src_ip, sport, dst_ip, dport, seq, win
                )
                self.tcp_flows[key] = flow
                if self.verbose:
                    print(f"  [net/tcp] nic{nic} SYN {ip_to_str(src_ip)}:{sport} -> {ip_to_str(dst_ip)}:{dport}")
                asyncio.create_task(flow.start())
            elif not (flags & 0x04):
                # Unknown non-SYN segment -> RST
                r_seq = ack if (flags & 0x10) else 0
                r_ack = (seq + len(data) + (1 if (flags & 0x01) else 0)) & 0xFFFFFFFF
                seg = struct.pack("!HHIIBBHHH", dport, sport, r_seq, r_ack, 0x50, 0x14, 0, 0, 0)
                csum = l4_csum(dst_ip, src_ip, 6, seg)
                seg = seg[:16] + struct.pack("!H", csum) + seg[18:]
                await self.send_ipv4(nic, guest_mac, gw_mac, dst_ip, src_ip, 6, seg)
            return

        await flow.handle_guest_seg(seq, ack, flags, win, data)

    async def _handle_udp(
        self,
        nic: int,
        guest_mac: bytes,
        gw_mac: bytes,
        src_ip: int,
        sport: int,
        dst_ip: int,
        dport: int,
        data: bytes,
    ) -> None:
        if self.public_relay:
            return  # name lookups have their own handler; no other UDP
        key = (nic, src_ip, sport, dst_ip, dport)
        proto = self.udp_flows.get(key)
        if proto is None:
            now = time.monotonic()
            for k in [k for k, p in self.udp_flows.items() if now - p.last_active > 30.0]:
                p = self.udp_flows.pop(k)
                if p.transport is not None:
                    p.transport.close()
            if len(self.udp_flows) >= self.max_flows:
                oldest_k = min(self.udp_flows, key=lambda k: self.udp_flows[k].last_active)
                p = self.udp_flows.pop(oldest_k)
                if p.transport is not None:
                    p.transport.close()
            loop = asyncio.get_running_loop()
            try:
                _tr, proto_obj = await loop.create_datagram_endpoint(
                    lambda: UdpProxyProtocol(
                        self, nic, guest_mac, gw_mac, src_ip, sport, dst_ip, dport
                    ),
                    remote_addr=(ip_to_str(dst_ip), dport),
                )
                proto = proto_obj  # type: ignore[assignment]
                self.udp_flows[key] = proto
            except Exception:
                return
        proto.last_active = time.monotonic()
        if proto.transport is not None:
            try:
                proto.transport.sendto(data)
            except Exception:
                pass

    def close_all(self) -> None:
        self.closed = True
        for flow in list(self.tcp_flows.values()):
            flow.close()
        self.tcp_flows.clear()
        for p in list(self.udp_flows.values()):
            if p.transport is not None:
                p.transport.close()
        self.udp_flows.clear()


# ============================================================================
# Unified Async HTTP Static File Server + WebSocket /net Endpoint
# ============================================================================
class JES68KDevServer:
    def __init__(
        self,
        web_dir: Path,
        verbose: bool = False,
        public_relay: bool = False,
        allowed_origins: Optional[set[str]] = None,
        relay_secret: str = "",
        max_clients: int = 32,
        max_per_ip: int = 4,
        max_flows: int = 64,
        limits: Optional[RelayLimits] = None,
        idle_timeout: float = 0.0,
        ws_ping_interval: float = 25.0,
    ) -> None:
        self.guard = RelayGuard(limits or RelayLimits()) if public_relay else None
        self.web_dir = web_dir.resolve()
        self.verbose = verbose
        self.public_relay = public_relay
        self.allowed_origins = allowed_origins or set()
        self.relay_secret = relay_secret
        self.max_clients = max_clients
        self.max_per_ip = max_per_ip
        self.max_flows = max_flows
        self.idle_timeout = idle_timeout
        self.ws_ping_interval = ws_ping_interval
        self.active_clients = 0
        self.clients_by_ip: dict[str, int] = {}

    def _client_ip(self, headers: dict[str, str], writer: asyncio.StreamWriter) -> str:
        # CloudFront appends the address it sees; whatever stands before it came from the visitor
        xff = headers.get("x-forwarded-for", "")
        if xff:
            return visitor_key(xff.rsplit(",", 1)[-1])
        peer = writer.get_extra_info("peername")
        return str(peer[0]) if peer else "unknown"

    async def handle_client(
        self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ) -> None:
        try:
            raw_hdr = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), timeout=15.0)
        except Exception:
            writer.close()
            return

        lines = raw_hdr.decode("iso-8859-1", errors="replace").split("\r\n")
        if not lines:
            writer.close()
            return
        parts = lines[0].split(" ")
        if len(parts) < 2:
            writer.close()
            return
        method, raw_target = parts[0].upper(), parts[1]
        path_only = urllib.parse.unquote(raw_target.split("?", 1)[0])

        headers: dict[str, str] = {}
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                k, v = k.strip().lower(), v.strip()
                headers[k] = f"{headers[k]}, {v}" if k in headers else v

        # Lightweight health endpoint (useful for AWS / CloudFront verification)
        if path_only == "/healthz" and method in ("GET", "HEAD"):
            body = b"ok\n"
            writer.write(
                f"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: {len(body)}\r\n"
                "Cache-Control: no-store\r\nConnection: close\r\n\r\n".encode("ascii")
                + (body if method == "GET" else b"")
            )
            await writer.drain()
            writer.close()
            return

        # WebSocket Upgrade on /net
        if path_only == "/net" and headers.get("upgrade", "").lower() == "websocket":
            if self.relay_secret:
                got_secret = headers.get("x-jes68k-relay-key", "")
                if not hmac.compare_digest(got_secret, self.relay_secret):
                    writer.write(b"HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n")
                    await writer.drain()
                    writer.close()
                    return
            if self.allowed_origins:
                origin = headers.get("origin", "")
                if origin not in self.allowed_origins:
                    writer.write(b"HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n")
                    await writer.drain()
                    writer.close()
                    return
            ws_key = headers.get("sec-websocket-key", "")
            if not ws_key or not ws_key.isascii():
                writer.write(b"HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n")
                await writer.drain()
                writer.close()
                return
            cip = self._client_ip(headers, writer)
            visitor = self.guard.visitor(cip) if self.guard is not None else None
            if visitor is not None and (
                self.active_clients >= self.max_clients
                or self.clients_by_ip.get(cip, 0) >= self.max_per_ip
                or not visitor.opens.take()
            ):
                writer.write(b"HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\n\r\n")
                await writer.drain()
                writer.close()
                return
            accept = base64.b64encode(hashlib.sha1(ws_key.encode("ascii") + WS_MAGIC).digest()).decode("ascii")
            resp = (
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept}\r\n"
                "\r\n"
            ).encode("ascii")
            writer.write(resp)
            await self._run_ws_bridge(reader, writer, cip, visitor)
            return

        # In --public-relay mode, static file serving is disabled completely
        if self.public_relay:
            body = b"404 Not Found\n"
            writer.write(
                f"HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: {len(body)}\r\n"
                "Connection: close\r\n\r\n".encode("ascii")
                + (body if method == "GET" else b"")
            )
            await writer.drain()
            writer.close()
            return

        # Standard Static File Server
        if method not in ("GET", "HEAD"):
            writer.write(b"HTTP/1.1 405 Method Not Allowed\r\nConnection: close\r\n\r\n")
            await writer.drain()
            writer.close()
            return

        rel = path_only.lstrip("/")
        if not rel or rel.endswith("/"):
            rel += "index.html"
        target = (self.web_dir / rel).resolve()
        try:
            target.relative_to(self.web_dir)
        except ValueError:
            writer.write(b"HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n")
            await writer.drain()
            writer.close()
            return

        if not target.is_file():
            body = b"404 Not Found\n"
            writer.write(
                f"HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: {len(body)}\r\nConnection: close\r\n\r\n".encode(
                    "ascii"
                )
                + (body if method == "GET" else b"")
            )
            await writer.drain()
            writer.close()
            return

        size = target.stat().st_size
        ctype = MIME_OVERRIDES.get(target.suffix.lower())
        if ctype is None:
            ctype = mimetypes.guess_type(str(target))[0] or "application/octet-stream"
        hdr = (
            "HTTP/1.1 200 OK\r\n"
            f"Content-Type: {ctype}\r\n"
            f"Content-Length: {size}\r\n"
            "Cache-Control: no-cache\r\n"
            "Connection: close\r\n"
            "\r\n"
        ).encode("ascii")
        try:
            writer.write(hdr)
            await writer.drain()
            if method == "GET":
                with open(target, "rb") as f:
                    while True:
                        chunk = f.read(65536)
                        if not chunk:
                            break
                        writer.write(chunk)
                        await writer.drain()
        except (ConnectionError, OSError):
            pass
        finally:
            try:
                writer.close()
            except Exception:
                pass

    async def _run_ws_bridge(
        self,
        reader: asyncio.StreamReader,
        writer: asyncio.StreamWriter,
        client_ip: str = "local",
        visitor: Optional[Visitor] = None,
    ) -> None:
        self.active_clients += 1
        self.clients_by_ip[client_ip] = self.clients_by_ip.get(client_ip, 0) + 1
        bridge = GuestNetBridge(
            writer,
            verbose=self.verbose,
            public_relay=self.public_relay,
            max_flows=self.max_flows,
            guard=self.guard,
            visitor=visitor,
        )
        if self.verbose:
            print(f"  [ws/net] Browser emulator Ethernet bridge CONNECTED ({client_ip}, active={self.active_clients})", flush=True)

        async def keepalive_loop() -> None:
            try:
                while not bridge.closed:
                    await asyncio.sleep(self.ws_ping_interval)
                    if self.guard is not None:
                        self.guard.save()
                    if bridge.closed:
                        break
                    if self.idle_timeout > 0 and (time.monotonic() - bridge.last_guest_rx) > self.idle_timeout:
                        try:
                            await asyncio.wait_for(
                                bridge.send_ws_frame(0x8, b""), DRAIN_SECONDS if self.guard is not None else None
                            )
                        except asyncio.TimeoutError:
                            _drop(writer)
                        bridge.closed = True
                        try:
                            writer.close()
                        except Exception:
                            pass
                        break
                    # CloudFront does not say when a page is closed. Two pings without an answer: nobody is there
                    if self.guard is not None and time.monotonic() - bridge.last_heard > 2 * self.ws_ping_interval:
                        bridge.closed = True
                        _drop(writer)
                        break
                    # RFC 6455 Ping keeps CloudFront 60s origin read timeout alive indefinitely
                    if self.guard is None:
                        await bridge.send_ws_frame(0x9, b"jes68k")
                        continue
                    try:
                        await asyncio.wait_for(bridge.send_ws_frame(0x9, b"jes68k"), DRAIN_SECONDS)
                    except asyncio.TimeoutError:         # the browser side does not read
                        bridge.closed = True
                        _drop(writer)
            except asyncio.CancelledError:
                pass

        ping_task = asyncio.create_task(keepalive_loop()) if self.ws_ping_interval > 0 else None
        try:
            while not bridge.closed:
                msg = await ws_read_message(reader, bridge.heard)
                if msg is None:
                    break
                opcode, payload = msg
                if opcode == 0x8:  # Close
                    await bridge.send_ws_frame(0x8, b"")
                    break
                elif opcode == 0x9:  # Ping -> Pong
                    await bridge.send_ws_frame(0xA, payload)
                elif opcode == 0xA:  # Pong
                    continue
                elif opcode == 0x2 and len(payload) >= 15:  # [nic_idx][Ethernet frame]
                    bridge.last_guest_rx = time.monotonic()
                    nic = payload[0] & 1
                    frame = payload[1:]
                    await bridge.handle_guest_frame(nic, frame)
        finally:
            if ping_task is not None:
                ping_task.cancel()
            bridge.close_all()
            if self.guard is not None:
                self.guard.save()
            self.active_clients = max(0, self.active_clients - 1)
            rem = self.clients_by_ip.get(client_ip, 1) - 1
            if rem <= 0:
                self.clients_by_ip.pop(client_ip, None)
            else:
                self.clients_by_ip[client_ip] = rem
            if self.verbose:
                print(f"  [ws/net] Browser emulator Ethernet bridge DISCONNECTED ({client_ip}, active={self.active_clients})", flush=True)
            try:
                writer.close()
                if self.guard is not None:
                    asyncio.get_running_loop().call_later(LINGER_SECONDS, _drop, writer)
            except Exception:
                pass


# ============================================================================
# Built-In Self-Test (`python3 tools/jes68k_dev_server.py --selftest`)
# ============================================================================
def _build_test_ipv4_frame(
    src_mac: bytes,
    dst_mac: bytes,
    src_ip: int,
    dst_ip: int,
    proto: int,
    l4: bytes,
) -> bytes:
    ip_hdr = struct.pack("!BBHHHBBHII", 0x45, 0, 20 + len(l4), 0x1234, 0x4000, 64, proto, 0, src_ip, dst_ip)
    ip_hdr = ip_hdr[:10] + struct.pack("!H", inet_csum(ip_hdr)) + ip_hdr[12:]
    return dst_mac + src_mac + b"\x08\x00" + ip_hdr + l4


async def _run_selftest() -> None:
    dev = JES68KDevServer(DEFAULT_WEB_DIR, verbose=False)
    server = await asyncio.start_server(dev.handle_client, "127.0.0.1", 0)
    port = server.sockets[0].getsockname()[1]

    # Also spin up a local HTTP echo server so the TCP NAT self-test runs 100% deterministically!
    async def local_echo(r: asyncio.StreamReader, w: asyncio.StreamWriter) -> None:
        await r.read(1024)
        w.write(b"HTTP/1.0 200 OK\r\nContent-Length: 16\r\n\r\nJES68K_NAT_TCP_OK")
        await w.drain()
        w.close()

    echo_srv = await asyncio.start_server(local_echo, "127.0.0.1", 0)
    echo_port = echo_srv.sockets[0].getsockname()[1]

    try:
        # 1. Verify HTTP static serving of index.html
        r, w = await asyncio.open_connection("127.0.0.1", port)
        w.write(b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
        await w.drain()
        resp = await r.read()
        w.close()
        assert b"200 OK" in resp and (b"<title>JES-68K" in resp), "HTTP index.html serve failed"

        # 2. Verify WebSocket /net handshake + DNS + TCP NAT over raw Ethernet frames!
        r, w = await asyncio.open_connection("127.0.0.1", port)
        ws_key = base64.b64encode(b"0123456789abcdef").decode("ascii")
        w.write(
            (
                "GET /net HTTP/1.1\r\n"
                f"Host: 127.0.0.1:{port}\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                f"Sec-WebSocket-Key: {ws_key}\r\n"
                "Sec-WebSocket-Version: 13\r\n\r\n"
            ).encode("ascii")
        )
        await w.drain()
        hs = await r.readuntil(b"\r\n\r\n")
        assert b"101 Switching Protocols" in hs, f"WS upgrade failed: {hs!r}"

        def send_masked(payload: bytes) -> None:
            mask = b"\x12\x34\x56\x78"
            mp = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
            plen = len(mp)
            if plen < 126:
                hdr = bytes([0x82, 0x80 | plen]) + mask
            else:
                hdr = struct.pack("!BBH", 0x82, 0x80 | 126, plen) + mask
            w.write(hdr + mp)

        guest_mac = b"\x02\x4A\x45\x53\x16\x01"
        guest_ip = str_to_ip("10.16.0.1")
        gw_ip = str_to_ip("10.16.0.254")
        dst_ip = str_to_ip("127.0.0.1")

        # 2a. DNS query for localhost -> 127.0.0.1
        dns_q = (
            struct.pack("!HHHHHH", 0xBEEF, 0x0100, 1, 0, 0, 0)
            + b"\x09localhost\x00"
            + struct.pack("!HH", 1, 1)
        )
        udp_q = struct.pack("!HHHH", 55000, 53, 8 + len(dns_q), 0) + dns_q
        send_masked(b"\x00" + _build_test_ipv4_frame(guest_mac, GW_MACS[0], guest_ip, gw_ip, 17, udp_q))
        await w.drain()
        op, dns_msg = await asyncio.wait_for(ws_read_message(r), timeout=3.0)  # type: ignore[misc]
        assert op == 0x2 and dns_msg[0] == 0
        dns_rep = dns_msg[1 + 14 + 20 + 8 :]
        assert dns_rep[:2] == b"\xBE\xEF" and dns_rep[-4:] == socket.inet_aton("127.0.0.1"), "DNS localhost failed"

        # 2b. Full 3-way TCP handshake + HTTP GET against echo_srv over raw Ethernet frames!
        cli_seq = 1000
        syn = struct.pack("!HHIIBBHHH", 44000, echo_port, cli_seq, 0, 0x50, 0x02, 8192, 0, 0)
        syn = syn[:16] + struct.pack("!H", l4_csum(guest_ip, dst_ip, 6, syn)) + syn[18:]
        send_masked(b"\x00" + _build_test_ipv4_frame(guest_mac, GW_MACS[0], guest_ip, dst_ip, 6, syn))
        await w.drain()

        op, synack_msg = await asyncio.wait_for(ws_read_message(r), timeout=3.0)  # type: ignore[misc]
        assert op == 0x2
        sa_tcp = synack_msg[1 + 14 + 20 :]
        srv_seq, sa_ack, _, sa_flags = struct.unpack("!IIBB", sa_tcp[4:14])
        assert sa_flags == 0x12 and sa_ack == cli_seq + 1, "TCP SYN-ACK mismatch"

        # Send ACK + HTTP GET
        req_bytes = b"GET / HTTP/1.0\r\n\r\n"
        get_seg = struct.pack(
            "!HHIIBBHHH", 44000, echo_port, cli_seq + 1, srv_seq + 1, 0x50, 0x18, 8192, 0, 0
        ) + req_bytes
        get_seg = get_seg[:16] + struct.pack("!H", l4_csum(guest_ip, dst_ip, 6, get_seg)) + get_seg[18:]
        send_masked(b"\x00" + _build_test_ipv4_frame(guest_mac, GW_MACS[0], guest_ip, dst_ip, 6, get_seg))
        await w.drain()

        got_body = b""
        for _ in range(6):
            op, seg_msg = await asyncio.wait_for(ws_read_message(r), timeout=3.0)  # type: ignore[misc]
            t = seg_msg[1 + 14 + 20 :]
            doff = (t[12] >> 4) * 4
            got_body += t[doff:]
            if b"JES68K_NAT_TCP_OK" in got_body:
                break
        assert b"JES68K_NAT_TCP_OK" in got_body, f"TCP NAT HTTP response missing: {got_body!r}"
        w.close()

        # 3. Verify --public-relay SSRF/IMDS/SMTP/Origin/Secret security hardening!
        assert is_public_ipv4(str_to_ip("1.1.1.1")) and is_public_ipv4(str_to_ip("8.8.8.8"))
        for bad_ip in ("127.0.0.1", "10.0.0.2", "10.0.1.50", "100.64.0.1", "169.254.169.254", "172.16.0.1", "192.168.1.1", "224.0.0.1"):
            assert not is_public_ipv4(str_to_ip(bad_ip)), f"Public filter leaked {bad_ip}"

        pub_srv_obj = JES68KDevServer(
            DEFAULT_WEB_DIR,
            public_relay=True,
            allowed_origins={"https://jes68k.jes.quest"},
            relay_secret="selftest-secret-key",
            max_flows=24,
            idle_timeout=900.0,
        )
        pub_srv = await asyncio.start_server(pub_srv_obj.handle_client, "127.0.0.1", 0)
        pub_port = pub_srv.sockets[0].getsockname()[1]
        try:
            # 3a. /healthz -> 200 OK, /index.html -> 404 in relay-only mode
            r, w = await asyncio.open_connection("127.0.0.1", pub_port)
            w.write(b"GET /healthz HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
            await w.drain()
            assert b"200 OK" in await r.read()
            w.close()

            r, w = await asyncio.open_connection("127.0.0.1", pub_port)
            w.write(b"GET /index.html HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
            await w.drain()
            assert b"404 Not Found" in await r.read()
            w.close()

            # 3b. Missing/wrong secret or wrong origin -> 403 Forbidden
            r, w = await asyncio.open_connection("127.0.0.1", pub_port)
            w.write(
                f"GET /net HTTP/1.1\r\nHost: 127.0.0.1:{pub_port}\r\n"
                f"Origin: https://evil.example\r\nX-JES68K-Relay-Key: selftest-secret-key\r\n"
                f"Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {ws_key}\r\n\r\n".encode("ascii")
            )
            await w.drain()
            assert b"403 Forbidden" in await r.read()
            w.close()

            # 3c. Valid Origin + Secret upgrades, and blocks IMDS/private/loopback/SMTP with immediate RST|ACK
            r, w = await asyncio.open_connection("127.0.0.1", pub_port)
            w.write(
                f"GET /net HTTP/1.1\r\nHost: 127.0.0.1:{pub_port}\r\n"
                f"Origin: https://jes68k.jes.quest\r\nX-JES68K-Relay-Key: selftest-secret-key\r\n"
                f"Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {ws_key}\r\n\r\n".encode("ascii")
            )
            await w.drain()
            hs = await r.readuntil(b"\r\n\r\n")
            assert b"101 Switching Protocols" in hs
            for blocked_ip, blocked_port in (("127.0.0.1", echo_port), ("169.254.169.254", 80), ("10.0.1.50", 22), ("1.1.1.1", 25)):
                dip = str_to_ip(blocked_ip)
                syn = struct.pack("!HHIIBBHHH", 44100, blocked_port, 5000, 0, 0x50, 0x02, 8192, 0, 0)
                syn = syn[:16] + struct.pack("!H", l4_csum(guest_ip, dip, 6, syn)) + syn[18:]
                send_masked(b"\x00" + _build_test_ipv4_frame(guest_mac, GW_MACS[0], guest_ip, dip, 6, syn))
                await w.drain()
                op, rst_msg = await asyncio.wait_for(ws_read_message(r), timeout=2.0)  # type: ignore[misc]
                assert op == 0x2 and (rst_msg[1 + 14 + 20 + 13] & 0x04) != 0, f"Expected RST for {blocked_ip}:{blocked_port}"
            w.close()
        finally:
            pub_srv.close()

        print("  [PASS] jes68k_dev_server.py HTTP + WebSocket /net + DNS + TCP NAT + public-relay security self-test passed!")
    finally:
        echo_srv.close()
        server.close()


async def _serve(
    host: str,
    port: int,
    web_dir: Path,
    verbose: bool,
    public_relay: bool = False,
    allowed_origins: Optional[set[str]] = None,
    relay_secret: str = "",
    max_clients: int = 32,
    max_per_ip: int = 4,
    max_flows: int = 64,
    limits: Optional[RelayLimits] = None,
    idle_timeout: float = 0.0,
    ws_ping_interval: float = 25.0,
) -> None:
    dev = JES68KDevServer(
        web_dir,
        verbose=verbose,
        public_relay=public_relay,
        allowed_origins=allowed_origins,
        relay_secret=relay_secret,
        max_clients=max_clients,
        max_per_ip=max_per_ip,
        max_flows=max_flows,
        limits=limits,
        idle_timeout=idle_timeout,
        ws_ping_interval=ws_ping_interval,
    )
    server = await asyncio.start_server(dev.handle_client, host, port)
    mode = "HARDENED PUBLIC WSS RELAY" if public_relay else "Dev Server"
    print(f"JES-68K {mode} running on http://{host}:{port}/  (WS Ethernet NAT bridge: ws://{host}:{port}/net)", flush=True)
    async with server:
        await server.serve_forever()


def main() -> int:
    ap = argparse.ArgumentParser(description="JES-68K HTTP + WebSocket Ethernet NAT Dev Server")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--dir", type=Path, default=DEFAULT_WEB_DIR)
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--public-relay", action="store_true", help="Relay for a public site: no static files, only web pages, name lookups and ping, with the limits of RelayLimits")
    ap.add_argument("--allowed-origin", action="append", default=[], help="Allowed WebSocket Origin header (repeatable)")
    ap.add_argument("--relay-secret", default="", help="Required X-JES68K-Relay-Key header value (or JES68K_RELAY_SECRET env)")
    ap.add_argument("--max-clients", type=int, default=32)
    ap.add_argument("--max-per-ip", type=int, default=4)
    ap.add_argument("--max-flows", type=int, default=0, help="Max concurrent TCP/UDP flows per client (default 16 public, 64 local)")
    ap.add_argument("--telnet-host", action="append", default=[], help="Public mode: a host that telnet may reach (repeatable)")
    ap.add_argument("--blocked-dest", action="append", default=[], help="Public mode: a public IPv4 address that stays out of reach, such as one of your own servers (repeatable)")
    ap.add_argument("--visitor-mb-per-day", type=int, default=100, help="Public mode: megabytes per visitor and day")
    ap.add_argument("--total-mb-per-day", type=int, default=1000, help="Public mode: megabytes per day for all visitors together")
    ap.add_argument("--state-file", type=Path, default=None, help="Public mode: keeps today's totals over a restart")
    ap.add_argument("--idle-timeout", type=float, default=-1.0, help="Disconnect idle WS clients after N seconds (default 900 public, 0 local)")
    ap.add_argument("--ws-ping", type=float, default=-1.0, help="WebSocket keepalive Ping interval in seconds (default 10 public, 25 local)")
    args = ap.parse_args()

    if args.selftest:
        asyncio.run(_run_selftest())
        return 0
    secret = args.relay_secret or os.environ.get("JES68K_RELAY_SECRET", "")
    if args.public_relay and not secret and args.host not in ("127.0.0.1", "::1", "localhost"):
        ap.error("--public-relay needs JES68K_RELAY_SECRET: without it, whoever reaches the port could claim any address")
    origins = {o.strip() for item in args.allowed_origin for o in item.split(",") if o.strip()}
    max_flows = args.max_flows if args.max_flows > 0 else (16 if args.public_relay else 64)
    limits = RelayLimits(
        telnet_hosts=tuple(args.telnet_host),
        blocked_dests=tuple(args.blocked_dest),
        visitor_bytes_per_day=args.visitor_mb_per_day * 1_000_000,
        total_bytes_per_day=args.total_mb_per_day * 1_000_000,
        state_file=args.state_file,
    )
    idle_to = args.idle_timeout if args.idle_timeout >= 0 else (900.0 if args.public_relay else 0.0)
    ws_ping = args.ws_ping if args.ws_ping >= 0 else (10.0 if args.public_relay else 25.0)
    try:
        asyncio.run(
            _serve(
                args.host,
                args.port,
                args.dir,
                args.verbose,
                public_relay=args.public_relay,
                allowed_origins=origins,
                relay_secret=secret,
                max_clients=args.max_clients,
                max_per_ip=args.max_per_ip,
                max_flows=max_flows,
                limits=limits,
                idle_timeout=idle_to,
                ws_ping_interval=ws_ping,
            )
        )
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
