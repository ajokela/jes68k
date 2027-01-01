#!/usr/bin/env python3
"""
Compile all JES-68K (Mini Mac IIci Snow White) and JES-DG64 (Sega Genesis Dock)
parametric OpenSCAD enclosures into watertight STLs and studio preview PNGs.
"""

import os
import subprocess
from concurrent.futures import ThreadPoolExecutor

OPENSCAD = "/opt/homebrew/bin/openscad"
BASE = os.path.dirname(os.path.abspath(__file__))
STL_DIR = os.path.join(BASE, "stl")
RND_DIR = os.path.join(BASE, "renders")

os.makedirs(STL_DIR, exist_ok=True)
os.makedirs(RND_DIR, exist_ok=True)

TARGETS = [
    ("jes68k_console_case.scad", "jes68k_console", "80,59,18,62,0,26,390", "80,59,18,58,0,206,390"),
    ("jes_dg64_dock_case.scad", "jes_dg64_dock", "64,39,14,62,0,24,310", "64,39,14,58,0,204,310"),
]


def run_job(desc, cmd):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    print(f"  [OK] {desc}")


def main():
    jobs = []
    for scad, prefix, cam_front, cam_rear in TARGETS:
        scad_path = os.path.join(BASE, scad)
        for part in ("bottom", "top", "trim", "lightpipes", "buttons"):
            stl_out = os.path.join(STL_DIR, f"{prefix}_{part}.stl")
            jobs.append((
                f"STL {prefix}_{part}.stl",
                [OPENSCAD, "-q", "-D", f'PART="{part}"', "-o", stl_out, scad_path],
            ))
        jobs.append((
            f"PNG {prefix}_front.png",
            [OPENSCAD, "-q", "--colorscheme=Tomorrow", "--imgsize=1600,1100",
             f"--camera={cam_front}", "-D", 'PART="assembly"', "-o",
             os.path.join(RND_DIR, f"{prefix}_front.png"), scad_path],
        ))
        jobs.append((
            f"PNG {prefix}_rear.png",
            [OPENSCAD, "-q", "--colorscheme=Tomorrow", "--imgsize=1600,1100",
             f"--camera={cam_rear}", "-D", 'PART="assembly"', "-o",
             os.path.join(RND_DIR, f"{prefix}_rear.png"), scad_path],
        ))

    with ThreadPoolExecutor(max_workers=4) as pool:
        for fut in [pool.submit(run_job, d, c) for d, c in jobs]:
            fut.result()

    print("\nGenerated Enclosure STLs & Previews:")
    for d in (STL_DIR, RND_DIR):
        for fn in sorted(os.listdir(d)):
            p = os.path.join(d, fn)
            print(f"  {os.path.relpath(p, BASE):40s} {os.path.getsize(p)//1024:4d} KB")


if __name__ == "__main__":
    main()
