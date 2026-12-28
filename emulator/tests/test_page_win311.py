#!/usr/bin/env python3
"""Starts Win311-030 on the emulator page in Chrome and uses it like a visitor: mouse, keyboard, Turbo, Exit Windows.

    python3 emulator/tests/test_page_win311.py [--shots DIR]

Needs Python Playwright, Google Chrome and the files of "make win311"; skipped without those files.
"""
import functools
import gzip
import http.server
import sys
import threading
from pathlib import Path

from page_run import finish, playwright

WEB = Path(__file__).resolve().parents[1] / "web"
TEAL = [0, 128, 128]
NOTICE = ("Win311-030 is our own rewrite for the 68030. It contains no Microsoft code and is not affiliated with or approved by "
          "Microsoft. Windows is a trademark of Microsoft.")
NOT_YET = "Runs in our emulator. The real board is designed, but not built yet."


class Quiet(http.server.SimpleHTTPRequestHandler):
    asked = []

    def log_message(self, *a):
        pass

    def do_GET(self):
        self.asked.append(self.path.split("?")[0])
        super().do_GET()

    def end_headers(self):
        if self.path.startswith("/os/"):
            self.send_header("Cache-Control", "public, max-age=86400")      # as on the public site
        super().end_headers()


def main():
    shots = Path(sys.argv[sys.argv.index("--shots") + 1]) if "--shots" in sys.argv else None
    if not all((WEB / "os" / f).exists() for f in ("win311.elf.gz", "win311-disk.img.gz")):
        return print("  [SKIP] Win311-030 page: run 'make win311' first")
    disk = gzip.decompress((WEB / "os" / "win311-disk.img.gz").read_bytes())
    assert b"Microsoft(R)" not in disk, "a program on the disk introduces itself as Microsoft's"
    assert b"DOS030, compatible with MS-DOS 6.22" in disk and b"JES-68K browser emulator" in disk, "old texts on the disk"
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=str(WEB)))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    with playwright() as p:
        browser = p.chromium.launch(channel="chrome")
        page = browser.new_page(viewport={"width": 1400, "height": 1000})
        errors = []
        page.on("pageerror", lambda e: errors.append(str(e)))
        page.goto(f"http://127.0.0.1:{srv.server_port}/?boot=win311")

        def at(x, y):
            b = page.locator("#hdmi").bounding_box()
            return b["x"] + (x + .5) * b["width"] / 640, b["y"] + (y + .5) * b["height"] / 480

        def pixel(x, y):
            return page.evaluate("([x, y]) => [...document.getElementById('hdmi').getContext('2d').getImageData(x, y, 1, 1).data].slice(0, 3)", [x, y])

        def until(what, test, seconds=20):
            for _ in range(seconds * 10):
                if test():
                    return
                page.wait_for_timeout(100)
            shots and page.screenshot(path=str(shots / "win311_failed.png"))
            raise AssertionError(what)

        def shot(name):
            shots and page.screenshot(path=str(shots / f"win311_{name}.png"))

        def click(x, y, **kw):
            page.mouse.move(*at(x, y))
            page.mouse.click(*at(x, y), delay=60, **kw)

        until("no desktop", lambda: pixel(10, 470) == TEAL and pixel(200, 173) != TEAL, 40)
        page.wait_for_timeout(1500)
        assert "WIN311" in page.inner_text("#modeBadge").upper()
        assert NOTICE in " ".join(page.inner_text("body").split()), "the page does not say whose software this is"
        assert NOT_YET in " ".join(page.inner_text("#win311Guide").split()), "the page does not say that the real board is not built yet"
        assert page.evaluate("getComputedStyle(document.getElementById('screenWrap')).cursor") == "none", "two mouse pointers"
        shot("desktop")

        click(170, 173)                                  # Notepad button
        until("Notepad did not open", lambda: pixel(80, 126) == [0, 0, 128])
        page.wait_for_timeout(500)
        click(230, 300)
        text = """() => { const d = document.getElementById('hdmi').getContext('2d').getImageData(46, 167, 384, 216).data;
                         let n = 0; for (let i = 0; i < d.length; i += 4) n = (n * 31 + d[i]) >>> 0; return n; }"""
        page.mouse.move(*at(500, 60))                    # keep the mouse pointer out of the text
        page.wait_for_timeout(500)
        before = page.evaluate(text)
        page.keyboard.type("Hi 68030!", delay=70)
        page.wait_for_timeout(1500)
        assert page.evaluate(text) != before, "the typed text does not show in Notepad"
        shot("notepad")

        # What counts is the character, not the key's place on a US keyboard: ":" is Shift+; there, Shift+. in Sweden
        def typed(do):
            do()
            page.wait_for_timeout(700)
            n = page.evaluate(text)
            page.keyboard.press("Backspace")
            page.wait_for_timeout(700)
            return n

        def key(code, char, **mods):
            page.evaluate("""([code, key, mods]) => { for (const type of ["keydown", "keyup"]) document.getElementById("screenWrap")
                .dispatchEvent(new KeyboardEvent(type, { code, key, bubbles: true, cancelable: true, ...mods })); }""", [code, char, mods])

        def shifted(code, char):
            key_event = """([type, code, key]) => document.getElementById("screenWrap").dispatchEvent(
                new KeyboardEvent(type, { code, key, shiftKey: true, bubbles: true, cancelable: true }))"""
            page.evaluate(key_event, ["keydown", "ShiftLeft", "Shift"])
            key(code, char, shiftKey=True)
            page.evaluate(key_event, ["keyup", "ShiftLeft", "Shift"])

        us_colon, semicolon = typed(lambda: shifted("Semicolon", ":")), typed(lambda: key("Semicolon", ";"))
        assert us_colon != semicolon
        assert typed(lambda: shifted("Period", ":")) == us_colon, "wrong character from a Swedish keyboard"
        assert typed(lambda: key("Semicolon", ":")) == us_colon, "wrong character without a Shift key event"
        assert typed(lambda: shifted("Digit7", "/")) == typed(lambda: key("Slash", "/")), "a shifted key for an unshifted character"
        assert typed(lambda: key("KeyA", "A")) == typed(lambda: shifted("KeyA", "A")), "Caps Lock is lost"

        # Drag the window by its title bar
        page.mouse.move(*at(300, 134))
        page.mouse.down()
        page.mouse.move(*at(320, 150), steps=5)
        page.mouse.move(*at(340, 184), steps=5)
        page.mouse.up()
        until("the window did not move", lambda: pixel(120, 176) == [0, 0, 128])
        page.mouse.move(*at(500, 60), steps=5)
        page.wait_for_timeout(700)
        assert pixel(120, 176) == [0, 0, 128], "the window still hangs on the mouse"

        # Turbo is 50 MHz with a correct clock, not a racing one
        page.click("#btnTurbo")
        assert "50 MHz" in page.inner_text("#btnTurbo")
        assert page.evaluate("document.activeElement.id") == "screenWrap", "after Turbo, Enter presses the button again instead of going to Windows"
        rtc = "Number(document.getElementById('statGrid').innerText.match(/RTC\\s+([0-9.]+) s/i)[1])"
        a, t0 = page.evaluate(rtc), page.evaluate("performance.now()")
        page.wait_for_timeout(3000)
        b, t1 = page.evaluate(rtc), page.evaluate("performance.now()")
        rate = (b - a) / ((t1 - t0) / 1000)
        assert .8 < rate < 1.2, f"clock runs at {rate:.2f} times real time"
        page.click("#btnTurbo")

        # Exit Windows stops the machine and says how to go on
        click(200, 28)
        page.wait_for_timeout(500)
        click(42, 49)
        page.wait_for_timeout(500)
        click(80, 209)
        page.wait_for_function("document.getElementById('cpuState').textContent === 'HALTED'", timeout=15000)
        page.wait_for_timeout(300)
        assert "ended" in page.inner_text("#focusHint")
        shot("ended")

        # The next system starts clean, and Windows is in the boot menu
        page.click("#btnBootMenu")
        page.wait_for_timeout(500)
        shot("menu")
        page.keyboard.press("9")
        until("the boot menu did not start Windows", lambda: pixel(10, 470) == TEAL, 40)
        page.click("#btnMon")
        page.wait_for_timeout(800)
        assert pixel(320, 470) == [12, 16, 23], "the monitor's text screen is not back"
        assert NOTICE not in " ".join(page.inner_text("body").split()), "the Windows notice stays with other systems"
        assert page.evaluate("getComputedStyle(document.getElementById('screenWrap')).cursor") == "text"
        # Windows and the emulator belong together: a returning visitor must not get yesterday's Windows out of the browser's cache
        files = ("/os/win311.elf.gz", "/os/win311-disk.img.gz")
        before = [Quiet.asked.count(f) for f in files]
        page.goto(f"http://127.0.0.1:{srv.server_port}/?boot=win311")
        until("the second visit does not ask for a newer Windows", lambda: all(Quiet.asked.count(f) > n for f, n in zip(files, before)), 10)
        until("no desktop on the second visit", lambda: pixel(10, 470) == TEAL)
        assert not errors, errors
        print(f"  [PASS] Win311-030 page: desktop, typing, dragging, 50 MHz (clock x{rate:.2f}), exit, boot menu")


if __name__ == "__main__":
    finish(main)
