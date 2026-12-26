// ============================================================================
// XTIDE-SD Two-Piece 3D Printable Enclosure V2 (4.5 mm Rounded Corners & 26x4 SD)
// ============================================================================
// External Dimensions: 87.0 x 87.0 x 35.0 mm (2.0 mm walls, 4.5 mm corner radius)
// Internal Cavity:     83.0 x 83.0 x 33.0 mm (0.5 mm clearance around 82x82 PCB)
//
// Set PART = "bottom", "top", or "both" to render and export STLs in OpenSCAD.
PART = "both"; // ["bottom", "top", "both"]

$fn = 48;

w_pcb = 82.0;
d_pcb = 82.0;
clear = 0.5;
wall = 2.0;
floor_t = 2.0;
lid_t = 2.0;
h_in = 33.0;
corner_r = 4.5; // 4.5 mm outer corner radius (2.5 mm inner cavity radius)

w_in = w_pcb + 2 * clear;
d_in = d_pcb + 2 * clear;
w_out = w_in + 2 * wall;
d_out = d_in + 2 * wall;
h_box = floor_t + h_in;

off_x = wall + clear;
off_y = wall + clear;

corner_holes = [
    [6.0, 5.0],
    [76.0, 5.0],
    [6.0, 77.0],
    [76.0, 77.0]
];

module rounded_box(w, d, h, r) {
    hull() {
        for (x = [r, w - r])
            for (y = [r, d - r])
                translate([x, y, 0]) cylinder(r = r, h = h);
    }
}

module bottom_case() {
    difference() {
        rounded_box(w_out, d_out, h_box, corner_r);

        translate([wall, wall, floor_t])
            rounded_box(w_in, d_in, h_in + 1.0, corner_r - wall);

        // Left Wall Cutout 1: NodeMCU Micro-USB (12.0 x 8.0 mm at PCB Y = 24.5)
        translate([-1, off_y + 24.5 - 6.0, floor_t + 6.5])
            cube([wall + 2, 12.0, 8.0]);

        // Left Wall Cutout 2: MAX3232 DB9 Connector (32.0 x 14.0 mm at PCB Y = 57.5)
        translate([-1, off_y + 57.5 - 16.0, floor_t + 6.5])
            cube([wall + 2, 32.0, 14.0]);

        // Right Wall Cutout: MicroSD Card Slot (26.0 x 4.0 mm at PCB Y = 56.5)
        translate([w_out - wall - 1, off_y + 56.5 - 13.0, floor_t + 7.0])
            cube([wall + 2, 26.0, 4.0]);
    }

    for (p = corner_holes) {
        translate([off_x + p[0], off_y + p[1], floor_t])
            difference() {
                cylinder(d = 7.2, h = h_in - lid_t);
                cylinder(d = 3.1, h = h_in);
            }
    }

    mod_holes = [
        [3.0, 12.0], [55.0, 12.0], [3.0, 37.0], [55.0, 37.0],
        [3.0, 43.5], [3.0, 71.5], [26.0, 43.5], [26.0, 71.5],
        [38.5, 43.75], [38.5, 69.25]
    ];
    for (m = mod_holes) {
        translate([off_x + m[0], off_y + m[1], floor_t])
            difference() {
                cylinder(d = 5.2, h = 5.0);
                cylinder(d = 2.9, h = 6.0);
            }
    }
}

module top_bezel_cover() {
    oled_x = off_x + 24.0;
    oled_y = off_y + 41.0;
    enc_x  = off_x + 61.0;
    enc_y  = off_y + 41.0;

    difference() {
        union() {
            rounded_box(w_out, d_out, lid_t, corner_r);

            translate([oled_x - 14.0, oled_y - 8.7, lid_t])
                cube([28.0, 17.4, 1.0]);

            translate([enc_x, enc_y, lid_t])
                cylinder(d = 15.0, h = 1.2);

            translate([wall + 0.3, wall + 10.0, -1.8]) cube([1.2, d_in - 20.0, 1.8]);
            translate([w_out - wall - 1.5, wall + 10.0, -1.8]) cube([1.2, d_in - 20.0, 1.8]);
            translate([wall + 11.0, wall + 0.3, -1.8]) cube([w_in - 22.0, 1.2, 1.8]);
            translate([wall + 11.0, d_out - wall - 1.5, -1.8]) cube([w_in - 22.0, 1.2, 1.8]);
        }

        translate([oled_x - 12.25, oled_y - 6.9, -1])
            cube([24.5, 13.8, lid_t + 3]);

        for (dx = [-11.25, 11.25])
            for (dy = [-11.25, 11.25])
                translate([oled_x + dx, oled_y + dy, -1])
                    cylinder(d = 2.2, h = lid_t + 3);

        translate([enc_x, enc_y, -1])
            cylinder(d = 7.2, h = lid_t + 3);
        translate([enc_x, off_y + 33.5, -1])
            cylinder(d = 2.2, h = lid_t + 3);

        for (p = corner_holes)
            translate([off_x + p[0], off_y + p[1], -1])
                cylinder(d = 3.3, h = lid_t + 3);
    }
}

if (PART == "bottom") {
    bottom_case();
} else if (PART == "top") {
    top_bezel_cover();
} else {
    bottom_case();
    translate([w_out + 10, 0, 0])
        top_bezel_cover();
}
