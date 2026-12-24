"""Minimal, dependency-free reader for .kicad_pcb files (KiCad 8-10).

Reads footprints and pads straight from the board file, so a pin check does not
depend on the generator script, on pcbnew, or on any pin table written for either.
"""
import math
import re

_TOKEN = re.compile(r'"((?:[^"\\]|\\.)*)"|([()])|([^\s()"]+)')


def parse_sexpr(text):
    root, stack = [], []
    cur = root
    for m in _TOKEN.finditer(text):
        quoted, paren, atom = m.group(1), m.group(2), m.group(3)
        if paren == "(":
            new = []
            cur.append(new)
            stack.append(cur)
            cur = new
        elif paren == ")":
            cur = stack.pop()
        elif atom is not None:
            cur.append(atom)
        else:
            cur.append(re.sub(r"\\(.)", r"\1", quoted))
    if stack:
        raise ValueError("unbalanced parentheses: file truncated?")
    return root[0]


def _child(node, name):
    for c in node:
        if isinstance(c, list) and c and c[0] == name:
            return c
    return None


def _children(node, name):
    return [c for c in node if isinstance(c, list) and c and c[0] == name]


def read_board(path):
    """Return {ref: {value, footprint, side, x, y, rot, pads: [...], dots: [...]}} in page millimetres (y down)."""
    with open(path, encoding="utf-8") as f:
        tree = parse_sexpr(f.read())
    if tree[0] != "kicad_pcb":
        raise ValueError(f"{path}: not a KiCad board")
    out = {}
    for fp in _children(tree, "footprint"):
        at = _child(fp, "at")
        fx, fy = float(at[1]), float(at[2])
        rot = float(at[3]) if len(at) > 3 else 0.0
        props = {p[1]: p[2] for p in _children(fp, "property")}
        ref = props.get("Reference", "?")
        th = math.radians(rot)
        pads = []
        for p in _children(fp, "pad"):
            pat = _child(p, "at")
            px, py = float(pat[1]), float(pat[2])
            net = _child(p, "net")
            drill = _child(p, "drill")
            pads.append({
                "num": p[1],
                "kind": p[2],
                "shape": p[3],
                "net": net[-1] if net else "",
                "x": fx + px * math.cos(th) + py * math.sin(th),
                "y": fy - px * math.sin(th) + py * math.cos(th),
                "size": [float(v) for v in _child(p, "size")[1:3]],
                "drill": [v for v in drill[1:] if not isinstance(v, list)] if drill else [],
                "layers": _child(p, "layers")[1:] if _child(p, "layers") else [],
            })
        dots = []                      # small filled circles on the silkscreen: pin 1 and polarity marks
        for c in _children(fp, "fp_circle"):
            if _child(c, "layer")[1] == "F.SilkS" and (_child(c, "fill") or ["", "no"])[1] in ("yes", "solid"):
                px, py = float(_child(c, "center")[1]), float(_child(c, "center")[2])
                dots.append((fx + px * math.cos(th) + py * math.sin(th), fy - px * math.sin(th) + py * math.cos(th)))
        if ref in out:
            raise ValueError(f"duplicate reference designator {ref}")
        out[ref] = {
            "value": props.get("Value", ""), "footprint": fp[1],
            "side": "B" if _child(fp, "layer")[1].startswith("B.") else "F",
            "x": fx, "y": fy, "rot": rot, "pads": pads, "dots": dots,
        }
    return out
