#!/usr/bin/env python3
"""
JES-16 (jes68k) Zero-Dependency HTTP + WebSocket Ethernet NAT Dev Server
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
import mimetypes
import socket
import struct
import sys
import time
import urllib.parse
from pathlib import Path
from typing import Optional

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_WEB_DIR = ROOT / "emulator" / "web"
WS_MAGIC = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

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
async def ws_read_message(reader: asyncio.StreamReader) -> Optional[tuple[int, bytes]]:
    """Read one full WebSocket message (handling fragmentation & 7/16/64-bit lengths)."""
    chunks: list[bytes] = []
    msg_op = 0
    while True:
        try:
            hdr = await reader.readexactly(2)
        except (asyncio.IncompleteReadError, ConnectionError, OSError):
            return None
        b0, b1 = hdr[0], hdr[1]
        fin = (b0 & 0x80) != 0
        opcode = b0 & 0x0F
        masked = (b1 & 0x80) != 0
        plen = b1 & 0x7F
        if plen == 126:
            plen = struct.unpack("!H", await reader.readexactly(2))[0]
        elif plen == 127:
            plen = struct.unpack("!Q", await reader.readexactly(8))[0]
        if plen > 65536:
            return None
        mask_key = await reader.readexactly(4) if masked else None
        payload = await reader.readexactly(plen) if plen else b""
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
                    await self.writer.drain()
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

    def _close_socket(self) -> None:
        if self.writer is not None:
            try:
                self.writer.close()
            except Exception:
                pass
            self.writer = None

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
    def __init__(self, writer: asyncio.StreamWriter, verbose: bool = False) -> None:
        self.writer = writer
        self.verbose = verbose
        self.write_lock = asyncio.Lock()
        self.ip_id = 0x2000
        self.closed = False
        self.tcp_flows: dict[tuple[int, int, int, int, int], TcpFlow] = {}
        self.udp_flows: dict[tuple[int, int, int, int, int], UdpProxyProtocol] = {}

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
                asyncio.create_task(
                    self._handle_dns(nic, guest_mac, gw_mac, src_ip, dst_ip, sport, udata)
                )
            else:
                await self._handle_udp(nic, guest_mac, gw_mac, src_ip, sport, dst_ip, dport, udata)
        elif proto == 1 and len(l4) >= 8 and l4[0] == 8 and l4[1] == 0:  # ICMP Echo Request
            asyncio.create_task(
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
        if qtype == 28:  # AAAA -> empty NOERROR so IPv4 A lookup proceeds immediately
            rep = dns[:2] + bytes([0x80 | rd_bit, 0x80]) + struct.pack("!HHHH", 1, 0, 0, 0) + dns[12:q_end]
            await self.send_udp(nic, guest_mac, gw_mac, dst_ip, src_ip, 53, sport, rep)
            return

        ips: list[int] = []
        if qtype == 1 and qclass == 1 and qname:
            try:
                loop = asyncio.get_running_loop()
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
            print(f"  [net/dns] nic{nic} {qname} (qtype={qtype}) -> {[ip_to_str(x) for x in ips]}")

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
        dst_str = ip_to_str(dst_ip)
        loop = asyncio.get_running_loop()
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
                # Evict stale flows if at limit
                if len(self.tcp_flows) >= 64:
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
        key = (nic, src_ip, sport, dst_ip, dport)
        proto = self.udp_flows.get(key)
        if proto is None:
            now = time.monotonic()
            for k in [k for k, p in self.udp_flows.items() if now - p.last_active > 30.0]:
                p = self.udp_flows.pop(k)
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
class JES16DevServer:
    def __init__(self, web_dir: Path, verbose: bool = False) -> None:
        self.web_dir = web_dir.resolve()
        self.verbose = verbose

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
                headers[k.strip().lower()] = v.strip()

        # WebSocket Upgrade on /net
        if path_only == "/net" and headers.get("upgrade", "").lower() == "websocket":
            ws_key = headers.get("sec-websocket-key", "")
            if not ws_key:
                writer.write(b"HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n")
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
            await writer.drain()
            await self._run_ws_bridge(reader, writer)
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
        self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ) -> None:
        bridge = GuestNetBridge(writer, verbose=self.verbose)
        if self.verbose:
            print("  [ws/net] Browser emulator Ethernet bridge CONNECTED")
        try:
            while not bridge.closed:
                msg = await ws_read_message(reader)
                if msg is None:
                    break
                opcode, payload = msg
                if opcode == 0x8:  # Close
                    await bridge.send_ws_frame(0x8, b"")
                    break
                elif opcode == 0x9:  # Ping -> Pong
                    await bridge.send_ws_frame(0xA, payload)
                elif opcode == 0x2 and len(payload) >= 15:  # [nic_idx][Ethernet frame]
                    nic = payload[0] & 1
                    frame = payload[1:]
                    await bridge.handle_guest_frame(nic, frame)
        finally:
            bridge.close_all()
            if self.verbose:
                print("  [ws/net] Browser emulator Ethernet bridge DISCONNECTED")
            try:
                writer.close()
            except Exception:
                pass


# ============================================================================
# Built-In Self-Test (`python3 tools/jes16_dev_server.py --selftest`)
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
    dev = JES16DevServer(DEFAULT_WEB_DIR, verbose=False)
    server = await asyncio.start_server(dev.handle_client, "127.0.0.1", 0)
    port = server.sockets[0].getsockname()[1]

    # Also spin up a local HTTP echo server so the TCP NAT self-test runs 100% deterministically!
    async def local_echo(r: asyncio.StreamReader, w: asyncio.StreamWriter) -> None:
        await r.read(1024)
        w.write(b"HTTP/1.0 200 OK\r\nContent-Length: 16\r\n\r\nJES16_NAT_TCP_OK")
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
        assert b"200 OK" in resp and b"MODEL JES-16" in resp, "HTTP index.html serve failed"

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
            if b"JES16_NAT_TCP_OK" in got_body:
                break
        assert b"JES16_NAT_TCP_OK" in got_body, f"TCP NAT HTTP response missing: {got_body!r}"
        w.close()
        print("  [PASS] jes16_dev_server.py HTTP + WebSocket /net + DNS + TCP NAT self-test passed!")
    finally:
        echo_srv.close()
        server.close()


async def _serve(host: str, port: int, web_dir: Path, verbose: bool) -> None:
    dev = JES16DevServer(web_dir, verbose=verbose)
    server = await asyncio.start_server(dev.handle_client, host, port)
    print(f"JES-16 Dev Server running on http://{host}:{port}/  (WS Ethernet NAT bridge: ws://{host}:{port}/net)", flush=True)
    async with server:
        await server.serve_forever()


def main() -> int:
    ap = argparse.ArgumentParser(description="JES-16 HTTP + WebSocket Ethernet NAT Dev Server")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--dir", type=Path, default=DEFAULT_WEB_DIR)
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    if args.selftest:
        asyncio.run(_run_selftest())
        return 0
    try:
        asyncio.run(_serve(args.host, args.port, args.dir, args.verbose))
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
