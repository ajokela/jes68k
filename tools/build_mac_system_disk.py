#!/usr/bin/env python3
"""Makes a Macintosh disk with nothing but Apple's System 7.5.3 from a System 7.5.3 disk that has more on it.

    python3 tools/build_mac_system_disk.py YOUR-DISK.dsk[.gz] emulator/web/os/mac-system753.dsk.gz [--name "Macintosh HD"]

The disk has to be a plain HFS volume, without a partition map, with an English System 7.5.3.

Apple marked nearly every file of that release with a second version text, "System 7.5 Version 7.5.3". Only files with
this mark are kept, plus the few without one that are listed in ALSO_APPLES, which are recognised by their names alone.
Applications, games, documents, settings and aliases of anybody else are left out.

The new disk is written from scratch, not emptied in place: free space, the ends of the last blocks and the
directory hold no old data. The boot blocks are copied. The result is the same every time.

The disk is Apple's software. It is not part of this project and never goes into the repository.
"""
from __future__ import annotations

import argparse
import gzip
import struct
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path

STAMP = b"System 7.5 Version 7.5.3"
FONTS = ("Chicago", "Courier", "Geneva", "Helvetica", "Monaco", "New York", "Palatino", "Symbol", "Times")
ALSO_APPLES = {f"System Folder:Fonts:{n}" for n in FONTS} | {
    "System Folder:Apple Menu Items:Control Panels", "System Folder:Launcher Items:Script Editor",
    "System Folder:Launcher Items:SimpleText"}                      # aliases to Apple's own programs
# Folders that belong to the system even when they are empty
STANDARD = {"", "Desktop Folder", "Trash", "System Folder"} | {"System Folder:" + n for n in (
    "Apple Menu Items", "Control Panels", "Control Panels (Disabled)", "Extensions", "Extensions (Disabled)", "Fonts",
    "Preferences", "Shutdown Items", "Startup Items")}
FOLDER, FILE, FOLDER_THREAD, FILE_THREAD = 1, 2, 3, 4
CUSTOM_ICON = 0x0400
EXTENTS_TREE = 512 * 1024                                          # at most: with 768 KB or more the IIci's ROM refuses a disk that
                                                                   # was not put away and has a file in many pieces (a 16-bit division)
NODE = 512


@dataclass
class File:
    path: str
    name: str
    parent: int
    rec: bytes
    extents: list[tuple[int, int]] = field(default_factory=list)    # every block range of both forks
    forks: list[bytes] = field(default_factory=list)                # data, resource

    type = property(lambda s: s.rec[4:8])
    creator = property(lambda s: s.rec[8:12])
    cnid = property(lambda s: struct.unpack_from(">I", s.rec, 20)[0])
    created = property(lambda s: struct.unpack_from(">I", s.rec, 44)[0])
    modified = property(lambda s: struct.unpack_from(">I", s.rec, 48)[0])


@dataclass
class Folder:
    path: str
    parent: int
    rec: bytes

    valence = property(lambda s: struct.unpack_from(">H", s.rec, 4)[0])
    cnid = property(lambda s: struct.unpack_from(">I", s.rec, 6)[0])
    flags = property(lambda s: struct.unpack_from(">H", s.rec, 30)[0])


class Volume:
    """Reads a plain HFS volume."""

    def __init__(self, image: bytes):
        self.d, m = image, 1024
        if len(image) % 512 or len(image) < 2048:
            raise SystemExit("this is not a disk image of whole sectors")
        if image[m:m + 2] != b"BD":
            raise SystemExit("this is not a plain HFS disk (a disk with a partition map has to be unpacked first)")
        self.created, self.modified, self.attributes = struct.unpack_from(">IIH", image, m + 2)
        self.bitmap_at, = struct.unpack_from(">H", image, m + 14)
        self.blocks, self.block_size = struct.unpack_from(">HI", image, m + 18)
        self.first, self.next_cnid, self.free = struct.unpack_from(">HIH", image, m + 28)
        self.raw_name = image[m + 37:m + 37 + image[m + 36]]
        self.name = self.raw_name.decode("mac_roman")
        self.finder_info = image[m + 92:m + 124]
        self.blessed, = struct.unpack_from(">I", self.finder_info)
        ext_size, cat_size = struct.unpack_from(">I", image, m + 130)[0], struct.unpack_from(">I", image, m + 146)[0]
        self.overflow: dict[tuple[int, int, int], list[tuple[int, int]]] = {}
        self.ext_extents, self.extents_tree = self._fork(m + 134, ext_size, 3, 0)
        for k, r in leaves(self.extents_tree):
            kind, cnid, at = struct.unpack_from(">BIH", k, 1)
            self.overflow[cnid, kind, at] = [struct.unpack_from(">HH", r, 4 * i) for i in range(3)]
        self.cat_extents, self.catalog = self._fork(m + 150, cat_size, 4, 0)
        self.records = list(leaves(self.catalog))
        self._names = {1: (0, "")}
        for k, r in self.records:
            if r[0] == FOLDER:
                cnid, = struct.unpack_from(">I", r, 6)
                self._names[cnid] = (key_parent(k), "" if cnid == 2 else key_name(k))

    def offset(self, block: int) -> int:
        return self.first * 512 + block * self.block_size

    def _extents(self, at: int, size: int, cnid: int, kind: int, where: bytes | None = None):
        rec, got, out = [struct.unpack_from(">HH", where or self.d, at + 4 * i) for i in range(3)], 0, []
        while got * self.block_size < size:
            new = [(a, n) for a, n in rec if n]
            if not new:
                raise SystemExit(f"damaged disk: blocks of file {cnid} are missing")
            out += new
            got += sum(n for _, n in new)
            if got * self.block_size < size:
                rec = self.overflow.get((cnid, kind, got), [])
        return out

    def _fork(self, at: int, size: int, cnid: int, kind: int, where: bytes | None = None):
        ext = self._extents(at, size, cnid, kind, where)
        if any(a + n > self.blocks for a, n in ext):
            raise SystemExit(f"damaged disk: blocks of file {cnid} are outside the disk")
        return ext, b"".join(self.d[self.offset(a):self.offset(a + n)] for a, n in ext)[:size]

    def path(self, cnid: int) -> str:
        parts = []
        while cnid > 2:
            cnid, name = self._names[cnid]
            parts.append(name)
        return ":".join(reversed(parts))

    def files(self) -> list[File]:
        out = []
        for k, r in self.records:
            if r[0] == FILE:
                folder, cnid = self.path(key_parent(k)), struct.unpack_from(">I", r, 20)[0]
                f = File(f"{folder}:{key_name(k)}" if folder else key_name(k), key_name(k), key_parent(k), r)
                for ext_at, size_at, kind in ((74, 26, 0), (86, 36, 255)):
                    ext, data = self._fork(ext_at, struct.unpack_from(">I", r, size_at)[0], cnid, kind, r)
                    f.extents += ext
                    f.forks.append(data)
                out.append(f)
        return out

    def data(self, f: File) -> bytes:
        return f.forks[0]

    def rsrc(self, f: File) -> bytes:
        return f.forks[1]

    def folders(self) -> list[Folder]:
        return [Folder(self.path(struct.unpack_from(">I", r, 6)[0]), key_parent(k), r) for k, r in self.records if r[0] == FOLDER]

    @property
    def root(self) -> Folder:
        return next(d for d in self.folders() if d.cnid == 2)


# --- directory trees --------------------------------------------------------------------------------------------------

def key_parent(k: bytes) -> int:
    return struct.unpack_from(">I", k, 2)[0]


def key_name(k: bytes) -> str:
    return k[7:7 + k[6]].decode("mac_roman")


def node_records(node: bytes) -> list[bytes]:
    n, = struct.unpack_from(">H", node, 10)
    at = [struct.unpack_from(">H", node, NODE - 2 * (i + 1))[0] for i in range(n + 1)]
    return [node[at[i]:at[i + 1]] for i in range(n)]


def split(rec: bytes) -> tuple[bytes, bytes]:
    end = rec[0] + 1
    return rec[:end], rec[end + (end & 1):]


def leaves(tree: bytes):
    if struct.unpack_from(">H", tree, 32)[0] != NODE:
        raise SystemExit("damaged disk: unexpected directory")
    n, = struct.unpack_from(">I", tree, 24)
    while n:
        node = tree[n * NODE:(n + 1) * NODE]
        yield from (split(r) for r in node_records(node))
        n, = struct.unpack_from(">I", node)


def make_node(kind: int, height: int, recs: list[bytes], after: int = 0, before: int = 0) -> bytes:
    out, at = bytearray(NODE), 14
    struct.pack_into(">IIbBH", out, 0, after, before, kind, height, len(recs))
    for i, r in enumerate(recs):
        out[at:at + len(r)] = r
        struct.pack_into(">H", out, NODE - 2 * (i + 1), at)
        at += len(r)
    struct.pack_into(">H", out, NODE - 2 * (len(recs) + 1), at)
    assert at <= NODE - 2 * (len(recs) + 1)
    return bytes(out)


def make_tree(recs: list[tuple[bytes, bytes]], key_size: int, size: int) -> bytes:
    """A B-tree file of `size` bytes. The records have to come in the right order."""
    total, nodes = size // NODE, [b""]
    level = [(k, k + bytes(len(k) & 1) + r) for k, r in recs]
    kind, height, first, last, root = -1, 1, 0, 0, 0
    while level:
        groups, room = [[]], 0
        for k, r in level:
            if room + len(r) + 2 > NODE - 14 - 2:
                groups.append([])
                room = 0
            groups[-1].append((k, r))
            room += len(r) + 2
        start = len(nodes)
        for i, g in enumerate(groups):
            nodes.append(make_node(kind, height, [r for _, r in g], start + i + 1 if i + 1 < len(groups) else 0, start + i - 1 if i else 0))
        if kind == -1:
            first, last = start, len(nodes) - 1
        if len(groups) == 1:
            root = start
            break
        level = [(g[0][0], bytes([key_size]) + g[0][0][1:].ljust(key_size, b"\0") + struct.pack(">I", start + i)) for i, g in enumerate(groups)]
        kind, height = 0, height + 1
    if total > 2048 or len(nodes) > total:
        raise SystemExit("the directory does not fit")
    head = struct.pack(">HIIIIHHII", height if root else 0, root, len(recs), first, last, NODE, key_size, total, total - len(nodes))
    used = bytearray(256)
    for i in range(len(nodes)):
        used[i >> 3] |= 0x80 >> (i & 7)
    nodes[0] = make_node(1, 0, [head.ljust(106, b"\0"), bytes(128), bytes(used)])
    return b"".join(nodes).ljust(size, b"\0")


# --- writing a volume -------------------------------------------------------------------------------------------------

def write_volume(*, name: bytes, size: int, block_size: int, first: int, bitmap_at: int, blocks: int, created: int, modified: int,
                 next_cnid: int, finder_info: bytes, boot: bytes, tree_sizes: tuple[int, int], clump: int, entries: list[tuple[bytes, bytes]],
                 forks: dict[int, list[bytes]]) -> bytes:
    out, at = bytearray(size), 0
    out[:1024] = boot

    def store(data: bytes) -> bytes:                                # in one piece; what is left of the last block stays zero
        nonlocal at
        n = -(-len(data) // block_size)
        if at + n > blocks:
            raise SystemExit("the disk is too small")
        pos = first * 512 + at * block_size
        out[pos:pos + len(data)] = data
        ext = struct.pack(">6H", at if n else 0, n, 0, 0, 0, 0)
        at += n
        return ext

    ext_rec = store(make_tree([], 7, tree_sizes[0]))
    cat_at = at
    at += -(-tree_sizes[1] // block_size)
    recs, inside = [], Counter(key_parent(k) for k, r in entries if r[0] in (FOLDER, FILE))
    for k, r in entries:
        r = bytearray(r)
        if r[0] == FOLDER:
            struct.pack_into(">H", r, 4, inside[struct.unpack_from(">I", r, 6)[0]])
        elif r[0] == FILE:
            for data, len_at, ext_at in zip(forks[struct.unpack_from(">I", r, 20)[0]], (26, 36), (74, 86)):
                ext = store(data)
                n = struct.unpack_from(">H", ext, 2)[0]
                struct.pack_into(">HII", r, len_at - 2, 0, len(data), n * block_size)
                r[ext_at:ext_at + 12] = ext
        recs.append((k, bytes(r)))
    end, at = at, cat_at
    cat_rec = store(make_tree(recs, 37, tree_sizes[1]))
    for i in range(end):
        out[bitmap_at * 512 + (i >> 3)] |= 0x80 >> (i & 7)
    kinds = Counter((r[0], key_parent(k) == 2) for k, r in recs)
    m = bytearray(512)
    struct.pack_into(">2sIIHHHHHIIHIH", m, 0, b"BD", created, modified, 0x0100, kinds[FILE, True], bitmap_at, end, blocks, block_size,
                     clump, first, next_cnid, blocks - end)
    m[36:37 + len(name)] = bytes([len(name)]) + name
    struct.pack_into(">IHIIIHII", m, 64, 0, 0, 1, *tree_sizes, kinds[FOLDER, True], kinds[FILE, True] + kinds[FILE, False],
                     kinds[FOLDER, True] + kinds[FOLDER, False] - 1)
    m[92:124] = finder_info
    struct.pack_into(">I12sI12s", m, 130, tree_sizes[0], ext_rec, tree_sizes[1], cat_rec)
    out[1024:1536] = m
    out[size - 1024:size - 512] = m
    return bytes(out)


def make_key(parent: int, name: bytes) -> bytes:
    return bytes([6 + len(name), 0]) + struct.pack(">I", parent) + bytes([len(name)]) + name


def make_disk(name: str, tree: dict, *, size: int, when: int, root_flags: int = 0x0100, tree_sizes: tuple[int, int] = (32768, 65536)) -> bytes:
    """A new disk with these folders (dictionaries) and files (type, creator, data, resource fork). Made for the tests: it
    sorts plain English names only."""
    entries, forks, cnid, blessed = [], {}, 16, 0

    def folder(parent: int, me: int, title: bytes, flags: int, inside: dict):
        nonlocal cnid, blessed
        r = bytearray(70)
        r[0] = FOLDER
        struct.pack_into(">III", r, 6, me, when, when)
        struct.pack_into(">H", r, 30, flags)
        entries.append((make_key(parent, title), bytes(r)))
        entries.append((make_key(me, b""), struct.pack(">BB8xI", FOLDER_THREAD, 0, parent) + (bytes([len(title)]) + title).ljust(32, b"\0")))
        for n, what in inside.items():
            cnid += 1
            if isinstance(what, dict):
                blessed = blessed or (cnid if n == "System Folder" else 0)
                folder(me, cnid, n.encode("mac_roman"), 0x0100, what)
            else:
                f = bytearray(102)
                f[0], f[4:12] = FILE, what[0] + what[1]
                struct.pack_into(">I", f, 20, cnid)
                struct.pack_into(">II", f, 44, when + cnid, when + 2 * cnid)
                entries.append((make_key(me, n.encode("mac_roman")), bytes(f)))
                forks[cnid] = list(what[2:])

    folder(1, 2, name.encode("mac_roman"), root_flags, tree)
    entries.sort(key=lambda e: (key_parent(e[0]), key_name(e[0]).upper()))
    block, bitmap = 4096, -(-(size // 4096) // 4096)
    first = 3 + bitmap
    return write_volume(name=name.encode("mac_roman"), size=size, block_size=block, first=first, bitmap_at=3, blocks=(size - 1024 - first * 512) // block,
                        created=when, modified=when, next_cnid=cnid + 1, finder_info=struct.pack(">8I", blessed, *[0] * 7), boot=b"LK".ljust(1024, b"\0"),
                        tree_sizes=tree_sizes, clump=4 * block, entries=entries, forks=forks)


# --- what stays -------------------------------------------------------------------------------------------------------

def resource_refs(fork: bytes) -> list[tuple[bytes, int]]:
    """Every resource: its type and where the map notes the place of its contents."""
    if len(fork) < 16:
        return []
    rmap, = struct.unpack_from(">I", fork, 4)
    lst, out = rmap + struct.unpack_from(">H", fork, rmap + 24)[0], []
    for i in range((struct.unpack_from(">H", fork, lst)[0] + 1) & 0xFFFF):
        ty, n, at = struct.unpack_from(">4sHH", fork, lst + 2 + 8 * i)
        out += [(ty, lst + at + 12 * j + 4) for j in range(n + 1)]
    return out


def find_resources(fork: bytes, kind: bytes) -> list[tuple[int, int]]:
    """Where the contents of these resources are in a resource fork: (offset, length)."""
    out = []
    try:
        for ty, ref in resource_refs(fork):
            if ty == kind:
                pos = struct.unpack_from(">I", fork)[0] + (struct.unpack_from(">I", fork, ref)[0] & 0xFFFFFF)
                out.append((pos + 4, struct.unpack_from(">I", fork, pos)[0]))
    except struct.error:
        raise SystemExit("damaged disk: a resource map is wrong") from None
    if any(a + n > len(fork) for a, n in out):
        raise SystemExit("damaged disk: a resource runs past the end of its file")
    return out


def replace_resource(fork: bytes, at: int, size: int, new: bytes) -> bytes:
    """The fork with other contents, also of another length, for the resource that find_resources() found there."""
    out, more = bytearray(fork[:at - 4] + struct.pack(">I", len(new)) + new + fork[at + size:]), len(new) - size
    data, rmap, data_size = struct.unpack_from(">III", fork)
    struct.pack_into(">II", out, 4, rmap + more, data_size + more)
    for _, ref in resource_refs(fork):
        attributes_and_place, = struct.unpack_from(">I", fork, ref)
        if data + (attributes_and_place & 0xFFFFFF) > at - 4:
            struct.pack_into(">I", out, ref + more, attributes_and_place + more)
    return bytes(out)


def alias_target(record: bytes) -> int:
    return struct.unpack_from(">I", record, 114)[0]


def renew_alias(record: bytes, disk: bytes, folders: list[tuple[int, bytes]], name: bytes) -> bytes:
    """The same alias on a disk of this name. folders: the target's folder first, then the ones around it, without the disk."""
    out = bytearray(record[:150])
    out[10:38] = (bytes([len(disk)]) + disk).ljust(28, b"\0")
    struct.pack_into(">I", out, 46, folders[0][0] if folders else 2)
    out[50:114] = (bytes([len(name)]) + name).ljust(64, b"\0")
    tags, at = {}, 150
    while (tag := struct.unpack_from(">h", record, at)[0]) != -1:
        n, = struct.unpack_from(">H", record, at + 2)
        tags[tag] = record[at + 4:at + 4 + n]
        at += 4 + n + (n & 1)
    tags[0] = folders[0][1] if folders else disk
    tags[1] = b"".join(struct.pack(">I", i) for i, _ in folders)
    tags[2] = b":".join([disk, *(n for _, n in reversed(folders)), name])
    for tag in sorted(t for t in tags if tags[t]):
        out += struct.pack(">hH", tag, len(tags[tag])) + tags[tag] + bytes(len(tags[tag]) & 1)
    out += struct.pack(">hH", -1, 0)
    struct.pack_into(">H", out, 4, len(out))
    return bytes(out)


def belongs_to_the_system(f: File) -> bool:
    return f.path in ALSO_APPLES or any(STAMP in f.forks[1][a:a + n] for a, n in find_resources(f.forks[1], b"vers"))


def clean(image: bytes, name: str = "Macintosh HD") -> bytes:
    title = name.encode("mac_roman", "replace")
    if not 1 <= len(title) <= 27 or b":" in title:
        raise SystemExit("the name of a Mac disk has 1 to 27 characters and no colon")
    v = Volume(image)
    if twice := used_twice(v):
        raise SystemExit("damaged disk: " + twice[0])
    files, parents = [f for f in v.files() if belongs_to_the_system(f)], {d.cnid: d.parent for d in v.folders()}
    names = {struct.unpack_from(">I", r, {FOLDER: 6, FILE: 20}[r[0]])[0]: (key_parent(k), k[7:7 + k[6]]) for k, r in v.records if r[0] in (FOLDER, FILE)}
    links = {f.cnid: [alias_target(f.forks[1][a:a + n]) for a, n in find_resources(f.forks[1], b"alis")] for f in files}
    there = {f.cnid for f in files} | set(parents)
    files = [f for f in files if all(x in there for x in links[f.cnid])]
    if not any(f.path == "System Folder:System" for f in files):
        raise SystemExit("there is no System 7.5.3 on this disk")
    up = set()
    for cnid in [f.parent for f in files] + [d.cnid for d in v.folders() if d.path in STANDARD]:
        while cnid > 1:
            up.add(cnid)
            cnid = parents[cnid]
    files = [f for f in files if all(x in up or x not in parents for x in links[f.cnid])]
    own_icon = {f.parent for f in files if f.name == "Icon\r"}
    keep, forks = {f.cnid for f in files}, {}
    for f in files:
        fork = f.forks[1]
        for a, n in find_resources(fork, b"dnsl"):                  # MacTCP: name servers somebody typed in
            fork = fork[:a] + bytes(n) + fork[a + n:]
        for a, n in reversed(sorted(find_resources(fork, b"alis"))):
            around, (at, own) = [], names[alias_target(fork[a:a + n])]
            while at > 2:
                around.append((at, names[at][1]))
                at = names[at][0]
            fork = replace_resource(fork, a, n, renew_alias(fork[a:a + n], title, around, own))
        forks[f.cnid] = [f.forks[0], fork]
    entries = []
    for k, r in v.records:                                          # already in the Mac's own sorting order
        if r[0] == FOLDER:
            cnid, r = struct.unpack_from(">I", r, 6)[0], bytearray(r)
            if cnid not in up:
                continue
            if cnid not in own_icon:
                struct.pack_into(">H", r, 30, struct.unpack_from(">H", r, 30)[0] & ~CUSTOM_ICON)
            struct.pack_into(">I", r, 42, 0)                        # no window is open
            if struct.unpack_from(">I", r, 50)[0] not in up:        # "Put Away" into a folder that is gone
                struct.pack_into(">I", r, 50, 0)
            r[54:70] = bytes(16)
            entries.append((make_key(1, title) if cnid == 2 else k, bytes(r)))
        elif r[0] == FILE:
            if struct.unpack_from(">I", r, 20)[0] in keep:
                away = r[68:72] if struct.unpack_from(">I", r, 68)[0] in up else bytes(4)
                entries.append((k, r[:68] + away + r[72:98] + bytes(4)))
        elif key_parent(k) in (up if r[0] == FOLDER_THREAD else keep):
            own = title if key_parent(k) == 2 else r[15:15 + r[14]]
            entries.append((k, r[:2] + bytes(8) + r[10:14] + (bytes([len(own)]) + own).ljust(32, b"\0")))
    system = next(f.parent for f in files if f.path == "System Folder:System")
    return write_volume(name=title, size=len(image), block_size=v.block_size, first=v.first, bitmap_at=v.bitmap_at, blocks=v.blocks, created=v.created,
                        modified=v.modified, next_cnid=v.next_cnid, finder_info=struct.pack(">8I", system, *[0] * 7), boot=image[:1024],
                        tree_sizes=(min(len(v.extents_tree), EXTENTS_TREE), len(v.catalog)), clump=4 * v.block_size, entries=entries, forks=forks)


# --- checking ---------------------------------------------------------------------------------------------------------

def block_ranges(v: Volume):
    for what, ext in [("extents tree", v.ext_extents), ("catalog", v.cat_extents)] + [(f.path, f.extents) for f in v.files()]:
        yield from ((what, a, n) for a, n in ext)


def used_twice(v: Volume) -> list[str]:
    bad, used = [], bytearray(v.blocks)
    for what, a, n in block_ranges(v):
        if any(used[a:a + n]):
            bad.append(f"{what}: blocks {a}-{a + n - 1} are used twice")
        used[a:a + n] = b"\1" * n
    return bad


def check(image: bytes) -> list[str]:
    """What is wrong with a volume, also data where there should be none."""
    try:
        v = Volume(image)
        files, folders, used, bad = v.files(), v.folders(), bytearray(v.blocks), used_twice(v)
    except SystemExit as e:
        return [str(e)]
    for _, a, n in block_ranges(v):
        used[a:a + n] = b"\1" * n
    if v.raw_name != next(k[7:7 + k[6]] for k, r in v.records if r[0] == FOLDER and key_parent(k) == 1):
        bad.append("the disk has two different names")
    unused = {FOLDER: ((1, 2), (54, 70)), FILE: ((1, 2), (98, 102)), FOLDER_THREAD: ((1, 10),), FILE_THREAD: ((1, 10),)}
    bad += [f"old data in the directory entry {key_name(k)!r}" for k, r in v.records if any(any(r[a:z]) for a, z in unused[r[0]])]
    bitmap = image[v.bitmap_at * 512:v.first * 512]
    if [i for i in range(len(bitmap) * 8) if (bitmap[i >> 3] >> (7 - (i & 7)) & 1) != (i < v.blocks and used[i])]:
        bad.append("the map of used blocks is wrong")
    if v.free != used.count(0):
        bad.append(f"{v.free} free blocks noted, {used.count(0)} are free")
    inside = Counter(x.parent for x in files + folders)
    bad += [f"folder {d.path!r}: {d.valence} items noted, {inside[d.cnid]} found" for d in folders if d.valence != inside[d.cnid]]
    counts = struct.unpack_from(">H", image, 1024 + 12) + struct.unpack_from(">HII", image, 1024 + 82)
    found = (sum(f.parent == 2 for f in files), sum(d.parent == 2 for d in folders), len(files), len(folders) - 1)
    if counts != found:
        bad.append(f"number of files and folders noted {counts}, found {found}")
    if image[-1024:-512] != image[1024:1536]:
        bad.append("the second copy of the volume's header differs")
    if not v.attributes & 0x0100:
        bad.append("the disk was not put away properly")
    ids = [x.cnid for x in files + folders]
    if len(set(ids)) != len(ids) or max(ids) >= v.next_cnid:
        bad.append("file numbers are used twice or too high")
    threads = {key_parent(k): (struct.unpack_from(">I", r, 10)[0], r[15:15 + r[14]]) for k, r in v.records if r[0] == FOLDER_THREAD}
    if threads != {struct.unpack_from(">I", r, 6)[0]: (key_parent(k), k[7:7 + k[6]]) for k, r in v.records if r[0] == FOLDER}:
        bad.append("folders and their back references do not match")
    bad += [f"{t}: {x}" for t, tree in (("extents tree", v.extents_tree), ("catalog", v.catalog)) for x in check_tree(tree)]
    for a in (i for i in range(v.blocks) if not used[i]):
        if any(image[v.offset(a):v.offset(a + 1)]):
            bad.append(f"data in free block {a}")
            break
    for f in files:
        for ext_at, size_at, kind in ((74, 26, 0), (86, 36, 255)):
            size = struct.unpack_from(">I", f.rec, size_at)[0]
            ext = v._extents(ext_at, size, f.cnid, kind, f.rec)
            if b"".join(image[v.offset(a):v.offset(a + n)] for a, n in ext)[size:].strip(b"\0"):
                bad.append(f"{f.path}: data behind the end of the file")
    if image[v.offset(v.blocks):-1024].strip(b"\0") or image[-512:].strip(b"\0") or image[1024 + 162:3 * 512].strip(b"\0"):
        bad.append("data outside the files")
    return bad


def check_tree(tree: bytes) -> list[str]:
    depth, root, n_recs, first, last, _, _, total, free = struct.unpack_from(">HIIIIHHII", tree, 14)
    bad, seen, leaf_recs = [], {0}, []

    def down(n: int, height: int) -> bytes:
        seen.add(n)
        node = tree[n * NODE:(n + 1) * NODE]
        recs = [split(r) for r in node_records(node)]
        if node[9] != height or node[8] != (0xFF if height == 1 else 0):
            bad.append(f"node {n} is at the wrong height")
        for k, r in recs:
            if height == 1:
                leaf_recs.append(k)
            elif down(struct.unpack_from(">I", r)[0], height - 1) != plain(k):
                bad.append(f"node {n} points to the wrong place")
        end = struct.unpack_from(">H", node, NODE - 2 * (len(recs) + 1))[0]
        if node[end:NODE - 2 * (len(recs) + 1)].strip(b"\0"):
            bad.append(f"old data in node {n}")
        return plain(recs[0][0])

    def plain(k: bytes) -> bytes:                                   # index keys are padded to full length
        return k[1:7 + k[6]]

    if root:
        down(root, depth)
    chain, n, before = [], first, 0
    while n:
        after, prev = struct.unpack_from(">II", tree, n * NODE)
        if prev != before:
            bad.append(f"node {n} has the wrong neighbour")
        chain.append(n)
        before, n = n, after
    if (before, sum(struct.unpack_from(">H", tree, n * NODE + 10)[0] for n in chain)) != (last, n_recs) or len(leaf_recs) != n_recs:
        bad.append("the number of records is wrong")
    for k, after in zip(leaf_recs, leaf_recs[1:]):                  # names: as far as they are plain English, without the Mac's own table
        a, z = key_name(k).upper(), key_name(after).upper()
        if key_parent(k) > key_parent(after) or key_parent(k) == key_parent(after) and (a == z or max(a + z) < "`" and a > z):
            bad.append(f"{key_name(after)!r} is in the wrong place")
    marks = node_records(tree[:NODE])[2]
    if {i for i in range(len(marks) * 8) if marks[i >> 3] >> (7 - (i & 7)) & 1} != seen or free != total - len(seen):
        bad.append("the map of used nodes is wrong")
    if any(tree[n * NODE:(n + 1) * NODE].strip(b"\0") for n in range(total) if n not in seen):
        bad.append("old data in a free node")
    return bad


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("disk")
    ap.add_argument("out")
    ap.add_argument("--name", default="Macintosh HD")
    a = ap.parse_args()
    raw = Path(a.disk).read_bytes()
    image = gzip.decompress(raw) if raw[:2] == b"\x1f\x8b" else raw
    new = clean(image, a.name)
    faults = check(new)
    if faults:
        raise SystemExit("the new disk is faulty: " + "; ".join(faults))
    Path(a.out).write_bytes(gzip.compress(new, 9, mtime=0) if a.out.endswith(".gz") else new)
    kept = {f.path for f in Volume(new).files()}
    for f in sorted(f.path for f in Volume(image).files()):
        print("left out" if f not in kept else "by name " if f in ALSO_APPLES else "kept    ", f.replace("\r", "\\r"))
    print(f"{len(kept)} files kept, {a.out}: {Path(a.out).stat().st_size:,} bytes")


if __name__ == "__main__":
    main()
