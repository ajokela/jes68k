# Pre-order red-team of both boards

23 December 2026, checked at commit `adb336c`; updated on 24, 25 and 28 December. Stock figures are from 23 December.

> **25 December 2026: both boards are changed and their order files are new.** The dock was done on 24 December, the motherboard on
> 25 December: sections 1.2, 1.3, 2 and 3, among them a CPU clock that never stops and a protection of the FPGA at power-on. `make test-hw`:
> 113 PASSED, 0 FAILED. Pin check: PASS, no order code left to replace. What is left is yours: see "Order of work". **A dock fit-check
> sheet that was downloaded or printed before 24 December is wrong: throw it away.**
>
> **28 December 2026: the motherboard has 128 MB of memory instead of 64 MB** (section 1.6). Two order codes, one line of print and the
> order files changed, the copper did not. `make test-hw`: 114 PASSED, 0 FAILED. Pin check: PASS. **A BOM that names W9825G6KH-6 is the old one.**
>
> **29 December 2026: the motherboard has a clock with a battery** (section 1.7), so it keeps the date while the power is off. Ten parts and
> their copper are new, everything else stayed where it was. `make test-hw`: 115 PASSED, 0 FAILED. Pin check: PASS. **A BOM without U_RTC and
> J_BAT is the old one.** You buy the cell yourself: one CR2032.

"Motherboard" is JES-68K, "dock" is JES-DG64. Nothing was measured on hardware. Line numbers are those of 25 December, except
in 1.1, which describes the dock as it was at commit `adb336c`.

## Verdict

- **Motherboard: the files are ready. Order when PCBWay has answered the export question (1.4), you have U2 and the paper check is done.**
  No wrong connection was found. The clock chip that is no longer made, the regulator's dangerous look-alike, seven order codes, the
  print, the copper, the CPU clock that used to stop and the FPGA's power-on are dealt with. PCBWay fits every small part.
- **Dock: the blocking fault is fixed.** The cartridge slot was a mirror image of a real one. Before you order: the cartridge test in 1.1,
  the slot connector, the export question (1.4) and the order texts (section 4).
- `make test-hw` said "99 PASSED" before any of this was fixed. It even demanded the mirrored slot. So always run the pin check as well
  (section 5).

## Order of work

1. **Ask PCBWay the export question** (1.4), then **buy the scarce parts:** U2 and U_AMP, both PGA sockets (section 2) and, for the dock,
   the slot connector (1.1). If you buy U2 before the answer, because so few are left, you carry the risk that PCBWay will not fit it.
2. **Check on paper:** print both 1:1 sheets at 100 % and go through section 1 of `PRE_ORDER_CHECKS.md` with your CPU, FPU, sockets and
   connectors. For the dock also do the cartridge test in 1.1.
3. **Order** with the ZIP, the `_bom.csv` and the `_cpl.csv` from `hardware/fab/pcbway/` and from `hardware/cart_dock_genesis/fab/pcbway/`,
   and with the settings and texts of section 4. Two things in PCBWay's viewer show that you uploaded the new ZIPs: the print at the
   dock's slot reads `B1 LEFT -> B32 RIGHT`, and on the motherboard there is a battery holder with the print `CLOCK BATTERY: CR2032, + SIDE UP`. (The dock's drawing still says 2026-12-23. That is all right, the print
   at the slot is what counts.) When PCBWay sends the placement drawing, compare it with section 2 of `PRE_ORDER_CHECKS.md` before you say yes.
4. **When the motherboards are here,** do stages 1 to 3 of `docs/05` while both socket places are still empty, stages 1 and 2 within 5 working
   days: that is PCBWay's limit for complaints. **If a value is wrong, change nothing.** Send PCBWay the value and photos. You need a
   multimeter, an oscilloscope and a 5 V supply with a current limit (list under "Deadlines" in section 4).
5. **Then solder in the two sockets,** U1 and U_FPU. They are the only parts of the motherboard that you fit yourself: large ones, with pins
   through the board. **Before the CPU goes in,** both clock tests must have passed: 25 MHz at U_CLKBUF pin 4 while the FPGA is still empty
   (stage 1), and no pause when it restarts (stage 3). Then test the empty sockets as in stage 5: it finds a bridge or a missed joint before it
   can harm the CPU. No clock, no CPU.

**If you change something later:** change the build script, then run, in this order, `make pcb`, `make fab`, `make test-hw` and the pin check.
`make test-hw` compares the ZIPs with the boards, so it fails until `make fab` has run, even if you only saved a board in KiCad or installed a
new KiCad. `make pcb` rebuilds **both** boards and writes both BOMs and placement files, so never edit those by hand. It takes a few
minutes. The copper changes of 3.2 are in the script and in `jes68k_rev01.ses`,
so they survive. A new order code must also go into the list `VERIFIED_MPN_FOOTPRINT` in `verify_all_ics.py`. Order only if `make test-hw`
says `115 PASSED, 0 FAILED` and `python3 hardware/pin_audit/check_pins.py` says `PASS`. After a change of the FPGA code in `rtl/` also run
`make test-rtl`: `make test-hw` only reads the lines of the CPU clock pin, `make test-rtl` simulates the whole FPGA with them.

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

### 1.2 Motherboard BOM: clock buffer U_CLK50 was discontinued (done)

NB3L553DG is obsolete (onsemi notice PD26295X). The replacement that onsemi and DigiKey name, NB3U1548C, has a **different
pin order**; with it the FPGA and both network ports get no clock.

The BOM now says **553MLFT** (Renesas), whose pin table is identical to the board's pads. Alternates: 553MILFT, 553MILF. Never
NB3U1548C or PI6C49X0204C. The description in the BOM says the same. Renesas' clock chips belong to SiTime now, so either maker's name is right.

### 1.3 Motherboard BOM: regulator U_BUCK33, and a look-alike that destroys the board (warning added)

AP63300WU-7 has no stock. **AP63203WU-7** has the same package and pins and 204,000 pieces in stock, so it is a likely offer. It is a
fixed 3.3 V type. Behind this board's divider it would push the 3.3 V rail to nearly 5 V; the FPGA's limit is 3.63 V.

**AP63200WU-7** fits: same pins, same 0.8 V feedback, 2 A. U_BUCK11 uses it already. From datasheet values I estimate at most
about 1.5 A for the rail with the 128 MB memory (section 1.6); nobody has measured it, so measure it on the first board.
The BOM now names it as the approved alternate and forbids AP63203 and AP63205, for U_BUCK11 too.

To order AP63200WU-7 directly, change only `mpn=` of U_BUCK33 in `build_jes68k_pcb.py` and keep `val=`, which `verify_all_ics.py` demands.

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

### 1.6 Motherboard BOM: 128 MB of memory (done on 28 December)

U_SDRAM0 and U_SDRAM1 are now **AS4C32M16SB-7TCN** (Alliance Memory, 64 MB each) instead of W9825G6KH-6 (32 MB each). Same 54 pins,
same case, same solder pads. I compared all 108 pads with the [maker's datasheet](https://www.alliancememory.com/AS4C32M16SB/) (rev. 1.4,
June 2024): no difference. The extra memory is reached through address line A9, which was already connected. No track, via or part moved.

- **Alternates:** AS4C32M16SB-7TIN and -6TIN, the same chip for a wider temperature range. **Refuse** every 32 MB type (`16Mx16`): it fits
  the pads, but half the memory is missing. Refuse -7BIN too, a BGA. ISSI's IS42S16320F-7TL has the same size and case, but I could not read
  its datasheet, so it is not approved.
- **Stock:** in production; several distributors list it at about 12 to 31 dollars each.
- **Power:** a chip may draw 120 mA in bursts, 150 mA for the moment of a refresh (old: 80 and 75) and 80 mA at rest. Worst case for
  the 3.3 V rail, everything at once:

  | Load on 3.3 V | mA | From |
  |---|---:|---|
  | Both memory chips, bursts without a pause | 240 | datasheet maximum |
  | Bluetooth module, transmitting | 271 | maker's figure for Wi-Fi, Bluetooth needs less |
  | microSD card | 200 | SD high-speed limit |
  | Controller RP2350B with its pins | 185 | 100 mA pin limit, 85 mA for the core |
  | Both network chips with their sockets | 180 | `ARCHITECTURE.md` |
  | FPGA pins and its 2.5 V supply | 200 | estimate |
  | Level shifters | 50 | estimate |
  | Both flash chips | 50 | estimate |
  | Clock chips and oscillators | 80 | datasheet maximum |
  | Lights, serial port | 25 | estimate |
  | **Sum** | **1481** | |

  That is 49 % of the 3 A regulator and 74 % of its 2 A alternate. While both chips refresh it is 60 mA more for 63 ns, which their
  capacitors supply: about 25 mV on the 100 nF ones alone. The rail may move by about 300 mV.
- **First power-on:** the datasheet allows each chip 80 mA even at rest, so the empty board may draw up to about 310 mA from 5 V instead of
  the 120 to 180 mA expected until now. That is no fault, and the 500 mA limit of `docs/05` still fits. Sheet 1 of the bench schematic says so.
- **Heat:** at most 0.43 W per chip; it may have 1 W.
- **FPGA code:** the datasheet (page 23) wants CKE low until the clock has run for 200 us. `rtl/jes68k_sdram_ctrl.v` has to do that; the board itself holds CKE low until the FPGA is loaded.

### 1.7 Motherboard: a clock with a battery (done on 29 December)

Without it every system started with a wrong date. Everything is on the top side and fitted by PCBWay, except the cell: **buy one CR2032 and
clip it into J_BAT, plus side up**, before you close the case.

- **Parts:** U_RTC, Micro Crystal **RV-3028-C7 TA QC** (shops write it with hyphens, for example RV-3028-C7-32.768KHZ-1PPM-TA-QC; TA QC are
  the temperature range and the quality grade), and J_BAT, Keystone **1060TR** (1060 is the same holder without the reel). With them come
  C_RTC, C_RTC_VDD, C_RTC_BAT, R_RTC_VDD, R_RTC_BAT, R_RTC_EVI, R_RTC_SDA and R_RTC_SCL, all values that were in the BOM already.
- **Wiring:** two lines to the RP2350B, GPIO46 (SDA) and GPIO47 (SCL). They were free. The FPGA and its pins are untouched.
- **R_RTC_VDD and C_RTC_VDD:** the chip's supply may rise by at most 1 V/ms when it first gets power and fall by at most 2.2 V/ms (manual rev.
  1.4, pages 100 and 101). 470 ohm and 22 uF make that about 0.3 V/ms. The pull-ups of both lines hang on this slowed supply, because the
  pins must never be more than 0.3 V above it.
- **The chip ignores the battery until the firmware tells it not to** (register 37h, delivered as "off"). A board with a dead battery
  function therefore needs new firmware first, not a repair.
- **Checked:** pin table and holder drawing taken from the makers' documents without seeing the board, then compared. The two ends of the holder
  look alike to the check, so its plus was compared by eye: chamfered corner and + mark at pad 1, as on the print. KiCad's rule check: 0
  errors, 0 open connections. Compared with the old board only the two free pins of the RP2350B changed, all else is added.
- **Life of the cell:** the chip draws at most 0.18 uA from it. A CR2032 holds about 220 mAh, so age empties it long before the clock does.

## 2. BOM and print: what changed, and what you still have to buy

All changes are in the scripts, in both BOMs and in the list of `verify_all_ics.py`. The rows in bold are yours.

| Part | Problem | Now |
|---|---|---|
| **U2, FPGA** | -6BG381I has no stock; about 104 pieces of the alternates in sight, 40 weeks lead time | The BOM says LFE5U-85F-8BG381I (same pins), alternates -8BG381C, -6BG381I, -6BG381C, no LFE5UM. **Buy it now**, choose "Combo" in the order form and send it to PCBWay with a spare, the part number on the bag and the order number on the parcel |
| **U_AMP TPA6132A2RTER** | About 3 pieces in sight | **Buy now and send it along.** If nobody can get it, have it left empty (only the headphone jack is silent) and leave the scripts as they are. Refuse TPA6135A2: it would stay muted |
| **U_LS1-U_LS5, U_LS_A, U_LS_D** | Out of stock until 28 January | If PCBWay asks, approve 74LVCH16T245DGGRE4 or CLVCH16T245MDGGREP. No plain LVC at U_LS1-U_LS5 and U_LS_D |
| **PCM5102APWR** | Only one large source found (Mouser, 2,478) | Ask PCBWay to confirm stock |
| **CPU and FPU sockets** | No part number anywhere | You buy and fit these yourself: Mill-Max 510-43-128-13-041001 and 510-93-068-10-041001. Leave the scripts as they are |
| L_RP (motherboard), L1 (dock) | The RP2350 datasheet puts the dot at the 1.1 V end; both boards printed it at the switching end. Raspberry Pi staff say boards still work, about 30 mV off | Dot and text are at pad 2, the 1.1 V end. Pad numbers and nets were right and are unchanged |
| Y3, USB hub crystal | May have 120 ohm; the hub allows 50. If it does not start, both USB-A ports and J_ACC data are dead | Hosonic E3SB12E00004KE (LCSC C2757519; 20 pF, 50 ohm, same pads). Alternates TAXM12M4RLBDDT2T (C133334), TX322512M4LBCE2T (C5182760) |
| U_LATCH_M, U_LATCH_H (dock) | Distributors suggest 74VHC574 or AHC, which need 3.5 V and get 3.3 V | The text demands TTL inputs: AHCT574 or VHCT574. Alternate 74VHCT574AMTCX. On the motherboard U_FPU_DEC1-3 and U_FPU_COMB demand ACT or AHCT |
| R_CFG0, R_CFG2 | 4.7K; Lattice asks for less than 500 ohm. Worked, with 0.04 to 0.09 V to spare | 470R, a part that was in the BOM already |
| U_FL_RP | Same flash as U_FL_FPGA, but without the no-substitute note | `(NO-SUB)` added |
| 22 uF capacitors | GRM21BR61C226ME44L has no stock in small quantities | The text allows any 22 uF X5R 0805 with 16 V or more, for example CL21A226KOQNNNE |
| MAX3232ECSE+T, SJ-3523-SMT | Awkward pack size; incomplete code | MAX3232ECSE+ and SJ-3523-SMT-TR |
| D_68K, F1, L1 (motherboard) | The text did not fit the part | `Orange`, `~2.4A hold @ 50C`, `5A Irms / 8A Isat` |
| C_RP_DV1, C_DAC_AV, C_DAC_DV, C_AMP_VDD, dock C11 | Smaller than the datasheets advise | 4.7 uF, C_AMP_VDD 2.2 uF |
| Eight motherboard connectors marked THT, POP | The BOM said PCBWay fits them, `docs/05` said you do | PCBWay fits them, and J_SWD on the dock. Yours are only the two sockets U1 and U_FPU and the dock's slot J_CART |

U_LS_D on the dock asks 3.5 V for a high, and cartridges guarantee only 2.4 V. The risk is low and nothing can break, so keep the part. If
wrong bits appear later, you cannot exchange it yourself: that is a job for PCBWay or for the next dock order.

New on the motherboard since 25 December are Y4, U_KEEPCLK and Q_LSOE with their resistors and capacitors, and C_FPGA15-C_FPGA19. All are
stock parts: distributors list millions of [MMBT3904WT1G](https://www.futureelectronics.com/p/4505566) and tens of thousands of the 1 uF
capacitor [GRM155R61E105KA12D](https://www.lcsc.com/product-detail/C77009.html).

## 3. Copper: done

All coordinates are KiCad page coordinates.

### 3.1 Before routing (done)

- **Hole clearance** 0.19 mm instead of 0.18 (dock 0.16). 0.20 gives errors at the USB-C sockets.
- **Radio keep-out** widened to the right, to x = 138.75 (was 137.5).
- **Pull-up of IPC_CS_N** comes from the script now. It stood in `jes68k_rev01.lpf` only by hand, and `make pcb` would have dropped it silently.
- **Pads of L_RP and of the dock's L1** are 0.70 x 1.70 mm, Raspberry Pi's own size. On the motherboard leave the regulator's other parts where
  they are: moving them would need other parts.
- **Dot at pin 1 of Y1.** Turned round, the oscillator would probably be destroyed.
- **Dock: regulator parts next to the chip.** The input capacitor was 5 mm away, Raspberry Pi has 1.2 mm.
- **Dock: a check for thin 5 V track** in `jes_dg64_cart_dock.kicad_dru`. `make test-hw` reports a routing like the old one (54 errors).
  If a later routing gives a "thermal relief" error at the slot, add `z.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL)` to the zones in
  `build_genesis_dock_pcb.py`.

### 3.2 Motherboard copper

The script makes all six rows, so `make pcb` keeps them. Each is demanded by at least one of the two checks. KiCad's rule check gives
0 errors and 0 open connections.

| Change | Why | State |
|---|---|---|
| CPU side of U_LS1-U_LS5 (pins 7 and 18, C_LS1B-C_LS5B) on +3V3 instead of +5V | The CPU guarantees 2.4 V for a high; the shifters need 3.5 V on a 5 V supply, 2.0 V on 3.3 V. They still take 5 V signals | **Done.** Each of the 15 pads has its own via into the +3V3 plane. U_LS6 only drives the CPU and stays on 5 V |
| Five more capacitors for the FPGA core, C_FPGA15-C_FPGA19, 1 uF | Four of the five old ones share thin tracks and a single via | **Done, on the top side, fitted by PCBWay.** They sit at the lower edge of U2, 8 to 12 mm from the supply balls. By my calculation the supply is now about 7 times stiffer at 3 MHz (18 instead of 128 mOhm) and twice as stiff at 10 MHz (60 instead of 132). Parts right below the chip would be better still, but one-sided assembly cannot fit them |
| The +1V1 strip from the regulator to U2 is 7 mm wide, it was 1.8 mm | The narrow strip caused about 70 % of the voltage drop | **Done.** Calculated worst case at 1 A: 1.058 V at the chip instead of 1.041 V. It needs 1.045 V. Today's FPGA design draws 0.35 to 0.5 A by my estimate |
| Ground vias for the USB-C protection | Pin 2 of D_ESD_PWR and D_ESD_ACC reached ground only through 5 mm of thin track | **Done** |
| A CPU clock that never stops | See below | **Done:** Y4, U_KEEPCLK, R_KEEPCLK, C_Y4 and C_KEEPCLK, below U_FPU_DEC3, and a change in the FPGA code |
| U_LS3 and U_LS4 stay off until the FPGA has power | See below | **Done:** Q_LSOE, R_LSOE_PU, R_LSOE_B and C_LSOE, to the right of U_LS3 |

**The CPU clock.** CPU and FPU used to get their clock only from the loaded FPGA. It stopped for about 20 to 50 ms at power-on, about
30 ms at every press of SW_RST, and about 7 s, in the worst case a minute, while the FPGA flash was rewritten. The 68030
manual says: "A continuous clock must be supplied to the MC68030 when it is powered up" (section 13.1), and Motorola's FAQ says of the closely
related MC68EC030: "may be permanently damaged by removing the clock while powered up". How long a 68030 survives it is not published.

- **On the board:** a second 50 MHz oscillator (Y4, the same part as Y1) and a flip-flop that halves it (U_KEEPCLK, SN74LVC1G80DBVR) feed
  25 MHz through 330 ohm into FPGA_CPU_CLK, the input of both clock buffers. That clock runs whenever the board has power. While the FPGA
  drives the line it overrules the 330 ohm.
- **In the FPGA** (`rtl/jes68k_cpu_clk_out.v`): the clock pin is switched on only when the PLL has locked, and off when it loses lock. Each
  time it takes over, the CPU gets a full reset. The pin drives with 16 mA and slow edges (`jes68k_rev01.lpf`): leave it so, that keeps the clock
  edge clean. The old code drove the pin at once and held the clock still until the PLL had locked, for which Lattice allows up to 15 ms. **So run
  `make bitstream` right before you program the board.** To test a file: `grep -A3 'MIB_R0C75:PIOT1' build/jes68k_virt68k.config` must show `PIOB.DRIVE 16`.
- **Checked:** rule check, both checks, FPGA build, and simulations of start, PLL loss and restart. Normal is 20 ns between two clock edges.
  It is at most about 40 ns when the FPGA takes over or lets go (65 ns if the PLL stops before it reports that), and up to about 200 ns when SW_RST is pressed (from the data sheet). The old code fails the same simulation. **Not checked: anything on hardware.** Hence the two clock tests in step 5 of "Order of work".
- **What remains:** at power-on the CPU has its 5 V about 4 to 6 ms before the first clock (3.3 V supply 4 ms typical, Y4 1 ms typical, 2 ms
  at most). Before the change it was 20 to 50 ms. The 68030 manual wants a stable clock by the time the 5 V is up (section 7.8). Motorola
  gives a number only for the 68040: it lasted about 0.1 ms without a clock in the laboratory, and its factory had seen no damage from a
  missing one ([FAQ, pages 10 and 11](https://retrocdn.net/images/b/ba/M68000_Family_FAQs.pdf)). Common 5 V oscillators may take
  [4 to 10 ms to start](https://download.epson.eu/pub/electronics-de/quartz/sg51_531.pdf), so other computers have a gap like this one. Only a
  switch that turns on the CPU's 5 V later would remove it.
- **Use JTAG only while both sockets are empty,** both for loading the FPGA's memory and for writing the flash (`-f`). The clock goes on, but the
  CPU would run without a reset for a moment, up to about a second. With a CPU or FPU fitted, copy the file to the card as
  `/JES68K/BIT/VIRT68K.BIT`, type `mode netbsd` on the second serial port of J_PWR and wait for `OK loaded`. Copying alone is not enough once
  the flash holds a bitstream.
- **Never fit an SN74LVC1G79 as U_KEEPCLK.** It has the same pins, but its output is not inverted: it would not divide, and there would be
  no clock.

**The FPGA at power-on.** The 3.3 V supply is up about 5.5 ms before the FPGA's 1.1 V. U_LS3 and U_LS4 used to be switched on all the time, so
they drove the FPGA's address pins in that gap; I estimate 25 mA per pin pair. Lattice says about the left and right side of the chip that
neighbouring pins "present a low-impedance path" to each other in that state and that "care should be taken to limit current available to the A/B
and C/D pin pairs to avoid possible device damage" (FPGA-DS-02012-3.4, section 3.6). TI says of the enable pin of these shifters that it "must be tied
to VCCA through a pullup resistor and must not be enabled until VCCA and VCCB are fully ramped and stable" (SCES635B, section 11).

- **On the board:** R_LSOE_PU (10K to +3V3) keeps both chips off. Q_LSOE, a transistor (MMBT3904WT1G), switches them on 3 to 12 ms after the
  1.1 V is there; R_LSOE_B (10K) and C_LSOE (1 uF) make the delay. The CPU is still held in reset then.
- **R_DATA_OE is 1K, it was 4.7K.** It keeps the data chips U_LS1 and U_LS2 off until the FPGA runs. Before its 1.1 V is there, the FPGA pin on this
  line may draw up to 1 mA (table 3.5), and 4.7K could then let the two chips switch on.
- **Checked:** calculated for -10 to 70 degrees C with the tolerances of all parts, rule check, both checks. **Not checked: anything on
  hardware.** Stage 1 of `docs/05` measures the enable line.
- **Never fit an MMBT3906WT1G as Q_LSOE.** It has the same case but the opposite polarity: the two chips would never switch on.

## 4. Order form

**Settings, both boards:** single pieces; 5 boards; FR-4 TG150; 1.6 mm; 4/4 mil; 0.2 mm hole; solder mask **green** (matte black
cannot keep the mask between these pins); white print; ENIG; "Plugged vias with solder mask"; 1 oz outer and inner; no impedance
control. Motherboard 150 x 128 mm, 6 layers. Dock 118 x 68 mm, 4 layers. For Gerber files the form ignores the via option, so the
sentence in the text below is what counts.

**Assembly:** "Combo" if you send U2 or U_AMP yourself, otherwise "Turnkey"; top side; 1 or 2 boards in the first run; sensitive
components: yes; alternatives made in China: no; depanel: yes; "Number of X-ray test": as many as boards assembled.
Motherboard 88 unique parts, 350 SMD, 20 BGA/QFP, 8 through-hole. Dock 29, 65, 7, 1. Parts marked DNP are not counted.
Under BGA/QFP PCBWay counts chips with more than 16 pins, and SMD connectors and modules with more than 10.

The texts fit PCBWay's limits (600, 600 and 500 characters).

Motherboard, "Other special request":

```
SMT rails only on the two SHORT edges (128 mm), 5 mm wide, tab-routed with stamp holes, no V-cut, 3 fiducials + tooling holes. No rail or tab on the two long edges: HDMI will stick out 1 mm. Tabs on both sides only at 27-36 and 58-81 mm from the microSD edge. All 0.20 and 0.25 mm plated holes are vias: do not enlarge. 0.10 mm via ring and 4 mil gaps are intended. Plug all mask-covered vias with solder mask; leave vias in IC centre pads as drawn. Keep mask bridges between IC pins (0.2 mm gap). Your standard stackup, inner copper 1 oz, no impedance control. Ask before any change.
```

Motherboard, "Detailed information of assembly" (change "I supply U2, U_AMP." to what you really send):

```
Machine placed, SAC305, top side only. Fit the 8 THT parts marked POP (not in the CPL). Do not fit U1, U_FPU; keep their holes free of solder. J_HDMI, J_PWR, J_ACC: also solder all 4 shell legs. I supply U2, U_AMP. Positions, pin 1: top_assembly.pdf in ZIP (name inside a part counts). First send a placement drawing with pin 1 and polarity for my OK. Then build ONE board, send photos of both sides and X-rays of U2, U_RP, U_ETH, U_ETH1, U_AMP; wait for my OK. No substitutes without my OK. U_FL_FPGA, U_FL_RP: only W25Q128JVSIQ. U_LS6: LVC, not LVCH. U_BUCK33, U_BUCK11: never AP63203 or AP63205.
```

Motherboard, sensitive components:

```
LFE5U-85F (U2): MSL 3, bake before placement if the dry pack was opened. SC1510-A4 (U_RP): MSL not published, treat as MSL 3. SJ-3523-SMT (J_AUDIO): dry it if out of its bag for more than 6 hours. DM3AT-SF-PEJM5 (J_SD): max 250 C, no board washing, no immersion. EVQ-P7A01P (SW_RST, SW_MODE) and RMC20452T (U_BT): no board washing. RV-3028-C7 (U_RTC): crystal inside, no ultrasonic cleaning. Reflow peak at U2 235-245 C, 60-90 s above 217 C.
```

Dock, "Other special request":

```
SMT rails only on the two SHORT edges (68 mm), 5 mm wide, tab-routed with stamp holes, no V-cut, 3 fiducials + tooling holes. No rail or tab on the two long edges. Tabs on both sides only at 13-22 and 32-55 mm from the edge opposite the USB-C. All 0.20 and 0.25 mm plated holes are vias: do not enlarge. 0.10 mm via ring and 4 mil gaps are intended. Plug all mask-covered vias with solder mask; leave vias in the U4 centre pad as drawn. Keep mask bridges between IC pins (0.2 mm gap). Your standard stackup, inner copper 1 oz, no impedance control. Ask before any change.
```

Dock, "Detailed information of assembly":

```
Lead-free SAC305, machine placed, top side only. Fit J_SWD (THT, not in the CPL). Do not fit J_CART; keep its holes free of solder. J_USB: also solder all 4 shell legs. Positions and pin 1: see top_assembly.pdf in the ZIP (name inside a part counts). First send a placement drawing with pin 1 and polarity for my OK. Then build ONE board, send photos of both sides and X-rays of U4, and wait for my OK. No substitutes without my OK. U_LS_AUX: LVC, not LVCH. U_LATCH_M, U_LATCH_H: only AHCT574 or VHCT574. After assembly remove the rails and smooth the edges.
```

Dock, sensitive components:

```
SC1510-A4 (U4): MSL not published, treat as MSL 3, bake before placement if the dry pack was opened. EVQ-P7A01P (SW1, SW2): no board washing. Reflow peak 235-245 C, 60-90 s above 217 C.
```

In the assembly drawing the name **inside** a part counts. The outer names of L_RP and C_RP_DV, and of L1 and C7 on the dock, look swapped.
With the new places from 3.1 the outer names of L1 and C8 cover the name inside C7; harmless, because C7 and C8 are the same part.

**Deadlines.** PCBWay's quality page gives 5 working days for complaints, its return policy 14 days for returns and one month for
quality claims. Have ready before the boards arrive: multimeter, oscilloscope with a pulse-width trigger (100 MHz
recommended), 5 V supply with an adjustable current limit and a USB-C adapter for it (check its polarity first), JTAG programmer with single wires,
microSD card and test files. Its Chinese New Year dates, not final:
standard boards and assembly closed 4-7 February, advanced boards 1-12 February.

## 5. Pin check: every chip against its datasheet

`make test-hw` cannot prove that the wiring is right. It uses one outside source, KiCad's symbol for the FPGA. Everything else it compares
with names typed by the same author. With the two regulator resistors R_FB33_T and R_FB11_T exchanged on a copy (board, BOM and ZIP), which
would put about 3.3 V on the FPGA's 1.1 V core, it finds nothing wrong. Nor does it if the 1.1 V regulator is marked "do not fit"
everywhere, or if a quantity in the BOM is wrong. All three were tried again on 25 December with the new version.

The new check in `hardware/pin_audit/` closes that gap (start with its `README.md`):

```
python3 hardware/pin_audit/check_pins.py     # exit code 1 while there is a fault
python3 hardware/pin_audit/selftest.py       # plants mistakes in memory and counts what is noticed
```

| | Motherboard | Dock |
|---|---:|---:|
| Parts compared with the maker's document or the interface standard | 81 | 20 |
| Pins | 1591 | 389 |
| Resistors, capacitors and the like: value, order code, nets | 265 | 46 |
| Plain pin headers, no maker to compare with, reviewed by eye | 4 | 1 |
| Wrong connections | **0** | **0** besides the slot |
| Other faults on 23 December, all fixed | L_RP dot | slot mirrored, L1 dot |

`hardware/pin_audit/LEDGER.md` lists for each of these 101 parts which document, revision and page it was compared with. The check also
compares the pad positions of the chips and connectors with the datasheet, and both BOMs and placement files with the boards.

It now says PASS for both boards and has no order code to replace. The order codes of this report, alternates included, are approved in it.
Not approved are the parts you buy for yourself (both sockets, slot connector); keep those out of the scripts. After any other deliberate change of a net, value or order code, follow "After you change a board"
in the README; until then the check fails on purpose. It is not part of `make test-hw`.

How far to trust it: the pin tables were copied from the documents without sight of the board, and 35 of them were compared a second time
without a difference. The reviewers caught all 21 wiring errors planted for them. Three independent checkers then planted 204 mistakes in
copies of the files, and most of the gaps they found were closed. Both checks together still missed 9: six wrong texts beside a right
order code, a forgotten pin 1 dot, holes drilled too small, and a KiCad flag that does not reach the order files. The self-test plants
another 4,378 and misses none. On 25 December I planted 58 more around the new supply, the FPGA's capacitors, the clock circuit and the
power-on protection; each was caught by at least one of the two checks. `make test-hw` has fourteen new checks since then, among them: is the ZIP up to date, are the dots
at Y1, Y4, L_RP and the dock's L1 there, do KiCad's "do not fit" marks equal the BOM, is every part on the top side, does the CPU clock never
stop, do U_LS3 and U_LS4 wait for the FPGA's supply. A reviewer then found four mistakes in the clock lines of the FPGA code that neither `make test-hw` nor `make test-rtl` noticed. Both
are stricter now and catch them. `make test-rtl` also simulates the whole FPGA design now and catches seven more mistakes in its clock and reset lines.

Always run both checks. Parts that were turned or moved on the board, and a wrong footprint for an LED or a coil, are noticed only by
`make test-hw`; wrong nets, order codes and quantities mostly only by the pin check. Changes of the FPGA code need `make test-rtl` as well.

## 6. After ordering: firmware, FPGA code, tools

None of this holds up the boards. The first three rows matter before a CPU or a cartridge you care about is plugged in.

| Where | Problem | Change |
|---|---|---|
| Bitstream on the flash and the microSD card | One built before 25 December holds the CPU clock still for up to 15 ms at every start (3.2) | `make bitstream`, then write the new one to both: the first time by JTAG with empty sockets, later with `mode netbsd` (3.2) |
| Dock, slot supply | The slot got 5 V 15 ms before the control lines were driven; a battery save could be damaged | `dg64_bus.c` drives strobes high and /VRES low first, and holds them until the slot is discharged. **Done 28 December**, not tried on real hardware. |
| Dock, slot supply | The slot kept its 5 V after a failed probe, and after the cartridge was pulled | `dg64_dock.c` switches it off in both cases, and also when nobody has sent a command for a while. **Done 28 December**, not tried on real hardware. |
| `rtl/jes68k_virtio_net_mmio.v:136-137`, `rtl/jes68k_virtio_blk_sd.v:156` | 2-bit counters wrap round, so a good board would seem faulty. Network reception stops: in simulation 1 of 40 frames arrived. The disk stalls when 4 or 8 requests wait: 1 of 4 finished, the rest only after another request | `reg [31:0]` in all three lines: 40 of 40 and 4 of 4 |
| `tools/jes68k_cart_tool.py` | Was a stub that always reported success | Now talks to the dock: `ping`, `probe`, `dump`, `dump-ram`, `off`. **Done 28 December**, not tried on real hardware. |
| Dock, bank registers | Wrote $A030xx instead of $A130xx | `dg64_bus.c`. **Done 28 December**, not tried on real hardware. |
| Dock, header and button | Refused headers that start with a space; the ACTION button did nothing | ` SEGA` is accepted, ACTION switches the slot off. **Done 28 December**, not tried on real hardware. |
| `rtl/jes68k_ecp5_top.v:637` | Audio output is constant silence, so a good board seems faulty | Add a test tone |
| `rtl/jes68k_eth_rmii_mac.v:19`, `rtl/jes68k_virt68k_eth_soc.v:14` | Network chips may come out of reset too early | `PHY_RST_CYCLES = 1000000` |
| `rtl/jes68k_sdram_ctrl.v:171-178` | 2 refresh cycles at start instead of 8 | Send 8 |
| Motherboard `main_pico.c:303, 615, 634, 183-185, 256-258` | Short low pulse on select lines and PROGRAM_N; IPC_CS_N driven against an empty FPGA | `gpio_put` before `gpio_set_dir`; return early in `hw_ipc_cs` while DONE is low |
| `rtl/jes68k_ecp5_top.v:534, 579` | Fixed network addresses | Only matters with two motherboards on one network |

## 7. The other documents

`docs/04`, `docs/05`, `ARCHITECTURE.md`, `JTAG.md` and `PRE_ORDER_CHECKS.md` were corrected on 25 December and agree with the boards and the code. After a later
change of an order code, look for the old one:
`grep -rnF 'OLD-CODE' --include='*.md' --include='*.py' --include='*.v' --exclude-dir=pin_audit .`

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
- PCBWay was not contacted: price class, stock, export rule, plugging of vias 0.09 mm from pads and the placement drawing are its answers to give.
- Stock partly comes from the aggregator OEMsTrade and changes daily.
- The new clock circuit and the FPGA's power-on protection were simulated and calculated, never built.
- Supply noise, signal levels, temperatures and radio range can only be measured on a finished board.
- If you change anything else on the dock before routing, Freerouting gives another result. `make test-hw` decides whether it is good.

## Sources

- Slot: [Sega Genesis II service manual](https://consolemods.org/wiki/images/b/b5/Sega_Genesis_Model_2_VA0_Service_Manual.pdf), [Plutiedev cartridge slot](https://plutiedev.com/cartridge-slot)
- Inductor and regulator: [RP2350 datasheet](https://datasheets.raspberrypi.com/rp2350/rp2350-datasheet.pdf), [Hardware design with RP2350](https://datasheets.raspberrypi.com/rp2350/hardware-design-with-rp2350.pdf)
- U_CLK50: [onsemi notice](https://farnell.com/datasheets/4385454.pdf)
- CPU clock: [MC68030 User's Manual](https://www.nxp.com/docs/en/reference-manual/MC68030UM.pdf), sections 7.8 and 13.1;
  [Motorola M68000 family FAQ](https://retrocdn.net/images/b/ba/M68000_Family_FAQs.pdf), PDF pages 10, 11 and 24
- Home-built devices: [47 CFR 15.23](https://www.law.cornell.edu/cfr/text/47/15.23)
- Level shifters: [TI SN74LVCH16T245](https://www.ti.com/lit/ds/symlink/sn74lvch16t245.pdf), SCES635B, section 11
- FPGA at power-on: Lattice FPGA-DS-02012-3.4, sections 3.5 and 3.6 ([ECP5 family data sheet](https://www.latticesemi.com/view_document?document_id=50461)); transistor: [onsemi MMBT3904WT1](https://www.onsemi.com/pdf/datasheet/mmbt3904wt1-d.pdf)
- PCBWay: [terms](https://www.pcbway.com/terms_service.html), [returns](https://www.pcbway.com/return_policy.html), [quality](https://www.pcbway.com/oem/quality-control.html), [New Year closure](https://www.pcbway.com/blog/News/Holiday_Schedule_of_Chinese_New_Year_2027_4665fdf4.html), [capabilities](https://www.pcbway.com/capabilities.html), [mask bridges](https://www.pcbway.com/helpcenter/soldermask_issues/Soldermask_bridge.html), [rails](https://www.pcbway.com/helpcenter/ordering_parameter_instruction/Board_type.html), [photos after assembly](https://www.pcbway.com/helpcenter/checkingorders/How_to_ensure_correctness_of_assembly_boards_.html)
- All pin tables: `sources` in each file of `hardware/pin_audit/datasheet_pins/`
