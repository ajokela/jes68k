#!/usr/bin/env python3
"""Adds a visitor's own Windows programs to Win311-030 on the emulator page in Chrome: files, a folder and a .zip.
As stand-ins it uses this project's own programs from the Windows disk under other names.

    python3 emulator/tests/test_page_win311_own_programs.py [--shots DIR]

Needs Python Playwright, Google Chrome and the files of "make win311"; skipped without those files.
"""
import functools
import gzip
import http.server
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import zipfile
from pathlib import Path

from page_run import finish, playwright

WEB = Path(__file__).resolve().parents[1] / "web"
KEEP_DISK = """window.disks = []; const set = Uint8Array.prototype.set;
    Uint8Array.prototype.set = function (a, at) {
        if (a.length >= 16 << 20 && a[510] === 0x55 && a[511] === 0xAA) window.disks.push(a.slice());
        return set.call(this, a, at); };"""


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a):
        pass


def read_disk(b):
    """{path: contents} of a FAT16 image"""
    n = lambda o, k: int.from_bytes(b[o:o + k], "little")
    per_cluster, fat = n(13, 1) * 512, n(14, 2) * 512
    root = fat + n(16, 1) * n(22, 2) * 512
    data, out = root + n(17, 2) * 32, {}

    def chain(c):
        got = b""
        while 2 <= c < 0xFFF0:
            got += b[data + (c - 2) * per_cluster:data + (c - 1) * per_cluster]
            c = n(fat + 2 * c, 2)
        return got

    def walk(d, path):
        for o in range(0, len(d), 32):
            e = d[o:o + 32]
            if e[0] == 0:
                return
            if e[0] in (0xE5, 0x2E) or e[11] & 8:
                continue
            name = path + (e[:8].decode().strip() + "." + e[8:11].decode().strip()).rstrip(".")
            size, body = int.from_bytes(e[28:32], "little"), chain(int.from_bytes(e[26:28], "little"))
            if e[11] & 16:
                walk(body, name + "/")
            else:
                assert len(body) >= size and e[11] == 0x20, f"{name} is cut off or has the wrong attribute"
                out[name] = body[:size]

    walk(b[root:data], "")
    return out


def main():
    shots = Path(sys.argv[sys.argv.index("--shots") + 1]) if "--shots" in sys.argv else None
    if not all((WEB / "os" / f).exists() for f in ("win311.elf.gz", "win311-disk.img.gz")):
        return print("  [SKIP] Win311-030 with own programs: run 'make win311' first")
    ours = read_disk(gzip.decompress((WEB / "os/win311-disk.img.gz").read_bytes()))
    hello, fpu = ours["WINDOWS/W16HELLO.EXE"], ours["WINDOWS/W16FPU.EXE"]
    dos = b"MZ" + bytes(58) + (0).to_bytes(4, "little") + bytes(200)
    win95 = b"MZ" + bytes(58) + (64).to_bytes(4, "little") + b"PE\0\0" + bytes(200)
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=str(WEB)))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    with playwright() as p, tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        browser = p.chromium.launch(channel="chrome")
        page = browser.new_page(viewport={"width": 1400, "height": 1000})
        page.add_init_script(KEEP_DISK)
        errors, sent = [], []
        page.on("pageerror", lambda e: errors.append(str(e)))
        page.on("request", lambda r: sent.append(r) if r.method != "GET" else None)
        page.goto(f"http://127.0.0.1:{srv.server_port}/?boot=win311")
        guide = lambda: " ".join(page.inner_text("#win311Guide").split())

        def pixel(x, y):
            return page.evaluate("([x, y]) => [...document.getElementById('hdmi').getContext('2d').getImageData(x, y, 1, 1).data].slice(0, 3)", [x, y])

        def until(what, test, seconds=25):
            for _ in range(seconds * 10):
                if test():
                    return
                page.wait_for_timeout(100)
            shots and page.screenshot(path=str(shots / "own_failed.png"))
            raise AssertionError(what)

        def disk(number):
            until("Windows did not get a new disk", lambda: page.evaluate("disks.length") >= number)
            f = tmp / "disk.img"
            f.write_bytes(gzip.decompress(bytes(page.evaluate(
                """async (i) => [...new Uint8Array(await new Response(new Blob([disks[i]]).stream()
                    .pipeThrough(new CompressionStream("gzip"))).arrayBuffer())]""", number - 1))))
            if shutil.which("fsck_msdos"):
                r = subprocess.run(["fsck_msdos", "-n", str(f)], capture_output=True, text=True)
                assert r.returncode == 0, r.stdout
            return read_disk(f.read_bytes())

        hello_runs = lambda: pixel(394, 210)[1] > 120 and pixel(394, 210)[0] < 60 and pixel(394, 210)[2] < 60
        fpu_runs = lambda: pixel(161, 304)[0] < 40 and 20 < pixel(161, 304)[2] < 90
        until("no desktop", lambda: pixel(10, 470) == [0, 128, 128] and pixel(200, 173) != [0, 128, 128], 40)
        page.wait_for_timeout(1000)
        assert "not included" in guide(), "the guide says nothing about own programs"
        assert "Never Uploaded".upper() in guide().upper()
        assert not hello_runs() and not fpu_runs()

        # One Windows program and a file of its own: both are on the disk and the program starts by itself
        (tmp / "MyHello.exe").write_bytes(hello)
        (tmp / "A long file name.txt").write_bytes(b"own text")
        (tmp / "WIN.INI").write_bytes(b"not a settings file of this Windows")
        page.set_input_files("#winFilesInput", [str(tmp / f) for f in ("MyHello.exe", "A long file name.txt", "WIN.INI")])
        until("the visitor's program did not start", hello_runs)
        d = disk(2)
        assert d.pop("WINDOWS/MYHELLO.EXE") == hello and d.pop("WINDOWS/ALONGF~1.TXT") == b"own text"
        assert d["WINDOWS/WIN.INI"] == re.sub(rb"run=[^\r]*", b"run=MYHELLO.EXE", ours["WINDOWS/WIN.INI"]) and b"shell=" in d["WINDOWS/SYSTEM.INI"]
        assert set(d) == set(ours) and all(d[f] == ours[f] for f in ours if f != "WINDOWS/WIN.INI"), "our own files changed"
        assert "2 files" in guide() and "MYHELLO.EXE" in guide() and "WIN.INI" in guide()
        shots and page.screenshot(path=str(shots / "own_files.png"))

        # A .zip with folders: what cannot run is named, every Windows program gets a button, earlier files stay
        with zipfile.ZipFile(tmp / "tools.zip", "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr("TOOLS/BIN/FPU1.EXE", fpu)
            z.writestr("TOOLS/BIN/FPU2.EXE", fpu)
            z.writestr("TOOLS/OLD.EXE", dos)
            z.writestr("TOOLS/NEW.EXE", win95)
            z.writestr("TOOLS/INCLUDE/BIG.H", b"x" * 20_000_000)
        page.set_input_files("#winFilesInput", str(tmp / "tools.zip"))
        page.wait_for_selector("button:has-text('FPU2.EXE')", timeout=20000)
        d = disk(3)
        assert d["WINDOWS/FPU1.EXE"] == fpu and d["WINDOWS/MYHELLO.EXE"] == hello and len(d["WINDOWS/BIG.H"]) == 20_000_000
        text = guide()
        assert "OLD.EXE" in text and "DOS" in text and "NEW.EXE" in text and "Windows 95" in text
        assert page.locator("button:has-text('OLD.EXE')").count() == 0
        page.wait_for_timeout(6000)
        assert not fpu_runs(), "with several programs the visitor chooses"
        shots and page.screenshot(path=str(shots / "own_zip.png"))
        page.click("button:has-text('FPU2.EXE')")
        until("the chosen program did not start", fpu_runs)
        assert page.evaluate("document.activeElement.id") == "screenWrap", "the keyboard stays on the start button"
        assert b"run=FPU2.EXE" in disk(4)["WINDOWS/WIN.INI"]

        # A folder
        (tmp / "APP/SUB").mkdir(parents=True)
        (tmp / "APP/HELLO3.EXE").write_bytes(hello)
        (tmp / "APP/SUB/DATA.TXT").write_bytes(b"data")
        page.set_input_files("#winFolderInput", str(tmp / "APP"))
        page.wait_for_selector("button:has-text('HELLO3.EXE')", timeout=20000)
        d = disk(5)
        assert d["WINDOWS/HELLO3.EXE"] == hello and d["WINDOWS/DATA.TXT"] == b"data" and d["WINDOWS/FPU1.EXE"] == fpu

        # Too much for the disk: a clear answer, and Windows goes on
        (tmp / "HUGE.DAT").write_bytes(bytes(130_000_000))
        page.set_input_files("#winFilesInput", str(tmp / "HUGE.DAT"))
        until("no answer to a file that is too big", lambda: "too much" in guide().lower())
        assert page.evaluate("disks.length") == 5

        # The files stay when Windows starts again, until the visitor takes them off
        page.click("#btnWin311")
        d = disk(6)
        assert d["WINDOWS/HELLO3.EXE"] == hello and b"HELLO3" not in d["WINDOWS/WIN.INI"]
        page.click("#btnWinRemoveOwn")
        assert disk(7) == ours
        assert "MYHELLO.EXE" not in guide()
        assert not sent, f"the page sent something: {[r.url for r in sent]}"
        assert not errors, errors
        print("  [PASS] Win311-030 with own programs: files, folder, .zip, start, nothing sent")


if __name__ == "__main__":
    finish(main)
