// ============================================================================
// JES-DG64 — Sega Genesis 64-Pin USB-C Cartridge Reader Dock Enclosure
// Matches JES-16 Mini Macintosh IIci "Snow White" + Matte Charcoal/Crimson Trim
// Outer dimensions: 128.0 x 78.0 x 28.0 mm (houses 118.0 x 68.0 mm PCB)
//
// Parts: PART = "assembly" | "bottom" | "top" | "trim" | "lightpipes"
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
CLEAR   = 2.4;

CASE_W  = PCB_W + 2 * (WALL + CLEAR);  // 128.0 mm
CASE_D  = PCB_D + 2 * (WALL + CLEAR);  // 78.0 mm
CASE_H  = 31.0;                        // Full seating depth for 15.24mm EDAC 345-064-520-201 slot + cart skirt!
RAD     = 2.5;

OX      = WALL + CLEAR;  // 5.0 mm
OY      = WALL + CLEAR;  // 5.0 mm
FLOOR_T = 2.4;
STAND_H = 4.2;
PCB_Z   = FLOOR_T + STAND_H;           // 6.6 mm
PCB_TOP = PCB_Z + PCB_T;               // 8.2 mm
SPLIT_Z = 13.5;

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
    // Recessed exterior rear USB-C plug-bay so bulky USB-C cable overmolds seat 100% into J_USB!
    translate([OX + 59.0 - 7.5, CASE_D - 2.6, PCB_TOP - 2.0]) cube([15.0, 3.2, 9.2]);
    // Rear-Center USB-C Receptacle (J_USB @ x_case=59.0, y_case=68.0)
    translate([OX + 59.0 - 5.6, CASE_D - WALL - 2.0, PCB_TOP - 0.5])
        cube([11.2, WALL + 5.0, 5.6]);

    // Rear-Left BOOTSEL pinhole (x_case=19.0) & Rear-Right ACTION side-push button (Panasonic EVQ-P7A01P height=1.35mm)
    translate([OX + 19.0, CASE_D + 1.0, PCB_TOP + 1.0])
        rotate([90, 0, 0]) cylinder(d = 3.2, h = WALL + 4.0);
    translate([OX + 99.0, CASE_D + 1.0, PCB_TOP + 1.0])
        rotate([90, 0, 0]) cylinder(d = 4.6, h = WALL + 4.0);

    // Top Sega Genesis Cartridge Well (J_CART @ x_case=59.0, y_case=12.0 -> EDAC 345-064-520-201 top = 23.44mm)
    // Deep 111 x 19 mm cartridge shell chute descends to z = 14.5 mm so Genesis cart skirts seat completely!
    translate([OX + 59.0 - 55.5, OY + 12.0 - 9.5, 14.5])
        cube([111.0, 19.0, CASE_H - 12.0]);
    translate([OX + 59.0 - 46.0, OY + 12.0 - 5.5, SPLIT_Z - 1.0])
        cube([92.0, 11.0, CASE_H]);

    // 3x Top Status Light-Pipe bores (D1=92.5, D2=99.0, D3=105.5 @ y_case=53.0)
    for (lx = [92.5, 99.0, 105.5]) {
        translate([OX + lx, OY + 53.0, SPLIT_Z]) cylinder(d = 3.2, h = CASE_H);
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
            // 4x M3 Standoffs matching H1..H4 (4.8mm inset)
            for (sx = [4.8, PCB_W - 4.8], sy = [4.8, PCB_D - 4.8]) {
                translate([OX + sx, OY + sy, FLOOR_T]) cylinder(d = 7.0, h = STAND_H);
            }
        }
        for (sx = [4.8, PCB_W - 4.8], sy = [4.8, PCB_D - 4.8]) {
            translate([OX + sx, OY + sy, -0.5]) cylinder(d = 3.4, h = FLOOR_T + STAND_H + 1.0);
        }
        difference() {
            translate([-0.5, -0.5, SPLIT_Z - 1.5]) cube([CASE_W + 1.0, CASE_D + 1.0, 2.0]);
            translate([1.4, 1.4, SPLIT_Z - 2.0]) rbox(CASE_W - 2.8, CASE_D - 2.8, 3.0, 1.5);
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
            // Molded internal Sega Genesis cartridge guide chute descending from top roof to z = 14.5 mm
            translate([OX + 59.0 - 58.0, OY + 12.0 - 11.8, 14.5])
                cube([116.0, 23.6, CASE_H - 14.5]);
        }
        // Matching 2x2mm Snow White side & front striations
        translate([-0.5, -0.5, 20.0]) cube([2.0, CASE_D + 1.0, 2.0]);
        translate([CASE_W - 1.5, -0.5, 20.0]) cube([2.0, CASE_D + 1.0, 2.0]);
        translate([-0.5, -0.5, 20.0]) cube([CASE_W + 1.0, 2.0, 2.0]);
        dock_cutouts();
    }
}

module waist_trim() {
    difference() {
        translate([0.3, 0.3, SPLIT_Z - 1.45]) rbox(CASE_W - 0.6, CASE_D - 0.6, 1.4, RAD - 0.2);
        translate([WALL - 0.2, WALL - 0.2, SPLIT_Z - 2.0])
            rbox(CASE_W - 2 * WALL + 0.4, CASE_D - 2 * WALL + 0.4, 3.0, 1.2);
        dock_cutouts();
    }
}

module lightpipes() {
    for (lx = [92.5, 99.0, 105.5]) {
        translate([OX + lx, OY + 53.0, PCB_TOP + 1.0])
            cylinder(d = 2.8, h = CASE_H - PCB_TOP - 0.8);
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
} else {
    color(COL_PLATINUM) bottom_tray();
    color(COL_PLATINUM) top_shell();
    color(COL_TRIM)     waist_trim();
    color(COL_PIPE)     lightpipes();
}
