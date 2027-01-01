#!/usr/bin/env python3
"""Tests for the public mode of the network relay (jes68k_dev_server.py --public-relay).

Every test opens the relay the way a browser does: a WebSocket through a proxy that appends the visitor's
address to X-Forwarded-For. The "internet" behind the relay is a small server on this computer, so no test
sends anything outside.
"""
from __future__ import annotations

import asyncio
import base64
import contextlib
import io
import os
import struct
import sys
import tempfile
import time
import traceback
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import jes68k_dev_server as relay  # noqa: E402

ORIGIN = "https://jes68k.jes.quest"
GUEST_IP = relay.str_to_ip("10.16.0.10")
GUEST_MAC = b"\x02\x4a\x45\x53\x00\x01"
WEB = "93.184.216.34"        # stands for any web site
BBS = "64.13.139.230"        # stands for the one computer that telnet may reach
OWN = "52.1.2.3"             # stands for one of our own servers


class Internet:
    """Everything the relay opens towards the outside ends here."""

    def __init__(self) -> None:
        self.reached: list[tuple[str, int]] = []
        self.received = 0
        self.udp = 0
        self.pings = 0
        self.lookups = 0
        self.names = {"telehack.com": [BBS], "example.com": [WEB]}

    async def __aenter__(self) -> "Internet":
        self.server = await asyncio.start_server(self._serve, "127.0.0.1", 0)
        self.port = self.server.sockets[0].getsockname()[1]
        self.saved = (asyncio.open_connection, relay._sync_public_dns_a, relay._sync_icmp_echo)
        real = asyncio.open_connection

        async def opened(host: str, port: int, **kw):  # type: ignore[no-untyped-def]
            if kw.pop("test_client", False):
                return await real(host, port, **kw)
            self.reached.append((host, port))
            return await real("127.0.0.1", self.port)

        def lookup(name: str, timeout: float = 2.0) -> list[int]:
            self.lookups += 1
            return [relay.str_to_ip(x) for x in self.names.get(name.lower().rstrip("."), [])]

        def ping(dst: str, req: bytes, timeout: float = 1.8):  # type: ignore[no-untyped-def]
            self.pings += 1
            return 56, b"\x00\x00\x00\x00" + req[4:]

        asyncio.open_connection = opened  # type: ignore[assignment]
        relay._sync_public_dns_a = lookup
        relay._sync_icmp_echo = ping
        loop = asyncio.get_running_loop()
        self.saved_udp = loop.create_datagram_endpoint

        async def datagram(*a, **kw):  # type: ignore[no-untyped-def]
            self.udp += 1
            raise OSError("no UDP in the tests")

        loop.create_datagram_endpoint = datagram  # type: ignore[method-assign]
        return self

    async def __aexit__(self, *exc: object) -> None:
        asyncio.open_connection, relay._sync_public_dns_a, relay._sync_icmp_echo = self.saved  # type: ignore[assignment]
        asyncio.get_running_loop().create_datagram_endpoint = self.saved_udp  # type: ignore[method-assign]
        self.server.close()

    async def _serve(self, r: asyncio.StreamReader, w: asyncio.StreamWriter) -> None:
        """Sends as many bytes as the first line asks for, and counts everything it gets."""
        try:
            line = await r.readline()
            self.received += len(line)
            if line.startswith(b"SEND "):
                left = int(line.split()[1])
                while left > 0:
                    n = min(left, 4096)
                    w.write(b"x" * n)
                    await w.drain()
                    left -= n
            while True:
                more = await r.read(65536)
                if not more:
                    break
                self.received += len(more)
        except (ConnectionError, OSError):
            pass
        finally:
            w.close()


class Visitor:
    """A browser with a guest system in it."""

    def __init__(self, port: int, address: str = "198.51.100.7", forged: str = "", headers: str = "") -> None:
        self.port, self.address, self.forged, self.headers = port, address, forged, headers
        self.sport = 40000 + (int.from_bytes(os.urandom(2), "big") % 9000)

    async def open(self) -> str:
        r, w = await asyncio.open_connection("127.0.0.1", self.port, test_client=True)  # type: ignore[call-arg]
        xff = f"{self.forged}, {self.address}" if self.forged else self.address
        w.write(
            (
                f"GET /net HTTP/1.1\r\nHost: x\r\nOrigin: {ORIGIN}\r\n{self.headers}X-Forwarded-For: {xff}\r\n"
                "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                f"Sec-WebSocket-Key: {base64.b64encode(os.urandom(16)).decode()}\r\n\r\n"
            ).encode()
        )
        await w.drain()
        head = await asyncio.wait_for(r.readuntil(b"\r\n\r\n"), 3)
        self.r, self.w = r, w
        return head.split(b" ")[1].decode()

    def raw(self, first: int, payload: bytes) -> None:
        key = os.urandom(4)
        n = len(payload)
        size = bytes([0x80 | n]) if n < 126 else bytes([0xFE]) + struct.pack("!H", n) if n < 65536 else bytes([0xFF]) + struct.pack("!Q", n)
        self.w.write(bytes([first]) + size + key + bytes(b ^ key[i & 3] for i, b in enumerate(payload)))

    def packet(self, dst: str, proto: int, l4: bytes) -> None:
        self.raw(0x82, b"\x00" + relay._build_test_ipv4_frame(GUEST_MAC, relay.GW_MACS[0], GUEST_IP, relay.str_to_ip(dst), proto, l4))

    def tcp(self, dst: str, port: int, sport: int, seq: int, ack: int, flags: int, data: bytes = b"") -> None:
        s = struct.pack("!HHIIBBHHH", sport, port, seq, ack, 0x50, flags, 16384, 0, 0) + data
        c = relay.l4_csum(GUEST_IP, relay.str_to_ip(dst), 6, s)
        self.packet(dst, 6, s[:16] + struct.pack("!H", c) + s[18:])

    async def answer(self, proto: int, wait: float = 1.5):  # type: ignore[no-untyped-def]
        """The next packet of this protocol, or None. Everything else is skipped."""
        end = asyncio.get_running_loop().time() + wait
        while True:
            left = end - asyncio.get_running_loop().time()
            if left <= 0:
                return None
            try:
                m = await asyncio.wait_for(relay.ws_read_message(self.r), left)
            except asyncio.TimeoutError:
                return None
            if m is None:
                return None
            if m[0] == 0x2 and m[1][1 + 14 + 9] == proto:
                return m[1][1 + 14 + 20 :]

    async def connect(self, dst: str, port: int, wait: float = 1.5) -> str:
        self.sport += 1
        self.tcp(dst, port, self.sport, 5000, 0, 0x02)
        t = await self.answer(6, wait)
        if t is None:
            return "nothing"
        self.srv = (struct.unpack("!I", t[4:8])[0] + 1) & 0xFFFFFFFF
        return "refused" if t[13] & 0x04 else "open"

    async def download(self, dst: str, size: int) -> tuple[int, str]:
        """Asks for size bytes; gives back how many came and how it ended."""
        state = await self.connect(dst, 80)
        if state != "open":
            return 0, state
        p, seq, ack, got = self.sport, 5001, self.srv, 0
        ask = b"SEND %d\n" % size
        self.tcp(dst, 80, p, seq, ack, 0x18, ask)
        seq += len(ask)
        while got < size:
            t = await self.answer(6, 4)
            if t is None:
                return got, "stopped"
            if t[13] & 0x04:
                return got, "reset"
            data = t[20:] if len(t) > 26 else b""
            if data and struct.unpack("!I", t[4:8])[0] == ack:
                got += len(data)
                ack = (ack + len(data)) & 0xFFFFFFFF
                self.tcp(dst, 80, p, seq, ack, 0x10)
        return got, "complete"

    def udp(self, dst: str, port: int, data: bytes) -> None:
        self.packet(dst, 17, struct.pack("!HHHH", 5353, port, 8 + len(data), 0) + data)

    def lookup(self, name: str, kind: int = 1) -> None:
        q = b"".join(bytes([len(x)]) + x.encode() for x in name.split(".")) + struct.pack("!BHH", 0, kind, 1)
        self.udp("10.16.0.254", 53, b"\x12\x34\x01\x00\0\1\0\0\0\0\0\0" + q)

    async def alive(self) -> bool:
        self.raw(0x89, b"there?")
        while True:
            try:
                m = await asyncio.wait_for(relay.ws_read_message(self.r), 2)
            except asyncio.TimeoutError:
                return False
            if m is None:
                return False
            if m[0] == 0xA:
                return True

    def close(self) -> None:
        self.w.close()


class DeafServer:
    """A web server that takes connections and never reads from them."""

    def __init__(self, net: Internet) -> None:
        self.net = net
        self.sockets: list = []

    async def __aenter__(self) -> "DeafServer":
        self.wait = asyncio.Event()

        async def serve(r: asyncio.StreamReader, w: asyncio.StreamWriter) -> None:
            w.transport.pause_reading()  # type: ignore[attr-defined]
            await self.wait.wait()
            w.transport.abort()

        self.server = await asyncio.start_server(serve, "127.0.0.1", 0)
        self.net.port = self.server.sockets[0].getsockname()[1]
        opened = asyncio.open_connection

        async def noted(*a, **kw):  # type: ignore[no-untyped-def]
            r, w = await opened(*a, **kw)
            if not kw.get("test_client"):
                self.sockets.append(w.get_extra_info("socket"))
                self.last = w.transport
            return r, w

        asyncio.open_connection = noted  # type: ignore[assignment]
        return self

    async def __aexit__(self, *exc: object) -> None:
        self.wait.set()
        self.server.close()

    def still_open(self) -> int:
        return sum(s.fileno() != -1 for s in self.sockets)

    async def fill_a_little(self, v: Visitor) -> None:
        """Just so much that something is left unsent, but the relay still takes more."""
        assert await v.connect(WEB, 80) == "open"
        seq = 5001
        while self.last.get_write_buffer_size() < 30_000:
            v.tcp(WEB, 80, v.sport, seq, v.srv, 0x18, b"u" * 1400)
            seq += 1400
            assert await v.alive()

    async def fill(self, v: Visitor, size: int = 1_400_000) -> None:
        """Sends more than all the buffers in between can hold."""
        assert await v.connect(WEB, 80) == "open"
        seq = 5001
        for _ in range(size // 1400):
            v.tcp(WEB, 80, v.sport, seq, v.srv, 0x18, b"u" * 1400)
            seq += 1400
        await asyncio.sleep(1.0)


class Relay:
    """The relay in public mode, with the limits a test asks for."""

    def __init__(self, public: bool = True, **limits: object) -> None:
        kw: dict = dict(public_relay=public, allowed_origins={ORIGIN}, max_flows=16, idle_timeout=900.0)
        if public:
            kw["limits"] = relay.RelayLimits(telnet_hosts=("telehack.com",), blocked_dests=(OWN,), **limits)  # type: ignore[arg-type]
        self.dev = relay.JES68KDevServer(relay.DEFAULT_WEB_DIR, **kw)

    async def __aenter__(self) -> "Relay":
        self.server = await asyncio.start_server(self.dev.handle_client, "127.0.0.1", 0)
        self.port = self.server.sockets[0].getsockname()[1]
        return self

    async def __aexit__(self, *exc: object) -> None:
        self.server.close()
        if self.dev.guard is not None:
            self.dev.guard.save = lambda: None  # type: ignore[method-assign]


async def test_only_web_ports() -> None:
    async with Internet() as net, Relay() as r:
        v = Visitor(r.port)
        assert await v.open() == "101"
        for port in (80, 443):
            assert await v.connect(WEB, port) == "open", port
        for port in (21, 22, 25, 53, 110, 143, 465, 587, 853, 993, 3389, 5432, 6667, 8080, 8443):
            assert await v.connect(WEB, port) == "refused", port
        for dst in ("10.0.0.5", "10.1.1.5", "127.0.0.1", "169.254.169.254", "192.168.0.1", "172.16.0.1", "100.64.0.1", OWN):
            for port in (80, 443):
                assert await v.connect(dst, port) == "refused", (dst, port)
        assert net.reached == [(WEB, 80), (WEB, 443)], net.reached


async def test_telnet_only_to_the_named_host() -> None:
    async with Internet() as net, Relay() as r:
        v = Visitor(r.port)
        await v.open()
        assert await v.connect(WEB, 23) == "refused"
        assert await v.connect(BBS, 23) == "open"      # also when the guest has the address from an earlier visit
        assert await v.connect("10.0.0.5", 23) == "refused"
        for _ in range(8):
            await v.connect(WEB, 23)
        assert net.lookups <= 2, f"each refused telnet costs a lookup: {net.lookups}"
        net.names["telehack.com"] = ["10.0.0.5", "64.13.139.231"]     # its name server may say what it likes
        r.dev.guard.named_checked = -1e9
        assert await v.connect("10.0.0.5", 23) == "refused"
        assert await v.connect("64.13.139.231", 23) == "open"


async def test_no_udp_but_lookups() -> None:
    async with Internet() as net, Relay() as r:
        v = Visitor(r.port)
        await v.open()
        for port in (123, 443, 5060, 1900, 27015):
            v.udp(WEB, port, b"hello")
        v.lookup("example.com")
        rep = await v.answer(17)
        assert rep is not None and relay.str_to_ip(WEB).to_bytes(4, "big") in rep
        assert net.udp == 0 and net.lookups == 1


async def test_forged_address_does_not_help() -> None:
    async with Internet(), Relay() as r:
        r.dev.max_per_ip = 2
        a = Visitor(r.port, forged="203.0.113.1")
        b = Visitor(r.port, forged="203.0.113.2", headers="CloudFront-Viewer-Address: 203.0.113.9:1234\r\n")
        c = Visitor(r.port, forged="203.0.113.3, 203.0.113.4")
        d = Visitor(r.port, headers="X-Forwarded-For: 203.0.113.5\r\n")   # two header lines
        assert (await a.open(), await b.open(), await c.open(), await d.open()) == ("101", "101", "503", "503")
        assert await Visitor(r.port, "198.51.100.8").open() == "101"
        assert set(r.dev.clients_by_ip) == {"198.51.100.7", "198.51.100.8"}


async def test_one_home_with_ipv6_is_one_visitor() -> None:
    async with Internet(), Relay() as r:
        r.dev.max_per_ip = 1
        homes = ("2001:db8:1:ab01::1", "2001:db8:1:abff:1:2:3:4", "2001:db8:1:ac00::1", "nonsense")
        visitors = [Visitor(r.port, home) for home in homes]
        assert [await v.open() for v in visitors] == ["101", "503", "101", "101"]


async def test_reconnecting_does_not_refill_the_limits() -> None:
    async with Internet(), Relay(connects_burst=3, connects_per_second=0.0) as r:
        v = Visitor(r.port)
        await v.open()
        # too fast is no refusal: the guest asks again by itself, and a page with 40 pictures stays complete
        assert [await v.connect(WEB, 80, 0.5) for _ in range(4)] == ["open"] * 3 + ["nothing"]
        v.close()
        again, other = Visitor(r.port), Visitor(r.port, "198.51.100.8")
        await again.open()
        await other.open()
        assert await again.connect(WEB, 80, 0.5) == "nothing"
        assert await other.connect(WEB, 80) == "open"


async def test_pings_and_lookups_are_limited() -> None:
    async with Internet() as net, Relay(pings_burst=3, pings_per_second=0.0, lookups_burst=4, lookups_per_second=0.0) as r:
        v = Visitor(r.port)
        await v.open()
        for i in range(12):
            v.packet(WEB, 1, b"\x08\x00\x00\x00\x00\x01" + struct.pack("!H", i) + b"abcdefgh")
            v.lookup("example.com")
        assert await v.alive()
        await asyncio.sleep(0.2)
        assert (net.pings, net.lookups) == (3, 4), (net.pings, net.lookups)


async def test_one_visitor_cannot_block_the_lookups_of_others() -> None:
    async with Internet() as net, Relay(lookups_burst=100, pings_burst=100) as r:
        quick, quick_ping = relay._sync_public_dns_a, relay._sync_icmp_echo

        def slow(name: str, timeout: float = 2.0) -> list[int]:
            if name.startswith("slow"):
                time.sleep(1.5)
                return []
            return quick(name)

        def slow_ping(dst: str, req: bytes, timeout: float = 1.8):  # type: ignore[no-untyped-def]
            if dst == BBS:
                time.sleep(1.5)
            return quick_ping(dst, req)

        relay._sync_public_dns_a, relay._sync_icmp_echo = slow, slow_ping
        v, other = Visitor(r.port), Visitor(r.port, "198.51.100.8")
        await v.open()
        await other.open()
        for i in range(40):
            v.lookup(f"slow{i}.example")
            v.packet(BBS, 1, b"\x08\x00\x00\x00\x00\x01" + struct.pack("!H", i) + b"abcdefgh")
        assert await v.alive()
        other.lookup("example.com")
        assert await other.answer(17, 0.7) is not None
        other.packet(WEB, 1, b"\x08\x00\x00\x00\x00\x01\x00\x01abcdefgh")
        assert await other.answer(1, 0.7) is not None
        await asyncio.sleep(1.2)
        v.lookup("example.com")
        assert await v.answer(17) is not None, "the visitor's own lookups work again afterwards"


async def test_visitor_has_a_daily_amount() -> None:
    async with Internet(), Relay(visitor_bytes_per_day=120_000, bytes_per_second=10_000_000) as r:
        v, other = Visitor(r.port), Visitor(r.port, "198.51.100.8")
        await v.open()
        await other.open()
        assert await v.download(WEB, 40_000) == (40_000, "complete")
        got, how = await v.download(WEB, 400_000)
        assert how == "reset" and got < 120_000, (got, how)
        assert await v.connect(WEB, 80) == "refused"
        assert await v.alive(), "the page would reconnect every four seconds if the relay hung up"
        assert await other.download(WEB, 40_000) == (40_000, "complete")
        v.close()
        again = Visitor(r.port)
        assert await again.open() == "101"
        assert await again.connect(WEB, 80) == "refused"


async def test_uploads_count_too() -> None:
    async with Internet() as net, Relay(visitor_bytes_per_day=60_000, bytes_per_second=10_000_000) as r:
        v = Visitor(r.port)
        await v.open()
        assert await v.connect(WEB, 80) == "open"
        seq = 5001
        for _ in range(120):
            v.tcp(WEB, 80, v.sport, seq, v.srv, 0x18, b"u" * 1000)
            seq += 1000
        await v.w.drain()
        await asyncio.sleep(0.8)
        assert 0 < net.received < 60_000, net.received
        again = Visitor(r.port)
        await again.open()
        assert await again.connect(WEB, 80) == "refused"


async def test_waiting_lookups_have_a_number() -> None:
    async with Internet() as net, Relay(lookups_burst=1000, pings_burst=1000, bytes_per_second=10_000_000) as r:
        quick = relay._sync_public_dns_a

        def slow(name: str, timeout: float = 2.0) -> list[int]:
            time.sleep(0.03)
            return quick(name)

        relay._sync_public_dns_a = slow
        v = Visitor(r.port)
        await v.open()
        for i in range(300):
            v.lookup(f"a{i}.example")
        await v.alive()
        await asyncio.sleep(1.5)
        assert 30 <= net.lookups <= 75, net.lookups
        for i in range(60):
            v.lookup(f"b{i}.example")
        await v.alive()
        before = net.lookups
        v.close()
        await asyncio.sleep(0.8)
        assert net.lookups - before <= 8, "nobody waits for these answers any more"


async def test_oversized_lookups_and_pings_are_ignored() -> None:
    async with Internet() as net, Relay() as r:
        v = Visitor(r.port)
        await v.open()
        v.lookup(".".join(["x"] * 300))
        v.packet(WEB, 1, b"\x08\x00\x00\x00\x00\x01\x00\x01" + b"p" * 2000)
        v.packet(WEB, 1, b"\x08\x00\x00\x00\x00\x01\x00\x02" + b"p" * 1400)
        assert await v.alive()
        await asyncio.sleep(0.2)
        assert (net.lookups, net.pings) == (0, 1), (net.lookups, net.pings)


async def test_many_names_at_once_are_all_answered() -> None:
    async with Internet() as net, Relay() as r:
        v = Visitor(r.port)
        await v.open()
        for _ in range(15):                 # a page with pictures from 15 hosts; the guest asks for IPv6 and IPv4
            v.lookup("example.com", 28)
            v.lookup("example.com")
        got = 0
        while got < 30 and await v.answer(17, 1.0) is not None:
            got += 1
        assert (got, net.lookups) == (30, 15), (got, net.lookups)


async def test_lookup_fails_at_once_when_the_day_is_used_up() -> None:
    async with Internet() as net, Relay(visitor_bytes_per_day=100) as r:
        v = Visitor(r.port)
        await v.open()
        v.raw(0x82, b"\0" * 200)
        v.lookup("example.com")
        rep = await v.answer(17, 2.0)
        assert rep is not None and rep[8 + 3] & 0x0F == 2, "SERVFAIL, instead of a guest that waits"
        assert net.lookups == 0


async def test_unfinished_messages_count_too() -> None:
    async with Internet(), Relay(bytes_per_second=10_000_000) as r:
        v = Visitor(r.port)
        await v.open()
        for _ in range(20):
            v.raw(0x02, b"d" * 50_000)       # no end of the message ...
            v.raw(0x8A, b"")                 # ... but something else
        assert await v.alive()
        assert r.dev.guard.total_bytes >= 1_000_000, r.dev.guard.total_bytes


async def test_tiny_frames_are_slowed_down() -> None:
    async with Internet(), Relay() as r:
        v, other = Visitor(r.port), Visitor(r.port, "198.51.100.8")
        await v.open()
        await other.open()
        at = time.monotonic()
        for _ in range(2000):
            v.raw(0x82, b"")
        assert await other.alive()
        assert time.monotonic() - at < 0.8, "others must not wait"
        v.raw(0x89, b"there?")
        m = await asyncio.wait_for(relay.ws_read_message(v.r), 8)
        assert m is not None and time.monotonic() - at > 1.4, time.monotonic() - at


async def test_a_web_server_that_never_reads_blocks_nothing() -> None:
    relay.DRAIN_SECONDS, relay.LINGER_SECONDS = 1.0, 1.0
    async with Internet() as net, DeafServer(net) as deaf, Relay(bytes_per_second=50_000_000) as r:
        v = Visitor(r.port)
        await v.open()
        await deaf.fill(v)
        v.w.transport.abort()
        await asyncio.sleep(2.5)
        assert r.dev.active_clients == 0, "the visitor has left, the place must be free"
        assert deaf.still_open() == 0, deaf.still_open()


async def test_connections_really_end() -> None:
    relay.DRAIN_SECONDS, relay.LINGER_SECONDS = 30.0, 1.0
    async with Internet() as net, DeafServer(net) as deaf, Relay(bytes_per_second=50_000_000) as r:
        v = Visitor(r.port)
        await v.open()
        await deaf.fill_a_little(v)
        v.tcp(WEB, 80, v.sport, 5001, v.srv, 0x04)          # the guest resets the connection
        await deaf.fill_a_little(v)
        await asyncio.sleep(1.3)
        assert deaf.still_open() == 1, "unsent data must not keep a connection for good"
        r.dev.guard.visitor("198.51.100.7").bytes_today = 100_000_000
        v.raw(0x82, b"\0" * 20)
        await asyncio.sleep(0.5)
        assert deaf.still_open() == 0, "the day is used up"


async def test_browser_that_stops_reading_gives_its_place_back() -> None:
    relay.DRAIN_SECONDS, relay.LINGER_SECONDS = 1.0, 1.0
    async with Internet(), Relay(bytes_per_second=50_000_000) as r:
        r.dev.ws_ping_interval, r.dev.idle_timeout = 0.3, 2.0
        flows: list = []
        start = relay.TcpFlow.start

        async def noted(self) -> None:  # type: ignore[no-untyped-def]
            flows.append(self)
            await start(self)

        relay.TcpFlow.start = noted  # type: ignore[method-assign]
        try:
            v = Visitor(r.port)
            await v.open()
            assert await v.connect(WEB, 80) == "open"
            v.w.transport.pause_reading()  # type: ignore[attr-defined]
            v.tcp(WEB, 80, v.sport, 5001, v.srv, 0x18, b"SEND 90000000\n")
            last = 0
            for _ in range(600):             # acknowledges everything without reading it, until the relay is stuck
                await asyncio.sleep(0.004)
                v.tcp(WEB, 80, v.sport, 5015, flows[0].srv_seq, 0x10)
                last = flows[0].srv_seq
            await asyncio.sleep(0.1)
            assert flows[0].srv_seq == last, "the relay can still send, so this shows nothing"
            await asyncio.sleep(4.5)
            assert r.dev.active_clients == 0
        finally:
            relay.TcpFlow.start = start  # type: ignore[method-assign]


async def test_closed_pages_give_their_places_back() -> None:
    """CloudFront keeps its side open when a page is closed: pings are received, but nobody answers them."""
    async with Internet(), Relay() as r:
        r.dev.ws_ping_interval = 0.2
        gone = [Visitor(r.port) for _ in range(3)]
        for v in gone:
            assert await v.open() == "101"
        quiet = Visitor(r.port)                             # an open page whose guest sends nothing
        assert await quiet.open() == "101"

        async def browser() -> None:
            while (m := await relay.ws_read_message(quiet.r)) is not None:
                if m[0] == 0x9:
                    quiet.raw(0x8A, m[1])

        answering = asyncio.create_task(browser())
        assert await Visitor(r.port).open() == "503", "four at the same time are allowed"
        await asyncio.sleep(1.5)
        assert r.dev.active_clients == 1, f"{r.dev.active_clients} places are taken, one page is open"
        assert not answering.done(), "the open page was thrown out"
        again = Visitor(r.port)
        assert await again.open() == "101"
        answering.cancel()


async def test_a_used_up_visitor_takes_nothing_from_the_others() -> None:
    async with Internet(), Relay(visitor_bytes_per_day=50_000, bytes_per_second=10_000_000) as r:
        v = Visitor(r.port)
        await v.open()
        r.dev.guard.visitor("198.51.100.7").bytes_today = 50_000
        before = r.dev.guard.total_bytes
        for _ in range(4):
            v.raw(0x82, b"\0" * 500)
        assert await v.alive()
        assert r.dev.guard.total_bytes == before, (before, r.dev.guard.total_bytes)


async def test_totals_are_saved_while_a_visitor_stays() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        state = Path(tmp) / "today.json"
        async with Internet(), Relay(bytes_per_second=50_000_000, state_file=state) as r:
            r.dev.guard.SAVE_EVERY = 100_000
            v = Visitor(r.port)
            await v.open()
            for _ in range(5):
                v.raw(0x82, b"\0" * 50_000)
            assert await v.alive()
            assert state.exists() and '"bytes"' in state.read_text(), "a restart would forget them"


async def test_visitors_cannot_write_log_lines() -> None:
    async with Internet(), Relay() as r:
        r.dev.verbose = True
        v = Visitor(r.port)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            await v.open()
            v.lookup("x\n  [limit] forged")
            assert await v.answer(17) is not None
        assert "forged" in out.getvalue() and "\n  [limit] forged" not in out.getvalue(), out.getvalue()


async def test_strange_key_gets_an_answer() -> None:
    async with Internet(), Relay() as r:
        reader, w = await asyncio.open_connection("127.0.0.1", r.port, test_client=True)  # type: ignore[call-arg]
        w.write((f"GET /net HTTP/1.1\r\nOrigin: {ORIGIN}\r\nX-Forwarded-For: 198.51.100.7\r\nUpgrade: websocket\r\n"
                 "Connection: Upgrade\r\nSec-WebSocket-Key: \u00e9\u00e9\r\n\r\n").encode("latin1"))
        assert b" 400 " in await asyncio.wait_for(reader.readline(), 2)
        w.close()


async def test_slow_lookup_of_the_telnet_host() -> None:
    async with Internet() as net, Relay() as r:
        quick = relay._sync_public_dns_a

        def slow(name: str, timeout: float = 2.0) -> list[int]:
            if name == "telehack.com":
                time.sleep(3.5)
                return []
            return quick(name)

        relay._sync_public_dns_a = slow
        v = Visitor(r.port)
        await v.open()
        at = time.monotonic()
        assert await v.connect(BBS, 23, 5) == "refused"
        assert time.monotonic() - at < 2.6, "everything else of this visitor waits as well"
        relay._sync_public_dns_a = quick
        assert await v.connect(BBS, 23) == "refused"
        r.dev.guard.named_checked -= 11.0
        assert await v.connect(BBS, 23) == "open", "one failed lookup must not close telnet for a minute"


async def test_no_public_start_without_the_secret() -> None:
    env = {k: v for k, v in os.environ.items() if k != "JES68K_RELAY_SECRET"}
    script = str(Path(__file__).resolve().parent / "jes68k_dev_server.py")
    p = await asyncio.create_subprocess_exec(sys.executable, script, "--host", "0.0.0.0", "--port", "0", "--public-relay",
                                             env=env, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT)
    try:
        code = await asyncio.wait_for(p.wait(), 4)
    except asyncio.TimeoutError:
        p.kill()
        code = 0
    assert code != 0, "without it, anybody who reaches the port could claim any address"


async def test_all_visitors_share_a_daily_amount() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        state = Path(tmp) / "today.json"
        lim = dict(total_bytes_per_day=100_000, bytes_per_second=10_000_000, state_file=state)
        day = relay._utc_day
        try:
            relay._utc_day = lambda: "2027-01-01"
            async with Internet():
                async with Relay(**lim) as r:
                    a, b = Visitor(r.port), Visitor(r.port, "198.51.100.8")
                    await a.open()
                    await b.open()
                    assert (await a.download(WEB, 60_000))[1] == "complete"
                    assert (await b.download(WEB, 60_000))[1] == "reset"
                    assert await Visitor(r.port, "198.51.100.9").open() == "101"
                    assert await a.connect(WEB, 80) == "refused"
                    r.dev.guard.save()
                    assert "198.51" not in state.read_text(), "visitors' addresses must not be stored"
                async with Relay(**lim) as r:                       # after a restart
                    c = Visitor(r.port, "198.51.100.9")
                    await c.open()
                    assert await c.connect(WEB, 80) == "refused"
                    relay._utc_day = lambda: "2027-01-02"
                    assert await c.connect(WEB, 80) == "open"
                state.write_text("{ not json")
                async with Relay(**lim) as r:
                    assert await Visitor(r.port).open() == "101"
        finally:
            relay._utc_day = day


async def test_daily_number_of_connections() -> None:
    lim = dict(connects_burst=100, visitor_connects_per_day=4, total_connects_per_day=6)
    async with Internet(), Relay(**lim) as r:
        a, b = Visitor(r.port), Visitor(r.port, "198.51.100.8")
        await a.open()
        await b.open()
        assert [await a.connect(WEB, 80) for _ in range(5)] == ["open"] * 4 + ["refused"]
        assert [await b.connect(WEB, 80) for _ in range(3)] == ["open"] * 2 + ["refused"]


async def test_opening_the_relay_is_limited() -> None:
    async with Internet(), Relay(opens_burst=3, opens_per_second=0.0) as r:
        got = []
        for _ in range(4):
            v = Visitor(r.port)
            got.append(await v.open())
            v.close()
            await asyncio.sleep(0.05)
        assert got == ["101"] * 3 + ["503"], got
        assert await Visitor(r.port, "198.51.100.8").open() == "101"


async def test_speed_limit_covers_both_directions() -> None:
    async with Internet(), Relay(bytes_per_second=100_000) as r:
        loop = asyncio.get_running_loop()
        v = Visitor(r.port)
        await v.open()
        t = loop.time()
        assert (await v.download(WEB, 300_000))[1] == "complete"
        assert loop.time() - t > 0.9, "two seconds' worth may come at once, the rest at the set speed"
        t = loop.time()
        for _ in range(100):
            v.raw(0x82, b"\x00" + b"\xff" * 1500)        # not even a valid packet
        assert await v.alive() or True
        while not await v.alive():
            pass
        assert loop.time() - t > 0.9


async def test_huge_messages_end_the_connection() -> None:
    async with Internet(), Relay() as r:
        v = Visitor(r.port)
        await v.open()
        v.raw(0x02, b"a" * 60_000)
        for _ in range(3):
            v.raw(0x00, b"a" * 60_000)
        try:
            await v.w.drain()
            assert not await v.alive()
        except ConnectionError:
            pass


async def test_the_local_server_stays_open() -> None:
    """make serve on one's own computer has none of these limits."""
    async with Internet() as net, Relay(public=False) as r:
        v = Visitor(r.port)
        await v.open()
        for dst, port in ((WEB, 80), (WEB, 22), (WEB, 8080), ("192.168.0.1", 80), (BBS, 23), (WEB, 23)):
            assert await v.connect(dst, port) == "open", (dst, port)
        for _ in range(60):
            assert await v.connect(WEB, 80) == "open"
        v.udp(WEB, 123, b"hello")
        await v.alive()
        assert net.udp == 1


async def main() -> int:
    tests = [(n, f) for n, f in globals().items() if n.startswith("test_")]
    if len(sys.argv) > 1:
        tests = [(n, f) for n, f in tests if any(a in n for a in sys.argv[1:])]
    bad = 0
    for name, f in tests:
        try:
            await asyncio.wait_for(f(), 30)
            print(f"  [PASS] {name[5:].replace('_', ' ')}")
        except Exception as e:  # noqa: BLE001
            bad += 1
            at = [f.lineno for f in traceback.extract_tb(e.__traceback__) if f.name == name]
            print(f"  [FAIL] {name[5:].replace('_', ' ')}: {type(e).__name__} {e} (line {at[-1] if at else '?'})")
    print(f"network relay: {len(tests) - bad} of {len(tests)} tests passed")
    return 1 if bad or not tests else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
