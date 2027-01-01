#!/usr/bin/env python3
"""The page with Apple's Mac ROM and System 7.5.3, as on the public site: one click starts System 7, the fast start ends by
itself, and the page says whose software this is, that Apple has nothing to do with the site, and where to write. Also what
goes wrong on the way: a slow or broken download, another choice meanwhile, and a visitor's own ROM or disk.

    python3 emulator/tests/test_page_mac.py [PART ...] [--url URL] [--shots DIR]

PART is one of PARTS below; without one, all are tested. Needs Python Playwright and Google Chrome, and mac-iici.rom and
mac-system753.dsk.gz in emulator/web/os/ (tools/build_mac_system_disk.py makes the disk); without them only "address" is
tested. --url tests a page that is already online, without the parts that need a faulty server.
"""
import functools
import gzip
import re
import http.server
import sys
import tempfile
import threading
import time
from pathlib import Path

from page_run import finish, playwright

WEB = Path(__file__).resolve().parents[1] / "web"
ADDRESS = "legal@tinymachines.io"
FAULTY = ("no_system", "switch_away", "broken", "unreachable", "given_up", "bad_files", "late_faults", "watched",
          "own_early", "own_at_menu", "early_click", "stands_still")   # these need our own server
PARTS = ("address", "key_table", "keys", "system7", "own_disk", "own_rom", "turbo") + FAULTY
ROM, DISK = "os/mac-iici.rom", "os/mac-system753.dsk.gz"
HINT = "document.getElementById('focusHint').textContent"
# How much of the picture is white: [the menu bar, the desktop below it, the right edge where the disk is]
WHITE = """() => {
    const c = document.getElementById('hdmi'), g = c.getContext('2d');
    return [[0, 2, 640, 16], [0, 24, 560, 440], [570, 36, 60, 18]].map(([x, y, w, h]) => {
        const d = g.getImageData(x, y, w, h).data; let n = 0;
        for (let i = 0; i < d.length; i += 4) n += d[i] > 200 && d[i + 1] > 200 && d[i + 2] > 200;
        return n / (w * h); }); }"""


class Server(http.server.SimpleHTTPRequestHandler):
    """Serves the page, and plays a slow or broken line: faults = {path: {"status": n, "rate": bytes/s, "cut": bytes, "wait": s}}"""
    faults = {}

    def log_message(self, *a):
        pass

    def do_GET(self):
        fault = self.faults.get(self.path.lstrip("/"))
        if not fault:
            return super().do_GET()
        if "status" in fault:
            time.sleep(fault.get("wait", 0))
            try:
                return self.send_error(fault["status"])
            except OSError:
                return None
        time.sleep(fault.get("wait", 0))
        data = (WEB / self.path.lstrip("/")).read_bytes()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        step = 65536
        try:
            for at in range(0, min(len(data), fault.get("cut", len(data))), step):
                self.wfile.write(data[at:at + step])
                if "rate" in fault:
                    time.sleep(step / fault["rate"])
        except OSError:
            pass    # the page has given up this download
        self.close_connection = True


def address(page, url, shot):
    """The address is on the page from the start, on a phone too, as a link that opens a mail."""
    for name, w, h in (("desktop", 1400, 1000), ("phone", 390, 844)):
        page.set_viewport_size({"width": w, "height": h})
        page.goto(url)
        link = page.locator(f"footer a[href='mailto:{ADDRESS}']")
        assert link.is_visible() and ADDRESS in link.inner_text(), name
        box = link.bounding_box()
        assert box["x"] >= 0 and box["x"] + box["width"] <= w, f"{name}: the address runs out of the page"
        link.scroll_into_view_if_needed()
        shot(f"address_{name}")


def system7(page, url, shot):
    page.goto(url)
    page.click("#btnMacII")
    page.wait_for_selector("#macApple", state="visible", timeout=60000)
    text = " ".join(page.inner_text("#macApple").split())
    for fact in ("Apple's software", "not affiliated with", "approved by Apple", "trademark of Apple", ADDRESS, "not built yet"):
        assert fact in text, f"'{fact}' is missing: {text}"
    assert page.locator(f"#macApple a[href='mailto:{ADDRESS}']").is_visible()
    assert page.is_hidden("#macMissing") and "not included" not in page.inner_text("#macGuide")
    assert "not included" not in page.get_attribute("#btnMacII", "title")
    # The fast start ends by itself, and not before the desktop is there
    page.wait_for_function("document.getElementById('focusHint').textContent.includes('System 7.5 Ready')", timeout=100000)
    assert "active" not in (page.get_attribute("#btnTurbo", "class") or "").split(), "still in fast motion"
    shot("system7_ready")
    bar, desktop, disk = page.evaluate(WHITE)
    assert bar > 0.6, f"no menu bar ({bar:.2f})"
    assert desktop < 0.35, f"a window or message covers the desktop ({desktop:.2f})"
    assert disk > 0.1, f"no disk on the desktop ({disk:.2f})"
    # Another system: nothing of Apple's is running any more
    page.click("#btnBootMenu")
    page.wait_for_selector("#macGuide", state="hidden", timeout=15000)
    # The self-test is ours, and the files are here, so there is nothing to say about either
    page.click("#btnMacII")
    page.wait_for_selector("#macApple", state="visible", timeout=60000)
    page.click("#btnMacSelfTest")
    page.wait_for_selector("#macGuide", state="hidden", timeout=15000)
    assert ".rom" not in page.evaluate(HINT), "nobody has to bring a ROM here"


def key_table(page, url, shot):
    """The page numbers the keys as the board does (rtl/mac/jes68k_mac_keys.v), by way of Linux' key numbers."""
    source = (WEB / "index.html").read_text()
    ours = {k: int(v, 16) for k, v in re.findall(r"(\w+): ?(0x[0-9A-F]+)", source[source.index("const MAC_ADB_MAP = {"):].split("};")[0])}
    linux = {"MetaLeft": 125, "MetaRight": 126, "PrintScreen": 99, "ScrollLock": 70, "Pause": 119, "NumpadEqual": 117}
    block = source[source.index("const WIN_KEY_MAP = {};"):].split("].forEach")[0]
    for first, names in re.findall(r'\[(\d+), "([^"]+)"\]', block):
        linux.update({n: int(first) + i for i, n in enumerate(names.split())})
    verilog, board = (WEB.parents[1] / "rtl/mac/jes68k_mac_keys.v").read_text().split("case (code)")[1].split("default:")[0], {58: 0x39}
    for codes, apple in re.findall(r"((?:12'd\d+,? ?)+): *apple = 8'h([0-9A-F]+)", verilog):
        board.update({int(c): int(apple, 16) for c in re.findall(r"12'd(\d+)", codes)})
    assert len(board) > 100, len(board)
    wrong = {n: (ours.get(n), board[c]) for n, c in linux.items() if c in board and ours.get(n) != board[c]}
    assert not wrong, f"page and board differ: {wrong}"
    assert not set(board) - set(linux.values()), "keys of the board without a name here"
    extra = {"F13": 0x69, "F14": 0x6B, "F15": 0x71, "Help": 0x72}   # Apple's own keyboard has these
    assert all(ours.get(k) == v for k, v in extra.items()) and not set(ours) - set(linux) - set(extra)


def keys(page, url, shot):
    """Command and Option work in the Finder, from the keyboard and from the page's own keys for what the browser keeps to itself."""
    def windows(there, what):
        for _ in range(40):
            white = page.evaluate(WHITE)[1]
            if (white > 0.3) == there:
                return
            page.wait_for_timeout(250)
        shot("keys_" + what)
        raise AssertionError(f"{what}: {white:.2f} of the desktop is white")
    page.goto(url)
    page.click("#btnMacII")
    wait_hint(page, "System 7.5 Ready", 80)
    windows(False, "before")
    page.mouse.click(*[page.locator("#hdmi").bounding_box()[k] + 200 for k in ("x", "y")])
    page.keyboard.type("mac", delay=60)     # selects "Macintosh HD"
    page.wait_for_timeout(1200)
    page.keyboard.press("Meta+o")
    windows(True, "Command-O")
    shot("keys_open")
    # As browsers on a Mac do it: no release of the letter as long as Command is down. The Mac must not repeat it.
    page.keyboard.type("sys", delay=60)
    page.wait_for_timeout(1200)
    page.keyboard.down("Meta")
    page.keyboard.down("o")
    page.wait_for_timeout(1500)
    page.keyboard.up("Meta")
    page.keyboard.up("o")       # only so that the next O is no repetition
    page.wait_for_timeout(1500)
    shot("keys_two")
    page.keyboard.down("Meta")
    page.keyboard.down("w")
    page.wait_for_timeout(2500)
    page.keyboard.up("Meta")
    page.keyboard.up("w")
    page.wait_for_timeout(1000)
    windows(True, "one Command-W closes one window")
    page.keyboard.press("Meta+o")
    page.wait_for_timeout(2500)
    shot("keys_two_again")
    # The page's own keys stay down for one key, here Option and Command with W: closes all windows
    page.click("#macKeyOption")
    page.click("#macKeyCommand")
    assert page.get_attribute("#macKeyCommand", "aria-pressed") == "true" == page.get_attribute("#macKeyOption", "aria-pressed")
    page.keyboard.press("w")
    windows(False, "Option-Command-W")
    assert page.get_attribute("#macKeyCommand", "aria-pressed") == "false" == page.get_attribute("#macKeyOption", "aria-pressed")
    page.keyboard.type("mac", delay=60)     # and nothing is stuck
    page.wait_for_timeout(1200)
    page.keyboard.press("o")
    page.wait_for_timeout(1500)
    windows(False, "a plain O opens nothing")


CYCLES = "document.getElementById('statGrid').textContent.match(/[0-9.]+ M( cyc|(?![a-zA-Z]))/g).join()"   # millions of cycles


def stands_still(page, url, shot):
    """A system must not write to the disk that is just being copied in for the next one, so it stands still until then."""
    def runs(for_ms=900):
        before = page.evaluate(CYCLES)
        page.wait_for_timeout(for_ms)
        return page.evaluate(CYCLES) != before
    def copying(what):
        page.wait_for_function(f"/{what}.*[1-9]%/.test(document.getElementById('dasmBox').textContent)", timeout=20000)
        page.wait_for_timeout(400)
    page.goto(url)
    page.click("#btnMacII")
    page.wait_for_function(f"/SCSI R[1-9]/.test({HINT})", timeout=60000)
    assert runs(), "the Mac doesn't run"
    Server.faults = {"os/openbsd55-root.img.gz": {"rate": 4e6}, "os/netbsd-root.img.gz": {"rate": 4e6, "cut": 12000000}}
    page.click("#btnOpenBSD")
    copying("OpenBSD")
    assert not runs(), "the Mac writes to OpenBSD's disk"
    page.click("#btnMon")           # given up: the monitor gets a disk of its own and runs
    page.wait_for_timeout(600)
    assert runs(), "the monitor stands still"
    page.click("#btnNetBSD")
    copying("NetBSD")
    assert not runs(), "the monitor runs while NetBSD's disk is copied in"
    page.wait_for_function("document.getElementById('modeBadge').textContent.includes('MENU')", timeout=20000)   # the line breaks: back to the menu
    page.click("#btnGenesis")       # a Genesis has no disk, so it goes on
    page.wait_for_function("document.getElementById('modeBadge').textContent.includes('GENESIS')", timeout=20000)
    page.click("#btnOpenBSD")
    copying("OpenBSD")
    assert runs(), "the Genesis stands still"


def early_click(page, url, shot):
    """A click while the emulator itself is still downloading isn't lost. The last one counts, also over ?boot= in the address."""
    for address in (url, url + "?boot=linux"):
        Server.faults = {"jes68k.wasm": {"rate": 5e5}}
        page.goto(address)
        page.click("#btnTI68k")
        page.click("#btnMacII")
        assert "Loading the emulator" in page.evaluate(HINT), said(page)
        wait_hint(page, "Testing 64 MB RAM", 20)
        page.wait_for_timeout(1000)
        assert "MAC" in badge(page), badge(page)


def wait_hint(page, text, seconds):
    try:
        page.wait_for_function(f"{HINT}.includes({text!r})", timeout=seconds * 1000)
    except Exception:
        raise AssertionError(f"waited {seconds} s for {text!r}, the page says: {said(page)}") from None


def wait_loading(page, seconds=20):
    try:
        page.wait_for_function(f"/System 7.5: [1-9]/.test({HINT})", timeout=seconds * 1000)
    except Exception:
        raise AssertionError(f"System 7 isn't loading, the page says: {said(page)}") from None


def turbo_on(page):
    return "active" in (page.get_attribute("#btnTurbo", "class") or "").split()


def own_rom(page, url, shot):
    """A visitor's own ROM, loaded over the site's System 7: that is still Apple's System from this site, so the page says so."""
    page.goto(url)
    page.click("#btnMacII")
    page.wait_for_function(f"/SCSI R[1-9]/.test({HINT})", timeout=60000)
    page.set_input_files("#macRomInput", str(WEB / ROM))
    wait_hint(page, "Testing 64 MB RAM", 30)
    assert page.is_visible("#macApple"), "System 7 from this site runs without the notice"
    wait_hint(page, "System 7.5 Ready", 80)
    assert page.is_visible("#macApple") and page.is_visible("#macSiteDisk")
    bar, desktop, disk = page.evaluate(WHITE)
    assert bar > 0.6 and desktop < 0.35 and disk > 0.1, f"no desktop ({bar:.2f}, {desktop:.2f}, {disk:.2f})"
    shot("own_rom")


def turbo(page, url, shot):
    """The Turbo button changes the speed, not what the page says about the start."""
    page.goto(url)
    page.click("#btnMacII")
    page.wait_for_function(f"/SCSI R[1-9]/.test({HINT})", timeout=60000)
    page.wait_for_function("document.getElementById('btnTurbo').classList.contains('active')", timeout=10000)
    page.click("#btnTurbo")
    assert not turbo_on(page)
    page.wait_for_timeout(2500)
    hint = page.evaluate(HINT)
    assert "Ready" not in hint and "Booting" in hint, f"System 7 is still starting, the page says: {hint}"
    page.click("#btnTurbo")                     # back to fast, by hand
    wait_hint(page, "System 7.5 Ready", 80)
    assert turbo_on(page), "the visitor's own choice of speed has to stay"
    bar, desktop, _ = page.evaluate(WHITE)
    assert bar > 0.6 and desktop < 0.35, f"'Ready' without a desktop ({bar:.2f}, {desktop:.2f})"


def no_system(page, url, shot):
    """An own disk without a System: the fast start ends and the page says what is wrong."""
    with tempfile.TemporaryDirectory() as d:
        own = Path(d) / "holiday-photos.dsk"
        own.write_bytes(bytes(8 << 20))
        page.goto(url)
        page.click("#btnMacII")
        page.wait_for_function(f"/SCSI R[1-9]/.test({HINT})", timeout=60000)
        page.set_input_files("#macDiskInput", str(own))
        wait_hint(page, "Testing 64 MB RAM", 30)
        assert page.is_visible("#macApple"), "the ROM is still the one from this site"
        assert page.is_hidden("#macSiteDisk"), "the page describes its own disk, but the visitor's is running"
        page.wait_for_function(f"{HINT}.includes('holiday-photos.dsk') && {HINT}.includes('no System')", timeout=60000)
    assert not turbo_on(page), "still in fast motion"
    page.wait_for_timeout(1500)
    assert "no System" in page.evaluate(HINT)
    shot("no_system")


def switch_away(page, url, shot):
    """Whoever chooses something else while System 7 is loading gets that, and keeps it."""
    Server.faults = {DISK: {"rate": 2.5e6}}     # 9.6 MB in about 4 s
    def said():
        return page.evaluate(f"{HINT} + ' | ' + document.getElementById('dasmBox').textContent")
    for button, kind in (("#btnGenesis", "GENESIS"), ("#btnLinux", "LINUX"), ("#btnOpenBSD", "OPENBSD"), ("#btnBootMenu", "MENU")):
        page.goto(url)
        page.click("#btnMacII")
        wait_loading(page)
        page.click(button)
        page.wait_for_function(f"document.getElementById('modeBadge').textContent.includes({kind!r})", timeout=30000)
        for _ in range(6):
            page.wait_for_timeout(1000)
            assert kind in page.inner_text("#modeBadge"), f"{button}: the Mac has taken over"
            assert "System 7" not in said(), f"{button}: {said()}"
        assert page.is_hidden("#macGuide") and page.is_enabled("#btnMacII"), button
    # The other way round: System 7 chosen while another disk is loading
    Server.faults = {"os/openbsd55-root.img.gz": {"rate": 8e6}}
    page.goto(url)
    page.click("#btnOpenBSD")
    page.wait_for_timeout(1200)
    page.click("#btnMacII")
    page.wait_for_function(f"/SCSI R[1-9]/.test({HINT})", timeout=60000)
    page.wait_for_timeout(6000)
    assert "MAC" in page.inner_text("#modeBadge") and "OpenBSD" not in said(), said()
    # A visitor's own disk while the site's is loading: the Mac starts from theirs
    Server.faults = {DISK: {"rate": 2.5e6}}
    with tempfile.TemporaryDirectory() as d:
        own = Path(d) / "mine.dsk"
        own.write_bytes(bytes(8 << 20))
        page.goto(url)
        page.click("#btnMacII")
        wait_loading(page)
        page.set_input_files("#fileInput", str(own))
        wait_hint(page, "Testing 64 MB RAM", 20)
        for _ in range(4):
            page.wait_for_timeout(1000)
            assert "error" not in said() and page.is_hidden("#macSiteDisk"), said()


def broken(page, url, shot):
    """The line breaks during the download: the page says so, nothing goes on running from half a disk, and a new try works."""
    for running in (False, True):
        Server.faults = {}
        page.goto(url)
        if running:
            page.click("#btnNetBSD")
            page.wait_for_function("document.getElementById('modeBadge').textContent.includes('NETBSD')", timeout=60000)
        Server.faults = {DISK: {"cut": 4 << 20, "rate": 20e6}}
        page.click("#btnMacII")
        wait_hint(page, "could not be loaded", 20)
        assert "MENU" in page.inner_text("#modeBadge"), "a system goes on running although its disk is gone"
        page.wait_for_timeout(1000)
        assert "could not be loaded" in page.evaluate(HINT) and page.is_hidden("#macGuide")
    shot("broken")
    Server.faults = {}
    page.click("#btnMacII")
    page.wait_for_function(f"/SCSI R[1-9]/.test({HINT})", timeout=60000)
    assert page.is_visible("#macApple")


def unreachable(page, url, shot):
    """A server fault is not the same as files that this copy of the project doesn't have."""
    Server.faults = {ROM: {"status": 503}}
    page.goto(url)
    page.click("#btnMacII")
    wait_hint(page, "could not be loaded", 20)
    assert page.is_hidden("#macMissing")
    Server.faults = {ROM: {"status": 404}, DISK: {"status": 404}}
    page.click("#btnMacII")
    page.wait_for_selector("#macMissing", state="visible", timeout=20000)
    assert page.is_hidden("#macApple") and "MAC" in page.inner_text("#modeBadge")
    assert "self-test" in page.get_attribute("#btnMacII", "title"), "the button promises System 7"


def given_up(page, url, shot):
    """A download nobody waits for any more ends at once: its button works again and the line is free for the next system."""
    slow = {"os/netbsd-root.img.gz": {"rate": 3e5}, "os/openbsd55-root.img.gz": {"rate": 3e5}, DISK: {"rate": 3e5},
            "os/linux-initrd.cpio.gz": {"rate": 3e5}, "os/win311-disk.img.gz": {"rate": 3e5}}
    for button in ("#btnNetBSD", "#btnOpenBSD", "#btnMacII", "#btnLinux", "#btnWin311"):
        Server.faults = slow
        page.goto(url)
        open_lines = set()
        page.on("request", lambda r: open_lines.add(r))
        page.on("requestfailed", lambda r: open_lines.discard(r))
        page.on("requestfinished", lambda r: open_lines.discard(r))
        page.click(button)
        page.wait_for_timeout(1500)
        page.click("#btnBootMenu")
        page.wait_for_timeout(700)
        assert page.is_enabled(button), f"{button} stays locked after going back to the menu"
        left = [r.url.split("/os/")[-1] for r in open_lines if "/os/" in r.url]
        assert not left, f"{button}: still downloading {left}"
        hint = page.evaluate(HINT)
        assert "Boot Menu" in hint, f"{button}: in the menu the page says: {hint}"
    Server.faults = {}
    page.click("#btnLinux")
    page.wait_for_function("document.getElementById('modeBadge').textContent.includes('LINUX')", timeout=20000)


def bad_files(page, url, shot):
    """A file the page can't use changes nothing: what is loading goes on, and the page says what was wrong with the file."""
    with tempfile.TemporaryDirectory() as d:
        for name, kind in (("bad.89u", "TI"), ("bad.gen", "Genesis"), ("kick-bad.rom", "Amiga"), ("sun3-bad.rom", "Sun")):
            Server.faults = {DISK: {"rate": 3e6}}
            file = Path(d) / name
            file.write_bytes(bytes(70000 if kind == "TI" else 100))
            page.goto(url)
            page.click("#btnMacII")
            wait_loading(page)
            page.set_input_files("#fileInput", str(file))
            page.wait_for_function(f"/SCSI R[1-9]/.test({HINT})", timeout=60000)
            assert "MAC" in page.inner_text("#modeBadge") and page.is_visible("#macApple"), name


def badge(page):
    return page.inner_text("#modeBadge")


def said(page):
    return page.evaluate(f"{HINT} + ' | ' + document.getElementById('dasmBox').textContent")


def press(page, button):
    """A real click at the button's place. page.click() would wait until the button works, a visitor doesn't."""
    box = page.locator(button).bounding_box()
    page.mouse.click(box["x"] + box["width"] / 2, box["y"] + box["height"] / 2)


def late_faults(page, url, shot):
    """An older choice that fails late changes nothing for the newer one. And the last click always counts."""
    for first, file, fault, then, kind in (
            ("#btnGenesis", "os/genesis/miniplanets.gen.gz", {"status": 503, "wait": 3}, "#btnLinux", "LINUX"),
            ("#btnLinux", "os/linux-vmlinux.gz", {"rate": 6e5, "cut": 1200000}, "#btnGenesis", "GENESIS"),
            ("#btnMacII", ROM, {"rate": 1.5e5, "cut": 300000}, "#btnTI68k", "CALCULATOR"),
            ("#btnOpenBSD", "os/openbsd55-bsd.gz", {"status": 503, "wait": 3}, "#btnMacII", "MAC")):
        Server.faults = {file: fault}
        page.goto(url)
        page.click(first)
        page.wait_for_timeout(600)
        press(page, then)
        page.wait_for_timeout(4500)
        assert kind in badge(page), f"{first}, then {then}: {badge(page)}"
        assert "error" not in said(page) and "could not" not in said(page), f"{first}, then {then}: {said(page)}"
    for button, file, kind in (("#btnLinux", "os/linux-vmlinux.gz", "LINUX"), ("#btnMacII", ROM, "MAC")):
        Server.faults = {file: {"rate": 7e5}}
        page.goto(url)
        press(page, button)
        page.wait_for_timeout(700)
        press(page, "#btnBootMenu")
        page.wait_for_timeout(300)
        press(page, button)
        page.wait_for_function(f"document.getElementById('modeBadge').textContent.includes({kind!r})", timeout=30000)


def watched(page, url, shot):
    """Something else fails while the Mac starts: the Mac goes on, its fast start ends, and its own text comes back."""
    with tempfile.TemporaryDirectory() as d:
        huge, big = Path(d) / "huge.dsk", Path(d) / "big.rom"
        with open(huge, "wb") as f:
            f.truncate(1300 << 20)
        big.write_bytes(bytes(2 << 20))
        for what in ("linux", "huge", "rom"):
            Server.faults = {"os/linux-vmlinux.gz": {"status": 503}}
            page.goto(url)
            page.click("#btnMacII")
            page.wait_for_function(f"/SCSI R[1-9]/.test({HINT})", timeout=60000)
            if what == "linux":
                page.click("#btnLinux")
                wait_hint(page, "503", 5)
            else:
                page.set_input_files("#macRomInput" if what == "rom" else "#macDiskInput", str(big if what == "rom" else huge))
                wait_hint(page, "big.rom" if what == "rom" else "huge.dsk", 5)
            wait_hint(page, "System 7.5 Ready", 60)
            assert not turbo_on(page) and page.is_visible("#macSiteDisk"), what
    # NetBSD's own disk is replaced while OpenBSD loads: when that fails, NetBSD can't go on
    Server.faults = {"os/openbsd55-root.img.gz": {"cut": 3 << 20}}
    page.click("#btnNetBSD")
    page.wait_for_function("document.getElementById('modeBadge').textContent.includes('NETBSD')", timeout=60000)
    page.click("#btnOpenBSD")
    wait_hint(page, "OpenBSD 5.5 boot error", 20)
    assert "MENU" in badge(page), badge(page)


def own_early(page, url, shot):
    """Own ROM and own disk at any moment of a slow System 7 start: the Mac starts from what the visitor gave."""
    with tempfile.TemporaryDirectory() as d:
        own, rom = Path(d) / "mine.dsk", Path(d) / "mine.rom"
        own.write_bytes(bytes(8 << 20))
        rom.write_bytes((WEB / ROM).read_bytes())
        packed = Path(d) / "mine.dsk.gz"
        packed.write_bytes(gzip.compress(own.read_bytes(), 1))
        for disk in (own, packed):              # while the Mac's ROM is still on its way
            Server.faults = {ROM: {"rate": 2e5}, DISK: {"rate": 2.5e6}}
            page.goto(url)
            page.click("#btnMacII")
            page.wait_for_timeout(700)
            page.set_input_files("#fileInput", str(disk))
            wait_hint(page, "Testing 64 MB RAM", 20)
            assert page.is_visible("#macApple") and page.is_hidden("#macSiteDisk"), disk.name
        Server.faults = {DISK: {"rate": 2e6}}   # own ROM first, then an own disk, and both keys of the boot menu before
        page.goto(url)
        wait_hint(page, "Boot Menu", 20)
        page.keyboard.press("6")
        page.keyboard.press("Enter")
        wait_loading(page)
        page.set_input_files("#fileInput", str(rom))
        page.wait_for_timeout(300)
        wait_loading(page)
        page.set_input_files("#fileInput", str(own))
        wait_hint(page, "Testing 64 MB RAM", 20)
        assert page.is_hidden("#macGuide"), "nothing here is from this site"
        page.goto(url)                          # given up at a few percent, then an own ROM: never from half a disk
        page.click("#btnMacII")
        wait_loading(page)
        page.click("#btnBootMenu")
        page.set_input_files("#fileInput", str(rom))
        wait_loading(page)
        wait_hint(page, "Testing 64 MB RAM", 30)
        assert page.is_visible("#macApple") and page.is_visible("#macSiteDisk")


def own_at_menu(page, url, shot):
    """Own Mac disks start the Mac right away, also from the boot menu. Other disks are attached, and the page says so."""
    with tempfile.TemporaryDirectory() as d:
        mac = bytearray(8 << 20)
        mac[1024:1026] = b"BD"                  # the mark of a Mac volume
        files = {"mac.dsk": bytes(mac), "mac.dsk.gz": gzip.compress(mac, 1), "mac.img.gz": gzip.compress(mac, 1)}
        for name, data in files.items():
            (Path(d) / name).write_bytes(data)
            page.goto(url)
            page.set_input_files("#fileInput", str(Path(d) / name))
            wait_hint(page, "Testing 64 MB RAM", 20)
            assert page.is_visible("#macApple") and page.is_hidden("#macSiteDisk"), name
            assert page.input_value("#fileInput") == "", "the same file can't be chosen again"
        other = Path(d) / "other.img.gz"
        other.write_bytes(gzip.compress(bytes(8 << 20), 1))
        page.goto(url)
        page.set_input_files("#fileInput", str(other))
        wait_hint(page, "Attached other.img.gz", 20)
        assert "MENU" in badge(page) and "wait for boot" not in said(page)
        assert ".gz" in page.get_attribute("#macDiskInput", "accept")
        rom = Path(d) / "mine.rom"              # a ROM alone: the page says that there is no disk, and where System 7 is
        rom.write_bytes((WEB / ROM).read_bytes())
        page.goto(url)
        page.set_input_files("#fileInput", str(rom))
        wait_hint(page, "no disk", 60)
        assert "Mac IIci / Sys 7" in page.evaluate(HINT) and not turbo_on(page)
        loop = Path(d) / "other-mac.rom"        # a ROM that never gets as far as the memory test
        loop.write_bytes(bytes([0, 0, 0x20, 0, 0x40, 0x80, 0, 8, 0x60, 0xFE]) + bytes(131062))
        page.set_input_files("#macRomInput", str(loop))
        wait_hint(page, "other-mac.rom does not start", 60)
        assert not turbo_on(page)


def own_disk(page, url, shot):
    """A visitor's own disk needs no ROM of theirs: the Mac starts again, from that disk."""
    sys.path.insert(0, str(WEB.parents[1] / "tools"))
    import build_mac_system_disk as disk
    with tempfile.TemporaryDirectory() as d:
        own = Path(d) / "mine.dsk"
        own.write_bytes(disk.clean(gzip.decompress((WEB / "os" / "mac-system753.dsk.gz").read_bytes()), "My Own Disk"))
        page.goto(url)
        page.click("#btnMacII")
        page.wait_for_function("/SCSI R[1-9]/.test(document.getElementById('focusHint').textContent)", timeout=60000)   # the first one is past its memory test
        page.set_input_files("#macDiskInput", str(own))
        page.wait_for_function("document.getElementById('focusHint').textContent.includes('Testing 64 MB RAM')", timeout=30000)
        wait_hint(page, "mine.dsk Ready", 80)
        bar, desktop, _ = page.evaluate(WHITE)
        assert bar > 0.6 and desktop < 0.35, f"no desktop ({bar:.2f}, {desktop:.2f})"
        assert page.is_visible("#macApple") and page.is_hidden("#macSiteDisk")
        shot("own_disk")
        # Packed, as such disks are often passed on
        packed = Path(d) / "packed.dsk.gz"
        packed.write_bytes(gzip.compress(own.read_bytes(), 1))
        page.set_input_files("#macDiskInput", str(packed))
        wait_hint(page, "Testing 64 MB RAM", 30)
        wait_hint(page, "packed.dsk.gz Ready", 80)


def main():
    args = sys.argv[1:]
    shots = Path(args[args.index("--shots") + 1]) if "--shots" in args else None
    url = args[args.index("--url") + 1] if "--url" in args else None
    names = [a for a in args if a in PARTS] or list(PARTS)
    if url:
        names = [n for n in names if n not in FAULTY]
    else:
        srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Server, directory=str(WEB)))
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        if not all((WEB / "os" / f).exists() for f in ("mac-iici.rom", "mac-system753.dsk.gz")):
            print("  [SKIP] Mac: no ROM and disk in emulator/web/os")
            names = ["address", "key_table"]
    with playwright() as p:
        browser = p.chromium.launch(channel="chrome")
        for n in names:
            page = browser.new_page(viewport={"width": 1400, "height": 1000})
            globals()[n](page, url or f"http://127.0.0.1:{srv.server_port}/", lambda name: shots and page.screenshot(path=str(shots / f"{name}.png")))
            page.close()
            Server.faults = {}
            print(f"  [PASS] Mac: {n}")


if __name__ == "__main__":
    finish(main)
