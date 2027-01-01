#!/usr/bin/env python3
"""The page looks like its sister pages on jes.quest and stays usable: every text can be read in every state of the page,
nothing runs out of the window on a phone, the whole screen of the machine is in view on a desktop, and clicks and taps
land where the visitor aims, in low windows too.

    python3 emulator/tests/test_page_look.py [frame|fit|read|use] [--shots DIR]

Needs Python Playwright and Google Chrome.
"""
import functools
import http.server
import sys
import threading
from pathlib import Path

from page_run import finish, playwright

WEB = Path(__file__).resolve().parents[1] / "web"
PARTS = ("frame", "fit", "read", "use")
SIZES = (("phone", 390, 844), ("tablet", 768, 1024), ("desktop", 1440, 900))

# The parts of the page that show up with one system only. Shown by hand, because starting nine systems takes minutes.
STATES = {
    "menu": [],
    "monitor": ["cmdBarMon"],
    "netbsd": ["cmdBarNetBSD", "cmdBarInst"],
    "linux": ["cmdBarLinux"],
    "sun": ["cmdBarSun3x", "sunGuide"],
    "openbsd": ["cmdBarOpenBSD"],
    "amiga": ["cmdBarAmiga", "amigaGuide"],
    "mac": ["cmdBarMac", "macGuide"],
    "genesis": ["cmdBarGenesis"],
    "ti": ["cmdBarTI", "ti68kKeypadPanel"],
    "windows": ["win311Guide"],
}
SHOW = """ids => {
    document.querySelectorAll('.cmd-bar').forEach(e => e.style.display = 'none');
    document.querySelectorAll('.amiga-guide').forEach(e => e.style.display = 'none');
    const pad = document.getElementById('ti68kKeypadPanel'); pad.classList.remove('visible');
    if (!ids.length) document.getElementById('cmdBarMenu').style.display = 'flex';
    for (const i of ids) {
        const e = document.getElementById(i);
        if (e === pad) e.classList.add('visible'); else e.style.display = i.startsWith('cmdBar') ? 'flex' : 'block';
    }
    const own = document.getElementById('winOwn');
    own.innerHTML = '<div>Your programs in C:\\\\WINDOWS: 2 files</div><div><button class="tactile">BCW.EXE</button></div>';
}"""

# For each visible text: its colour against the colours that can lie behind it (all stops, if that is a gradient).
CONTRAST = """() => {
    const rgba = s => { const m = s.match(/[\\d.]+/g).map(Number); return [m[0], m[1], m[2], m.length > 3 ? m[3] : 1]; };
    const over = (a, b) => [0, 1, 2].map(i => a[i] * a[3] + b[i] * (1 - a[3])).concat(1);
    const lum = c => { const f = v => (v /= 255) <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4; return 0.2126 * f(c[0]) + 0.7152 * f(c[1]) + 0.0722 * f(c[2]); };
    const ratio = (a, b) => { const [x, y] = [lum(a), lum(b)].sort((p, q) => q - p); return (x + 0.05) / (y + 0.05); };
    const behind = el => {
        const layers = [];
        for (let e = el; e; e = e.parentElement) {
            const s = getComputedStyle(e), stops = (s.backgroundImage.match(/rgba?\\([^)]*\\)/g) || []).map(rgba), c = rgba(s.backgroundColor);
            if (stops.length) layers.push(stops); else if (c[3] > 0) layers.push([c]);
            if ((layers.at(-1) || []).length && layers.at(-1).every(x => x[3] === 1)) break;
        }
        let base = [[255, 255, 255, 1]];
        for (const l of layers.reverse()) base = l.flatMap(a => base.map(b => over(a, b)));
        return base;
    };
    const bad = [], walk = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT);
    let count = 0;
    while (walk.nextNode()) {
        const el = walk.currentNode.parentElement, text = walk.currentNode.textContent.trim();
        if (!text || el.closest('script, style, noscript, svg, [disabled], [aria-hidden=true]')) continue;
        const r = document.createRange(); r.selectNodeContents(walk.currentNode);
        const box = r.getBoundingClientRect(), s = getComputedStyle(el);
        if (!box.width || s.visibility === 'hidden') continue;
        count++;
        const size = parseFloat(s.fontSize), need = size >= 24 || (size >= 18.66 && Number(s.fontWeight) >= 700) ? 3 : 4.5;
        const worst = Math.min(...behind(el).map(b => ratio(over(rgba(s.color), b), b)));
        if (worst < need) bad.push(`${worst.toFixed(1)} '${text.slice(0, 40)}' (${el.className || el.tagName})`);
        if (size < 9.5) bad.push(`${size}px '${text.slice(0, 40)}' (${el.className || el.tagName})`);
    }
    return [count, [...new Set(bad)]];
}"""


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a):
        pass


def opened(page, url, width, height):
    page.set_viewport_size({"width": width, "height": height})
    page.goto(url, wait_until="domcontentloaded")
    page.wait_for_function("document.getElementById('modeBadge').textContent.includes('MENU') && document.getElementById('regGrid').children.length > 8", timeout=20000)
    page.wait_for_timeout(700)


def frame(page, url, shot):
    """The header and footer of jes.quest. A link must not end the running machine, and the old name must not come back."""
    opened(page, url, 1440, 900)
    html = (WEB / "index.html").read_text(encoding="utf-8").lower()
    assert "jes16" not in html and "jes-16" not in html, "the old name is in the page"
    names = [t.strip().lower() for t in page.locator("header nav a").all_inner_texts()]
    for n in ("overview", "hardware", "cart dock", "manual", "gallery"):
        assert n in names, f"'{n}' is missing in the header: {names}"
    for part in ("header", "footer"):
        for a in page.locator(f"{part} a").all():
            href = a.get_attribute("href")
            assert href.startswith(("https://", "#", "mailto:legal@")), f"{href} does not exist on this host"
            assert href.startswith("#") or a.get_attribute("target") == "_blank", f"{href} ends the running machine"
    assert "Barlow Condensed" in page.evaluate("getComputedStyle(document.querySelector('h1')).fontFamily")
    # Nobody else learns of the visit: the page loads everything, the fonts too, from its own host.
    asked = []
    page.on("request", lambda r: asked.append(r.url))
    page.goto(url, wait_until="load")
    page.evaluate("document.fonts.ready")
    page.wait_for_timeout(500)
    strangers = [u for u in asked if not u.startswith((url, "data:", "blob:"))]
    assert not strangers, f"the page asks other hosts: {strangers[:3]}"
    assert "Google" not in page.inner_text("#privacyNote"), "the notice still names Google"
    loaded = page.evaluate("[...document.fonts].filter(f => f.status === 'loaded').map(f => f.family.replace(/[\"']/g, ''))")
    assert {"Barlow", "Barlow Condensed", "IBM Plex Mono"} <= set(loaded), f"fonts that came: {sorted(set(loaded))}"
    opened(page, url, 390, 844)
    assert not page.locator("header nav").is_visible()
    page.click("header button")
    assert page.locator("header nav").is_visible(), "the menu button opens nothing"
    shot("phone_navigation")


def fit(page, url, shot):
    for name, w, h in SIZES:
        opened(page, url, w, h)
        for state, ids in STATES.items():
            page.evaluate(SHOW, ids)
            wide = page.evaluate("document.documentElement.scrollWidth")
            assert wide <= w, f"{name}, {state}: the page is {wide} wide in a window of {w}"
    opened(page, url, 1440, 900)
    box = page.locator("#hdmi").bounding_box()
    assert box["y"] >= 0 and box["y"] + box["height"] <= 900, f"the screen of the machine is not in view: {box}"
    assert abs(box["width"] / box["height"] - 4 / 3) < 0.01, f"the picture is distorted: {box}"
    for fx, fy in ((0.02, 0.02), (0.98, 0.02), (0.5, 0.5), (0.02, 0.98), (0.98, 0.98)):
        x, y = box["x"] + fx * box["width"], box["y"] + fy * box["height"]
        on_top = page.evaluate("([x, y]) => document.elementFromPoint(x, y).id", [x, y])
        assert on_top == "hdmi", f"'{on_top}' lies over the screen at {fx}, {fy}"


def read(page, url, shot):
    bad = []
    for name, w, h in SIZES:
        opened(page, url, w, h)
        if name == "desktop":                                       # a paired device, and the pressed state of its button
            page.click("#btnBtPairPad")
            page.wait_for_selector(".bt-dev-row")
        for state, ids in STATES.items():
            page.evaluate(SHOW, ids)
            page.wait_for_timeout(250)                              # colours change gradually
            count, found = page.evaluate(CONTRAST)
            assert count > 60, f"{name}, {state}: only {count} texts found"
            bad += [f"{name}, {state}: {f}" for f in found]
            if name != "tablet":
                shot(f"{name}_{state}")
    assert not bad, f"{len(bad)} texts are hard to read:\n  " + "\n  ".join(sorted(set(b.split(": ", 1)[1] for b in bad)))


def use(page, url, shot):
    # A laptop's window is lower than the page: it opens at the top, and a click goes to the spot that the visitor sees.
    for w, h in ((1366, 650), (1280, 720)):
        for start in ("", "?boot=genesis"):
            page.set_viewport_size({"width": w, "height": h})
            page.goto(url + start, wait_until="domcontentloaded")
            page.wait_for_function("t => document.getElementById('modeBadge').textContent.toUpperCase().includes(t)", arg="GENESIS" if start else "MENU", timeout=20000)
            page.wait_for_timeout(700)
            assert page.evaluate("scrollY") == 0, f"{w}x{h} {start}: the page opens scrolled down by {page.evaluate('scrollY')}"
    opened(page, url, 1280, 720)
    page.mouse.click(5, 300)                                        # beside the page's content: the screen loses the focus
    page.evaluate("document.activeElement.blur()")
    box = page.locator("#hdmi").bounding_box()
    page.mouse.click(box["x"] + box["width"] * 0.2, box["y"] + box["height"] * 5.5 / 30)   # line 6 of 30: [2] Linux
    page.wait_for_function("document.querySelector('#launcherGrid .selected').id !== 'btnBootMenu'", timeout=10000)
    started = page.evaluate("document.querySelector('#launcherGrid .selected').id")
    assert started == "btnLinux", f"a click on Linux in the boot menu started {started}"

    # The boot menu leaves the Tab key to the browser, or nobody could reach the links and buttons by keyboard.
    opened(page, url, 1440, 900)
    page.locator("#screenWrap").focus()
    page.keyboard.press("Tab")
    assert page.evaluate("document.activeElement.id") == "btnReset", "the Tab key does not leave the screen"
    page.locator("header nav a").first.focus()
    page.keyboard.press("Tab")
    ring = page.evaluate("getComputedStyle(document.activeElement).outlineColor")
    assert sum(int(x) for x in ring[ring.index("(") + 1:-1].split(",")[:3]) < 200, f"the focus ring {ring} is too pale for the light header"

    # A font server that does not answer must not hold up the machine.
    page.route("**/*.woff2", lambda route: None)
    page.goto(url, wait_until="commit")
    page.wait_for_function("document.getElementById('regGrid') && document.getElementById('regGrid').children.length > 8", timeout=8000)   # the machine runs

    # A phone: each tap counts, also the one that takes the focus away from the screen and changes the status line.
    phone = page.context.browser.new_context(viewport={"width": 390, "height": 844}, has_touch=True, is_mobile=True).new_page()
    opened(phone, url, 390, 844)
    phone.evaluate("window.taps = 0; document.getElementById('btnMenuDown').addEventListener('click', () => window.taps++)")
    phone.locator("#btnMenuDown").scroll_into_view_if_needed()
    for n in range(6):
        b = phone.locator("#btnMenuDown").bounding_box()
        phone.touchscreen.tap(b["x"] + b["width"] / 2, b["y"] + b["height"] * 0.6)
        phone.wait_for_timeout(250)
    assert phone.evaluate("taps") == 6, f"only {phone.evaluate('taps')} of 6 taps reached the button"
    phone.evaluate("scrollTo(0, 0)")
    phone.tap("#navToggle")
    phone.tap("#siteNav a[href='#screenWrap']")
    phone.wait_for_timeout(300)
    assert not phone.locator("#siteNav").is_visible() and phone.get_attribute("#navToggle", "aria-expanded") == "false", "the menu stays open over the screen"
    phone.evaluate("scrollTo(0, document.body.scrollHeight)")
    phone.locator("#btnGenesis").scroll_into_view_if_needed()
    phone.evaluate("scrollBy(0, document.getElementById('btnGenesis').getBoundingClientRect().top - 60)")
    phone.tap("#btnGenesis")
    phone.wait_for_timeout(1500)
    b = phone.locator("#hdmi").bounding_box()
    assert b["y"] >= -1 and b["y"] + b["height"] <= 845, f"a system starts on the phone, but its screen is out of view: {b}"


def main():
    args = sys.argv[1:]
    shots = Path(args[args.index("--shots") + 1]) if "--shots" in args else None
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=str(WEB)))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    with playwright() as p:
        browser = p.chromium.launch(channel="chrome")
        for n in [a for a in args if a in PARTS] or PARTS:
            page = browser.new_page(viewport={"width": 1440, "height": 900})
            globals()[n](page, f"http://127.0.0.1:{srv.server_port}/", lambda name: shots and page.screenshot(path=str(shots / f"{name}.png"), full_page=True))
            page.close()
            print(f"  [PASS] look: {n}", flush=True)


if __name__ == "__main__":
    finish(main)
