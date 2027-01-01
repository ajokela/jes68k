#!/usr/bin/env python3
"""
Host USB-C CLI Utility for JES-DG64 (Sega Genesis 64-Pin USB-C Cart Dock).
Talks JECD (binary framing + CRC-16/CCITT-FALSE) with the dock over its USB serial port. It only reads cartridges and
has no command that writes to one. The slot has 5 V only while a command reads it. Exit code 0 = done, 1 = failed,
2 = wrong command line, 3 = ROM saved, but its checksum is not the one in its header.

Usage:
  python3 tools/jes68k_cart_tool.py --selftest
  python3 tools/jes68k_cart_tool.py --port /dev/cu.usbmodemXXXX ping
  python3 tools/jes68k_cart_tool.py --port /dev/cu.usbmodemXXXX probe
  python3 tools/jes68k_cart_tool.py --port /dev/cu.usbmodemXXXX dump game.md
  python3 tools/jes68k_cart_tool.py --port /dev/cu.usbmodemXXXX dump-ram game.srm
  python3 tools/jes68k_cart_tool.py --port /dev/cu.usbmodemXXXX off

macOS and Linux need nothing but Python; Windows needs pyserial.
"""

import argparse
import os
import select
import struct
import sys
import time

try:
    import fcntl
    import termios
    import tty
except ImportError:  # Windows
    termios = None
try:
    import serial
except ImportError:
    serial = None

JECD_MAGIC = b"JECD"
JECD_MAX_PAYLOAD = 1024
DOCK_GENESIS_64 = 0x03
CMD_PING = 0x01
CMD_PROBE_CART = 0x02
CMD_READ_ROM = 0x03
CMD_READ_SRAM = 0x04
CMD_WRITE_SRAM = 0x05  # never sent by this tool
CMD_POWER_OFF = 0x06

STATUS_TEXT = {
    1: "no cartridge in the slot, or it was pulled out",
    2: "the dock refused the request",
    3: "the cartridge draws too much current, the slot was switched off",
    4: "no Sega header: contacts dirty, or not a Genesis cartridge",
    5: "the slot was switched off meanwhile (button, or 5 s without a command)",
}
PING_CART = 0x01
PING_POWERED = 0x02

ROM_MIN = 0x200
ROM_MAX = 0x800000
RAM_MAX = 0x10000
REPLY_S = 0.5
PROBE_S = 2.0
TRIES = 5


class DockError(Exception):
    pass


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else ((crc << 1) & 0xFFFF)
    return crc


def encode_frame(cmd: int, status: int = 0, payload: bytes = b"") -> bytes:
    hdr = JECD_MAGIC + struct.pack("<BBH", cmd, status, len(payload))
    body = hdr + payload
    return body + struct.pack("<H", crc16_ccitt(body))


def decode_frame(raw: bytes):
    if len(raw) < 10 or raw[:4] != JECD_MAGIC:
        raise ValueError("Invalid JECD magic/length")
    cmd, status, plen = struct.unpack("<BBH", raw[4:8])
    if len(raw) < 8 + plen + 2:
        raise ValueError("Truncated JECD frame")
    rx_crc, = struct.unpack("<H", raw[8 + plen : 10 + plen])
    if rx_crc != crc16_ccitt(raw[: 8 + plen]):
        raise ValueError("JECD CRC-16 mismatch")
    return cmd, status, raw[8 : 8 + plen]


def take_frame(buf: bytearray):
    """Removes the next good frame from buf and returns it, None if there is none yet. Skips noise and damaged frames."""
    while True:
        start = buf.find(JECD_MAGIC)
        if start < 0:
            del buf[: max(0, len(buf) - 3)]
            return None
        del buf[:start]
        if len(buf) < 8:
            return None
        plen, = struct.unpack("<H", buf[6:8])
        if plen <= JECD_MAX_PAYLOAD:
            if len(buf) < 10 + plen:
                return None
            try:
                frame = decode_frame(bytes(buf[: 10 + plen]))
                del buf[: 10 + plen]
                return frame
            except ValueError:
                pass
        del buf[:1]


def parse_genesis_header(hdr_256b: bytes) -> dict:
    if len(hdr_256b) < 0x100:
        raise ValueError("Need 256-byte header from $000100")
    if not hdr_256b.startswith((b"SEGA", b" SEGA")):
        raise ValueError("No Sega header")
    console = hdr_256b[0x00:0x10].decode("ascii", errors="replace").strip()
    title = " ".join(hdr_256b[0x20:0x50].decode("ascii", errors="replace").split())
    checksum, = struct.unpack(">H", hdr_256b[0x8E:0x90])
    rom_start, rom_end = struct.unpack(">II", hdr_256b[0xA0:0xA8])
    s_start, s_end = struct.unpack(">II", hdr_256b[0xB4:0xBC])
    # Type bit 7 = RAM, bits 4..3 = on one half of the bus only; next byte $20 = RAM on the bus ($40 = serial EEPROM)
    has_sram = (hdr_256b[0xB0:0xB2] == b"RA" and (hdr_256b[0xB2] & 0x80) != 0 and hdr_256b[0xB3] == 0x20
                and s_start <= s_end <= 0xFFFFFF)
    sram_size = 0
    if has_sram:
        stype = hdr_256b[0xB2] & 0x18
        sram_size = ((s_end - s_start) // 2 + 1) if stype in (0x10, 0x18) else (s_end - s_start + 1)
    return {
        "console": console,
        "title": title,
        "checksum": checksum,
        "rom_size": (rom_end - rom_start) + 1,
        "has_sram": has_sram,
        "sram_size": sram_size,
    }


def rom_checksum(rom: bytes) -> int:
    body = rom[0x200:]
    if len(body) & 1:
        body += b"\0"
    return sum(struct.unpack(f">{len(body) // 2}H", body)) & 0xFFFF


class TermiosPort:
    """Serial port on macOS and Linux, standard library only."""

    def __init__(self, path: str):
        try:
            self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        except OSError as e:
            raise DockError(f"cannot open {path}: {e.strerror}") from e
        try:
            fcntl.ioctl(self.fd, termios.TIOCEXCL)
            tty.setraw(self.fd)
            termios.tcflush(self.fd, termios.TCIOFLUSH)
        except (OSError, termios.error) as e:
            os.close(self.fd)
            raise DockError(f"{path} is not a serial port, or it is in use") from e
        try:  # the dock only answers while DTR is set; opening the port has done it already on most systems
            fcntl.ioctl(self.fd, termios.TIOCMBIS, struct.pack("I", termios.TIOCM_DTR | termios.TIOCM_RTS))
        except OSError:
            pass  # pseudo terminals have no DTR

    def read(self, timeout: float) -> bytes:
        try:
            if not select.select([self.fd], [], [], timeout)[0]:
                return b""
            data = os.read(self.fd, 4096)
        except OSError as e:
            raise DockError("the dock was unplugged") from e
        if not data:
            raise DockError("the dock was unplugged")
        return data

    def write(self, data: bytes):
        try:
            while data:
                if not select.select([], [self.fd], [], 1.0)[1]:
                    raise DockError("the dock takes no data")
                data = data[os.write(self.fd, data) :]
        except OSError as e:
            raise DockError("the dock was unplugged") from e

    def close(self):
        os.close(self.fd)


class PyserialPort:
    """Serial port on Windows."""

    def __init__(self, path: str):
        try:
            self.port = serial.Serial(path, 115200, timeout=0, write_timeout=1.0)
            self.port.dtr = True
            self.port.reset_input_buffer()
        except (OSError, ValueError) as e:  # SerialException is an OSError
            raise DockError(f"cannot open {path}: {e}") from e

    def read(self, timeout: float) -> bytes:
        try:
            self.port.timeout = timeout
            data = self.port.read(1)
            return data + self.port.read(self.port.in_waiting) if data else b""
        except OSError as e:
            raise DockError("the dock was unplugged") from e

    def write(self, data: bytes):
        try:
            self.port.write(data)
        except OSError as e:
            raise DockError("the dock was unplugged") from e

    def close(self):
        self.port.close()


def open_port(path: str):
    if termios is not None:
        return TermiosPort(path)
    if serial is not None:
        return PyserialPort(path)
    raise DockError("Python cannot open serial ports on this system without pyserial (python -m pip install pyserial)")


class Dock:
    def __init__(self, port):
        self.port = port
        self.rx = bytearray()

    def _exchange(self, cmd: int, payload: bytes, timeout: float):
        """One command, one try. Returns (status, payload), None when no good reply came in time."""
        self.port.write(encode_frame(cmd, 0, payload))
        end = time.monotonic() + timeout
        while True:
            frame = take_frame(self.rx)
            if frame is not None:
                if frame[0] == cmd:
                    return frame[1], frame[2]
                continue
            left = end - time.monotonic()
            if left <= 0:
                self.rx.clear()  # half a frame would swallow the replies that follow
                return None
            self.rx += self.port.read(left)

    def ping(self) -> int:
        """Returns the PING_* bits. Whatever the dock still had to say about earlier commands is gone after it."""
        for _ in range(TRIES):
            reply = self._exchange(CMD_PING, b"", REPLY_S)
            if reply is None:
                continue
            if reply[1][:5] != bytes([DOCK_GENESIS_64]) + b"DG64":
                raise DockError("a JECD dock answers, but it is not a JES-DG64")
            if len(reply[1]) < 6:
                raise DockError("the dock has old firmware that can damage battery saves: flash jes_dg64_dock.uf2 first")
            return reply[1][5]
        raise DockError("no answer: not a JES-DG64 dock, or its firmware hangs")

    def request(self, cmd: int, payload: bytes = b"", timeout: float = 0.0) -> bytes:
        for _ in range(TRIES):
            reply = self._exchange(cmd, payload, timeout or REPLY_S)
            if reply is not None:
                status, data = reply
                if status != 0:
                    raise DockError(STATUS_TEXT.get(status, f"the dock reports error {status}"))
                return data
            self.ping()  # so a late reply cannot be taken for the reply to the next command
        raise DockError("the dock answers PING, but not this command")

    def read(self, cmd: int, start: int, size: int, what: str = "") -> bytes:
        out = bytearray()
        try:
            while len(out) < size:
                n = min(JECD_MAX_PAYLOAD, size - len(out))
                data = self.request(cmd, struct.pack("<IH", start + len(out), n))
                if len(data) != n:
                    raise DockError("the dock sent a reply of the wrong length")
                out += data
                if what and (len(out) % 0x10000 == 0 or len(out) == size):
                    print(f"\r{what}: {len(out) // 1024} of {size // 1024} KB", end="", flush=True)
        finally:
            if what:
                print()
        return bytes(out)

    def probe(self) -> dict:
        """Switches the slot on and reads the header."""
        reply = self.request(CMD_PROBE_CART, timeout=PROBE_S)
        if len(reply) != 52:
            raise DockError("the dock sent a reply of the wrong length")
        try:
            info = parse_genesis_header(self.read(CMD_READ_ROM, 0x100, 0x100))
        except ValueError as e:
            raise DockError(STATUS_TEXT[4]) from e
        info["rom_size"], = struct.unpack(">I", reply[48:52])  # the dock has worked it out from the header
        return info

    def power_off(self):
        self.request(CMD_POWER_OFF)
        if self.ping() & PING_POWERED:
            raise DockError("the slot still has 5 V: unplug the dock before you touch the cartridge")


def save_new_file(path: str, data: bytes):
    with open(path, "xb") as f:
        f.write(data)
    print(f"Saved {len(data)} bytes in {path}")


def run_action(dock: Dock, action: str, path: str) -> int:
    bits = dock.ping()
    if action == "ping":
        print(f"JES-DG64 dock: {'cartridge in the slot' if bits & PING_CART else 'no cartridge'}, "
              f"slot {'ON (5 V)' if bits & PING_POWERED else 'off'}")
        return 0
    if action == "off":
        dock.power_off()
        print("Slot is off")
        return 0

    rc = 0
    done = False
    try:
        info = dock.probe()
        ram = f"{info['sram_size']} bytes" if info["has_sram"] else "none"
        print(f"{info['title']}\n  system {info['console']}, ROM {info['rom_size'] // 1024} KB, "
              f"checksum {info['checksum']:04X}, battery RAM {ram}")
        if action == "dump":
            if not ROM_MIN <= info["rom_size"] <= ROM_MAX:
                raise DockError(f"the header gives an impossible ROM size: {info['rom_size']} bytes")
            rom = dock.read(CMD_READ_ROM, 0, info["rom_size"], "ROM")
            save_new_file(path, rom)
            if rom_checksum(rom) == info["checksum"]:
                print("Checksum matches the header")
            else:
                print(f"WARNING: checksum is {rom_checksum(rom):04X}, the header says {info['checksum']:04X}. Clean the "
                      "contacts and compare with a second dump (a few games have a wrong one in the header).",
                      file=sys.stderr)
                rc = 3
        elif action == "dump-ram":
            if not info["has_sram"]:
                raise DockError("this cartridge has no battery RAM that the dock can read")
            if info["sram_size"] > RAM_MAX:
                raise DockError(f"the header gives an impossible RAM size: {info['sram_size']} bytes")
            save_new_file(path, dock.read(CMD_READ_SRAM, 0, info["sram_size"]))
        done = True
    finally:
        try:
            dock.power_off()
        except DockError as e:
            print("WARNING: could not switch the slot off. Unplug the dock before you touch the cartridge.",
                  file=sys.stderr)
            if done:
                raise e
    return rc


# ---------------------------------------------------------------------------
# Self-test: the commands above against a dock made of software
# ---------------------------------------------------------------------------
class FakeDock:
    """Answers like firmware/cart_dock_genesis/src/dg64_dock.c. faults: number of the reply -> what goes wrong with it."""

    def __init__(self, rom: bytes, ram: bytes, faults=None, pull_at=0):
        self.rom, self.ram = rom, ram
        self.faults = dict(faults or {})
        self.pull_at = pull_at
        self.inserted, self.powered = bool(rom), False
        self.replies, self.log = 0, []
        self.rx, self.held = bytearray(), b""

    def answer(self, cmd: int, payload: bytes):
        if cmd == CMD_PING:
            bits = (PING_CART if self.inserted else 0) | (PING_POWERED if self.powered else 0)
            return 0, b"\x03DG64" + bytes([bits])
        if cmd == CMD_POWER_OFF:
            self.powered = False
            return 0, b""
        if not self.inserted:
            self.powered = False
            return 1, b""
        if cmd == CMD_PROBE_CART:
            self.powered = self.rom[0x100:].startswith((b"SEGA", b" SEGA"))
            return (0, self.rom[0x120:0x150] + struct.pack(">I", len(self.rom))) if self.powered else (4, b"")
        if not self.powered:
            return 5, b""
        mem = self.rom if cmd == CMD_READ_ROM else self.ram
        off, n = struct.unpack("<IH", payload)
        return (0, mem[off : off + n]) if n <= JECD_MAX_PAYLOAD and off + n <= len(mem) else (2, b"")

    def receive(self, data: bytes) -> bytes:
        self.rx += data
        out = b""
        while (frame := take_frame(self.rx)) is not None:
            self.log.append(frame[0])
            self.replies += 1
            if self.replies == self.pull_at:
                self.inserted = False
            reply = encode_frame(frame[0], *self.answer(frame[0], frame[2]))
            fault = self.faults.get(self.replies, "")
            if fault == "drop":
                continue
            if fault == "late":  # comes together with the next one
                self.held = reply
                continue
            if fault == "corrupt":
                reply = reply[:-3] + bytes([reply[-3] ^ 1]) + reply[-2:]
            elif fault == "cut":
                reply = reply[: len(reply) // 2]
            elif fault == "noise":
                reply = b"\x00JEC\xffJECD" + reply
            out += self.held + reply
            self.held = b""
        return out


class FakePort:
    def __init__(self, dock):
        self.dock, self.out = dock, b""

    def write(self, data: bytes):
        self.out += self.dock.receive(data)

    def read(self, timeout: float) -> bytes:
        if not self.out:
            time.sleep(min(timeout, 0.001))
        data, self.out = self.out[:64], self.out[64:]
        return data

    def close(self):
        pass


def make_test_rom(size: int, console: bytes, ram_bytes: int) -> bytes:
    rom = bytearray((i * 7 + (i >> 8) * 13) & 0xFF for i in range(size))
    rom[0x100:0x200] = b" " * 0x100
    rom[0x100 : 0x100 + len(console)] = console
    rom[0x120:0x12D] = b"SONIC 3 &   K"
    rom[0x1A0:0x1A8] = struct.pack(">II", 0, size - 1)
    if ram_bytes:
        rom[0x1B0:0x1BC] = b"RA\xF8\x20" + struct.pack(">II", 0x200001, 0x200001 + 2 * (ram_bytes - 1))
    rom[0x18E:0x190] = struct.pack(">H", rom_checksum(bytes(rom)))
    return bytes(rom)


def run_selftest():
    import contextlib
    import io
    import tempfile
    import threading
    global REPLY_S, PROBE_S

    # Framing: known CRC value, damaged frame, noise
    assert crc16_ccitt(b"123456789") == 0x29B1
    frame = encode_frame(CMD_PING, 0, b"JES-DG64")
    assert decode_frame(frame) == (CMD_PING, 0, b"JES-DG64")
    bad = bytearray(frame)
    bad[-3] ^= 0x01
    try:
        decode_frame(bytes(bad))
        raise AssertionError("Corrupted frame was not rejected")
    except ValueError:
        pass
    buf = bytearray(b"JEC" + bytes(bad) + frame + frame[:5])
    assert take_frame(buf) == (CMD_PING, 0, b"JES-DG64") and take_frame(buf) is None and buf == frame[:5]

    # Header: RAM on odd bytes, and a serial EEPROM that is no battery RAM
    rom = make_test_rom(0x40000, b"SEGA GENESIS", 8192)
    ram = bytes((i ^ 0x3C) & 0xFF for i in range(8192))
    info = parse_genesis_header(rom[0x100:0x200])
    assert info["rom_size"] == 0x40000 and info["has_sram"] and info["sram_size"] == 8192
    assert not parse_genesis_header(rom[0x100:0x1B2] + b"\xE8\x40" + rom[0x1B4:0x200])["has_sram"]

    def run(dock, action, path="", gone=False):
        """Returns exit code and output of one command; the slot must be off after it, and nothing may be written.
        gone = the dock stops answering, so only the dock itself can switch the slot off (it does after 5 s)."""
        text = io.StringIO()
        with contextlib.redirect_stdout(text), contextlib.redirect_stderr(text):
            rc = run_command(lambda: FakePort(dock), action, path)
        assert CMD_WRITE_SRAM not in dock.log
        assert gone or not dock.powered, f"{action}: slot still on"
        return rc, text.getvalue()

    normal_times = REPLY_S, PROBE_S
    with tempfile.TemporaryDirectory() as tmp:
        out = os.path.join(tmp, "out.md")
        try:
            REPLY_S = PROBE_S = 0.02

            # Everything goes well
            rc, text = run(FakeDock(rom, ram), "ping")
            assert rc == 0 and "cartridge in the slot, slot off" in text
            rc, text = run(FakeDock(rom, ram), "probe")
            assert rc == 0 and "SONIC 3 & K" in text and "256 KB" in text and "8192 bytes" in text
            assert run(FakeDock(make_test_rom(0x20000, b" SEGA GENESIS", 0), b""), "probe")[0] == 0
            dock = FakeDock(rom, ram)
            dock.powered = True
            assert run(dock, "off")[0] == 0 and dock.log[-2:] == [CMD_POWER_OFF, CMD_PING]
            assert run(FakeDock(rom, ram), "dump-ram", out)[0] == 0 and open(out, "rb").read() == ram

            # A file that exists is never replaced: it may be the only copy of a save
            dock = FakeDock(rom, ram)
            assert run(dock, "dump-ram", out)[0] == 1 and dock.log == [] and open(out, "rb").read() == ram
            os.remove(out)

            # Every kind of damage to a reply, at every stage
            for fault in ("drop", "late", "corrupt", "cut", "noise"):
                dock = FakeDock(rom, ram, {n: fault for n in (1, 2, 3, 4, 9, 50, 51, 120, 259, 260, 261)})
                assert run(dock, "dump", out)[0] == 0 and open(out, "rb").read() == rom, fault
                os.remove(out)

            # Nothing may look like success when it is none
            for dock, action, word in (
                (FakeDock(b"", b""), "dump", "no cartridge"),
                (FakeDock(rom, ram, pull_at=100), "dump", "pulled out"),
                (FakeDock(b"\xFF" * 0x1000, b""), "dump", "no Sega header"),
                (FakeDock(make_test_rom(0x20000, b"SEGA", 0), b""), "dump-ram", "no battery RAM"),
                (FakeDock(rom, ram, {n: "drop" for n in range(1, 1000)}), "ping", "no answer"),
                (FakeDock(rom, ram, {n: "drop" for n in range(40, 1000)}), "dump", "no answer"),
            ):
                rc, text = run(dock, action, out, gone=len(dock.faults) > 900)
                assert rc == 1 and "ERROR" in text and word in text, text
                assert not os.path.exists(out)
            wrong = bytearray(rom)
            wrong[0x5000] ^= 0x10
            rc, text = run(FakeDock(bytes(wrong), ram), "dump", out)
            assert rc == 3 and "WARNING" in text
            os.remove(out)
        finally:
            REPLY_S, PROBE_S = normal_times

        # The command line as a user types it, on a serial port of the operating system
        if termios is not None:
            def cli(*args):
                text = io.StringIO()
                with contextlib.redirect_stdout(text), contextlib.redirect_stderr(text):
                    return main(list(args)), text.getvalue()

            rc, text = cli("--port", os.path.join(tmp, "no_such_port"), "ping")
            assert rc == 1 and "cannot open" in text
            assert cli("ping")[0] == 2 and cli("--port", "x", "dump")[0] == 2
            master, slave = os.openpty()
            tty.setraw(slave)
            dock = FakeDock(rom, ram)
            stop = threading.Event()

            def serve():
                while not stop.is_set():
                    if select.select([master], [], [], 0.05)[0]:
                        reply = dock.receive(os.read(master, 4096))
                        while reply:
                            reply = reply[os.write(master, reply) :]

            thread = threading.Thread(target=serve, daemon=True)
            thread.start()
            try:
                rc, text = cli("--port", os.ttyname(slave), "dump", out)
                assert rc == 0 and open(out, "rb").read() == rom and "Checksum matches" in text, text
                assert not dock.powered and CMD_WRITE_SRAM not in dock.log
            finally:
                stop.set()
                thread.join()
                os.close(master)
                os.close(slave)
    print("  [PASS] jes68k_cart_tool.py: ping/probe/dump/dump-ram/off against a fake dock, damaged replies repeated, "
          "every failure reported")


def run_command(open_it, action: str, path: str) -> int:
    try:
        if path and os.path.exists(path):
            raise DockError(f"{path} exists already, it is not replaced")
        port = open_it()
        try:
            return run_action(Dock(port), action, path)
        finally:
            port.close()
    except (DockError, OSError) as e:
        print(f"ERROR: {e}", file=sys.stderr)
        return 1


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="JES-DG64 Sega Genesis USB-C Cart Dock Tool")
    ap.add_argument("--selftest", action="store_true", help="Run every command against a fake dock")
    ap.add_argument("--port", default="", help="Serial device path (e.g. /dev/cu.usbmodem...)")
    ap.add_argument("action", nargs="?", choices=["ping", "probe", "dump", "dump-ram", "off"], default="ping",
                    help="dump = ROM to FILE, dump-ram = battery RAM to FILE, off = switch the slot off")
    ap.add_argument("file", nargs="?", default="", metavar="FILE", help="New file for dump and dump-ram")
    args = ap.parse_args(argv)

    if args.selftest:
        run_selftest()
        return 0

    if not args.port:
        print("Specify --port /dev/cu.usbmodemXXXX (or run --selftest)", file=sys.stderr)
        return 2
    if (args.action in ("dump", "dump-ram")) != bool(args.file):
        print("dump and dump-ram need the name of a new file, the other commands take none", file=sys.stderr)
        return 2
    return run_command(lambda: open_port(args.port), args.action, args.file)


if __name__ == "__main__":
    sys.exit(main())
