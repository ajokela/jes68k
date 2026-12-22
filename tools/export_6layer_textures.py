#!/usr/bin/env python3
"""
Export high-resolution, pixel-registered copper masks for ALL SIX real copper layers
of JES-16 (jes68k) Rev 0.1 plus Silkscreen, Soldermask, and exact Via/Hole coordinates
for Blender 5.2 6-layer exploded isometric rendering.

Outputs into blender/assets/layers/:
  - L1_F_Cu.png       (Top Signal + SMD/PGA Pads, white copper on transparent/black alpha)
  - L2_In1_Cu.png     (Solid GND Reference Plane with anti-pads & thermal reliefs)
  - L3_In2_Cu.png     (Inner High-Speed Signal 1 — 68030 bus & SDRAM)
  - L4_In3_Cu.png     (Inner High-Speed Signal 2 — FPGA interconnect, RMII & HDMI)
  - L5_In4_Cu.png     (Solid +3.3V Power Plane with anti-pads & thermal reliefs)
  - L6_B_Cu.png       (Bottom Signal + Split +5V / +1.1V Core Zones)
  - F_Silkscreen.png  (Top crisp legend silkscreen)
  - F_Pads.png        (Exposed Top ENIG Pads — approximated via F.Mask openings)
  - board_meta.json   (Exact PCB dims, corner M3 hole positions, and representative via pillars)
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image, ImageChops, ImageFilter, ImageOps

REPO_ROOT = Path(__file__).resolve().parent.parent
PCB_PATH = REPO_ROOT / "hardware" / "jes16_rev01.kicad_pcb"
OUT_DIR = REPO_ROOT / "blender" / "assets" / "layers"

KICAD_CLI = "/opt/homebrew/bin/kicad-cli"
KICAD_PY = "/Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/Current/bin/python3"
RSVG_CONVERT = "/opt/homebrew/bin/rsvg-convert"

# Target raster width (150 x 128 mm -> 3000 x 2560 px = 20 px/mm, razor-sharp 0.15mm traces!)
RASTER_W = 3000
RASTER_H = 2560

LAYERS = [
    ("L1_F_Cu",      "F.Cu",         True,  "Top High-Speed Signal & 3D Components"),
    ("L2_In1_Cu",    "In1.Cu",       True,  "Solid GND Reference Plane"),
    ("L3_In2_Cu",    "In2.Cu",       True,  "Inner Signal 1 (32-Bit 68030 Bus & SDRAM)"),
    ("L4_In3_Cu",    "In3.Cu",       True,  "Inner Signal 2 (ECP5-85F, RMII & HDMI)"),
    ("L5_In4_Cu",    "In4.Cu",       True,  "Solid +3.3V Power Plane"),
    ("L6_B_Cu",      "B.Cu",         True,  "Bottom Signal & Split +5V / +1.1V Core"),
    ("F_Silkscreen", "F.Silkscreen", False, "Top White Silkscreen Legend"),
    ("F_Mask",       "F.Mask",       False, "Top Soldermask Openings (ENIG Gold Pads)"),
    ("B_Mask",       "B.Mask",       False, "Bottom Soldermask Openings"),
]


def export_svg_layer(layer_name: str, drill_holes: bool, out_svg: Path) -> tuple[float, float]:
    """Export a single KiCad layer cropped strictly to Edge.Cuts (--page-size-mode 2)."""
    cmd = [
        KICAD_CLI, "pcb", "export", "svg",
        "--layers", layer_name,
        "--page-size-mode", "2",          # Board area only (Edge.Cuts exact 150x128 mm!)
        "--exclude-drawing-sheet",
        "--black-and-white",
        "--drill-shape-opt", "2" if drill_holes else "0",
        "-o", str(out_svg),
        str(PCB_PATH),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True, check=True)
    svg_txt = out_svg.read_text(encoding="utf-8", errors="ignore")
    m = re.search(r'viewBox="([^"]+)"', svg_txt)
    if not m:
        raise RuntimeError(f"No viewBox found in {out_svg}")
    parts = [float(x) for x in m.group(1).split()]
    return (parts[2], parts[3])


def svg_to_copper_mask(svg_path: Path, out_png: Path, mode: str = "raw", flip_y: bool = False):
    """
    Rasterize B&W KiCad SVG (black copper/ink on white background) into a crisp
    white-feature RGBA mask PNG (RGB=mask, Alpha=mask).
      mode="signal": light 1-pass MaxFilter(3) so 0.15mm real tracks stay razor-sharp after
                     Cycles perspective mipmapping at 1920px without altering topology.
      mode="plane":  light 1-pass MinFilter(3) so real drilled PGA/BGA/via anti-pads read
                     crisply through solid copper planes at 1920px.
      mode="raw":    unmodified pixel-exact mask (silkscreen / soldermask openings).
    """
    with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as tf:
        raw_png = Path(tf.name)
    try:
        subprocess.run([
            RSVG_CONVERT,
            "-w", str(RASTER_W),
            "-h", str(RASTER_H),
            "--background-color=white",
            "-o", str(raw_png),
            str(svg_path),
        ], check=True)

        im = Image.open(raw_png).convert("L")
        mask = ImageOps.invert(im)
        if mode == "signal":
            mask = mask.filter(ImageFilter.MaxFilter(5))
        elif mode == "plane":
            mask = mask.filter(ImageFilter.MinFilter(5))
        if flip_y:
            mask = ImageOps.flip(mask)

        rgba = Image.merge("RGBA", (mask, mask, mask, mask))
        rgba.save(out_png, optimize=True)

        hist = mask.histogram()
        total = RASTER_W * RASTER_H
        lit = sum(hist[128:])
        return 100.0 * lit / total
    finally:
        if raw_png.exists():
            raw_png.unlink()


def extract_board_metadata() -> dict:
    """Use KiCad 10 Python (pcbnew) to extract exact board outline, M3 mounting holes, and sampled vias."""
    py_code = r"""
import json, pcbnew
b = pcbnew.LoadBoard("hardware/jes16_rev01.kicad_pcb")
bb = b.GetBoardEdgesBoundingBox()
x0 = pcbnew.ToMM(bb.GetLeft())
y0 = pcbnew.ToMM(bb.GetTop())
w  = pcbnew.ToMM(bb.GetWidth())
h  = pcbnew.ToMM(bb.GetHeight())
cx = x0 + w * 0.5
cy = y0 + h * 0.5

def to_local_m(x_mm, y_mm):
    # Centered on PCB: +X right, +Y rear (up in KiCad top view = -Y_kicad)
    return [round((x_mm - cx) * 0.001, 6), round((cy - y_mm) * 0.001, 6)]

holes = []
for fp in b.GetFootprints():
    ref = fp.GetReference()
    if ref in ("H1", "H2", "H3", "H4"):
        p = fp.GetPosition()
        holes.append({"ref": ref, "xy_m": to_local_m(pcbnew.ToMM(p.x), pcbnew.ToMM(p.y)), "drill_m": 0.0032})

# Collect all vias and select a spatially balanced subset (~90 crisp vertical interconnect columns)
all_vias = []
for t in b.GetTracks():
    if t.Type() == pcbnew.PCB_VIA_T:
        p = t.GetPosition()
        all_vias.append(to_local_m(pcbnew.ToMM(p.x), pcbnew.ToMM(p.y)))

# Spatial grid subsample (~8mm cells) so vertical via stitch columns look clean & authentic without clutter
cells = {}
for vx, vy in all_vias:
    key = (int((vx + 0.08) / 0.011), int((vy + 0.07) / 0.011))
    if key not in cells:
        cells[key] = [vx, vy]

layer_stats = {}
for lid in [pcbnew.F_Cu, pcbnew.In1_Cu, pcbnew.In2_Cu, pcbnew.In3_Cu, pcbnew.In4_Cu, pcbnew.B_Cu]:
    t_cnt = sum(1 for t in b.GetTracks() if t.GetLayer() == lid and t.Type() != pcbnew.PCB_VIA_T)
    z_nets = sorted(set(z.GetNetname() for z in b.Zones() if z.GetLayerSet().Contains(lid)))
    layer_stats[b.GetLayerName(lid)] = {"tracks": t_cnt, "zones": z_nets}

print("META_JSON:" + json.dumps({
    "pcb_width_m": round(w * 0.001, 6),
    "pcb_depth_m": round(h * 0.001, 6),
    "corner_radius_m": 0.003,
    "kicad_origin_mm": [round(x0, 3), round(y0, 3)],
    "kicad_center_mm": [round(cx, 3), round(cy, 3)],
    "mounting_holes": sorted(holes, key=lambda d: d["ref"]),
    "total_vias": len(all_vias),
    "representative_vias_m": list(cells.values()),
    "layer_stats": layer_stats,
}))
"""
    res = subprocess.run([KICAD_PY, "-c", py_code], cwd=str(REPO_ROOT), capture_output=True, text=True, check=True)
    for line in res.stdout.splitlines():
        if line.startswith("META_JSON:"):
            return json.loads(line[len("META_JSON:"):])
    raise RuntimeError(f"Failed to extract board metadata:\n{res.stdout}\n{res.stderr}")


def main() -> int:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    meta = extract_board_metadata()
    print(f"Board: {meta['pcb_width_m']*1000:.1f} x {meta['pcb_depth_m']*1000:.1f} mm, "
          f"{meta['total_vias']} total vias ({len(meta['representative_vias_m'])} stitch pillars sampled)")

    ref_vb = None
    meta["layers"] = []
    with tempfile.TemporaryDirectory(prefix="jes16_6l_") as tdir:
        for tag, kicad_layer, drills, desc in LAYERS:
            svg_p = Path(tdir) / f"{tag}.svg"
            png_p = OUT_DIR / f"{tag}.png"
            vb = export_svg_layer(kicad_layer, drills, svg_p)
            if ref_vb is None:
                ref_vb = vb
            else:
                assert abs(vb[0] - ref_vb[0]) < 0.05 and abs(vb[1] - ref_vb[1]) < 0.05, (
                    f"ViewBox mismatch on {tag}: {vb} vs {ref_vb}"
                )
            if tag in ("L3_In2_Cu", "L4_In3_Cu"):
                mask_mode = "signal"
            elif tag in ("L2_In1_Cu", "L5_In4_Cu"):
                mask_mode = "plane"
            else:
                mask_mode = "raw"
            fill_pct = svg_to_copper_mask(svg_p, png_p, mode=mask_mode)
            print(f"  [OK] {tag:14s} ({kicad_layer:12s}) viewBox={vb[0]:.2f}x{vb[1]:.2f} fill={fill_pct:5.1f}% -> {png_p.name}")
            if tag.startswith("L"):
                meta["layers"].append({
                    "id": tag,
                    "kicad_layer": kicad_layer,
                    "title": desc,
                    "png": str(png_p),
                    "fill_pct": round(fill_pct, 2),
                    "stats": meta["layer_stats"].get(kicad_layer, {}),
                })

    meta["aux_textures"] = {
        "F_Silkscreen": str(OUT_DIR / "F_Silkscreen.png"),
        "F_Mask": str(OUT_DIR / "F_Mask.png"),
        "B_Mask": str(OUT_DIR / "B_Mask.png"),
    }
    meta["glb_path"] = str(REPO_ROOT / "blender" / "assets" / "jes16_rev01.glb")

    meta_path = OUT_DIR / "board_meta.json"
    meta_path.write_text(json.dumps(meta, indent=2), encoding="utf-8")
    print(f"Saved metadata -> {meta_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
