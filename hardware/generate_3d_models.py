#!/usr/bin/env python3
"""
Generate dimensionally accurate, multi-material VRML 2.0 (.wrl) 3D models
for every JES-68K Rev 0.1 custom/unmodeled KiCad 10 footprint:
  - U1      : Motorola MC68030RC ceramic PGA-128 + gold lid + machined socket
  - U_FPU   : Motorola MC68881RC/MC68882RC ceramic PGA-68 + gold lid + socket
  - U2      : Lattice LFE5U-85F caBGA-381 (17x17 mm)
  - U_RP    : Raspberry Pi RP2350B QFN-80 (10x10 mm)
  - J_ETH*  : HanRun HR911105A MagJack RJ45 (shielded nickel + green/amber LEDs)
  - J_CON   : Amphenol 54602-908LF Cisco RS-232 RJ45 (matte black PBT)
  - J_USBA  : CUI UJ2-ADH-TH dual stacked horizontal USB-A
  - J_AUDIO : CUI SJ-3523-SMT 3.5mm stereo audio jack
  - U_ETH*  : Microchip LAN8720A QFN-24 (4x4 mm)
  - U_AMP   : TI TPA6132A2RTE WQFN-16 (3x3 mm)
  - Y1, Y4  : Abracon ASE 3.2x2.5 mm 50MHz crystal oscillator
  - U_RTC   : Micro Crystal RV-3028-C7 clock (1.5x3.2x0.8 mm)

KiCad VRML 2.0 conventions:
  - 1 VRML unit = 2.54 mm (0.1 inch)
  - +X_vrml = +X_pcb (right)
  - +Y_vrml = -Y_pcb (up in PCB top view)
  - +Z_vrml = +Z_up  (above F.Cu surface)
"""

import math
import os

OUT_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "models3d")
S = 1.0 / 2.54  # mm -> VRML units (0.1 inch)

# Material presets: (diffuse RGB, specular RGB, shininess, ambient, emissive)
MATERIALS = {
    "ceramic_moto": ((0.35, 0.33, 0.40), (0.25, 0.25, 0.28), 0.30, 0.25, (0.0, 0.0, 0.0)),
    "gold_lid":     ((0.83, 0.68, 0.22), (0.95, 0.85, 0.45), 0.82, 0.30, (0.04, 0.03, 0.0)),
    "gold_pin":     ((0.86, 0.70, 0.20), (0.95, 0.86, 0.40), 0.85, 0.28, (0.03, 0.02, 0.0)),
    "socket_blk":   ((0.10, 0.10, 0.11), (0.18, 0.18, 0.20), 0.25, 0.20, (0.0, 0.0, 0.0)),
    "epoxy_dark":   ((0.11, 0.11, 0.12), (0.22, 0.22, 0.24), 0.35, 0.20, (0.0, 0.0, 0.0)),
    "bga_sub":      ((0.08, 0.24, 0.14), (0.15, 0.25, 0.18), 0.25, 0.22, (0.0, 0.0, 0.0)),
    "silver_metal": ((0.74, 0.76, 0.79), (0.92, 0.93, 0.95), 0.80, 0.30, (0.02, 0.02, 0.02)),
    "nickel_shield":((0.68, 0.70, 0.73), (0.90, 0.91, 0.93), 0.78, 0.28, (0.02, 0.02, 0.02)),
    "cavity_dark":  ((0.015, 0.015, 0.018), (0.02, 0.02, 0.02), 0.05, 0.05, (0.0, 0.0, 0.0)),
    "plastic_blk":  ((0.18, 0.19, 0.21), (0.28, 0.28, 0.30), 0.35, 0.22, (0.0, 0.0, 0.0)),
    "cisco_blue":   ((0.16, 0.56, 0.78), (0.35, 0.65, 0.85), 0.45, 0.28, (0.01, 0.04, 0.06)),
    "usb_tongue":   ((0.12, 0.12, 0.14), (0.20, 0.20, 0.22), 0.25, 0.20, (0.0, 0.0, 0.0)),
    "pin1_mark":    ((0.82, 0.82, 0.80), (0.40, 0.40, 0.40), 0.30, 0.30, (0.02, 0.02, 0.02)),
    "led_green":    ((0.18, 0.76, 0.24), (0.50, 0.90, 0.50), 0.70, 0.35, (0.05, 0.20, 0.05)),
    "led_amber":    ((0.92, 0.68, 0.10), (0.95, 0.85, 0.40), 0.70, 0.35, (0.18, 0.12, 0.0)),
    "osc_ceramic":  ((0.24, 0.22, 0.20), (0.20, 0.20, 0.20), 0.25, 0.22, (0.0, 0.0, 0.0)),
    "solder_ball":  ((0.76, 0.78, 0.80), (0.95, 0.95, 0.95), 0.85, 0.30, (0.0, 0.0, 0.0)),
}


class VRMLBuilder:
    """Emit clean VRML 2.0 shapes using PCB mm coordinates (automatically flips Y -> VRML +Y)."""

    def __init__(self):
        self.nodes = []

    def _mat(self, name: str) -> str:
        d, sp, sh, amb, em = MATERIALS[name]
        return (
            f"appearance Appearance {{ material Material {{ "
            f"diffuseColor {d[0]:.3f} {d[1]:.3f} {d[2]:.3f} "
            f"specularColor {sp[0]:.3f} {sp[1]:.3f} {sp[2]:.3f} "
            f"shininess {sh:.2f} ambientIntensity {amb:.2f} "
            f"emissiveColor {em[0]:.3f} {em[1]:.3f} {em[2]:.3f} }} }}"
        )

    def box_pcb(self, x0, y0, z0, x1, y1, z1, mat: str):
        """Axis-aligned box in PCB mm coords (x right, y down, z up)."""
        cx = 0.5 * (x0 + x1) * S
        cy = -0.5 * (y0 + y1) * S
        cz = 0.5 * (z0 + z1) * S
        sx = abs(x1 - x0) * S
        sy = abs(y1 - y0) * S
        sz = abs(z1 - z0) * S
        self.nodes.append(
            f"Transform {{ translation {cx:.5f} {cy:.5f} {cz:.5f} children [ "
            f"Shape {{ {self._mat(mat)} geometry Box {{ size {sx:.5f} {sy:.5f} {sz:.5f} }} }} ] }}"
        )

    def cyl_z_pcb(self, x_mm, y_mm, z0, z1, radius_mm, mat: str):
        """Vertical cylinder (along Z) in PCB mm coords."""
        cx = x_mm * S
        cy = -y_mm * S
        cz = 0.5 * (z0 + z1) * S
        h = abs(z1 - z0) * S
        r = radius_mm * S
        # VRML Cylinder axis is +Y; rotate +90 deg around X -> aligns along +Z
        self.nodes.append(
            f"Transform {{ translation {cx:.5f} {cy:.5f} {cz:.5f} rotation 1 0 0 1.5707963 children [ "
            f"Shape {{ {self._mat(mat)} geometry Cylinder {{ radius {r:.5f} height {h:.5f} }} }} ] }}"
        )

    def cyl_y_pcb(self, x_mm, y0, y1, z_mm, radius_mm, mat: str):
        """Horizontal cylinder (along PCB Y) in PCB mm coords."""
        cx = x_mm * S
        cy = -0.5 * (y0 + y1) * S
        cz = z_mm * S
        h = abs(y1 - y0) * S
        r = radius_mm * S
        # VRML Cylinder axis is already Y!
        self.nodes.append(
            f"Transform {{ translation {cx:.5f} {cy:.5f} {cz:.5f} children [ "
            f"Shape {{ {self._mat(mat)} geometry Cylinder {{ radius {r:.5f} height {h:.5f} }} }} ] }}"
        )

    def prism_pcb(self, poly_xy_mm, z0, z1, mat: str):
        """
        Extrude a CCW/CW 2D polygon in PCB (x right, y down) coordinates from z0 to z1.
        """
        # Convert to VRML (x, -y) and ensure CCW winding in VRML XY plane
        pts = [(x * S, -y * S) for (x, y) in poly_xy_mm]
        area2 = sum(pts[i][0] * pts[(i + 1) % len(pts)][1] - pts[(i + 1) % len(pts)][0] * pts[i][1]
                    for i in range(len(pts)))
        if area2 < 0:
            pts.reverse()
        n = len(pts)
        z0v, z1v = z0 * S, z1 * S
        coords = []
        for x, y in pts:
            coords.append(f"{x:.5f} {y:.5f} {z0v:.5f}")
        for x, y in pts:
            coords.append(f"{x:.5f} {y:.5f} {z1v:.5f}")
        # Faces: bottom (CW viewed from +Z = reverse), top (CCW), and n side quads
        idx = []
        # Bottom face
        idx.append(" ".join(str(i) for i in reversed(range(n))) + " -1")
        # Top face
        idx.append(" ".join(str(n + i) for i in range(n)) + " -1")
        # Side quads
        for i in range(n):
            j = (i + 1) % n
            idx.append(f"{i} {j} {n + j} {n + i} -1")
        coord_str = ", ".join(coords)
        idx_str = ", ".join(idx)
        self.nodes.append(
            f"Shape {{ {self._mat(mat)} geometry IndexedFaceSet {{ solid TRUE creaseAngle 0.5 "
            f"coord Coordinate {{ point [ {coord_str} ] }} coordIndex [ {idx_str} ] }} }}"
        )

    def save(self, filename: str):
        os.makedirs(OUT_DIR, exist_ok=True)
        path = os.path.join(OUT_DIR, filename)
        with open(path, "w") as f:
            f.write("#VRML V2.0 utf8\n")
            f.write("# Generated by hardware/generate_3d_models.py for JES-68K Rev 0.1\n\n")
            for node in self.nodes:
                f.write(node + "\n")
        return path


def build_motorola_pga(filename: str, grid_n: int, inner_lo: int, inner_hi: int,
                       extra_inner_pins, body_mm: float, lid_mm: float, bevel_mm: float):
    """
    Authentic Motorola ceramic PGA (MC68030RC PGA-128 or MC68881RC/68882RC PGA-68)
    seated inside a black machined-pin Delrin PGA socket.
    A1 beveled index corner sits at Top-Left: PCB (-x, -y).
    """
    v = VRMLBuilder()
    half_s = (body_mm + 0.5) / 2.0
    half_b = body_mm / 2.0
    half_l = lid_mm / 2.0
    win = (inner_hi - inner_lo - 0.3) * 2.54 / 2.0  # central socket window half-size

    # 1. Black Delrin machined PGA socket frame (4 perimeter rails around central open window, z=0.3..3.1mm)
    v.box_pcb(-half_s, -half_s, 0.3,  half_s, -win,    3.1, "socket_blk")
    v.box_pcb(-half_s,  win,    0.3,  half_s,  half_s, 3.1, "socket_blk")
    v.box_pcb(-half_s, -win,    0.3, -win,     win,    3.1, "socket_blk")
    v.box_pcb( win,    -win,    0.3,  half_s,  win,    3.1, "socket_blk")
    # 4 corner standoff feet (z=0.0..0.3mm)
    for sx in (-1, 1):
        for sy in (-1, 1):
            fx = sx * (half_s - 1.5)
            fy = sy * (half_s - 1.5)
            v.box_pcb(fx - 1.2, fy - 1.2, 0.0, fx + 1.2, fy + 1.2, 0.35, "socket_blk")

    # 2. Gold machined pin sleeves & IC legs spanning socket -> ceramic bottom (z=0.0..3.6mm)
    inner_set = set(extra_inner_pins)
    half_grid = (grid_n - 1) * 2.54 / 2.0
    for r in range(grid_n):
        for c in range(grid_n):
            in_hollow = (inner_lo <= r <= inner_hi) and (inner_lo <= c <= inner_hi)
            if in_hollow and (r, c) not in inner_set:
                continue
            px = c * 2.54 - half_grid
            py = r * 2.54 - half_grid
            # Socket gold pin tail + upper IC pin visible between socket & ceramic
            v.cyl_z_pcb(px, py, 0.0, 3.6, 0.42, "gold_pin")

    # 3. Motorola dark purple-grey alumina ceramic body with A1 Top-Left chamfer (-x, -y in PCB)
    poly = [
        (-half_b + bevel_mm, -half_b),
        ( half_b,            -half_b),
        ( half_b,             half_b),
        (-half_b,             half_b),
        (-half_b,            -half_b + bevel_mm),
    ]
    v.prism_pcb(poly, 3.55, 6.00, "ceramic_moto")

    # 4. Authentic Motorola gold A1 corner index mark + diagonal trace from A1 to gold lid
    #    (Matches user's physical MC68030RC and MC68881RC20B photographs!)
    a1_x, a1_y = -half_b + 2.4, -half_b + 2.4
    # Small gold index dot/square near A1 bevel
    v.box_pcb(a1_x - 0.65, a1_y - 0.65, 5.98, a1_x + 0.65, a1_y + 0.65, 6.12, "gold_lid")
    # Diagonal gold stripe from A1 corner toward lid top-left corner
    dx = -half_l - (a1_x + 1.0)
    steps = 10
    for i in range(steps + 1):
        t = i / steps
        gx = (a1_x + 0.8) + t * (-half_l - (a1_x + 0.8))
        gy = (a1_y + 0.8) + t * (-half_l - (a1_y + 0.8))
        v.box_pcb(gx - 0.45, gy - 0.45, 5.98, gx + 0.45, gy + 0.45, 6.12, "gold_lid")
    # Small horizontal + vertical gold tick arms forming the classic Motorola "Y" index mark
    v.box_pcb(-half_b + 0.9, a1_y + 0.6, 5.98, a1_x + 1.4, a1_y + 1.4, 6.12, "gold_lid")
    v.box_pcb(a1_x + 0.6, -half_b + 0.9, 5.98, a1_x + 1.4, a1_y + 1.4, 6.12, "gold_lid")

    # 5. Gold solder-seal frame + raised brushed-gold metallic hermetic lid (z=6.00..6.75mm)
    v.box_pcb(-half_l - 0.6, -half_l - 0.6, 5.98, half_l + 0.6, half_l + 0.6, 6.18, "gold_pin")
    v.box_pcb(-half_l, -half_l, 6.15, half_l, half_l, 6.78, "gold_lid")

    return v.save(filename)


def build_cabga381():
    """Lattice LFE5U-85F caBGA-381 (17x17 mm)."""
    v = VRMLBuilder()
    # Perimeter solder ball rows visible under the BT substrate (z=0.0..0.38mm)
    for r in (0, 1, 18, 19):
        for c in range(20):
            px = (c - 9.5) * 0.80
            py = (r - 9.5) * 0.80
            v.cyl_z_pcb(px, py, 0.0, 0.38, 0.22, "solder_ball")
    for c in (0, 1, 18, 19):
        for r in range(2, 18):
            px = (c - 9.5) * 0.80
            py = (r - 9.5) * 0.80
            v.cyl_z_pcb(px, py, 0.0, 0.38, 0.22, "solder_ball")
    # Dark green BT substrate (17.0 x 17.0 mm, z=0.35..0.82mm)
    v.box_pcb(-8.5, -8.5, 0.35, 8.5, 8.5, 0.82, "bga_sub")
    # Matte charcoal epoxy mold cap (16.4 x 16.4 mm, z=0.80..1.75mm)
    v.box_pcb(-8.2, -8.2, 0.80, 8.2, 8.2, 1.75, "epoxy_dark")
    # Crisp pin-1 A1 marker dot at Top-Left (-x, -y in PCB)
    v.cyl_z_pcb(-6.6, -6.6, 1.74, 1.79, 0.55, "pin1_mark")
    return v.save("LFE5U_85F_caBGA381.wrl")


def build_qfn(filename: str, body_mm: float, height_mm: float, pins_per_side: int, pitch_mm: float):
    """Generic accurate QFN package (RP2350B QFN-80, LAN8720A QFN-24, TPA6132A2 WQFN-16)."""
    v = VRMLBuilder()
    hb = body_mm / 2.0
    # Matte dark charcoal package body
    v.box_pcb(-hb, -hb, 0.04, hb, hb, height_mm, "epoxy_dark")
    # Silver tin-plated perimeter wettable-flank leads
    span = (pins_per_side - 1) * pitch_mm / 2.0
    lw = pitch_mm * 0.45
    lh = min(0.32, height_mm * 0.38)
    for i in range(pins_per_side):
        pos = -span + i * pitch_mm
        # Left & right edges
        v.box_pcb(-hb - 0.08, pos - lw / 2, 0.0, -hb + 0.15, pos + lw / 2, lh, "silver_metal")
        v.box_pcb( hb - 0.15, pos - lw / 2, 0.0,  hb + 0.08, pos + lw / 2, lh, "silver_metal")
        # Top & bottom edges
        v.box_pcb(pos - lw / 2, -hb - 0.08, 0.0, pos + lw / 2, -hb + 0.15, lh, "silver_metal")
        v.box_pcb(pos - lw / 2,  hb - 0.15, 0.0, pos + lw / 2,  hb + 0.08, lh, "silver_metal")
    # Pin-1 orientation dot at Top-Left (-x, -y)
    dot_off = hb * 0.72
    dot_r = max(0.22, body_mm * 0.055)
    v.cyl_z_pcb(-dot_off, -dot_off, height_mm - 0.01, height_mm + 0.03, dot_r, "pin1_mark")
    return v.save(filename)


def _add_hollow_rj45_mouth(v: VRMLBuilder, x0: float, x1: float, y0: float, y1: float, h: float,
                           mw: float, shell_mat: str, recess_depth: float = 6.2):
    """
    Build a genuinely hollow, stepped-T 8P8C RJ45 modular jack housing with real open depth
    and 8 gleaming gold spring contacts clearly visible inside the recessed mouth!
    """
    cx = 0.5 * (x0 + x1)
    ym = y1 - recess_depth  # rear back-wall of hollow plug cavity

    # 1. Solid rear housing behind the open modular cavity
    v.box_pcb(x0, y0, 0.0, x1, ym, h, shell_mat)

    # 2. Hollow front surround forming true open 3D stepped-T 8P8C silhouette
    # Left & right outer sidewalls
    v.box_pcb(x0,           ym, 0.0,  cx - mw / 2, y1, h,    shell_mat)
    v.box_pcb(cx + mw / 2,  ym, 0.0,  x1,          y1, h,    shell_mat)
    # Bottom sill & upper roof above clip latch notch
    v.box_pcb(x0,           ym, 0.0,  x1,          y1, 1.85, shell_mat)
    v.box_pcb(x0,           ym, 10.8, x1,          y1, h,    shell_mat)
    # Classic stepped-T RJ45 upper shoulders (step 1: 8.2..10.8 mm wide cheeks; step 2: 9.5..10.8 mm narrow clip slot)
    v.box_pcb(cx - mw / 2,  ym, 8.2,  cx - 3.3,    y1, 10.8, shell_mat)
    v.box_pcb(cx + 3.3,     ym, 8.2,  cx + mw / 2, y1, 10.8, shell_mat)
    v.box_pcb(cx - 3.3,     ym, 9.5,  cx - 2.1,    y1, 10.8, shell_mat)
    v.box_pcb(cx + 2.1,     ym, 9.5,  cx + 3.3,    y1, 10.8, shell_mat)

    # 3. Pitch-black recessed interior back-wall & dark comb floor (strictly BEHIND the open cavity!)
    v.box_pcb(cx - mw / 2 + 0.05, ym - 0.05, 1.85, cx + mw / 2 - 0.05, ym + 0.35, 10.8, "cavity_dark")
    v.box_pcb(cx - mw / 2 + 0.05, ym,        1.85, cx + mw / 2 - 0.05, y1 - 0.25, 2.20, "cavity_dark")

    # 4. 8 gleaming gold 8P8C spring contacts exposed cleanly inside the open hollow mouth!
    for i in range(8):
        px = cx + (i - 3.5) * 1.02
        # Lower ramp + upper contact tip visible straight through the open mouth
        v.box_pcb(px - 0.22, ym + 0.6, 2.20, px + 0.22, y1 - 1.4, 3.60, "gold_pin")
        v.box_pcb(px - 0.20, ym + 0.4, 3.50, px + 0.20, y1 - 2.4, 5.20, "gold_pin")


def build_rj45_hr911105a():
    """
    HanRun HR911105A MagJack 100M Ethernet RJ45 (J_ETH, J_ETH1).
    Measured local F_Fab: x=[-3.63, 12.51] (16.14 mm), y=[-4.09, 17.31] (21.40 mm), h=13.5 mm.
    Port opening faces local +y (which becomes world -y = rear board edge after rot=180!).
    """
    v = VRMLBuilder()
    x0, x1 = -3.60, 12.48
    y0, y1 = -4.05, 17.28
    cx = 0.5 * (x0 + x1)
    h = 13.50

    _add_hollow_rj45_mouth(v, x0, x1, y0, y1, h, mw=12.0, shell_mat="nickel_shield", recess_depth=6.5)

    # Dual front-top Ethernet status LEDs (Green + Amber/Yellow) protruding cleanly at rear bezel
    v.box_pcb(x0 + 1.0, y1 - 0.6, 11.1, x0 + 3.6, y1 + 0.15, 12.8, "led_green")
    v.box_pcb(x1 - 3.6, y1 - 0.6, 11.1, x1 - 1.0, y1 + 0.15, 12.8, "led_amber")
    # Subtle top EMI spring crease detail
    v.box_pcb(cx - 3.6, y0 + 4.5, h - 0.05, cx + 3.6, y0 + 10.5, h + 0.14, "nickel_shield")
    return v.save("RJ45_HR911105A.wrl")


def build_rj45_amphenol_54602():
    """
    Amphenol 54602-908LF Cisco RS-232 Console RJ45 (J_CON).
    Measured local F_Fab: x=[-3.27, 12.16] (15.43 mm), y=[-3.83, 14.03] (17.86 mm), h=13.3 mm.
    Unshielded matte charcoal PBT housing with real hollow 8P8C stepped mouth, 8 exposed
    gold spring contacts, and iconic Cisco Console light-blue top identification stripe!
    """
    v = VRMLBuilder()
    x0, x1 = -3.25, 12.15
    y0, y1 = -3.80, 14.00
    cx = 0.5 * (x0 + x1)
    h = 13.30

    _add_hollow_rj45_mouth(v, x0, x1, y0, y1, h, mw=11.8, shell_mat="plastic_blk", recess_depth=6.2)

    # Iconic Cisco RS-232 Console powder-blue accent bezel bar along upper front face
    v.box_pcb(x0 + 1.4, y1 - 0.35, 11.35, x1 - 1.4, y1 + 0.10, 12.55, "cisco_blue")
    return v.save("RJ45_Amphenol_54602.wrl")


def build_usba_stacked():
    """
    CUI UJ2-ADH-TH Dual Stacked Horizontal USB-A (J_USBA).
    Measured local F_Fab: x=[-13.06, 3.99] (17.05 mm deep), y=[-4.10, 11.10] (15.20 mm wide), h=15.7 mm.
    Opening faces local -x (rotates to world -y = rear edge after rot=-90!).
    """
    v = VRMLBuilder()
    x0, x1 = -13.02, 3.96
    y0, y1 = -4.06, 11.06
    cy = 0.5 * (y0 + y1)
    h = 15.65

    # Brushed nickel double-deck metal shell
    v.box_pcb(x0 + 0.5, y0, 0.0, x1, y1, h, "nickel_shield")
    # Front lip around both stacked USB-A mouths at x=x0
    v.box_pcb(x0, y0,       0.0, x0 + 0.6, y0 + 1.2, h, "nickel_shield")
    v.box_pcb(x0, y1 - 1.2, 0.0, x0 + 0.6, y1,       h, "nickel_shield")
    # Horizontal bars: bottom, center divider, top
    v.box_pcb(x0, y0, 0.0,  x0 + 0.6, y1, 1.3,  "nickel_shield")
    v.box_pcb(x0, y0, 6.7,  x0 + 0.6, y1, 9.0,  "nickel_shield")
    v.box_pcb(x0, y0, 14.4, x0 + 0.6, y1, h,    "nickel_shield")
    # Lower and upper USB-A port cavities + internal tongues + 4 gold contacts each
    for z_lo, z_hi in [(1.3, 6.7), (9.0, 14.4)]:
        v.box_pcb(x0 + 0.10, y0 + 1.2, z_lo, x0 + 2.5, y1 - 1.2, z_hi, "cavity_dark")
        # Plastic tongue on upper half of each port
        tz0, tz1 = z_hi - 2.1, z_hi - 0.5
        v.box_pcb(x0 + 0.45, y0 + 2.1, tz0, x0 + 2.5, y1 - 2.1, tz1, "usb_tongue")
        for i, dy in enumerate((-3.5, -1.0, 1.0, 3.5)):
            v.box_pcb(x0 + 0.40, cy + dy - 0.35, tz0 - 0.12, x0 + 2.0, cy + dy + 0.35, tz0 + 0.15, "gold_pin")
    return v.save("USB_A_Stacked_UJ2.wrl")


def build_audio_jack():
    """
    CUI SJ-3523-SMT 3.5mm Stereo Audio Jack (J_AUDIO).
    Measured local F_Fab: x=[-3.10, 3.10] (6.2 mm wide), y=[-8.55, 8.55] (17.1 mm deep), h=5.0 mm.
    Barrel faces local -y (rot=0 -> world -y = rear board edge!).
    """
    v = VRMLBuilder()
    # Main matte black rectangular body (y=-6.0..8.4)
    v.box_pcb(-3.05, -6.0, 0.0, 3.05, 8.45, 5.0, "plastic_blk")
    # Cylindrical protruding 3.5mm bushing collar (y=-8.55..-6.0, centered at z=2.5, r=2.5mm)
    v.cyl_y_pcb(0.0, -8.55, -5.9, 2.5, 2.50, "plastic_blk")
    # Brushed metal bevel ring + dark 3.5mm bore
    v.cyl_y_pcb(0.0, -8.60, -8.2, 2.5, 2.15, "silver_metal")
    v.cyl_y_pcb(0.0, -8.65, -7.8, 2.5, 1.75, "cavity_dark")
    # Silver SMT contact legs on sides
    for y_leg in (-3.6, 1.5, 5.8):
        v.box_pcb(-3.8, y_leg - 0.55, 0.0, -3.0, y_leg + 0.55, 0.5, "silver_metal")
        v.box_pcb( 3.0, y_leg - 0.55, 0.0,  3.8, y_leg + 0.55, 0.5, "silver_metal")
    return v.save("Jack_35mm_SJ3523.wrl")


def build_oscillator_3225():
    """Abracon ASE 3.2x2.5 mm 50MHz crystal oscillator (Y1)."""
    v = VRMLBuilder()
    v.box_pcb(-1.60, -1.25, 0.0, 1.60, 1.25, 0.52, "osc_ceramic")
    v.box_pcb(-1.45, -1.10, 0.50, 1.45, 1.10, 1.02, "silver_metal")
    v.cyl_z_pcb(-1.05, 0.75, 1.00, 1.05, 0.22, "gold_lid")
    return v.save("Oscillator_ASE_3225.wrl")


def build_rtc_c7():
    """Micro Crystal RV-3028-C7: 1.5 x 3.2 x 0.8 mm ceramic body with a metal lid and four contacts on each long side."""
    v = VRMLBuilder()
    v.box_pcb(-0.75, -1.60, 0.02, 0.75, 1.60, 0.62, "osc_ceramic")
    v.box_pcb(-0.62, -1.47, 0.60, 0.62, 1.47, 0.80, "silver_metal")
    v.cyl_z_pcb(-0.42, -1.27, 0.78, 0.82, 0.12, "epoxy_dark")
    for i in range(4):
        y = -1.35 + 0.90 * i
        v.box_pcb(-0.77, y - 0.25, 0.0, -0.20, y + 0.25, 0.30, "gold_pin")
        v.box_pcb(0.20, y - 0.25, 0.0, 0.77, y + 0.25, 0.30, "gold_pin")
    return v.save("RV3028_C7_SON8.wrl")


def build_rm2_module():
    """
    Raspberry Pi Radio Module 2 (RM2 / RMC20452T, Infineon CYW43439 Wi-Fi + BT 5.2 Classic/BLE).
    Exact official RM2 Datasheet Rev 7 dimensions: 14.5 x 16.5 x 2.55 mm.
    Local -y = antenna end (top), +y = pins 8..14 edge (bottom).
    """
    v = VRMLBuilder()
    # 0.8 mm matte dark green FR4 module substrate
    v.box_pcb(-7.25, -8.25, 0.0, 7.25, 8.25, 0.80, "bga_sub")
    # Stamped brushed nickel RF EMI shield can over CYW43439 core (leaves top 5.0 mm clear for antenna)
    v.box_pcb(-6.10, -2.80, 0.80, 6.10, 6.80, 2.55, "nickel_shield")
    # Subtle laser-etched dark marking band on shield top
    v.box_pcb(-4.60, 0.40, 2.54, 4.60, 4.20, 2.57, "epoxy_dark")
    # Gold inverted-F PCB 2.4 GHz antenna trace on top 5.0 mm substrate (-y = -8.25..-3.25)
    v.box_pcb(-5.50, -7.60, 0.80, 5.50, -6.70, 0.86, "gold_pin")
    v.box_pcb(-5.50, -7.60, 0.80, -4.60, -3.50, 0.86, "gold_pin")
    v.box_pcb(-2.20, -7.60, 0.80, -1.40, -3.50, 0.86, "gold_pin")
    v.box_pcb( 4.60, -7.60, 0.80,  5.50, -5.10, 0.86, "gold_pin")
    # 21 ENIG gold castellated half-hole pads (1.5 mm pitch)
    for i in range(7):
        y_l = -2.55 + i * 1.50
        v.box_pcb(-7.45, y_l - 0.45, 0.0, -6.35, y_l + 0.45, 0.84, "gold_pin")
        v.box_pcb( 6.35, y_l - 0.45, 0.0,  7.45, y_l + 0.45, 0.84, "gold_pin")
        x_b = -4.50 + i * 1.50
        v.box_pcb(x_b - 0.45, 7.35, 0.0, x_b + 0.45, 8.45, 0.84, "gold_pin")
    return v.save("RaspberryPi_RM2_RMC20452T.wrl")


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    # U1: Motorola MC68030RC (13x13 PGA-128, hollow 3..9 except inner corner pins (3,3),(3,9),(9,3),(9,9) + 2 bonus?
    # Matches exact 128-pin Case 789C-01 grid!)
    m68030_inner = [(3, 3), (3, 9), (9, 3), (9, 9)]
    # Wait: 13*13 - 7*7 + 8 = 169 - 49 + 8 = 128 (actually Motorola Case 789C-01 has hollow 4..8 + edge notch;
    # here exact socket pins come from build_jes68k_pcb.py grid!)
    # Let's use the exact 128-pin MC68030RC inner-ring coordinates (D4,D10,E4,E10,J4,J10,K4,K10 -> indices (3,3),(3,9),(4,3),(4,9),(8,3),(8,9),(9,3),(9,9))
    m68030_inner = [(3, 3), (3, 9), (4, 3), (4, 9), (8, 3), (8, 9), (9, 3), (9, 9)]
    # U_FPU: Motorola MC68881/68882 (10x10 PGA-68, hollow 2..7 = 36 removed -> 64, + 4 inner corner pins C3,C8,H3,H8 = (2,2),(2,7),(7,2),(7,7) -> 68!)
    m68882_inner = [(2, 2), (2, 7), (7, 2), (7, 7)]

    paths = [
        build_motorola_pga("MC68030RC_PGA128.wrl", 13, 3, 9, m68030_inner, body_mm=34.2, lid_mm=17.4, bevel_mm=2.8),
        build_motorola_pga("MC68882RC_PGA68.wrl",  10, 2, 7, m68882_inner, body_mm=26.6, lid_mm=13.2, bevel_mm=2.5),
        build_cabga381(),
        build_qfn("RP2350B_QFN80.wrl",    body_mm=10.0, height_mm=0.92, pins_per_side=20, pitch_mm=0.40),
        build_qfn("LAN8720A_QFN24.wrl",   body_mm=4.0,  height_mm=0.90, pins_per_side=6,  pitch_mm=0.50),
        build_qfn("TPA6132A2_WQFN16.wrl", body_mm=3.0,  height_mm=0.80, pins_per_side=4,  pitch_mm=0.50),
        build_rj45_hr911105a(),
        build_rj45_amphenol_54602(),
        build_usba_stacked(),
        build_audio_jack(),
        build_oscillator_3225(),
        build_rtc_c7(),
        build_rm2_module(),
    ]
    print(f"Generated {len(paths)} VRML 2.0 3D models in {OUT_DIR}:")
    for p in paths:
        print(f"  - {os.path.basename(p)} ({os.path.getsize(p):,} bytes)")


if __name__ == "__main__":
    main()
