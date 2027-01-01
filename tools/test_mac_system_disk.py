#!/usr/bin/env python3
"""Tests for build_mac_system_disk.py, on a small disk made up here: nothing of Apple's is needed.

The made-up disk holds files that say they belong to System 7.5.3, files that don't, a font, an old alias, deleted
data in the free space and old data behind the end of a file. The tool has to keep the first kind byte by byte and to
leave no trace of the rest.
"""
from __future__ import annotations

import struct
import sys
import traceback
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_mac_system_disk as b  # noqa: E402

SECRET = b"OTHER COMPANY SERIAL 12345"
STAMP = b"\x07S\x80\x00\x00\x00\x057.5.3\x18System 7.5 Version 7.5.3"
T0 = 0xD0000000


def resources(*items: tuple[bytes, int, bytes]) -> bytes:
    """A resource fork with these resources (type, number, contents)."""
    data, refs, types = b"", b"", {}
    for ty, num, body in items:
        types.setdefault(ty, []).append((num, len(data)))
        data += struct.pack(">I", len(body)) + body
    lst, at = struct.pack(">H", len(types) - 1), 2 + 8 * len(types)
    for ty, got in types.items():
        lst += ty + struct.pack(">HH", len(got) - 1, at + len(refs))
        refs += b"".join(struct.pack(">hHII", n, 0xFFFF, o, 0) for n, o in got)
    rmap = bytes(24) + struct.pack(">HH", 28, 28 + len(lst) + len(refs)) + lst + refs
    head = struct.pack(">IIII", 256, 256 + len(data), len(data), len(rmap))
    return head + bytes(240) + data + rmap


def alias(volume: bytes, parent: int, folder: bytes, name: bytes, number: int) -> bytes:
    """What the Finder stores in an alias: the names of the disk, the folder and the file, their numbers, and the whole path."""
    out = bytearray(150)
    struct.pack_into(">HHH", out, 4, 0, 2, 0)
    out[10:11 + len(volume)] = bytes([len(volume)]) + volume
    struct.pack_into(">I2sHI", out, 38, T0, b"BD", 5, parent)
    out[50:51 + len(name)] = bytes([len(name)]) + name
    struct.pack_into(">I", out, 114, number)
    for tag, data in ((0, folder), (1, struct.pack(">I", parent)), (2, volume + b":" + folder + b":" + name), (6, b".Sony")):
        out += struct.pack(">hH", tag, len(data)) + data + bytes(len(data) & 1)
    out += struct.pack(">hH", -1, 0)
    struct.pack_into(">H", out, 4, len(out))
    return bytes(out)


def refused(work, word: str):
    try:
        work()
    except SystemExit as e:
        assert word in str(e), e
    else:
        raise AssertionError(f"accepted, although: {word}")


def made_up_disk() -> bytes:
    apple = resources((b"vers", 2, STAMP), (b"CODE", 0, b"apple code" * 700))
    dns = struct.pack(">H", 1) + b"\x01\x01\x01\x01\x01someone.example\0"
    tree = {"System Folder": {
        "Apple Menu Items": {
            "Calculator": (b"dfil", b"calc", b"", apple),
            "Control Panels": (b"fact", b"MACS", b"", resources((b"alis", 0, alias(b"Old Name", 17, b"System Folder", b"Control Panels", 22)), (b"ICN#", 1, b"icon"))),
            "Microsoft Word": (b"adrp", b"MSWD", b"", resources((b"alis", 0, SECRET)))},
        "Control Panels": {"MacTCP": (b"cdev", b"ztcp", b"", resources((b"vers", 2, STAMP), (b"dnsl", 128, dns)))},
        "Extensions": {"Later Extension": (b"INIT", b"appr", b"", resources((b"vers", 1, b"Copyright Apple 1998"), (b"CODE", 0, SECRET)))},
        "Fonts": {"Geneva": (b"FFIL", b"DMOV", b"", resources((b"FOND", 3, b"font"))),
                  "Their Font": (b"FFIL", b"DMOV", b"", resources((b"FOND", 9, SECRET)))},
        "Launcher Items": {"SimpleText": (b"adrp", b"ttxt", b"", resources((b"alis", 0, alias(b"Old Name", 40, b"Applications", b"Word", 41))))},
        "Preferences": {"Word Settings": (b"pref", b"MSWD", SECRET, b"")},
        "Startup Items": {},
        "Finder": (b"FNDR", b"MACS", b"finder data", apple),
        "System": (b"zsys", b"MACS", b"", apple)},
        "Applications": {"Word": (b"APPL", b"MSWD", SECRET * 300, resources((b"vers", 1, SECRET)))},
        "Icon\r": (b"\0\0\0\0", b"\0\0\0\0", b"", resources((b"icl8", 1, SECRET))),
        "Desktop DB": (b"BTFL", b"DMGR", SECRET, b"")}
    disk = bytearray(b.make_disk("Old Name", tree, size=4 << 20, when=T0, root_flags=0x0500))
    v = b.Volume(bytes(disk))
    first_free = max(a + n for f in v.files() for a, n in f.extents) if v.files() else 0
    at = v.offset(first_free + 3)
    disk[at:at + len(SECRET)] = SECRET                              # a deleted file
    f = next(f for f in v.files() if f.name == "Finder")
    end = v.offset(f.extents[0][0]) + len(b"finder data")
    disk[end:end + len(SECRET)] = SECRET                            # behind the end of a file that stays
    return bytes(disk)


def test_keeps_only_system_753():
    old, new = b.Volume(made_up_disk()), b.Volume(b.clean(made_up_disk(), "Macintosh HD"))
    names = sorted(f.path for f in new.files())
    assert names == ["System Folder:Apple Menu Items:Calculator", "System Folder:Apple Menu Items:Control Panels",
                     "System Folder:Control Panels:MacTCP", "System Folder:Finder", "System Folder:Fonts:Geneva",
                     "System Folder:System"], names
    before = {f.path: f for f in old.files()}
    for f in new.files():
        o = before[f.path]
        assert (f.type, f.creator, f.created, f.modified, f.cnid) == (o.type, o.creator, o.created, o.modified, o.cnid), f.path
        assert new.data(f) == old.data(o), f.path
        if f.name not in ("MacTCP", "Control Panels"):
            assert new.rsrc(f) == old.rsrc(o), f.path


def test_no_trace_of_the_rest():
    disk = b.clean(made_up_disk(), "Macintosh HD")
    assert SECRET in made_up_disk()
    for word in (SECRET, b"Applications", b"Microsoft", b"MSWD", b"Later Extension", b"Their Font", b"someone.example", b"Old Name", b"Desktop DB"):
        assert word not in disk, word


def test_folders():
    v = b.Volume(b.clean(made_up_disk(), "Macintosh HD"))
    got = {d.path: d.valence for d in v.folders()}
    assert got == {"": 1, "System Folder": 8, "System Folder:Apple Menu Items": 2, "System Folder:Control Panels": 1,
                   "System Folder:Extensions": 0, "System Folder:Fonts": 1, "System Folder:Preferences": 0,
                   "System Folder:Startup Items": 0}, got
    assert v.name == "Macintosh HD"
    assert v.root.flags & 0x0400 == 0, "the disk's own icon is gone, so its mark must go too"
    assert v.blessed == next(d.cnid for d in v.folders() if d.path == "System Folder")


def test_the_volume_is_consistent():
    assert b.check(b.clean(made_up_disk(), "Macintosh HD")) == []
    dirt = b.check(made_up_disk())                                  # only what was hidden there on purpose
    assert len(dirt) == 2 and "data in free block" in dirt[0] and "behind the end" in dirt[1], dirt


def test_check_finds_faults():
    good = b.clean(made_up_disk(), "Macintosh HD")
    def broken(at, new):
        x = bytearray(good); x[at:at + len(new)] = new
        return b.check(bytes(x))
    assert broken(3 * 512, b"\x00"), "a block in use is marked as free"
    assert broken(1024 + 34, b"\x00\x01"), "wrong number of free blocks"
    assert broken(1024 + 84, b"\x00\x00\x00\x63"), "wrong number of files"
    assert broken(len(good) - 1024, b"XX"), "the second copy of the volume's header is damaged"
    assert broken(len(good) - 5000, b"left over"), "data in the free space"
    v = b.Volume(good)
    assert broken(1024 + 37, b"N"), "the header and the directory name the disk differently"
    assert broken(good.index(v.root.rec) + 60, b"old"), "data in a part of the directory that is not used"
    assert b.check(good + bytes(100)), "not whole sectors"
    a, z = (good.index(k) for k, _ in v.records if b.key_name(k) in ("Finder", "Fonts"))
    assert broken(a + 7, b"Zinder"), "names in the wrong order"


def test_clean_twice_is_the_same():
    once = b.clean(made_up_disk(), "Macintosh HD")
    assert b.clean(once, "Macintosh HD") == once


def test_aliases_follow_the_new_disk():
    """An alias names the disk it was made on. It has to name the new one, and one to something that is gone is left out."""
    for name in (b"Macintosh HD", b"A", b"A Longer Name Than Before"):
        v = b.Volume(b.clean(made_up_disk(), name.decode()))
        assert not any(f.name == "SimpleText" for f in v.files()), "its program is not on the disk"
        target = next(d for d in v.folders() if d.path == "System Folder:Control Panels")
        fork = next(f for f in v.files() if f.name == "Control Panels").forks[1]
        (a, n), = b.find_resources(fork, b"alis")
        assert fork[a:a + n] == alias(name, 17, b"System Folder", b"Control Panels", target.cnid), fork[a:a + n]
        (a, n), = b.find_resources(fork, b"ICN#")
        assert fork[a:a + n] == b"icon"


def test_name_servers_go_wherever_the_panel_is():
    dns = struct.pack(">H", 1) + b"\x01\x01\x01\x01\x01someone.example\0"
    panel = (b"cdev", b"ztcp", b"", resources((b"vers", 2, STAMP), (b"dnsl", 128, dns)))
    system = (b"zsys", b"MACS", b"", resources((b"vers", 2, STAMP)))
    disk = b.make_disk("X", {"MacTCP": panel, "System Folder": {"Control Panels (Disabled)": {"MacTCP 2": panel}, "System": system}}, size=2 << 20, when=T0)
    new = b.clean(disk)
    assert len(b.Volume(new).files()) == 3 and b"someone.example" not in new
    at = disk.index(dns) - 4                                        # a length that runs past the end of the fork
    refused(lambda: b.clean(disk[:at] + struct.pack(">I", 5000) + disk[at + 4:]), "damaged")


def test_damaged_disks_are_refused():
    disk, v = made_up_disk(), b.Volume(made_up_disk())
    f, other = (next(f for f in v.files() if f.name == n) for n in ("Finder", "Word"))
    at = disk.index(f.rec) + 74                                     # where the Finder's first blocks are noted
    for first, n, word in ((v.blocks - 1, 3, "outside"), (60000, 1, "outside"), (other.extents[0][0], 1, "twice")):
        refused(lambda: b.clean(disk[:at] + struct.pack(">HH", first, n) + disk[at + 4:]), word)
    refused(lambda: b.clean(disk + b"x"), "sectors")


def test_only_names_a_mac_allows():
    for name in ("", "Mac:HD", "x" * 28, "x" * 31, "x" * 40):
        refused(lambda: b.clean(made_up_disk(), name), "27")
    disk = b.clean(made_up_disk(), "x" * 27)
    assert b.Volume(disk).name == "x" * 27 and b.check(disk) == []


def test_nothing_points_to_what_is_gone():
    """No window is open and nothing is to be put back into a folder that isn't there; the Mac starts from the System Folder."""
    disk, v = bytearray(made_up_disk()), b.Volume(made_up_disk())
    gone = next(d for d in v.folders() if d.path == "Applications").cnid
    root, finder = disk.index(v.root.rec), disk.index(next(f for f in v.files() if f.name == "Finder").rec)
    struct.pack_into(">I", disk, root + 42, gone)
    struct.pack_into(">I", disk, root + 50, gone)
    struct.pack_into(">I", disk, finder + 68, gone)
    struct.pack_into(">III", disk, 1024 + 92, gone, gone, gone)
    new = b.Volume(b.clean(bytes(disk)))
    assert struct.unpack_from(">I", new.root.rec, 42)[0] == struct.unpack_from(">I", new.root.rec, 50)[0] == 0
    assert struct.unpack_from(">I", next(f for f in new.files() if f.name == "Finder").rec, 68)[0] == 0
    assert struct.unpack(">8I", new.finder_info) == (17, 0, 0, 0, 0, 0, 0, 0)


def test_starts_again_after_a_hard_reset():
    """When a disk was not put away, the IIci's ROM counts the records of the extents tree, and lets itself be stopped after
    size / 12 of them. It divides with a 16-bit result: from 786432 bytes on that overflows, its limit becomes 1, and the Mac
    shows a question mark. So the tree has to be smaller, whatever the other disk has."""
    system = (b"zsys", b"MACS", b"", resources((b"vers", 2, STAMP)))
    disk = b.make_disk("X", {"System Folder": {"System": system}}, size=4 << 20, when=T0, tree_sizes=(1 << 20, 1 << 20))
    new = b.Volume(b.clean(disk))
    assert len(new.extents_tree) // 12 < 65536, len(new.extents_tree)
    assert len(new.catalog) == 1 << 20
    small = b.Volume(b.clean(made_up_disk()))
    assert len(small.extents_tree) == 32768


def test_refuses_another_system():
    other = b.make_disk("X", {"System Folder": {"System": (b"zsys", b"MACS", b"", resources((b"vers", 2, b"System 7.1")))}}, size=2 << 20, when=T0)
    refused(lambda: b.clean(other), "7.5.3")


if __name__ == "__main__":
    bad = 0
    for name, f in list(globals().items()):
        if name.startswith("test_"):
            try:
                f(); print(f"  [PASS] {name[5:].replace('_', ' ')}")
            except Exception:
                bad += 1; print(f"  [FAIL] {name[5:].replace('_', ' ')}"); traceback.print_exc()
    sys.exit(1 if bad else 0)
