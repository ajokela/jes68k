# 03 — Industrial Design: Frog Design "Snow White" & 3D-Printed Retro Enclosures

For the physical enclosure of `jes68k`, **Hartmut Esslinger / Frog Design's 1984–1990 "Snow White" design language** (and its dark 1988 sibling, the **NeXTcube**) is both historically iconic and uniquely well-suited to modern 3D printing.

---

## 1. Verified Historical Reference Links

- **Design Language Overview:** [Snow White design language — Wikipedia](https://en.wikipedia.org/wiki/Snow_White_design_language)
- **Museum & Prototype Galleries:**
  - [Hartmut Esslinger Collection — SFMOMA](https://www.sfmoma.org/artist/Hartmut_Esslinger/) *(Apple IIc, Macintosh keyboards/mice, and Snow White prototypes)*
  - [Hartmut Esslinger's Early Apple Computer & Tablet Designs — Designboom](https://www.designboom.com/technology/hartmut-esslingers-early-apple-computer-and-tablet-designs/)
- **Key Production Reference Enclosures:**
  - [Apple IIc (1984)](https://en.wikipedia.org/wiki/Apple_IIc) — debut of Snow White ("Fog" off-white, slanted vent grooves, tight crisp radii)
  - [Macintosh SE (1987)](https://en.wikipedia.org/wiki/Macintosh_SE) — first compact Mac in Snow White "Platinum" warm grey
  - [Macintosh IIci (1989)](https://en.wikipedia.org/wiki/Macintosh_IIci) — peak modular Snow White horizontal desktop chassis
  - [NeXTcube (1988)](https://en.wikipedia.org/wiki/NeXTcube) — Frog Design's matte-black geometric counterpoint for Steve Jobs

---

## 2. Signature Snow White Geometric Rules (Parametric OpenSCAD Playbook)

These proportions translate cleanly into parametric OpenSCAD / STEP CAD and print effortlessly:

1. **Parallel Striations (Grooves):** `2.0 mm` wide × `2.0 mm` deep linear channels spaced on **`10.0 mm` centers**. On real enclosures, the outer ribs are decorative/tactile while select grooves pierce through as passive ventilation slots.
2. **Waist Shadow Reveal:** A continuous `1.5 mm` recessed seam splitting the upper shell and lower tray visually conceals the 2-piece parting line (classic Mac IIci / Apple IIc detail).
3. **Crisp Architectural Planes & Radii:** Flat slabs with tight `2.0–3.0 mm` corner fillets—zero large organic domes that cause stair-stepping on FDM printers.
4. **Support-Free Face-Down Clamshell:** Designing the top shell and front bezel to print **face-down on a textured PEI sheet** produces an authentic 1987 micro-stippled ABS finish with virtually no supports.
5. **Hardware Details:**
   - `0.6 mm` recessed front badge pocket for an AMS multi-color emblem or anodized metal nameplate.
   - `3 mm` clear acrylic optical light-pipes flush with the front striations (`PWR`, `68K`, `Z80/FM`, `SCSI`).
   - M3 brass heat-set inserts + recessed silicone rubber feet on the bottom tray.

---

## 3. Recommended 3D-Printing Materials & Finishes

### Home FDM (Bambu / Prusa)
- **1987 Mac Platinum:** *Matte* PLA or ASA in warm light grey (`Bambu PLA Matte Ash Grey`, `Polymaker PolyTerra Matte Fossil Grey`).
- **1984 Apple IIc "Fog":** `eSUN Matte Bone White` / warm off-white matte PLA/ASA.
- **NeXTcube / Sega Genesis Accent:** Matte charcoal/black ASA or `PETG-CF` (subtle matte micro-sparkle resembles bead-blasted magnesium).
- **Key rule:** Always choose **matte** filament—glossy PLA/PETG breaks the injection-molded 1980s illusion immediately.

### Pro 3D Print (PCBWay / JLCPCB Alongside the PCB Order)
- **SLA Resin (`UTR-8100` / `9000R` + matte Platinum spray/clearcoat):** Zero visible layer lines, razor-sharp `2 mm` Snow White grooves, feels indistinguishable from injection-molded ABS.
- **MJF PA12 Nylon (bead-blasted & dyed black):** Indestructible matte pebble finish—instant mini NeXTcube / Mega Drive aesthetic.

---

## 4. Two Candidate Form Factors for `jes68k`

### Form Factor A: Mini Macintosh IIci Desktop ("Pizza Box") + `JES-DG64` Cart Dock
- Compact horizontal Snow White Platinum enclosure (`~160 × 120 × 38 mm`) with `2 mm` grooves across the front and sides.
- A stylized miniature 3.5" floppy slot recess on the front conceals the **microSD slot** and flush `68K` / `Z80` / `FM` / `SCSI` light-pipes.
- Rear panel: USB-C power, `J_ACC` USB-C Host, HDMI, 3.5 mm stereo line-out, tactile power/reset switches.
- Paired beside a matching Snow White + matte-black **64-pin Genesis Cart Dock (`JES-DG64`)**.

### Form Factor B: Mini Compact Mac ("SE/30 Cube")
- Upright desktop miniature classic Mac housing an integrated **4"–5" 4:3 IPS LCD** directly inside the sculpted Platinum CRT bezel.
- Snow White striations down the sides and rear vent grid, subtle matte-black/crimson Sega accent trim, plus HDMI-out and `J_ACC` USB-C dock port on the back for TV gaming and physical Genesis cartridges.
