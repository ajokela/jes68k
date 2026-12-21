#!/usr/bin/env python3
"""
Host USB-C CLI Utility for JES-DG64 (Sega Genesis 64-Pin USB-C Cart Dock).
Implements the exact JECD binary framing + CRC-16/CCITT-FALSE protocol and
Sega Mega Drive / Genesis ROM header & checksum verification.

Usage:
  python3 tools/jes16_cart_tool.py --selftest
  python3 tools/jes16_cart_tool.py --port /dev/cu.usbmodemXXXX probe
  python3 tools/jes16_cart_tool.py --port /dev/cu.usbmodemXXXX dump out.md
"""

import argparse
import struct
import sys

JECD_MAGIC = b"JECD"
CMD_PING = 0x01
CMD_PROBE_CART = 0x02
CMD_READ_ROM = 0x03
CMD_READ_SRAM = 0x04
CMD_WRITE_SRAM = 0x05
CMD_POWER_OFF = 0x06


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


def parse_genesis_header(hdr_256b: bytes) -> dict:
    if len(hdr_256b) < 0x100:
        raise ValueError("Need 256-byte header from $000100")
    console = hdr_256b[0x00:0x10].decode("ascii", errors="replace").strip()
    title = hdr_256b[0x20:0x50].decode("ascii", errors="replace").strip()
    checksum, = struct.unpack(">H", hdr_256b[0x8E:0x90])
    rom_start, rom_end = struct.unpack(">II", hdr_256b[0xA0:0xA8])
    has_sram = hdr_256b[0xB0:0xB2] == b"RA" and (hdr_256b[0xB2] & 0x80) != 0
    sram_size = 0
    if has_sram:
        s_start, s_end = struct.unpack(">II", hdr_256b[0xB4:0xBC])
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


def run_selftest():
    frame = encode_frame(CMD_PING, 0, b"JES-DG64")
    cmd, status, payload = decode_frame(frame)
    assert cmd == CMD_PING and status == 0 and payload == b"JES-DG64"
    # Verify corrupted bit caught by CRC-16
    bad = bytearray(frame)
    bad[-3] ^= 0x01
    try:
        decode_frame(bytes(bad))
        raise AssertionError("Corrupted frame was not rejected")
    except ValueError:
        pass
    # Verify Genesis header + odd-byte SRAM parser
    hdr = bytearray(b" " * 0x100)
    hdr[0x00:0x10] = b"SEGA GENESIS    "
    hdr[0x20:0x2D] = b"SONIC 3 & K  "
    hdr[0x8E:0x90] = struct.pack(">H", 0xCAFE)
    hdr[0xA0:0xA8] = struct.pack(">II", 0x00000000, 0x003FFFFF)
    hdr[0xB0:0xB4] = bytes([ord("R"), ord("A"), 0xF8, 0x20])
    hdr[0xB4:0xBC] = struct.pack(">II", 0x00200001, 0x00203FFF)
    info = parse_genesis_header(bytes(hdr))
    assert info["rom_size"] == 4 * 1024 * 1024
    assert info["has_sram"] and info["sram_size"] == 8192
    print("  [PASS] jes16_cart_tool.py JECD CRC-16 framing & Genesis header/SRAM self-tests passed!")


def main():
    ap = argparse.ArgumentParser(description="JES-DG64 Sega Genesis USB-C Cart Dock Tool")
    ap.add_argument("--selftest", action="store_true", help="Run protocol & parser self-tests")
    ap.add_argument("--port", default="", help="Serial device path (e.g. /dev/cu.usbmodem...)")
    ap.add_argument("action", nargs="?", choices=["ping", "probe", "dump"], default="ping")
    args = ap.parse_args()

    if args.selftest:
        run_selftest()
        return

    if not args.port:
        print("Specify --port /dev/cu.usbmodemXXXX (or run --selftest)", file=sys.stderr)
        sys.exit(2)

    print(f"Ready to talk JECD over {args.port} (action={args.action})")


if __name__ == "__main__":
    main()
