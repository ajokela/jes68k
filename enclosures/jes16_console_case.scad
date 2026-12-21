// ============================================================================
// JES-16 (jes68k) — Form Factor A: Mini Macintosh IIci "Snow White" Enclosure
// Frog Design 1984-1990 Geometric Playbook:
//   - Outer dimensions: 160.0 x 138.0 x 38.0 mm (houses 150.0 x 128.0 mm PCB w/ MC68030 + MC68882 FPU)
//   - 2.0 mm x 2.0 mm parallel Snow White striations on 10.0 mm pitch
//   - 1.5 mm recessed waist shadow reveal (snap-in matte-black/crimson trim)
//   - 0.6 mm recessed front emblem badge pocket
//   - Stylized miniature 3.5" floppy recess concealing front microSD slot (J_SD)
//   - 4x 3mm flush optical light-pipes (PWR, 68K, Z80, LAN)
//   - Exact rear-panel cutouts for J_PWR, J_ACC, J_USBA, J_ETH, J_ETH1, J_CON, J_AUDIO, J_HDMI
//
// Parts: PART = "assembly" | "bottom" | "top" | "trim" | "lightpipes"
// ============================================================================

PART = "assembly";
$fn = 36;

// PCB dimensions & local coordinate frame:
// x_case = x_pcb - 25.0  (0..150 mm, Left -> Right)
// y_case = 168.0 - y_pcb (0..128 mm, Front -> Rear)
PCB_W   = 150.0;
PCB_D   = 128.0;
PCB_T   = 1.6;
WALL    = 2.6;
CLEAR   = 2.4;  // Lateral clearance per side -> outer = 160.0 x 138.0 mm

CASE_W  = PCB_W + 2 * (WALL + CLEAR);  // 160.0 mm
CASE_D  = PCB_D + 2 * (WALL + CLEAR);  // 138.0 mm
CASE_H  = 38.0;
RAD     = 2.5;  // Crisp Frog Design architectural fillet

OX      = WALL + CLEAR;  // 5.0 mm PCB X offset from outer left wall
OY      = WALL + CLEAR;  // 5.0 mm PCB Y offset from outer front wall
FLOOR_T = 2.4;
STAND_H = 4.6;           // Bottom clearance under PGA-128 & TH solder tails
PCB_Z   = FLOOR_T + STAND_H;            // 7.0 mm (PCB bottom)
PCB_TOP = PCB_Z + PCB_T;                // 8.6 mm (PCB top surface)
SPLIT_Z = 15.5;                         // Waist shadow reveal plane

// Colors (1987 Mac Platinum + Matte Charcoal/NeXTcube Trim + Acrylic)
COL_PLATINUM = [0.85, 0.83, 0.79];
COL_TRIM     = [0.16, 0.16, 0.18];
COL_ACCENT   = [0.74, 0.14, 0.18];
COL_PIPE     = [0.88, 0.94, 1.00, 0.72];

module rbox(w, d, h, r) {
    hull() {
        for (x = [r, w - r], y = [r, d - r])
            translate([x, y, 0]) cylinder(r = r, h = h);
    }
}

module snow_white_grooves_front() {
    // 2.0mm wide x 2.0mm deep horizontal striations on 10.0mm pitch across front & sides
    for (z = [19.0, 29.0]) {
        translate([-0.5, -0.5, z]) cube([CASE_W + 1.0, 2.0, 2.0]);
        translate([-0.5, -0.5, z]) cube([2.0, CASE_D + 1.0, 2.0]);
        translate([CASE_W - 1.5, -0.5, z]) cube([2.0, CASE_D + 1.0, 2.0]);
    }
}

module top_convection_slots() {
    // Pierced Snow White 2mm slots on 10mm pitch directly over MC68030RC + MC68882RC FPU + ECP5-85F + SDRAM
    for (x = [18 : 10 : 142]) {
        translate([x, 22, CASE_H - 3.0]) cube([2.0, 92.0, 4.0]);
    }
}

module rear_io_cutouts() {
    y_back = CASE_D - WALL - 2.0;
    d_cut  = WALL + 5.0;
    // 8 Rear-Panel Ports across 150mm PCB (x_case = center_x_pcb - 25.0)
    // Sized for full plug overmold seating (1.5mm exterior chamfer/relief + clean inter-port pillars):
    // 1. J_PWR (USB-C Power + CDC @ x_case=15.2)
    translate([OX + 15.2 - 5.6, y_back, PCB_TOP - 0.5]) cube([11.2, d_cut, 5.6]);
    translate([OX + 15.2 - 6.6, CASE_D - 1.4, PCB_TOP - 1.5]) cube([13.2, 2.0, 7.6]);
    // 2. J_ACC (USB-C JES-DG64 Genesis Dock @ x_case=27.1)
    translate([OX + 27.1 - 5.6, y_back, PCB_TOP - 0.5]) cube([11.2, d_cut, 5.6]);
    translate([OX + 27.1 - 6.6, CASE_D - 1.4, PCB_TOP - 1.5]) cube([13.2, 2.0, 7.6]);
    // 3. J_USBA (Dual Stacked USB-A Host @ x_case=42.5)
    translate([OX + 42.5 - 8.2, y_back, PCB_TOP - 0.4]) cube([16.4, d_cut, 16.8]);
    // 4. J_ETH (RJ45 #1 100Mbit Ethernet vioif0 @ x_case=62.16)
    translate([OX + 62.16 - 8.6, y_back, PCB_TOP - 0.4]) cube([17.2, d_cut, 14.8]);
    // 5. J_ETH1 (RJ45 #2 100Mbit Ethernet vioif1 @ x_case=82.46)
    translate([OX + 82.46 - 8.6, y_back, PCB_TOP - 0.4]) cube([17.2, d_cut, 14.8]);
    // 6. J_CON (RJ45 Cisco RS-232 Dedicated Hardware Console @ x_case=101.65)
    translate([OX + 101.65 - 8.0, y_back, PCB_TOP - 0.4]) cube([16.0, d_cut, 14.2]);
    // 7. J_AUDIO (3.5mm Stereo Jack @ x_case=116.6, counterbored for 9.5mm plug barrels)
    translate([OX + 116.6, CASE_D + 1.0, PCB_TOP + 3.0]) rotate([90, 0, 0]) cylinder(d = 8.4, h = d_cut + 2.0);
    translate([OX + 116.6, CASE_D + 1.0, PCB_TOP + 3.0]) rotate([90, 0, 0]) cylinder(d = 10.0, h = 2.4);
    // 8. J_HDMI (HDMI Type-A @ x_case=131.8, counterbored for bulky HDMI plug boots)
    translate([OX + 131.8 - 8.4, y_back, PCB_TOP - 0.5]) cube([16.8, d_cut, 7.6]);
    translate([OX + 131.8 - 9.4, CASE_D - 1.4, PCB_TOP - 1.4]) cube([18.8, 2.0, 9.6]);
}

module front_panel_cutouts() {
    // Deepened 3.5" Floppy Thumb-Recess exposing J_SD (DM3AT-SF-PEJM5) so microSD push-push eject is finger-reachable!
    translate([OX + 124.0 - 15.0, -0.5, PCB_TOP - 0.5]) cube([30.0, WALL + 1.0, 6.8]);
    translate([OX + 124.0 - 9.0, -1.0, PCB_TOP + 0.6])  cube([18.0, WALL + 4.5, 4.8]);

    // 4x 3.2mm Light-Pipe holes (D_PWR=28, D_68K=35, D_Z80=42, D_ETH=49)
    for (lx = [28.0, 35.0, 42.0, 49.0]) {
        translate([OX + lx, WALL + 2.0, PCB_TOP + 1.8])
            rotate([90, 0, 0]) cylinder(d = 3.2, h = WALL + 4.0);
    }

    // Side-actuated Panasonic EVQ-P7A01P Reset (x_case=17.0) & Mode (x_case=59.0) recessed fingertip bores
    for (bx = [17.0, 59.0]) {
        translate([OX + bx, WALL + 2.0, PCB_TOP + 1.0])
            rotate([90, 0, 0]) cylinder(d = 5.0, h = WALL + 4.0);
    }

    // 0.6mm recessed Frog Design front badge pocket (left fascia)
    translate([14.0, -0.1, 22.0]) cube([26.0, 0.7, 6.0]);
}

module bottom_tray() {
    difference() {
        union() {
            difference() {
                rbox(CASE_W, CASE_D, SPLIT_Z, RAD);
                translate([WALL, WALL, FLOOR_T])
                    rbox(CASE_W - 2 * WALL, CASE_D - 2 * WALL, SPLIT_Z, max(0.8, RAD - 1.2));
            }
            // 4x M3 PCB Standoffs (5.5mm corner insets matching H1..H4)
            for (sx = [5.5, PCB_W - 5.5], sy = [5.5, PCB_D - 5.5]) {
                translate([OX + sx, OY + sy, FLOOR_T])
                    cylinder(d = 7.4, h = STAND_H);
            }
        }
        // M3 Heat-Set Insert / Screw Bores (4.0mm insert pocket)
        for (sx = [5.5, PCB_W - 5.5], sy = [5.5, PCB_D - 5.5]) {
            translate([OX + sx, OY + sy, -0.5])
                cylinder(d = 3.4, h = FLOOR_T + STAND_H + 1.0);
        }
        // Recessed silicone rubber foot pockets on bottom face
        for (fx = [14.0, CASE_W - 14.0], fy = [14.0, CASE_D - 14.0]) {
            translate([fx, fy, -0.1]) cylinder(d = 10.5, h = 0.9);
        }
        // Waist shadow reveal rebate along top lip of bottom tray
        difference() {
            translate([-0.5, -0.5, SPLIT_Z - 1.5]) cube([CASE_W + 1.0, CASE_D + 1.0, 2.0]);
            translate([1.4, 1.4, SPLIT_Z - 2.0]) rbox(CASE_W - 2.8, CASE_D - 2.8, 3.0, 1.5);
        }
        rear_io_cutouts();
        front_panel_cutouts();
    }
}

module top_shell() {
    difference() {
        translate([0, 0, SPLIT_Z])
            rbox(CASE_W, CASE_D, CASE_H - SPLIT_Z, RAD);
        translate([WALL, WALL, SPLIT_Z - 0.5])
            rbox(CASE_W - 2 * WALL, CASE_D - 2 * WALL, CASE_H - SPLIT_Z - WALL + 0.5, max(0.8, RAD - 1.2));
        snow_white_grooves_front();
        top_convection_slots();
        rear_io_cutouts();
        front_panel_cutouts();
    }
}

module waist_trim() {
    // Snap-in 1.5mm matte charcoal/Sega waist shadow reveal band
    difference() {
        translate([0.3, 0.3, SPLIT_Z - 1.45])
            rbox(CASE_W - 0.6, CASE_D - 0.6, 1.4, RAD - 0.2);
        translate([WALL - 0.2, WALL - 0.2, SPLIT_Z - 2.0])
            rbox(CASE_W - 2 * WALL + 0.4, CASE_D - 2 * WALL + 0.4, 3.0, 1.2);
        rear_io_cutouts();
        front_panel_cutouts();
    }
}

module lightpipes() {
    for (lx = [28.0, 35.0, 42.0, 49.0]) {
        translate([OX + lx, OY + 2.0, PCB_TOP + 1.8])
            rotate([90, 0, 0]) cylinder(d = 2.8, h = OY + 2.1);
    }
}

if (PART == "bottom") {
    color(COL_PLATINUM) bottom_tray();
} else if (PART == "top") {
    // Oriented upside-down for support-free face-down textured PEI printing!
    color(COL_PLATINUM) translate([0, CASE_D, CASE_H]) rotate([180, 0, 0]) top_shell();
} else if (PART == "trim") {
    color(COL_TRIM) waist_trim();
} else if (PART == "lightpipes") {
    color(COL_PIPE) lightpipes();
} else {
    color(COL_PLATINUM) bottom_tray();
    color(COL_PLATINUM) top_shell();
    color(COL_TRIM)     waist_trim();
    color(COL_PIPE)     lightpipes();
    // Stylized front badge accent in assembly render
    color(COL_ACCENT) translate([14.3, -0.15, 22.3]) cube([25.4, 0.6, 5.4]);
}
