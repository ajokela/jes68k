#!/usr/bin/env python3
"""
Export PCBWay Turnkey Gerber/Drill ZIP bundles and High-Resolution Raytraced 3D Renders
for BOTH Model JES-68K (jes68k) Rev 0.1 6-Layer Motherboard and JES-DG64 4-Layer Genesis Cart Dock.

Run with KiCad 10's Python:
  /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/Current/bin/python3 \
      hardware/export_fab_and_renders.py
"""

import os
import subprocess
import tempfile
import zipfile

KICAD_CLI = "/opt/homebrew/bin/kicad-cli"
HW_DIR = os.path.dirname(os.path.abspath(__file__))

BOARDS = [
    {
        "name": "Model JES-68K Rev 0.1 (6-Layer)",
        "pcb": os.path.join(HW_DIR, "jes68k_rev01.kicad_pcb"),
        "fab_dir": os.path.join(HW_DIR, "fab", "pcbway"),
        "render_dir": os.path.join(HW_DIR, "renders"),
        "prefix": "jes68k_rev01",
        "layers": "F.Cu,In1.Cu,In2.Cu,In3.Cu,In4.Cu,B.Cu,F.Paste,B.Paste,F.Silkscreen,B.Silkscreen,F.Mask,B.Mask,F.Fab,Edge.Cuts",
    },
    {
        "name": "JES-DG64 Genesis Cart Dock (4-Layer)",
        "pcb": os.path.join(HW_DIR, "cart_dock_genesis", "jes_dg64_cart_dock.kicad_pcb"),
        "fab_dir": os.path.join(HW_DIR, "cart_dock_genesis", "fab", "pcbway"),
        "render_dir": os.path.join(HW_DIR, "cart_dock_genesis", "renders"),
        "prefix": "jes_dg64_cart_dock",
        "layers": "F.Cu,In1.Cu,In2.Cu,B.Cu,F.Paste,B.Paste,F.Silkscreen,B.Silkscreen,F.Mask,B.Mask,F.Fab,Edge.Cuts",
    },
]


def run(cmd):
    res = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Command failed ({res.returncode}): {' '.join(cmd)}\n{res.stderr}")


def export_order_files(cfg, gdir, assy_pdf):
    """Gerbers, drill files and assembly drawing for PCBWay. verify_all_ics.py calls this too, to see whether the ZIP is up to date."""
    pcb = cfg["pcb"]
    # H10: Use --use-drill-file-origin / --drill-origin plot so Gerbers, Drills & CPL share exact (0,0) bottom-left!
    run([
        KICAD_CLI, "pcb", "export", "gerbers",
        "--output", gdir,
        "--layers", cfg["layers"],
        "--use-drill-file-origin",
        "--subtract-soldermask",
        "--check-zones",
        pcb,
    ])
    # The job file repeats KiCad's default layer stack and "Finish: None", which contradicts the order form (ENIG, PCBWay's stackup)
    for fn in os.listdir(gdir):
        if fn.endswith(".gbrjob"):
            os.remove(os.path.join(gdir, fn))
    run([
        KICAD_CLI, "pcb", "export", "drill",
        "--output", gdir + "/",
        "--format", "excellon",
        "--drill-origin", "plot",
        "--excellon-units", "mm",
        "--excellon-separate-th",
        "--generate-map",
        "--map-format", "gerberx2",
        pcb,
    ])
    # H10: Top Assembly Drawing PDF (F.Fab + F.Silkscreen + Edge.Cuts, DNP crossed out) included in fab_dir & ZIP!
    run([
        KICAD_CLI, "pcb", "export", "pdf",
        "--layers", "F.Fab,F.Silkscreen,Edge.Cuts",
        "--black-and-white",
        "--include-border-title",
        "--crossout-DNP-footprints-on-fab-layers",
        "-o", assy_pdf, pcb,
    ])


def export_board(cfg):
    os.makedirs(cfg["fab_dir"], exist_ok=True)
    os.makedirs(cfg["render_dir"], exist_ok=True)
    pcb = cfg["pcb"]
    pref = cfg["prefix"]

    # 1. Export PCBWay Gerbers + Excellon Drills + Top Assembly Drawing PDF -> ZIP
    with tempfile.TemporaryDirectory(prefix=f"{pref}_gerb_") as gdir:
        assy_pdf = os.path.join(cfg["fab_dir"], f"{pref}_top_assembly.pdf")
        export_order_files(cfg, gdir, assy_pdf)
        zip_path = os.path.join(cfg["fab_dir"], f"{pref}_pcbway_gerbers.zip")
        with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as zf:
            for fn in sorted(os.listdir(gdir)):
                zf.write(os.path.join(gdir, fn), arcname=fn)
            zf.write(assy_pdf, arcname=os.path.basename(assy_pdf))
        print(f"  [OK] {cfg['name']}: Gerbers+F.Fab+Assembly ZIP ({os.path.getsize(zip_path)//1024} KB) -> {zip_path}")

    # 1b. Export True 1:1 Scale Printable Fit-Check PDF (print at 100% scale to physically dry-fit PGA-128 & J_CART!)
    pdf_path = os.path.join(os.path.dirname(cfg["fab_dir"]), f"{pref}_1to1_fitcheck.pdf")
    run([
        KICAD_CLI, "pcb", "export", "pdf",
        "--layers", "F.Cu,F.Silkscreen,Edge.Cuts",
        "--black-and-white",
        "--drill-shape-opt", "2",
        "-o", pdf_path, pcb,
    ])
    print(f"  [OK] {cfg['name']}: 1:1 Fit-Check PDF -> {pdf_path}")

    # 2. High-quality raytraced Top, Bottom, Front-Iso, and Rear-I/O-Iso renders
    #    For 3D visualization, show socketed DNP TH chips (MC68030RC U1 & MC68882RC U_FPU) seated in place
    #    using a temporary render-only PCB copy (the real production PCB keeps FP_DNP intact for PCBWay!).
    views = [
        ("top",      ["--side", "top", "--zoom", "0.94"]),
        ("bottom",   ["--side", "bottom", "--zoom", "0.94"]),
        ("iso",      ["--side", "top", "--rotate", "-48,0,26", "--zoom", "0.86", "--perspective", "--floor"]),
        ("iso_rear", ["--side", "top", "--rotate", "-52,0,156", "--zoom", "0.86", "--perspective", "--floor"]),
    ]
    with tempfile.TemporaryDirectory(prefix=f"{pref}_ren_") as rdir:
        render_pcb = os.path.join(rdir, os.path.basename(pcb))
        raw = open(pcb, "r", encoding="utf-8").read()
        # Show socketed TH DNP chips (U1, U_FPU) in the 3D render without modifying production PCB
        raw = raw.replace("(attr dnp)", "(attr through_hole)").replace("(attr through_hole dnp)", "(attr through_hole)")
        with open(render_pcb, "w", encoding="utf-8") as f:
            f.write(raw)
        prj_dir = os.path.dirname(pcb)
        for tag, extra in views:
            out_png = os.path.join(cfg["render_dir"], f"{pref}_{tag}.png")
            run([
                KICAD_CLI, "pcb", "render",
                "--define-var", f"KIPRJMOD={prj_dir}",
                "--width", "1800", "--height", "1200",
                "--quality", "high", "--background", "opaque",
                *extra, "-o", out_png, render_pcb,
            ])
    print(f"  [OK] {cfg['name']}: Rendered top/bottom/iso/iso_rear views to {cfg['render_dir']}")


def main():
    for cfg in BOARDS:
        export_board(cfg)


if __name__ == "__main__":
    main()
