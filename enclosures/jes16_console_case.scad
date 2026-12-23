// ============================================================================
// JES-16 (jes68k) — Form Factor A: Mini Macintosh IIci "Snow White" Enclosure
// Frog Design 1984-1990 Geometric Playbook (Rev 0.2 — Red-Team Verified):
//   - Outer dimensions: 160.0 x 134.6 x 38.0 mm (houses 150.0 x 128.0 mm PCB)
//   - Tight 0.7 mm front/rear PCB clearance + local 1.4 mm rear port fascia
//     so USB-C, HDMI, 3.5mm audio & microSD seat 100% flush with zero recess trap
//   - 4x unified M3 through-bolted corner bosses (bottom counterbore -> PCB H1..H4
//     -> top shell M3 heat-set inserts) + continuous interlocking stepped seam lip
//   - Unbroken 1-piece 360-deg charcoal accent trim band at z = 26.2..28.0 mm
//     (completely above all rear & front cutouts — zero floating fragments!)
//   - Captive printable tactile plungers for front Reset & Mode switches
//
// Parts: PART = "assembly" | "bottom" | "top" | "trim" | "lightpipes" | "buttons"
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
CLEAR_X = 2.4;  // Lateral clearance -> outer W = 160.0 mm
CLEAR_Y = 0.7;  // Tight front/rear clearance -> outer D = 134.6 mm (flush ports & microSD!)

CASE_W  = PCB_W + 2 * (WALL + CLEAR_X);  // 160.0 mm
CASE_D  = PCB_D + 2 * (WALL + CLEAR_Y);  // 134.6 mm
CASE_H  = 38.0;
RAD     = 2.5;  // Crisp Frog Design architectural fillet

OX      = WALL + CLEAR_X;  // 5.0 mm PCB X offset from outer left wall
OY      = WALL + CLEAR_Y;  // 3.3 mm PCB Y offset from outer front wall
FLOOR_T = 2.4;
STAND_H = 4.6;             // Bottom clearance under PGA-128 & TH solder tails
PCB_Z   = FLOOR_T + STAND_H;             // 7.0 mm (PCB bottom)
PCB_TOP = PCB_Z + PCB_T;                 // 8.6 mm (PCB top surface)
SPLIT_Z = 15.5;                          // Interlocking top/bottom parting plane
TRIM_Z  = 26.2;                          // Unbroken 360-deg accent band (above all ports!)
TRIM_H  = 1.8;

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

module snow_white_grooves() {
    // Signature 2.0mm wide x 1.6mm deep horizontal striation above the accent band
    for (z = [31.5]) {
        translate([-0.5, -0.5, z]) cube([CASE_W + 1.0, 1.6, 2.0]);
        translate([-0.5, -0.5, z]) cube([1.6, CASE_D + 1.0, 2.0]);
        translate([CASE_W - 1.1, -0.5, z]) cube([1.6, CASE_D + 1.0, 2.0]);
    }
}

module top_convection_slots() {
    // Pierced Snow White 2mm slots on 10mm pitch directly over MC68030RC + MC68882RC + ECP5-85F + SDRAM
    for (x = [18 : 10 : 142]) {
        translate([x, 20, CASE_H - 3.2]) cube([2.0, 92.0, 4.0]);
    }
}

module rear_io_cutouts() {
    y_back = CASE_D - WALL - 1.5;
    d_cut  = WALL + 3.5;
    // 8 Rear-Panel Ports across 150mm PCB (x_case = center_x_pcb - 25.0)
    // All inter-port pillars >= 1.5 mm (FDM-safe); local 1.4 mm fascia for 100% flush seating!

    // 1 & 2. Unified Dual USB-C Recessed Bay (J_PWR @ 15.2, J_ACC @ 27.1; <=0.65mm plug setback + full 12.35x6.50mm boot clearance!)
    translate([OX + 8.7, CASE_D - 2.65, PCB_TOP - 1.9]) cube([24.9, 3.4, 8.3]);
    translate([OX + 15.2 - 4.9, y_back, PCB_TOP - 0.5]) cube([9.8, d_cut, 4.6]);
    translate([OX + 27.1 - 4.9, y_back, PCB_TOP - 0.5]) cube([9.8, d_cut, 4.6]);

    // 3. J_USBA (Dual Stacked USB-A Host @ x_case=42.5 -> +0.5mm M6 headroom, top at z=25.5mm < TRIM_Z=26.2)
    translate([OX + 42.5 - 8.2, y_back, PCB_TOP - 0.4]) cube([16.4, d_cut, 17.3]);

    // 4. J_ETH (RJ45 #1 100Mbit Ethernet vioif0 @ x_case=62.16)
    translate([OX + 62.16 - 8.6, y_back, PCB_TOP - 0.4]) cube([17.2, d_cut, 14.8]);

    // 5. J_ETH1 (RJ45 #2 100Mbit Ethernet vioif1 @ x_case=82.46)
    translate([OX + 82.46 - 8.6, y_back, PCB_TOP - 0.4]) cube([17.2, d_cut, 14.8]);

    // 6. J_CON (RJ45 Cisco RS-232 Dedicated Console @ true shell center x_case=101.45)
    translate([OX + 101.45 - 8.0, y_back, PCB_TOP - 0.4]) cube([16.0, d_cut, 14.2]);

    // 7. J_AUDIO (3.5mm SJ-3523-SMT Stereo Jack @ x_case=116.6, full through-wall d=9.4mm bore for studio 3.5mm plugs!)
    translate([OX + 116.6, CASE_D + 1.0, PCB_TOP + 2.5]) rotate([90, 0, 0]) cylinder(d = 9.4, h = d_cut + 2.0);

    // 8. J_HDMI (HDMI Type-A @ x_case=131.8, +0.5mm M6 headroom, local 1.4mm fascia for flush boot)
    translate([OX + 131.8 - 7.9, y_back, PCB_TOP - 0.5]) cube([15.8, d_cut, 7.3]);
    translate([OX + 131.8 - 8.7, CASE_D - 1.2, PCB_TOP - 1.3]) cube([17.4, 2.0, 9.3]);
}

module front_panel_cutouts() {
    // Stylized 3.5" Floppy Thumb-Recess exposing J_SD (DM3AT-SF-PEJM5 @ x_case=124.0)
    // Local 1.0mm front wall -> ejected microSD protrudes +2.5mm cleanly into finger recess!
    translate([OX + 124.0 - 14.0, -0.5, PCB_TOP - 0.6]) cube([28.0, 2.1, 6.4]);
    translate([OX + 124.0 - 8.5, -0.5, PCB_TOP + 0.3])  cube([17.0, WALL + 2.5, 4.0]);

    // 5x 3.2mm Light-Pipe holes + inner 4.8mm counterbores for captive flanged retention collars
    for (lx = [28.0, 35.0, 42.0, 49.0, 70.0]) {
        translate([OX + lx, WALL + 1.5, PCB_TOP + 1.8])
            rotate([90, 0, 0]) cylinder(d = 3.2, h = WALL + 3.0);
        translate([OX + lx, WALL + 0.1, PCB_TOP + 1.8])
            rotate([90, 0, 0]) cylinder(d = 4.8, h = 0.9);
    }

    // Front Reset (x_case=17.0) & Mode (x_case=59.0) bores + inner retention counterbores for captive plungers
    // Counterbore spans y = 1.4..WALL (inside front wall, strictly clear of PCB at y = OY = 3.3!)
    for (bx = [17.0, 59.0]) {
        translate([OX + bx, WALL + 1.5, PCB_TOP + 1.15])
            rotate([90, 0, 0]) cylinder(d = 4.6, h = WALL + 3.0);
        translate([OX + bx, WALL + 0.1, PCB_TOP + 1.15])
            rotate([90, 0, 0]) cylinder(d = 6.8, h = 1.3);
    }

    // 0.6mm recessed Frog Design front badge pocket (below unbroken TRIM_Z=26.2!)
    translate([14.0, -0.1, 19.2]) cube([26.0, 0.7, 5.4]);
}

module bottom_tray() {
    difference() {
        union() {
            // Main lower tub
            difference() {
                rbox(CASE_W, CASE_D, SPLIT_Z, RAD);
                translate([WALL, WALL, FLOOR_T])
                    rbox(CASE_W - 2 * WALL, CASE_D - 2 * WALL, SPLIT_Z, max(0.8, RAD - 1.2));
            }
            // Interlocking alignment lip rising 1.2mm into top_shell inner rabbet
            difference() {
                translate([WALL - 1.1, WALL - 1.1, SPLIT_Z - 0.1])
                    rbox(CASE_W - 2 * (WALL - 1.1), CASE_D - 2 * (WALL - 1.1), 1.3, max(0.8, RAD - 0.8));
                translate([WALL, WALL, SPLIT_Z - 0.5])
                    rbox(CASE_W - 2 * WALL, CASE_D - 2 * WALL, 2.2, max(0.8, RAD - 1.2));
            }
            // 4x M3 PCB Standoffs aligned with H1..H4 (5.5mm corner insets)
            for (sx = [5.5, PCB_W - 5.5], sy = [5.5, PCB_D - 5.5]) {
                translate([OX + sx, OY + sy, FLOOR_T])
                    cylinder(d = 7.4, h = STAND_H);
            }
            // Local 0.65mm internal rear USB-C bezel backing boss (0.05mm clear of PCB rear edge @ y=131.30!)
            translate([OX + 8.0, CASE_D - WALL - 0.65, FLOOR_T])
                cube([26.2, 0.80, SPLIT_Z - FLOOR_T]);
        }
        // Through-bolted M3 screw clearance holes (3.4mm) + bottom socket-head counterbores (6.2mm x 2.4mm)
        for (sx = [5.5, PCB_W - 5.5], sy = [5.5, PCB_D - 5.5]) {
            translate([OX + sx, OY + sy, -0.5])
                cylinder(d = 3.4, h = FLOOR_T + STAND_H + 1.0);
            translate([OX + sx, OY + sy, -0.1])
                cylinder(d = 6.2, h = 2.5);
        }
        // Recessed silicone rubber foot pockets on bottom face (inboard of corner screw heads)
        for (fx = [19.0, CASE_W - 19.0], fy = [16.0, CASE_D - 16.0]) {
            translate([fx, fy, -0.1]) cylinder(d = 10.5, h = 0.9);
        }
        rear_io_cutouts();
        front_panel_cutouts();
    }
}

module top_shell() {
    difference() {
        union() {
            difference() {
                translate([0, 0, SPLIT_Z])
                    rbox(CASE_W, CASE_D, CASE_H - SPLIT_Z, RAD);
                translate([WALL, WALL, SPLIT_Z - 0.5])
                    rbox(CASE_W - 2 * WALL, CASE_D - 2 * WALL, CASE_H - SPLIT_Z - WALL + 0.5, max(0.8, RAD - 1.2));
            }
            // 4x descending corner M3 fastener bosses meeting PCB top (H1..H4) cleanly!
            for (sx = [5.5, PCB_W - 5.5], sy = [5.5, PCB_D - 5.5]) {
                translate([OX + sx, OY + sy, PCB_TOP + 0.3])
                    cylinder(d = 7.0, h = CASE_H - WALL - PCB_TOP);
            }
        }
        // M3 brass heat-set insert pockets (4.2mm dia x 6.5mm deep, standard M3x5.7mm inserts)
        for (sx = [5.5, PCB_W - 5.5], sy = [5.5, PCB_D - 5.5]) {
            translate([OX + sx, OY + sy, PCB_TOP - 0.2])
                cylinder(d = 4.2, h = 7.0);
        }
        // Matching interlocking hollow perimeter rabbet ring (0.2mm print clearance) at SPLIT_Z
        difference() {
            translate([WALL - 1.3, WALL - 1.3, SPLIT_Z - 0.1])
                rbox(CASE_W - 2 * (WALL - 1.3), CASE_D - 2 * (WALL - 1.3), 1.5, max(0.8, RAD - 0.7));
            translate([WALL + 0.1, WALL + 0.1, SPLIT_Z - 0.5])
                rbox(CASE_W - 2 * (WALL + 0.1), CASE_D - 2 * (WALL + 0.1), 2.3, max(0.8, RAD - 1.3));
        }
        // Unbroken 360-deg perimeter recess for snap-in charcoal accent band (above ALL ports!)
        difference() {
            translate([-0.5, -0.5, TRIM_Z - 0.1]) cube([CASE_W + 1.0, CASE_D + 1.0, TRIM_H + 0.2]);
            translate([1.3, 1.3, TRIM_Z - 0.5]) rbox(CASE_W - 2.6, CASE_D - 2.6, TRIM_H + 1.0, max(0.8, RAD - 1.2));
        }
        snow_white_grooves();
        top_convection_slots();
        rear_io_cutouts();
        front_panel_cutouts();
    }
}

module waist_trim() {
    // V4-H6 & V5-MECH-M1: 1-piece C-spring charcoal shadow-reveal accent band with 0.8mm rear split kerf
    // and concentric +0.15mm radial inner clearance (inset 1.15mm vs 1.30mm groove floor -> 0 mesh overlap!)
    difference() {
        translate([0.2, 0.2, TRIM_Z + 0.05])
            rbox(CASE_W - 0.4, CASE_D - 0.4, TRIM_H - 0.1, RAD - 0.10);
        translate([1.15, 1.15, TRIM_Z - 0.5])
            rbox(CASE_W - 2.3, CASE_D - 2.3, TRIM_H + 1.0, max(0.8, RAD - 1.05));
        translate([CASE_W / 2 - 0.4, CASE_D - 3.0, TRIM_Z - 0.5])
            cube([0.8, 4.0, TRIM_H + 1.0]);
    }
}

module lightpipes() {
    // M6, V4-H6 & V5-MECH-M2: 5x 45-deg right-angle acrylic optical lightpipes with flanged positive retention collars!
    // Horizontal barrel terminates at Y = OY + 2.3 (0.80mm forward of 0603 LEDs) with Z_min >= PCB_TOP + 0.70 over PCB!
    for (lx = [28.0, 35.0, 42.0, 49.0, 70.0]) {
        union() {
            // Horizontal barrel exiting front fascia cleanly (y = -0.1 .. OY + 2.3, D-flatted >= PCB_TOP + 0.70 over PCB!)
            difference() {
                translate([OX + lx, OY + 2.3, PCB_TOP + 1.8])
                    rotate([90, 0, 0]) cylinder(d = 2.8, h = OY + 2.4);
                translate([OX + lx - 2.0, OY - 0.15, PCB_TOP - 0.5])
                    cube([4.0, 3.0, 1.20]);
            }
            // Captive positive retention collar riding inside front-wall 4.8mm counterbore (y = 2.00..2.85, clear of PCB @ 3.30!)
            translate([OX + lx, 2.85, PCB_TOP + 1.8])
                rotate([90, 0, 0]) cylinder(d = 4.4, h = 0.85);
            // Vertical collector prism directly above 0603 LED package (z = PCB_TOP + 0.7 .. PCB_TOP + 3.2) w/ 45-deg reflector top!
            difference() {
                translate([OX + lx, OY + 3.5, PCB_TOP + 0.7])
                    cylinder(d = 2.8, h = 2.5);
                translate([OX + lx - 2.0, OY + 3.5, PCB_TOP + 3.2])
                    rotate([45, 0, 0]) cube([4.0, 4.0, 4.0]);
            }
        }
    }
}

module button_plungers() {
    // CRIT-6 FIXED: 2x captive printable Snow White plungers for front Reset & Mode EVQ-P7A01P side-actuated switches:
    //   - Front cap (d=4.1mm) spans y = -0.4..2.60mm (protrudes 0.4mm proud; stays strictly forward of PCB @ y=OY=3.3)
    //   - Retention flange (d=6.2mm, h=0.85mm) rides strictly inside front-wall counterbore (y = 1.65..2.50mm -> 0.25mm travel!)
    //   - Stepped D-cut actuator nose spans y = 2.50..OY-0.15 (3.15mm): 0.15mm clear of unpressed EVQ-P7A01P actuator
    //     AND strictly above Z = PCB_TOP + 0.15 (8.75mm) -> ZERO PCB collision & ZERO switch pre-load!
    for (bx = [17.0, 59.0]) {
        union() {
            // Front cap + barrel strictly forward of PCB edge (y = -0.4 .. WALL)
            translate([OX + bx, WALL, PCB_TOP + 1.15]) rotate([90, 0, 0])
                cylinder(d = 4.1, h = WALL + 0.4);
            // Captive retention flange riding cleanly inside 6.8mm counterbore (y = 1.65 .. 2.50)
            translate([OX + bx, 2.50, PCB_TOP + 1.15]) rotate([90, 0, 0])
                cylinder(d = 6.2, h = 0.85);
            // Stepped actuator pusher nose clearing PCB_TOP + 0.15mm and stopping 0.15mm clear of EVQ-P7A01P face!
            translate([OX + bx - 1.3, 2.50, PCB_TOP + 0.15])
                cube([2.6, (OY - 0.15) - 2.50, 1.80]);
        }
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
} else if (PART == "buttons") {
    color(COL_PLATINUM) button_plungers();
} else {
    color(COL_PLATINUM) bottom_tray();
    color(COL_PLATINUM) top_shell();
    color(COL_TRIM)     waist_trim();
    color(COL_PIPE)     lightpipes();
    color(COL_PLATINUM) button_plungers();
    // Stylized front badge accent in assembly render
    color(COL_ACCENT) translate([14.3, -0.15, 19.5]) cube([25.4, 0.6, 4.8]);
}
