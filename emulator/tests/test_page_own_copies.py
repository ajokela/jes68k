#!/usr/bin/env python3
"""Sun's SunOS is not on the public page, and neither SunOS nor Apple's Mac ROM and System 7 are in the project's files. This
test opens the page in Chrome with all of them missing, and checks that a visitor is told so and can start both with their
own copies. (test_page_mac.py looks at the page with the Mac's files, as it is on the public site.)

    python3 emulator/tests/test_page_own_copies.py [notice|privacy|sun|mac] [--shots DIR]

Needs Python Playwright and Google Chrome. The "sun" and "mac" parts need your own files in emulator/web/os/ and are
skipped without them.
"""
import functools
import gzip
import http.server
import shutil
import sys
import tempfile
import threading
from pathlib import Path

from page_run import finish, playwright

WEB = Path(__file__).resolve().parents[1] / "web"
OS = WEB / "os"
BLOCKED = ["mac-iici.rom", "mac-system753.dsk.gz", "sunos411-vmunix.gz", "sunos411-root.img.gz"]

PARTS = ("notice", "privacy", "sun", "mac")


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.path.split("?")[0].rsplit("/", 1)[-1] in BLOCKED:
            return self.send_error(403)
        super().do_GET()


def hint(page, text, seconds):
    page.wait_for_function("t => document.getElementById('focusHint').textContent.includes(t)", arg=text, timeout=seconds * 1000)


def disk_reads(page, label, count, seconds):
    """The system is really loading from the visitor's disk: the status line counts the sectors read."""
    page.wait_for_function("""([label, n]) => {
        const m = document.getElementById('focusHint').textContent.match(new RegExp(label + ' R([0-9]+)'));
        return m && Number(m[1]) >= n; }""", arg=[label, count], timeout=seconds * 1000)


def notice(page, url, shot):
    page.goto(url + "/?boot=sun3x")
    page.wait_for_selector("#sunGuide", state="visible", timeout=15000)
    assert "not included" in page.inner_text("#sunGuide")
    assert "HTTP 403" not in page.inner_text("body"), "visitor sees a bare error"
    assert page.is_visible("#btnSunLoadDisk") and page.is_visible("#btnSunLoadKernel")
    assert page.is_disabled("#btnSunLoadKernel"), "the kernel needs its disk first"
    shot("sun_notice")
    page.click("#btnLinux")
    page.wait_for_selector("#sunGuide", state="hidden", timeout=30000)
    page.goto(url + "/?boot=mac")
    page.wait_for_selector("#macGuide", state="visible", timeout=15000)
    assert "not included" in page.inner_text("#macGuide")
    page.wait_for_timeout(2500)
    assert "System 7.5 Ready" not in page.inner_text("#focusHint"), "the self-test must not pass itself off as System 7"
    assert page.is_hidden("#macApple"), "nothing of Apple's is running"
    shot("mac_notice")


def privacy(page, url, shot):
    """The page connects to the relay by itself, so what is logged has to be said without a click, with every system."""
    for name, size in (("desktop", (1400, 1000)), ("phone", (390, 844))):
        page.set_viewport_size({"width": size[0], "height": size[1]})
        for start in ("", "/?boot=linux"):                          # the boot menu, and a running system
            page.goto(url + start)
            page.wait_for_selector("#privacyNote", state="visible", timeout=5000)
            text = " ".join(page.inner_text("#privacyNote").split())
            for fact in ("as soon as it opens", "IP address", "website names", "servers", "deletes those entries after 30 days", "400 days", "not uploaded"):
                assert fact in text, f"{name}: '{fact}' is missing"
            page.wait_for_timeout(2500)
            box = page.locator("#privacyNote").bounding_box()
            assert box["x"] >= 0 and box["x"] + box["width"] <= size[0], f"{name} {start}: the text runs out of the page"
            page.locator("#privacyNote").scroll_into_view_if_needed()
            shot(f"privacy_{name}{'_linux' if start else '_menu'}")


def sun(page, url, shot):
    page.goto(url + "/?boot=sun3x")
    page.wait_for_selector("#sunGuide", state="visible", timeout=15000)
    page.set_input_files("#sunDiskInput", str(OS / "sunos411-root.img.gz"))
    page.wait_for_selector("#btnSunLoadKernel:enabled", timeout=60000)
    page.set_input_files("#sunKernelInput", str(OS / "sunos411-vmunix.gz"))
    disk_reads(page, "sd0", 2100, 90)  # about 2,140 at the login prompt
    assert page.is_hidden("#sunGuide")
    shot("sun_own_copy")


def mac(page, url, shot):
    with tempfile.TemporaryDirectory() as d:
        disk = Path(d) / "my-system7.dsk"
        with gzip.open(OS / "mac-system753.dsk.gz") as a, open(disk, "wb") as b:
            shutil.copyfileobj(a, b, 1 << 20)
        page.goto(url + "/?boot=mac")
        page.wait_for_selector("#macGuide", state="visible", timeout=15000)
        page.set_input_files("#macDiskInput", str(disk))
        hint(page, "Attached my-system7.dsk", 60)
        page.set_input_files("#macRomInput", str(OS / "mac-iici.rom"))
        page.wait_for_selector("#macGuide", state="hidden", timeout=15000)
        disk_reads(page, "SCSI", 3000, 100)  # far beyond the start of System 7, close to the Finder
        shot("mac_own_copy")


def main():
    args = sys.argv[1:]
    shots = Path(args[args.index("--shots") + 1]) if "--shots" in args else None
    names = [a for a in args if a in PARTS] or list(PARTS)
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=str(WEB)))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    need = {"notice": [], "privacy": [], "sun": BLOCKED[2:], "mac": BLOCKED[:2]}
    with playwright() as p:
        browser = p.chromium.launch(channel="chrome")
        for n in names:
            if not all((OS / f).exists() for f in need[n]):
                print(f"  [SKIP] {n}: no own copies in {OS}")
                continue
            page = browser.new_page(viewport={"width": 1400, "height": 1000})
            globals()[n](page, f"http://127.0.0.1:{srv.server_port}", lambda name: shots and page.screenshot(path=str(shots / f"{name}.png")))
            page.close()
            print(f"  [PASS] own copies: {n}")


if __name__ == "__main__":
    finish(main)
