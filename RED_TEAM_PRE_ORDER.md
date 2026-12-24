# Pre-order red-team of both boards

23 December 2026, checked at commit `adb336c`. Stock figures are from that day.

> **Update, 24 December 2026: the dock is fixed in the project; the motherboard is unchanged.** Done: 1.1 and every dock item of sections 2
> and 3.1. The dock was routed again, its Gerbers, BOM, placement file, PDFs and renders were made again, and the sheets, handbooks and
> pictures on jes.quest were replaced. `make test-hw`: 99 PASSED. Pin check: no fault on the dock; one fault (L_RP dot) and 7 order codes
> are left on the motherboard. **A dock fit-check sheet that was downloaded or printed earlier is wrong: throw it away.**

"Motherboard" is JES-68K / JES-16, "dock" is JES-DG64. "Tested on a copy" means: changed on a copy of the project, and
KiCad's rule check stayed at 0 errors and 0 open connections. The copies are not in the repository. Nothing was measured
on hardware. Line numbers are those of commit `adb336c`, before any change.

## Verdict

- **Dock: the blocking fault is fixed.** The cartridge slot was a mirror image of a real one. Before you order: the cartridge test in 1.1,
  the slot connector, the export question (1.4) and the order texts (section 4).
- **Motherboard: no wrong connection found, but do not order it with today's files.** One chip is no longer made, one
  regulator is out of stock at every regular distributor, and its best-stocked look-alike would destroy the board. Some
  print and copper should change as well, so today's Gerber ZIP is out of date too.
- **Motherboard: the polarity dot of L_RP is printed at the wrong end.** The board would probably still run.
- `make test-hw` said "99 PASSED" for all of this. It even demanded the mirrored slot. See section 5.
- **Checked on 23 December and right in themselves, but do not upload the motherboard's:** the Gerber, drill and paste files match today's boards, no parts overlap, and all names,
  quantities, values and footprints in both BOMs (403 parts) and all 391 placement rows match the boards.

## Order of work

1. **Ask PCBWay the export question** (1.4), then **buy the scarce parts:** U2 and U_AMP (section 2) and, for the dock, the slot
   connector (1.1). If you buy U2 before the answer, because so few are left, you carry the risk that PCBWay will not fit it.
2. **Change the scripts of the motherboard:** sections 1.2, 1.3, 2 and 3.1. The dock's are done.
3. **Route the dock** (1.1, step 3): done. Do not route the motherboard again: nothing here needs it, and `make pcb` uses its existing
   `.ses` file.
4. **Run `make pcb` once.** It takes about 10 minutes, rebuilds **both** boards and writes both BOMs and placement files, so
   never edit those by hand. Then `make test-hw` must say `99 PASSED, 0 FAILED`, and
   `python3 hardware/pin_audit/check_pins.py` must say `PASS` and list no order code to replace.
5. **Edit the motherboard by hand** (3.2). This comes last, because the next `make pcb` removes it. The pin check must still say
   `PASS`; `make test-hw` then shows three failures that are expected. Keep a copy of the finished `hardware/jes16_rev01.kicad_pcb`.
6. **Run `make fab`.** It overwrites today's ZIPs under the same names. Upload the ZIP, the `_bom.csv` and the `_cpl.csv` from
   `hardware/fab/pcbway/` and from `hardware/cart_dock_genesis/fab/pcbway/`. In PCBWay's viewer the print at the dock's slot must
   read `B1 LEFT -> B32 RIGHT`; `B32 LEFT` means it is the old ZIP. `make fab` runs no check of its own.

If a check fails in step 4 or 5, do not order: find the cause and repeat the step.

**If only an order code changes later**, for example because a part is sold out, do not run `make pcb` again, because that would remove
step 5. Change the code in the build script, add it to the list `VERIFIED_MPN_FOOTPRINT` in `verify_all_ics.py` (line 72) and, this once, type
it into the MPN column of the BOM file (not into Value). Then run both checks. The ZIPs contain no BOM and stay valid.

I went through steps 2 to 6 on a copy, with every change from sections 1, 2 and 3.1 and the first three of 3.2, and with the dock
routed by Freerouting 2.6.0. All checks gave the results named above. Step 5 was done there by small scripts, so the work with the
mouse in KiCad is untested.

## 1. Must be settled before ordering

### 1.1 Dock: cartridge slot mirrored

**Fixed on 24 December 2026.** The text below describes the state before.

With the cartridge label towards you, a real slot has B1 at the left and B32 at the right. The dock had B32 left
and B1 right. Only 4 of 64 contacts meet the right net with the label to the front, none with the label to the rear.

- Label to the front fails safely: the dock never sees a cartridge and never switches its 5 V on.
- Label to the rear is worse: 5 V reaches the cartridge's /MRES and /TIME contacts, and /AS is shorted to ground.
  The 5 V part remains after the fix: never insert a cartridge backwards.

Commit `e16d38b` introduced it as "CRIT-5"; the two commits before had it right. Evidence: Sega's Genesis II
service manual (page 14, figure 6-3), 11 published cartridge layouts, photos of two Sega boards.

**Check it yourself in a minute.** Hold a cartridge with the label towards you, contacts down. Put one multimeter
probe on an end contact on the back. On the label side the far **right** contact beeps (B32), the far left does not (B1).

**Fix (steps 1 to 5 are done; only the cartridge test is left).** The dock changes of sections 2 and 3.1 were made at the same time.

1. `hardware/cart_dock_genesis/build_genesis_dock_pcb.py:289`: `dx = -half_span + i * pitch`
2. Same file: in line 380 `B32 LEFT -> B1 RIGHT` becomes `B1 LEFT -> B32 RIGHT`, in line 382 `A32` becomes `A1`, in line 383
   `A1` becomes `A32`; correct the comments at 15-16, 64-65, 270-271 and 287.
3. Run the script with `--stage prepare` (full command in its lines 18-20). Freerouting is not in the project. Take version 2.6.0, the
   one I used, from its [release page](https://github.com/freerouting/freerouting/releases/tag/v2.6.0): `freerouting-2.6.0.jar`, SHA-256
   `a2929fe37767a71d119f52ac99a1615a9aa2b0538742fa514ddafd72a7785729`. Then, in `hardware/cart_dock_genesis`:

   ```
   java -jar /path/to/freerouting-2.6.0.jar -de jes_dg64_cart_dock.dsn -do jes_dg64_cart_dock.ses \
     --gui.enabled=false --router.autorouter.max_passes=30 --router.autorouter.via_in_pad=false \
     --router.autorouter.via_touching_pad=false --router.neck_width_um=450
   ```

   On a copy, with your saved Freerouting settings, this took one minute and connected everything. The last option is new. Today's dock was
   routed with a saved width of 0.16 mm for tight spots, so the cartridge's 5 V runs mostly in 0.16 mm track although its rule says 0.45.
   The saved width is now 0.10, which would be worse. `make pcb` reads exactly this `.ses` file and does not warn if it is the old one;
   with the old one I got 55 shorts and 53 open connections.
4. `hardware/verify_all_ics.py:1147`: swap **both** pairs, `p_a1.x < p_a32.x` and `p_a32.x - p_a1.x`; correct the wording in
   1146 and 1148. Until then the audit rejects the good board.
5. Correct `docs/04:173` and `PRE_ORDER_CHECKS.md:47-52`, and do that cartridge test before ordering, not before soldering.

Buy the connector first: EDAC 345-064-520-201 has no stock (DigiKey: 25 pieces minimum, 9 weeks). The version with ears,
345-064-520-**202**, is stocked, but its ears cover C_SLOT_L and C_SLOT_R and do not fit the case. Saw both ears off.

### 1.2 Motherboard BOM: clock buffer U_CLK50 is discontinued

NB3L553DG is obsolete (onsemi notice PD26295X). The replacement that onsemi and DigiKey name, NB3U1548C, has a **different
pin order**; with it the FPGA and both network ports get no clock.

- New order code: **553MLFT** (Renesas). Pin table compared with the board's pads: identical. Alternates: 553MILFT, 553MILF.
- Never NB3U1548C or PI6C49X0204C. Put the alternates and this warning into the description.
- Change `build_jes16_pcb.py:1271,1277` (1277 twice) and `verify_all_ics.py:83`. Texts: `PRE_ORDER_CHECKS.md:33`, `ARCHITECTURE.md:189`,
  `docs/04:28,154`, `generate_bench_schematic.py:448-450`.

### 1.3 Motherboard BOM: regulator U_BUCK33, and a look-alike that destroys the board

AP63300WU-7 has no stock and the BOM names no alternate. **AP63203WU-7** has the same package and pins and 204,000 pieces in
stock, so it is a likely offer. It is a fixed 3.3 V type. Behind this board's divider it would push the 3.3 V rail to nearly
5 V; the FPGA's limit is 3.63 V. The BOM text "3.3V ... Synchronous Buck" invites the swap.

**AP63200WU-7** fits: same pins, same 0.8 V feedback, 2 A. U_BUCK11 uses it already. From datasheet values I estimate at most
about 1.3 A for the rail; nobody has measured it, so measure it on the first board.
Add to the descriptions in `build_jes16_pcb.py`:

- line 1736 (U_BUCK33): `Approved alternate AP63200WU-7. NO-SUB: never AP63203 or AP63205`
- line 1750 (U_BUCK11): `NO-SUB: never AP63203 or AP63205`

To order AP63200WU-7 directly, change only `mpn=` in line 1736 and keep `val=`, which `verify_all_ics.py:852` demands.

### 1.4 Ask PCBWay about its export rule

PCBWay's terms (8 December 2026, section 4) exclude parts with "EAR classifications beyond EAR99". Distributors list at least
four of yours above that: U2 LFE5U-85F (3A991.D), W25Q128JVSIQ and the dock's W25Q32JVSSIQ (3A991.B.1.A), LAN8720A (5A991.B.1).
LCSC adds the crystal ABM8-272-T3 (5A992.C), probably by mistake. The order form is stricter still: you certify that nothing is
"subject to the EAR". These are ordinary catalogue parts, so I expect a question rather than a refusal. Ask in writing before
you pay, and say it is a private hobby computer. The same section mentions FCC rule 26-50, but only for products that need an FCC
authorization. Up to five home-built devices for your own use, not for sale, need none (47 CFR 15.23).

### 1.5 Put the instructions into the order form

Neither the files nor the documents tell PCBWay about via plugging, rails, the HDMI connector's legs or the placement drawing.
Settings and ready-to-paste texts are in section 4.

## 2. Correct in the same pass: BOM and print

All of this is changed in the scripts; `make pcb` then writes the BOMs. None of it needs new routing. A main order code also
stands in the list of `verify_all_ics.py`: change both. `make test-hw` does not notice a forgotten order code; the pin check lists it.

| Part | Problem | Change |
|---|---|---|
| L_RP (motherboard), L1 (dock) | The RP2350 datasheet puts the dot at the 1.1 V end; both boards print it at the switching end. Raspberry Pi staff say boards still work, about 30 mV off | Text: `Pin 1 -> VREG_LX` to `dot at pad 2, the 1.1 V end` in `build_jes16_pcb.py:1826` and `build_genesis_dock_pcb.py:525`; correct the same claim in `PRE_ORDER_CHECKS.md:33`. Dot: `build_jes16_pcb.py:1831` `- 1.45` to `+ 1.45`, `:1832` `- 1.25` to `+ 1.65`; for the dock see 3.1. Do not swap pads or nets |
| U2, FPGA | -6BG381I has no stock; about 104 pieces of the alternates in sight, 40 weeks lead time | Main code **LFE5U-85F-8BG381I** (same pins): `build_jes16_pcb.py:1123` (twice), `verify_all_ics.py:74`, `PRE_ORDER_CHECKS.md:30`. Alternates in line 1124: -8BG381C / -6BG381I / -6BG381C. No LFE5UM. Buy it now, choose "Combo" in the order form and send it to PCBWay with a spare, the part number on the bag and the order number on the parcel |
| Y3, USB hub crystal | May have 120 ohm; the hub allows 50. If it does not start, both USB-A ports and J_ACC data are dead | **Hosonic E3SB12E00004KE** (LCSC C2757519; 20 pF, 50 ohm, same pads): `build_jes16_pcb.py:1721`, `verify_all_ics.py:115`; `18pF` becomes `20pF` in line 1721 and in `generate_bench_schematic.py:881,892`. Alternates TAXM12M4RLBDDT2T (C133334), TX322512M4LBCE2T (C5182760) |
| U_AMP TPA6132A2RTER | About 3 pieces in sight | Buy now and send it along. If nobody can get it, have it left empty (only the headphone jack is silent) and leave the scripts as they are. Refuse TPA6135A2: it would stay muted |
| U_LS1-U_LS5, U_LS_A, U_LS_D | Out of stock until 28 January | If PCBWay asks, approve 74LVCH16T245DGGRE4 or CLVCH16T245MDGGREP. No plain LVC at U_LS1-U_LS5 and U_LS_D |
| U_LATCH_M, U_LATCH_H (dock) | Distributors suggest 74VHC574 or AHC, which need 3.5 V and get 3.3 V | Add to `build_genesis_dock_pcb.py:617,622`: `TTL inputs only: AHCT574 or VHCT574, never AHC, VHC, HC, 374, 573`. Alternate 74VHCT574AMTCX. On the motherboard, for U_FPU_DEC1-3 and U_FPU_COMB, add to `build_jes16_pcb.py:1040,1053,1075,1088`: `TTL inputs only: ACT or AHCT` |
| R_CFG0, R_CFG2 | 4.7K; Lattice asks for less than 500 ohm. Works, with 0.04 to 0.09 V to spare | `"470R"` in `build_jes16_pcb.py:1260,1262` (part is already in the BOM); text in `generate_bench_schematic.py:752` |
| U_FL_RP | Same flash as U_FL_FPGA, but without the no-substitute note | Add `(NO-SUB)` in `build_jes16_pcb.py:1866` |
| 22 uF capacitors | GRM21BR61C226ME44L has no stock in small quantities | `build_jes16_pcb.py:752`, `build_genesis_dock_pcb.py:248`: after `desc=f"Capacitor {val} {pkg}"` add `+ (" or any 22uF X5R 0805, 16 V or more" if val == "22uF" else "")`. Example: CL21A226KOQNNNE |
| MAX3232ECSE+T, SJ-3523-SMT | Awkward pack size; incomplete code | MAX3232ECSE+ (`build_jes16_pcb.py:1490`, `verify_all_ics.py:95`) and SJ-3523-SMT-TR (`build_jes16_pcb.py:1421`, `verify_all_ics.py:98`). In the build script change only `mpn=`, not the footprint name |
| D_68K, F1, L1 (motherboard) | The text does not fit the part | `build_jes16_pcb.py`: 1914 `Orange`, 1730 `~2.4A hold @ 50C`, 1738 `5A Irms / 8A Isat` |
| PCM5102APWR | Only one large source found (Mouser, 2,478) | Ask PCBWay to confirm stock |
| CPU and FPU sockets | No part number anywhere | You buy and fit these yourself: Mill-Max 510-43-128-13-041001 and 510-93-068-10-041001. Leave the scripts as they are |
| Eight motherboard connectors marked THT, POP | The BOM says PCBWay fits them, `docs/05:21-24` says you do | Let PCBWay fit them, and J_SWD on the dock. Yours are only U1, U_FPU and J_CART |

U_LS_D on the dock asks 3.5 V for a high, and cartridges guarantee only 2.4 V. The risk is low and nothing can break, so keep the
part. If you see wrong bits later: 74ALVC164245DGG:11 has the same pins and needs 2.0 V, but no bus hold, so the firmware must then
drive the idle bus.

Optional and free, closer to the datasheets, with parts that are already in the BOM: `"4.7uF"` for C_RP_DV1 (`build_jes16_pcb.py:1844`;
not C_RP_DV2, which serves the core pin next to the regulator), C_DAC_AV and C_DAC_DV (`:1473-1474`) and the dock's C11 (`build_genesis_dock_pcb.py:541`); `"2.2uF"` for C_AMP_VDD
(`build_jes16_pcb.py:1449`).

## 3. Copper: small changes while the Gerbers are being made again

All coordinates are KiCad page coordinates.

### 3.1 In the scripts, before routing and `make pcb`

All tested together on a copy. Two items add lines to the script; make those last. The dock's changes are done, so its line numbers after
534 are now one higher.

- **Hole clearance** from 0.18 mm (dock 0.16) to 0.19: `build_jes16_pcb.py:240`, `build_genesis_dock_pcb.py:129`. 0.20 gives errors
  at the USB-C sockets.
- **Radio keep-out** to 138.75: `build_jes16_pcb.py:3558`, both 137.5 values.
- **Pull-up of IPC_CS_N:** add it to `eth_mode_nets` in `build_jes16_pcb.py:3592`. Today it stands in `jes16_rev01.lpf:403` only by
  hand, and `make pcb` would drop it silently. Not to `ext_pullup_nets`: that writes `NONE`.
- **Dock: regulator parts next to the chip.** The input capacitor is 5 mm away, Raspberry Pi has 1.2 mm.
  New x, y and angle in `build_genesis_dock_pcb.py`:
  - 525: L1 `102.65, 62.80, 180.0`; 530-531: dot centre `pt(101.20, 63.50)`, end `pt(101.40, 63.50)`
  - 536: C7 `102.05, 64.89`, without `rot`; 537: C8 `102.05, 66.41`; 538: C_AVDD `105.40, 66.30` with `rot=90.0`
  - 745: `lock_poly([u4_63, (102.0, 64.35), (103.2, 63.15), l1_1], "VREG_LX", 0.22)`
  - 746: `lock_poly([l1_2, (101.3, 63.9), c7_1], "+1V1", 0.60)`

  These need the smaller pads below. If you leave the parts where they are, change only the dot: 530 `- 1.45` to `+ 1.45`,
  531 `- 1.25` to `+ 1.65`. On the motherboard leave the regulator alone: it would need other parts.
- **Pads of L_RP and of the dock's L1** (adds lines) to 0.70 x 1.70 mm, Raspberry Pi's own size. After `build_jes16_pcb.py:1835`:
  `for pad in l_rp_fp.Pads(): pad.SetSize(pcbnew.VECTOR2I(mm(0.70), mm(1.70)))`; on the dock the same after line 534 with `l1_fp`.
  Leave L1 and L2 of the motherboard alone.
- **Dot at pin 1 of Y1** (adds lines): copy the loop `build_jes16_pcb.py:1827-1835` to below line 1273, with `self.footprints["Y1"]`
  instead of `l_rp_fp`, centre `pt(92.35, 95.43)`, end `pt(92.55, 95.43)`. Turned round, the oscillator would probably be destroyed.
- **Dock: a check for thin 5 V track.** Save this next to the board as `jes_dg64_cart_dock.kicad_dru`. `make test-hw` then reports a
  routing like today's (54 errors):

```
(version 1)
(rule "cartridge 5 V"
  (condition "A.NetName == '+5V_CART'")
  (constraint track_width (min 0.25mm)))
```

If a later routing gives a "thermal relief" error at the slot (I got one with a width of 0.30 mm), add
`z.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL)` below `build_genesis_dock_pcb.py:907`.

### 3.2 By hand in KiCad, after the last `make pcb` (motherboard)

The motherboard will probably run without these, but most of them cannot be added later.

| Change | Why | How | My advice |
|---|---|---|---|
| U_LS1-U_LS5 pins 7 and 18, and pad 1 of C_LS1B-C_LS5B, from +5V to +3V3 | The CPU guarantees 2.4 V for a high; the shifters need 3.5 V on a 5 V supply, 2.0 V on 3.3 V | At each of the 15 pads delete the +5V track, set the net to +3V3 and lead a track to a new via into the +3V3 plane (In4), at the places listed below. Remove the vias at (81.30, 73.62), (81.78, 84.75) and (71.16, 77.29); move (67.49, 87.70) and (67.46, 104.65) 0.15 mm to the left. Delete the loose +5V ends (Cleanup Tracks & Vias). `verify_all_ics.py:576,578,580,582,584`: `"+5V"` to `"+3V3"`. U_LS6 stays on 5 V | **Do it** |
| Five 100 nF 0402 on the underside of the FPGA | Core capacitors are 9 to 13 mm from the balls; comparable boards have them under the chip | Centre, then the side of the +1V1 pad as seen in KiCad: (110.35, 98.80) up, (111.20, 95.30) down, (109.30, 94.80) right, (110.70, 97.20) left, (108.80, 96.70) up. Any other way shorts +1V1 to GND. Join each GND pad to the GND vias at its corners with 0.3 mm tracks on B.Cu: without them, four of the five touch only at a corner, 0.04 mm wide. Name them C_FPGA_B1 to C_FPGA_B5, value 100nF, and hide the names on the board. Solder them by hand; keep them out of the script, which would list them as top-side parts | **Do it** |
| Ground vias for the USB-C protection | Pin 2 of D_ESD_PWR and D_ESD_ACC reaches ground only through 5 mm of thin track | Vias at (40.80, 51.20) and (52.60, 51.50), each joined to pin 2 by a 0.5 mm track | **Do it** |
| A CPU clock that never stops | See below | Calculated, **not routed** | Do it if there is room; it can also be wired by hand later |
| Own enable line for U_LS3 and U_LS4 | They drive the FPGA about 5.5 ms before its core has power. Lattice warns of possible damage; I estimate 25 mA per pin pair | Pins 25 and 48 of both (now GND) to ball C8, first cut off from U_LS5 pin 29; 4.7K to +3V3; FPGA code change in the same step. Not FPGA_NOT_DONE: it is low in exactly those milliseconds | Optional |

**Tested places for the 15 vias.** Vias 0.45/0.20 mm, tracks 0.3 mm on F.Cu; for C_LS2B 0.40/0.20 and 0.25 mm. "Bend" means: lead the track
straight out of the pad to that x first, because a direct line would touch the next pad.

```
U_LS1   pin 7  (69.29, 125.75)                 pin 18  (67.14, 132.21)  bend at x 67.39
U_LS2   pin 7  (70.59, 109.25)                 pin 18  (69.29, 114.75)
U_LS3   pin 7  (70.19, 92.75)                  pin 18  (70.19, 98.25)
U_LS4   pin 7  (70.51, 78.11) bend at x 69.09  pin 18  (69.29, 81.75)
U_LS5   pin 7  (82.41, 80.88) bend at x 81.79  pin 18  (82.33, 85.16)  bend at x 81.29
C_LS1B  (78.87, 81.86)    C_LS2B  (68.80, 87.01)    C_LS3B  (67.47, 103.93)    C_LS4B  (67.47, 120.97)    C_LS5B  (80.00, 73.86)
```

Press B to refill the copper areas before you save. After the first three rows, on a copy, KiCad's rule check stayed at 0 errors and
`make test-hw` showed exactly 3 failures, all from the five capacitors: overlap with U2, vias in their pads, BOM list. The pin check knows
the new nets and the five capacitors and says PASS, but only if all 15 pads are changed and all five capacitors are there.

**The CPU clock.** CPU and FPU get their clock only from the loaded FPGA. It stops for about 20 to 50 ms at power-on, about 30 ms at
every press of SW_RST, and about 7 s, in the worst case a minute, while the FPGA flash is rewritten. Motorola's FAQ says of the closely
related MC68EC030: "may be permanently damaged by removing the clock while powered up". How long a 68030 survives it is not published.

- Cure in copper: spare output U_CLK50 pin 7 (97.27, 87.86) to an SN74LVC1G80DBVR as divide-by-two (clock on pin 2, pin 4 back to pin 1,
  supply +3V3, **never +5V**), through 330 ohm to FPGA_CPU_CLK. By hand later: to pad 1 of R_CLK_PD (87.67, 106.50), 21 mm away.
- Without copper: change the firmware (section 6), keep both chips out of their sockets while flashing, and switch off at once if no HDMI
  picture appears. The gap at every power-on then remains.

## 4. Order form

**Settings, both boards:** single pieces; 5 boards; FR-4 TG150; 1.6 mm; 4/4 mil; 0.2 mm hole; solder mask **green** (matte black
cannot keep the mask between these pins); white print; ENIG; "Plugged vias with solder mask"; 1 oz outer and inner; no impedance
control. Motherboard 150 x 128 mm, 6 layers. Dock 118 x 68 mm, 4 layers. For Gerber files the form ignores the via option, so the
sentence in the text below is what counts.

**Assembly:** "Combo" if you send U2 or U_AMP yourself, otherwise "Turnkey"; top side; 1 or 2 boards in the first run; sensitive
components: yes; alternatives made in China: no; depanel: yes; "Number of X-ray test": as many as boards assembled.
Motherboard 83 unique parts, 326 SMD, 20 BGA/QFP, 8 through-hole. Dock 29, 65, 7, 1. The changes of section 2 do not alter these counts.

The texts fit PCBWay's limits (600, 600 and 500 characters).

Motherboard, "Other special request":

```
SMT rails only on the two SHORT edges (128 mm), 5 mm wide, tab-routed with stamp holes, no V-cut, 3 fiducials + tooling holes. No rail or tab on the two long edges: HDMI will stick out 1 mm. Tabs on both sides only at 27-36 and 58-81 mm from the microSD edge. All 0.20 and 0.25 mm plated holes are vias: do not enlarge. 0.10 mm via ring and 4 mil gaps are intended. Plug all mask-covered vias with solder mask; leave vias in IC centre pads as drawn. Keep mask bridges between IC pins (0.2 mm gap). Your standard stackup, inner copper 1 oz, no impedance control. Ask before any change.
```

Motherboard, "Detailed information of assembly" (delete "I supply U2." if PCBWay buys it; if you send both, write exactly
"I supply U2, U_AMP.", more does not fit):

```
Machine placed, SAC305, top side only, no bottom paste. Fit the 8 THT parts marked POP (not in the CPL). Do not fit U1 and U_FPU; keep their holes free of solder. J_HDMI, J_PWR, J_ACC: also solder all 4 shell legs. I supply U2. Positions, pin 1: top_assembly.pdf in the ZIP. First send a placement drawing with pin 1 and polarity for my OK. Then build ONE board, send photos of both sides and X-rays of U2, U_RP, U_ETH, U_ETH1, U_AMP, and wait for my OK. No substitutes without my OK. U_FL_FPGA, U_FL_RP: only W25Q128JVSIQ. U_LS6: LVC, not LVCH. U_BUCK33, U_BUCK11: never AP63203 or AP63205.
```

Motherboard, sensitive components:

```
LFE5U-85F (U2): MSL 3, bake before placement if the dry pack was opened. SC1510-A4 (U_RP): MSL not published, treat as MSL 3. SJ-3523-SMT (J_AUDIO): dry it if out of its bag for more than 6 hours. DM3AT-SF-PEJM5 (J_SD): max 250 C, no board washing, no immersion. EVQ-P7A01P (SW_RST, SW_MODE) and RMC20452T (U_BT): no board washing. Reflow peak at U2 235-245 C, 60-90 s above 217 C.
```

Dock, "Other special request":

```
SMT rails only on the two SHORT edges (68 mm), 5 mm wide, tab-routed with stamp holes, no V-cut, 3 fiducials + tooling holes. No rail or tab on the two long edges. Tabs on both sides only at 13-22 and 32-55 mm from the edge opposite the USB-C. All 0.20 and 0.25 mm plated holes are vias: do not enlarge. 0.10 mm via ring and 4 mil gaps are intended. Plug all mask-covered vias with solder mask; leave vias in the U4 centre pad as drawn. Keep mask bridges between IC pins (0.2 mm gap). Your standard stackup, inner copper 1 oz, no impedance control. Ask before any change.
```

Dock, "Detailed information of assembly":

```
Lead-free SAC305, machine placed, top side only. Fit J_SWD (THT, not in the CPL). Do not fit J_CART; keep its holes free of solder. J_USB: also solder all 4 shell legs. Positions and pin 1: see top_assembly.pdf in the ZIP. First send a placement drawing with pin 1 and polarity for my OK. Then build ONE board, send photos of both sides and X-rays of U4, and wait for my OK. No substitutes without my OK. U_LS_AUX: LVC, not LVCH. U_LATCH_M, U_LATCH_H: only AHCT574 or VHCT574. After assembly remove the rails and smooth the edges.
```

Dock, sensitive components:

```
SC1510-A4 (U4): MSL not published, treat as MSL 3, bake before placement if the dry pack was opened. EVQ-P7A01P (SW1, SW2): no board washing. Reflow peak 235-245 C, 60-90 s above 217 C.
```

In the assembly drawing the name **inside** a part counts. The outer names of L_RP and C_RP_DV, and of L1 and C7 on the dock, look swapped.
With the new places from 3.1 the outer names of L1 and C8 cover the name inside C7; harmless, because C7 and C8 are the same part.

**Deadlines.** PCBWay's quality page gives 5 working days for complaints, its return policy 14 days for returns and one month for
quality claims. Have programmer, card, cables and test files ready before the boards arrive. Its Chinese New Year dates, not final:
standard boards and assembly closed 4-7 February, advanced boards 1-12 February.

## 5. Pin check: every chip against its datasheet

`make test-hw` cannot prove that the wiring is right. It uses one outside source, KiCad's symbol for the FPGA. Everything else it compares
with names typed by the same author. With the two regulator resistors R_FB33_T and R_FB11_T exchanged on a copy (board and BOM), which
would put about 3.3 V on the FPGA's 1.1 V core, it still said "99 PASSED, 0 FAILED". It also stays at 99 if the 1.1 V regulator is marked
"do not fit" and missing from the placement file, or if a quantity in the BOM is wrong.

The new check in `hardware/pin_audit/` closes that gap (start with its `README.md`):

```
python3 hardware/pin_audit/check_pins.py     # exit code 1 while there is a fault
python3 hardware/pin_audit/selftest.py       # plants mistakes in memory and counts what is noticed
```

| | Motherboard | Dock |
|---|---:|---:|
| Parts compared with the maker's document or the interface standard | 78 | 20 |
| Pins | 1579 | 389 |
| Resistors, capacitors and the like: value, order code, nets | 254 | 46 |
| Plain pin headers, no maker to compare with, reviewed by eye | 4 | 1 |
| Wrong connections | **0** | **0** besides the slot |
| Other faults on 23 December | L_RP dot | slot mirrored, L1 dot (both fixed) |

`hardware/pin_audit/LEDGER.md` lists for each of these 98 parts which document, revision and page it was compared with. The check also
compares the pad positions of the chips and connectors with the datasheet, and both BOMs and placement files with the boards.

It now reports one fault, the L_RP dot, and lists 7 order codes to replace, all on the motherboard. Once the dot is fixed it says PASS. All order
codes of this report, alternates included, and the first two rows of 3.2 are approved in it already. Not approved are the CPU clock and the
enable line of 3.2, because they are untested, and the parts you buy for yourself (both sockets, slot connector); keep those out of the
scripts. After any other deliberate change of a net, value or order code, follow "After you change a board" in the README; until then the
check fails on purpose. It is not part of `make test-hw`.

How far to trust it: the pin tables were copied from the documents without sight of the board, and 35 of them were compared a second time
without a difference. The reviewers caught all 21 wiring errors planted for them. Three independent checkers then planted 204 mistakes in
copies of the files, and most of the gaps they found were closed. Pin check and `make test-hw` together still miss 9: six wrong texts beside a
right order code, a forgotten pin 1 dot, holes drilled too small, and a KiCad flag that does not reach the order files. The self-test plants
another 4,361 and misses none.

Always run both checks. Parts that were turned or moved on the board, and a wrong footprint for an LED or a coil, are noticed only by
`make test-hw`; wrong nets, order codes and quantities mostly only by the pin check.

## 6. After ordering: firmware, FPGA code, tools

None of this holds up the boards. The first three rows matter before a CPU or a cartridge you care about is plugged in.

| Where | Problem | Change |
|---|---|---|
| Motherboard `main_pico.c:710`, `jes16_boot.c` | SW_RST and flash rewriting stop the clock of a powered CPU | SW_RST: CPU_HOLD on, boot ROM back on (`jes16_ipc_set_overlay(.., true, false)`), CPU_HOLD off. Flash: write it with CPU_HOLD on, then pulse PROGRAM_N once. With an empty or silent FPGA: as today. Let CPU_HOLD reset the network blocks too (`jes16_ecp5_top.v:534, 579`, as in line 511). The unit test `test_sysctrl.c:65, 78` demands today's order |
| Dock `main_pico.c:103-104` | Slot gets 5 V 15 ms before the control lines are driven; a battery save could be damaged | In `hw_power_set()`: strobes high, /VRES low, shifters on, **then** CART_PWR_EN |
| Dock `main_pico.c:303-305` | Slot keeps its 5 V after a failed probe, and after the cartridge is pulled | Call `dg64_power_down()` in both cases; for the second, first poll `hw_is_cart_inserted()` in the main loop |
| `rtl/jes16_virtio_net_mmio.v:136-137`, `rtl/jes16_virtio_blk_sd.v:156` | 2-bit counters wrap round, so a good board would seem faulty. Network reception stops: in simulation 1 of 40 frames arrived. The disk stalls when 4 or 8 requests wait: 1 of 4 finished, the rest only after another request | `reg [31:0]` in all three lines: 40 of 40 and 4 of 4 |
| `tools/jes16_cart_tool.py` | A stub: it never opens the port and always reports success. The dock cannot be tested with it | Finish it before the dock arrives |
| Dock `main_pico.c:150` | Writes $A030xx instead of $A130xx | `0x18u` to `0x98u` |
| Dock `genesis_reader.c:90`, `main_pico.c:244` | Refuses headers that start with a space; the ACTION button does nothing | Accept ` SEGA`; make ACTION switch the slot off |
| `rtl/jes16_ecp5_top.v:635` | Audio output is constant silence, so a good board seems faulty | Add a test tone |
| `rtl/jes16_eth_rmii_mac.v:19`, `rtl/jes16_virt68k_eth_soc.v:14` | Network chips may come out of reset too early | `PHY_RST_CYCLES = 1000000` |
| `rtl/jes16_sdram_ctrl.v:171-178` | 2 refresh cycles at start instead of 8 | Send 8 |
| Motherboard `main_pico.c:303, 615, 634, 183-185, 256-258` | Short low pulse on select lines and PROGRAM_N; IPC_CS_N driven against an empty FPGA | `gpio_put` before `gpio_set_dir`; return early in `hw_ipc_cs` while DONE is low |
| `rtl/jes16_ecp5_top.v:532, 577` | Fixed network addresses | Only matters with two motherboards on one network |

## 7. Sentences to correct in the documents

After changing an order code, look for the old one everywhere except in `hardware/pin_audit/`, which needs the old names:
`grep -rnE 'NB3L553|LFE5U-85F-6BG381|MAX3232ECSE\+T|ABM8-12' --include='*.md' --include='*.py' --exclude-dir=pin_audit --exclude=RED_TEAM_PRE_ORDER.md .`

| File | Lines |
|---|---|
| `PRE_ORDER_CHECKS.md` | **25-27** PCBWay does not promise a placement proof before assembly; ask for it. **33** add Y1 and U_BUCK11. **35** L1 is 5 A / 8 A; U_BUCK33 may be AP63200WU-7. **37** impedance is neither ordered nor checked; SDRAM_CLK is about 70 ohm. **38** plugged, not tented. **39** three DNP parts: U1, U_FPU, J_CART |
| `docs/05` | **16** inner copper 1 oz. **20** delete "or Matte Black". **21-24** see section 2. **23** FPU for at least 25 MHz, best MC68882RC33. **41** inserts go into the top shell; two more, 3 mm long, into the front posts of the dock's tray (10 in all). **46** screws: motherboard 4x M3x12; dock 2x M3x12, 2x M3x16, 2x M3x5. **62-69** use `make firmware`; the commands there pick the wrong chip. **75** the card needs `/JES16/BIT/VIRT68K.BIT`, FAT32 with MBR, 32 GB or less. **82, 97** on a bench supply or an ordinary PC port the USB ports stay off by design. **88, 91** 3.23 to 3.43 V. **100** J_JTAG has USB-Blaster order: a Lattice 2x5 plug would short +3V3, so use single wires. **103** there are no colour bars; expect a nearly black screen with a cursor, or the boot menu. **118** flow control: none. **119** the file is `/NETBSD/BRINGUP.BIN` |
| `docs/05`, add | RP_DVDD at C_RP_DV, on the dock +1V1 at C7: 1.07 to 1.13 V, stop above 1.2 V. Dock without a cartridge: C4 5 V, J_SWD pin 1 3.3 V, C5 0 V. +5V under full load at C_CPU_BULK: 4.75 V or more. J_UART pin 1 is a 3.3 V supply: leave it open. Take CPU, FPU and cartridge out before flashing, and flash with only one board connected |
| `docs/04` | **19, 106, 108** the decoders are MC74ACT138. **73** the fast pairs run mainly on In2 and In3. **81** add the four headers. **87, 91** F1 holds about 2.4 A in a warm case. **92** 8 A. **109, 123, 124** the clock buffers are always on. **152, 157** no USB storage, HDMI sound or display data yet. **164** J_JTAG has USB-Blaster order, not Lattice. **173** slot order, see 1.1. **177, 179** /CART goes to GPIO20 through 1K; R_LOE is 4.7K |
| `ARCHITECTURE.md` | **114** the fast pairs run mainly on In2 and In3. **119** no capacitors on the bottom, unless you add the five from 3.2. **126, 128** ACT parts. **145, 290** as docs/04:157. **390** true only after the dock firmware fix |
| `generate_bench_schematic.py` | **307, 656** -8BG381I. **384** the drive is named RP2350. **387** `-c ft2232`. **407-408** 2.4 A. **409** 8 A. **429** 1 oz, vias plugged. **453, 746** about 70 ohm. **753** INITN is V3, DONE is Y3. **893** no USB storage |

The printed cases leave only 0.05 mm behind both USB-C ports and at one place on the dock. Measure the boards before printing. The two
USB-C ports are 11.9 mm apart, so choose slim plugs.

## 8. Looks wrong, is right: leave it alone

- microSD pull-ups 4.7K: with 10K, reading the card while the FPGA is empty can fail.
- Hot-plug divider 4.7K / 10K: every stronger ratio can overvolt the pin at power-up.
- CPL positions of connectors that sit off centre.
- Solid ground under the inductors: do not cut it open on the motherboard, tracks run below.
- D_ESD_H0-H2 pin 5 on a capacitor only: never tie D_ESD_H2 to 3.3 V.
- The FPGA's boot clock of 62 MHz: the build uses quad read, which the flash allows.
- The BOM CSV layout: changing it breaks the audit. Write a separate `.xlsx` for PCBWay if you want its layout.
- 0.10 mm via rings: PCBWay's KiCad rule file of 2026 (6-layer) accepts them; its 2023 file and its standard table (0.15) do not.
  Expect a question or a higher price class.

## 9. Not checked

- No real cartridge, socket, cable or printed case was tried.
- PCBWay was not contacted: price class, stock, export rule, plugging of vias 0.10 mm from pads and the placement drawing are its answers to give.
- Stock partly comes from the aggregator OEMsTrade and changes daily.
- The new clock circuit and the firmware changes for SW_RST and flash rewriting are untested.
- Supply noise, signal levels, temperatures and radio range can only be measured on a finished board.
- If you change anything else on the dock before routing, Freerouting gives another result. `make test-hw` decides whether it is good.

## Sources

- Slot: [Sega Genesis II service manual](https://consolemods.org/wiki/images/b/b5/Sega_Genesis_Model_2_VA0_Service_Manual.pdf), [Plutiedev cartridge slot](https://plutiedev.com/cartridge-slot)
- Inductor and regulator: [RP2350 datasheet](https://datasheets.raspberrypi.com/rp2350/rp2350-datasheet.pdf), [Hardware design with RP2350](https://datasheets.raspberrypi.com/rp2350/hardware-design-with-rp2350.pdf)
- U_CLK50: [onsemi notice](https://farnell.com/datasheets/4385454.pdf)
- CPU clock: [Motorola M68000 family FAQ, PDF page 24](https://retrocdn.net/images/b/ba/M68000_Family_FAQs.pdf)
- Home-built devices: [47 CFR 15.23](https://www.law.cornell.edu/cfr/text/47/15.23)
- Level shifters: [TI SN74LVCH16T245](https://www.ti.com/lit/ds/symlink/sn74lvch16t245.pdf)
- PCBWay: [terms](https://www.pcbway.com/terms_service.html), [returns](https://www.pcbway.com/return_policy.html), [quality](https://www.pcbway.com/oem/quality-control.html), [New Year closure](https://www.pcbway.com/blog/News/Holiday_Schedule_of_Chinese_New_Year_2027_4665fdf4.html), [capabilities](https://www.pcbway.com/capabilities.html), [mask bridges](https://www.pcbway.com/helpcenter/soldermask_issues/Soldermask_bridge.html), [rails](https://www.pcbway.com/helpcenter/ordering_parameter_instruction/Board_type.html), [photos after assembly](https://www.pcbway.com/helpcenter/checkingorders/How_to_ensure_correctness_of_assembly_boards_.html)
- All pin tables: `sources` in each file of `hardware/pin_audit/datasheet_pins/`
