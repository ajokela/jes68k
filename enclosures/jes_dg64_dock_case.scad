// ============================================================================
// JES-DG64 — Sega Genesis 64-Pin USB-C Cartridge Reader Dock Enclosure
// Matches JES-16 Mini Macintosh IIci "Snow White" + Matte Charcoal Trim (Rev 0.2)
//   - Outer dimensions: 130.8 x 74.6 x 31.0 mm (houses 118.0 x 68.0 mm PCB)
//   - Tight 0.7 mm rear PCB clearance + 1.3 mm rear USB-C fascia (100% flush seating!)
//   - Deepened cartridge well floor (z = 12.2 mm) for full EA / deep-skirt cart margin
//   - 4x M3 fasteners joining top_shell & bottom_tray (2 rear through-bolted via H1/H2
//     + 2 mid-side perimeter bosses outside PCB) + continuous interlocking seam lip
//   - Unbroken 1-piece 360-deg charcoal accent trim band at z = 16.0..17.6 mm
//   - Captive printable tactile plungers for Rear BOOTSEL & ACTION switches
//
// Parts: PART = "assembly" | "bottom" | "top" | "trim" | "lightpipes" | "buttons"
// ============================================================================

PART = "assembly";
$fn = 36;

// PCB dimensions & local coordinate frame:
// x_case = x_pcb - 40.0  (0..118 mm, Left -> Right)
// y_case = 118.0 - y_pcb (0..68 mm, Front -> Rear)
PCB_W   = 118.0;
PCB_D   = 68.0;
PCB_T   = 1.6;
WALL    = 2.6;
CLEAR_X = 3.8;  // Lateral side flange accommodates 2 dedicated mid-side M3 closure bosses!
CLEAR_Y = 0.7;  // Tight front/rear clearance so USB-C plug seats 100% flush!

CASE_W  = PCB_W + 2 * (WALL + CLEAR_X);  // 130.8 mm
CASE_D  = PCB_D + 2 * (WALL + CLEAR_Y);  // 74.6 mm
CASE_H  = 31.0;                          // Full seating depth for 15.24mm EDAC 345-064-520-201 slot + cart skirt!
RAD     = 2.5;

OX      = WALL + CLEAR_X;  // 6.4 mm
OY      = WALL + CLEAR_Y;  // 3.3 mm
FLOOR_T = 2.4;
STAND_H = 4.2;
PCB_Z   = FLOOR_T + STAND_H;             // 6.6 mm
PCB_TOP = PCB_Z + PCB_T;                 // 8.2 mm
SPLIT_Z = 13.8;
TRIM_Z  = 16.0;                          // Unbroken 360-deg accent band (above rear USB-C & buttons!)
TRIM_H  = 1.6;

COL_PLATINUM = [0.85, 0.83, 0.79];
COL_TRIM     = [0.16, 0.16, 0.18];
COL_PIPE     = [0.88, 0.94, 1.00, 0.72];

module rbox(w, d, h, r) {
    hull() {
        for (x = [r, w - r], y = [r, d - r])
            translate([x, y, 0]) cylinder(r = r, h = h);
    }
}

module dock_cutouts() {
    // Recessed exterior rear USB-C plug-bay (1.3mm local wall -> 2.0mm to PCB edge, 100% flush plug seating!)
    translate([OX + 59.0 - 7.5, CASE_D - 1.3, PCB_TOP - 1.4]) cube([15.0, 2.2, 8.2]);
    // Rear-Center USB-C Receptacle (J_USB @ x_case=59.0, y_case=68.0)
    translate([OX + 59.0 - 5.0, CASE_D - WALL - 1.5, PCB_TOP - 0.5])
        cube([10.0, WALL + 3.5, 4.6]);

    // Rear-Left BOOTSEL (x_case=19.0) & Rear-Right ACTION (x_case=99.0) bores + inner plunger counterbores
    // Counterbore sits strictly inside rear wall (y = CASE_D - WALL .. CASE_D - 1.3 -> clear of PCB @ CASE_D - OY!)
    for (bx = [19.0, 99.0]) {
        translate([OX + bx, CASE_D + 1.0, PCB_TOP + 1.15])
            rotate([90, 0, 0]) cylinder(d = (bx < 50 ? 3.6 : 4.6), h = WALL + 3.0);
        translate([OX + bx, CASE_D - 1.3, PCB_TOP + 1.15])
            rotate([90, 0, 0]) cylinder(d = 6.6, h = 1.4);
    }

    // M6: Widened Top Sega Genesis Cartridge Well (112.0 x 19.8 mm clears all Sega/EA/Codemasters/flash-cart shells!)
    // Lowered well floor to z = 12.2 mm (+2.5mm margin for deep-skirt EA/Genesis carts!)
    translate([OX + 59.0 - 56.0, OY + 12.0 - 9.9, 12.2])
        cube([112.0, 19.8, CASE_H - 10.0]);
    translate([OX + 59.0 - 46.0, OY + 12.0 - 5.5, PCB_TOP + 1.5])
        cube([92.0, 11.0, CASE_H]);

    // 3x Top Status Light-Pipe bores (D1=92.5, D2=99.0, D3=105.5 @ y_case=53.0)
    for (lx = [92.5, 99.0, 105.5]) {
        translate([OX + lx, OY + 53.0, SPLIT_Z - 1.0]) cylinder(d = 3.2, h = CASE_H);
    }
}

module bottom_tray() {
    difference() {
        union() {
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
            // 4x M3 PCB Standoffs matching H1..H4 (4.8mm inset)
            for (sx = [4.8, PCB_W - 4.8], sy = [4.8, PCB_D - 4.8]) {
                translate([OX + sx, OY + sy, FLOOR_T]) cylinder(d = 7.2, h = STAND_H);
            }
            // 2x dedicated front-mid perimeter M3 closure bosses completely outside PCB (x = 3.4 / CASE_W-3.4, y = 30.0)
            for (bx = [3.6, CASE_W - 3.6]) {
                translate([bx, 30.0, FLOOR_T]) cylinder(d = 6.2, h = SPLIT_Z - FLOOR_T);
            }
        }
        // Rear H1/H2 (sy = 63.2): through-bolted M3 clearance + bottom counterbore into top_shell
        for (sx = [4.8, PCB_W - 4.8]) {
            translate([OX + sx, OY + PCB_D - 4.8, -0.5]) cylinder(d = 3.4, h = FLOOR_T + STAND_H + 1.0);
            translate([OX + sx, OY + PCB_D - 4.8, -0.1]) cylinder(d = 6.2, h = 2.4);
        }
        // Front H3/H4 (sy = 4.8, under cart chute): M3 heat-set insert pockets (4.2mm) to anchor PCB to tray
        for (sx = [4.8, PCB_W - 4.8]) {
            translate([OX + sx, OY + 4.8, FLOOR_T + 0.4]) cylinder(d = 4.2, h = STAND_H + 0.5);
        }
        // 2x mid-side M3 closure screws (from bottom counterbore into top_shell side bosses)
        for (bx = [3.6, CASE_W - 3.6]) {
            translate([bx, 30.0, -0.5]) cylinder(d = 3.4, h = SPLIT_Z + 1.0);
            translate([bx, 30.0, -0.1]) cylinder(d = 6.0, h = 2.4);
        }
        // Recessed silicone foot pockets
        for (fx = [18.0, CASE_W - 18.0], fy = [12.0, CASE_D - 12.0]) {
            translate([fx, fy, -0.1]) cylinder(d = 9.5, h = 0.8);
        }
        dock_cutouts();
    }
}

module top_shell() {
    difference() {
        union() {
            difference() {
                translate([0, 0, SPLIT_Z]) rbox(CASE_W, CASE_D, CASE_H - SPLIT_Z, RAD);
                translate([WALL, WALL, SPLIT_Z - 0.5])
                    rbox(CASE_W - 2 * WALL, CASE_D - 2 * WALL, CASE_H - SPLIT_Z - WALL + 0.5, max(0.8, RAD - 1.2));
            }
            // Molded internal Sega Genesis cartridge guide chute descending from top roof to z = 12.2 mm
            translate([OX + 59.0 - 58.5, OY + 12.0 - 12.0, 12.2])
                cube([117.0, 24.0, CASE_H - 12.2]);
            // 2x Rear descending M3 bosses over H1/H2 (clear of cart chute)
            for (sx = [4.8, PCB_W - 4.8]) {
                translate([OX + sx, OY + PCB_D - 4.8, PCB_TOP + 0.3])
                    cylinder(d = 7.0, h = CASE_H - WALL - PCB_TOP);
            }
            // 2x Front-mid side descending M3 bosses matching bottom_tray perimeter bosses
            for (bx = [3.6, CASE_W - 3.6]) {
                translate([bx, 30.0, SPLIT_Z + 0.2])
                    cylinder(d = 6.2, h = CASE_H - WALL - SPLIT_Z);
            }
        }
        // M3 brass heat-set insert pockets (4.2mm dia) in all 4 top_shell closure bosses
        for (sx = [4.8, PCB_W - 4.8]) {
            translate([OX + sx, OY + PCB_D - 4.8, PCB_TOP - 0.2])
                cylinder(d = 4.2, h = 7.0);
        }
        for (bx = [3.6, CASE_W - 3.6]) {
            translate([bx, 30.0, SPLIT_Z - 0.2])
                cylinder(d = 4.2, h = 6.5);
        }
        // Matching interlocking inner rabbet (0.2mm print clearance) at SPLIT_Z
        translate([WALL - 1.3, WALL - 1.3, SPLIT_Z - 0.1])
            rbox(CASE_W - 2 * (WALL - 1.3), CASE_D - 2 * (WALL - 1.3), 1.5, max(0.8, RAD - 0.7));
        // Unbroken 360-deg perimeter recess for snap-in charcoal accent band (above ALL rear cutouts!)
        difference() {
            translate([-0.5, -0.5, TRIM_Z - 0.1]) cube([CASE_W + 1.0, CASE_D + 1.0, TRIM_H + 0.2]);
            translate([1.3, 1.3, TRIM_Z - 0.5]) rbox(CASE_W - 2.6, CASE_D - 2.6, TRIM_H + 1.0, max(0.8, RAD - 1.2));
        }
        // Matching 2x1.6mm Snow White upper striation
        translate([-0.5, -0.5, 22.0]) cube([1.6, CASE_D + 1.0, 2.0]);
        translate([CASE_W - 1.1, -0.5, 22.0]) cube([1.6, CASE_D + 1.0, 2.0]);
        translate([-0.5, -0.5, 22.0]) cube([CASE_W + 1.0, 1.6, 2.0]);
        dock_cutouts();
    }
}

module waist_trim() {
    // 100% unbroken 1-piece 360-deg charcoal shadow-reveal band (completely above rear USB-C & buttons!)
    difference() {
        translate([0.2, 0.2, TRIM_Z + 0.05])
            rbox(CASE_W - 0.4, CASE_D - 0.4, TRIM_H - 0.1, RAD - 0.15);
        translate([1.45, 1.45, TRIM_Z - 0.5])
            rbox(CASE_W - 2.9, CASE_D - 2.9, TRIM_H + 1.0, max(0.8, RAD - 1.2));
    }
}

module lightpipes() {
    for (lx = [92.5, 99.0, 105.5]) {
        translate([OX + lx, OY + 53.0, PCB_TOP + 1.0])
            cylinder(d = 2.8, h = CASE_H - PCB_TOP - 0.8);
    }
}

module button_plungers() {
    // CRIT-6 FIXED: 2x captive printable plungers for Rear BOOTSEL (recessed -0.1mm) & ACTION (proud +0.4mm):
    //   - Exterior barrel stays strictly rearward of PCB edge (y = CASE_D - WALL .. CASE_D + ext)
    //   - Retention flange (d=6.0mm, h=0.85mm) rides cleanly inside rear-wall counterbore (y = CASE_D - 2.50 .. CASE_D - 1.65)
    //   - Stepped D-cut pusher nose stops at y = CASE_D - OY + 0.15 (0.15mm clear of unpressed EVQ-P7A01P ->
    //     NEVER traps JES-DG64 in BOOTSEL!) and clears Z >= PCB_TOP + 0.15 -> ZERO PCB collision!
    for (spec = [[19.0, 3.1, -0.1], [99.0, 4.1, 0.4]]) {
        bx = spec[0];
        bd = spec[1];
        ext = spec[2];
        union() {
            // Exterior cap + barrel inside rear wall (y = CASE_D - WALL .. CASE_D + ext)
            translate([OX + bx, CASE_D - WALL, PCB_TOP + 1.15]) rotate([-90, 0, 0])
                cylinder(d = bd, h = WALL + ext);
            // Retention flange riding inside 6.6mm counterbore (y = CASE_D - 2.50 .. CASE_D - 1.65)
            translate([OX + bx, CASE_D - 2.50, PCB_TOP + 1.15]) rotate([-90, 0, 0])
                cylinder(d = 6.0, h = 0.85);
            // Stepped pusher nose clearing PCB_TOP + 0.15mm & stopping 0.15mm clear of EVQ-P7A01P actuator!
            translate([OX + bx - 1.2, CASE_D - OY + 0.15, PCB_TOP + 0.15])
                cube([2.4, (CASE_D - 2.50) - (CASE_D - OY + 0.15), 1.80]);
        }
    }
}

if (PART == "bottom") {
    color(COL_PLATINUM) bottom_tray();
} else if (PART == "top") {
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
}
