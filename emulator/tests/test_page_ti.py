#!/usr/bin/env python3
"""Uses the calculator on the emulator page in Chrome like a visitor: keyboard, keypad, fast typing, own software.

    python3 emulator/tests/test_page_ti.py [--shots DIR] [--rom FILE]

Needs Python Playwright and Google Chrome. FILE is your own calculator software (TI-89 family, for example a ROM dump);
it is only read here and never belongs in the repository. Without it that part is skipped.
"""
import functools
import http.server
import sys
import threading
from pathlib import Path

from page_run import finish, playwright

WEB = Path(__file__).resolve().parents[1] / "web"
GRAB = """() => { const d = document.getElementById('hdmi').getContext('2d').getImageData(60, 60, 520, 400).data;
                  let h = 0; for (let i = 0; i < d.length; i += 4) h = (Math.imul(h, 31) + d[i] + 3 * d[i + 1]) | 0; return h; }"""


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a):
        pass


def option(name):
    return Path(sys.argv[sys.argv.index(name) + 1]) if name in sys.argv else None


def main():
    shots, rom = option("--shots"), option("--rom")
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=str(WEB)))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    with playwright() as p:
        page = p.chromium.launch(channel="chrome").new_page(viewport={"width": 1400, "height": 1000})
        page.set_default_timeout(8000)
        errors = []
        page.on("pageerror", lambda e: errors.append(str(e)))
        page.goto(f"http://127.0.0.1:{srv.server_port}/?boot=ti68k")
        page.wait_for_function("document.body.innerText.includes('240×128')", timeout=30000)

        def picture(name):
            """The pictures of a second: a cursor may blink"""
            page.wait_for_timeout(700)
            shots and page.screenshot(path=str(shots / f"ti_{name}.png"))
            seen = set()
            for _ in range(12):
                seen.add(page.evaluate(GRAB))
                page.wait_for_timeout(90)
            return seen

        def restart():
            page.click("#btnTIBuiltin")
            page.wait_for_timeout(700)

        def click(*labels):
            for label in labels:
                n = page.evaluate("l => [...document.querySelectorAll('#ti68kKeyGrid button')].findIndex(b => b.textContent.trim() === l)", label)
                assert n >= 0, f"no key {label!r} on the keypad"
                page.locator("#ti68kKeyGrid button").nth(n).click()
                page.wait_for_timeout(110)

        empty = picture("empty")
        page.keyboard.type("2+3", delay=90)
        page.keyboard.press("Enter")
        typed = picture("typed")
        assert not typed & empty, "typing changes nothing"

        restart()
        click("2", "+", "3", "ENTER")
        assert typed & picture("clicked"), "the keypad does not give the same picture as the keyboard"

        restart()
        page.keyboard.type("2+4", delay=90)
        page.keyboard.press("Enter")
        assert not typed & picture("other"), "2+4 looks like 2+3"

        restart()
        page.keyboard.type("sqrt(1225)*(7-2)/ans", delay=110)
        slow = picture("slow")
        restart()
        page.keyboard.type("sqrt(1225)*(7-2)/ans")
        assert slow & picture("fast"), "fast typing loses keys"

        restart()
        page.keyboard.type("sin(pi", delay=90)
        letters = picture("letters")
        restart()
        click("2nd", "SIN", "2nd", "π")
        assert letters & picture("second"), "2nd functions of the keypad"
        print("PASS: calculator page, our own program: keyboard, keypad, fast typing, 2nd")

        if rom:
            page.set_input_files("#tiRomInput", str(rom))
            page.wait_for_function("document.body.innerText.includes('160×100')", timeout=20000)
            page.wait_for_timeout(16500)
            page.locator("#screenWrap").focus()
            page.keyboard.press("Home")
            first = picture("own_start")
            page.keyboard.type("factor(x^2-5*x+6)")
            page.keyboard.press("Enter")
            page.wait_for_timeout(3000)
            result = picture("own_result")
            assert not first & result, "the calculator software does not react"
            page.keyboard.press("Delete")
            click("2nd", "SIN", "1", ")", "◆", "≈")
            page.wait_for_timeout(1500)
            picture("own_keypad")
            page.keyboard.press("Control+Digit5")
            page.wait_for_timeout(600)
            picture("own_math_menu")
            print("PASS: calculator page with your own software; look at the pictures")
        else:
            print("  [SKIP] calculator page with your own software: --rom FILE")
        assert not errors, errors


finish(main)
