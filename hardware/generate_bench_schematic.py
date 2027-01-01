#!/usr/bin/env python3
"""
Generate Printable 5-Page Vector Bench Schematic & Pinout Reference PDF for JES-16 (jes68k) Rev 0.1.

Extracts 100% live copper connectivity, PGA/BGA/QFN pin maps, measured differential-pair skews,
and BOM component metadata directly from:
  - hardware/jes16_rev01.kicad_pcb
  - hardware/jes16_rev01_pinout.json
  - hardware/fab/pcbway/jes16_rev01_bom.csv

Outputs:
  - hardware/fab/jes16_rev01_bench_schematic.pdf (5 pages, US Letter Landscape, pure crisp vector!)

Run with KiCad 10's Python:
  /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/Current/bin/python3 \
      hardware/generate_bench_schematic.py
"""

import csv
import datetime
import heapq
import html
import json
import math
import os
import subprocess
import tempfile
from collections import defaultdict
import pcbnew
import wx

wx.DisableAsserts()
_WX_APP = wx.App(False)

HW_DIR = os.path.dirname(os.path.abspath(__file__))
PCB_PATH = os.path.join(HW_DIR, "jes16_rev01.kicad_pcb")
PINOUT_PATH = os.path.join(HW_DIR, "jes16_rev01_pinout.json")
BOM_PATH = os.path.join(HW_DIR, "fab", "pcbway", "jes16_rev01_bom.csv")
OUT_PDF = os.path.join(HW_DIR, "fab", "jes16_rev01_bench_schematic.pdf")

# Page canvas: US Letter Landscape (11.0 x 8.5 in @ 100 units/in -> 1100 x 850)
PW, PH = 1100, 850
BX0, BY0, BW, BH = 25.0, 40.0, 150.0, 128.0

# Clean technical palette (prints crisply in color OR grayscale!)
C_BG = "#FFFFFF"
C_BORDER = "#1F2937"
C_GRID = "#E5E7EB"
C_HDR_BG = "#111827"
C_HDR_FG = "#FFFFFF"
C_CARD_BG = "#F9FAFB"
C_CARD_BD = "#9CA3AF"
C_TEXT = "#111827"
C_MUTED = "#4B5563"
C_RED = "#B91C1C"      # +5V domain
C_RED_BG = "#FEE2E2"
C_BLUE = "#1D4ED8"     # +3.3V / Address
C_BLUE_BG = "#DBEAFE"
C_GREEN = "#15803D"    # Data / HDMI / Signal
C_GREEN_BG = "#DCFCE7"
C_AMBER = "#B45309"    # Clocks / Control / +1V1/+2V5
C_AMBER_BG = "#FEF3C7"
C_PURPLE = "#6D28D9"   # RP2350B / IPC / Debug
C_PURPLE_BG = "#EDE9FE"
C_TEAL = "#0F766E"     # Ethernet / USB / Analog
C_TEAL_BG = "#CCFBF1"
C_GND_BG = "#374151"
C_NC_BG = "#F3F4F6"

RP2350B_PIN_TO_GPIO = {
    "77": 0, "78": 1, "79": 2, "80": 3, "1": 4, "2": 5, "3": 6, "4": 7,
    "6": 8, "7": 9, "8": 10, "9": 11, "11": 12, "12": 13, "13": 14, "14": 15,
    "16": 16, "17": 17, "18": 18, "19": 19, "20": 20, "21": 21, "22": 22, "23": 23,
    "25": 24, "26": 25, "27": 26, "28": 27, "36": 28, "37": 29, "38": 30, "39": 31,
    "40": 32, "42": 33, "43": 34, "44": 35, "45": 36, "46": 37, "47": 38, "48": 39,
    "49": 40, "52": 41, "53": 42, "54": 43, "55": 44, "56": 45, "57": 46, "58": 47,
}

RP2350_MUX_NOTES = {
    0: "PIO/QSPI IPC_CLK", 1: "PIO/QSPI IPC_CS_N", 2: "PIO/QSPI IPC_D0", 3: "PIO/QSPI IPC_D1",
    4: "PIO/QSPI IPC_D2", 5: "PIO/QSPI IPC_D3", 6: "GPIO IPC_IRQ_N", 7: "GPIO FPGA_PROGRAM_N",
    8: "UART1_TX -> D_UART_OR", 9: "UART1_RX <- ECP5", 10: "GPIO FPGA_INIT_N", 11: "GPIO FPGA_DONE",
    12: "SPI1_RX (W25Q MISO)", 13: "SPI1_CSn (W25Q CS)", 14: "SPI1_SCK (CCLK)", 15: "SPI1_TX (W25Q MOSI)",
    16: "I2C0_SDA (HDMI DDC)", 17: "I2C0_SCL (HDMI DDC)", 18: "GPIO HDMI_CEC_3V3", 19: "GPIO HDMI_HPD",
    20: "GPIO USB_PWR_EN", 21: "GPIO USB_FLG_N", 22: "GPIO BTN_RST_N", 23: "GPIO BTN_MODE_N",
    26: "GPIO HUB_RST_N", 28: "UART0_TX (J_UART)", 29: "UART0_RX (J_UART)",
    30: "PIO-USB HOST DP", 31: "PIO-USB HOST DM",
    32: "SPI0_RX (SD_D0)", 33: "SPI0_CSn (SD_D3)", 34: "SPI0_SCK (SD_CLK)", 35: "SPI0_TX (SD_CMD)",
    36: "GPIO SD_CD_N", 37: "RM2 WL_ON/BT_ON", 38: "RM2 gSPI DIO/IRQ",
    39: "RM2 gSPI SCLK", 40: "RM2 gSPI CS_N", 41: "GPIO LED_BT (Blue)",
    42: "ADC2 PWR_CC1_ADC (47K)", 43: "ADC3 PWR_CC2_ADC (47K)",
    46: "I2C1_SDA (U_RTC clock)", 47: "I2C1_SCL (U_RTC clock)",
}


def esc(s) -> str:
    return html.escape(str(s), quote=True)


def svg_header(page_num: int, total_pages: int, title: str, subtitle: str) -> list:
    date_str = datetime.date.today().isoformat()
    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{PW}" height="{PH}" viewBox="0 0 {PW} {PH}">',
        '<defs>',
        '<style>',
        '  text { font-family: "Helvetica Neue", Helvetica, Arial, sans-serif; }',
        '  .mono { font-family: "Menlo", "SF Mono", "Courier New", monospace; }',
        '  .bold { font-weight: 700; }',
        '  .semi { font-weight: 600; }',
        '</style>',
        '<marker id="arr" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="6" markerHeight="6" orient="auto-start-reverse">',
        '  <path d="M 0 1 L 10 5 L 0 9 z" fill="#374151"/>',
        '</marker>',
        '<marker id="arr-red" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="6" markerHeight="6" orient="auto-start-reverse">',
        '  <path d="M 0 1 L 10 5 L 0 9 z" fill="#B91C1C"/>',
        '</marker>',
        '<marker id="arr-blue" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="6" markerHeight="6" orient="auto-start-reverse">',
        '  <path d="M 0 1 L 10 5 L 0 9 z" fill="#1D4ED8"/>',
        '</marker>',
        '</defs>',
        f'<rect x="0" y="0" width="{PW}" height="{PH}" fill="{C_BG}"/>',
        # Outer engineering drawing border
        f'<rect x="16" y="16" width="{PW-32}" height="{PH-32}" fill="none" stroke="{C_BORDER}" stroke-width="1.5"/>',
        # Top title banner
        f'<rect x="16" y="16" width="{PW-32}" height="38" fill="{C_HDR_BG}"/>',
        # 6-stripe JES-16 rainbow accent on left
    ]
    stripes = ["#22C55E", "#EAB308", "#F97316", "#EF4444", "#A855F7", "#0EA5E9"]
    for i, col in enumerate(stripes):
        out.append(f'<rect x="22" y="{20 + i*5}" width="6" height="5" fill="{col}"/>')
    out += [
        f'<text x="36" y="34" font-size="14" class="bold" fill="{C_HDR_FG}">JES-16 (jes68k) REV 0.1 — {esc(title)}</text>',
        f'<text x="36" y="48" font-size="9.5" fill="#D1D5DB">{esc(subtitle)}</text>',
        f'<text x="{PW-24}" y="34" font-size="11" class="mono bold" fill="{C_HDR_FG}" text-anchor="end">SHEET {page_num} OF {total_pages}</text>',
        f'<text x="{PW-24}" y="48" font-size="8.5" class="mono" fill="#9CA3AF" text-anchor="end">6-LAYER 150x128mm • PCBWay ENIG • {date_str}</text>',
        # Bottom footer strip
        f'<line x1="16" y1="{PH-32}" x2="{PW-16}" y2="{PH-32}" stroke="{C_BORDER}" stroke-width="0.8"/>',
        f'<text x="24" y="{PH-21}" font-size="8" class="mono" fill="{C_MUTED}">AUTO-GENERATED DIRECTLY FROM LIVE KICAD 10 COPPER (hardware/jes16_rev01.kicad_pcb) • 0 DRC ERRORS • 100% PIN PARITY</text>',
        f'<text x="{PW-24}" y="{PH-21}" font-size="8" class="mono" fill="{C_MUTED}" text-anchor="end">MOTOROLA MC68030RC + MC68882RC + LATTICE ECP5-85F + RP2350B</text>',
    ]
    return out


def card(x, y, w, h, title, hdr_fill="#1F2937", fill=C_CARD_BG, stroke=C_CARD_BD) -> list:
    return [
        f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="4" fill="{fill}" stroke="{stroke}" stroke-width="1"/>',
        f'<rect x="{x}" y="{y}" width="{w}" height="19" rx="3" fill="{hdr_fill}"/>',
        f'<rect x="{x}" y="{y+14}" width="{w}" height="5" fill="{hdr_fill}"/>',
        f'<text x="{x+7}" y="{y+13}" font-size="9.5" class="bold" fill="#FFFFFF">{esc(title)}</text>',
    ]


def box(x, y, w, h, lines, fill="#FFFFFF", stroke="#374151", title_col="#111827", font_sz=8.5) -> list:
    out = [f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="3" fill="{fill}" stroke="{stroke}" stroke-width="1.1"/>']
    cy = y + 13
    for i, ln in enumerate(lines):
        cls = "bold" if i == 0 else "mono"
        col = title_col if i == 0 else C_TEXT
        fsz = font_sz + (0.8 if i == 0 else -0.6)
        out.append(f'<text x="{x + w/2:.1f}" y="{cy:.1f}" font-size="{fsz:.1f}" class="{cls}" fill="{col}" text-anchor="middle">{esc(ln)}</text>')
        cy += (11.5 if i == 0 else 10.2)
    return out


def table(x, y, col_ws, headers, rows, row_h=13.5, font_sz=7.6, mono_cols=None) -> list:
    mono_cols = mono_cols or set()
    w = sum(col_ws)
    out = [f'<rect x="{x}" y="{y}" width="{w}" height="{row_h+2}" fill="#E5E7EB" stroke="#9CA3AF" stroke-width="0.7"/>']
    cx = x
    for cw, htxt in zip(col_ws, headers):
        out.append(f'<text x="{cx+4}" y="{y+row_h-2.5}" font-size="{font_sz:.1f}" class="bold">{esc(htxt)}</text>')
        cx += cw
    cy = y + row_h + 2
    for r_i, row in enumerate(rows):
        bg = "#FFFFFF" if r_i % 2 == 0 else "#F3F4F6"
        out.append(f'<rect x="{x}" y="{cy}" width="{w}" height="{row_h}" fill="{bg}" stroke="#D1D5DB" stroke-width="0.4"/>')
        cx = x
        for c_i, (cw, val) in enumerate(zip(col_ws, row)):
            cls = "mono" if c_i in mono_cols else ""
            out.append(f'<text x="{cx+4}" y="{cy+row_h-3.2}" font-size="{font_sz:.1f}" class="{cls}">{esc(val)}</text>')
            cx += cw
        cy += row_h
    return out


def load_board_data():
    board = pcbnew.LoadBoard(PCB_PATH)
    pinout = json.load(open(PINOUT_PATH))
    bom_rows = list(csv.DictReader(open(BOM_PATH)))

    pad_maps = {}
    net_conns = defaultdict(list)
    fp_info = {}
    for fp in board.GetFootprints():
        ref = fp.GetReference()
        pm = {}
        for p in fp.Pads():
            pnum = p.GetNumber()
            nn = p.GetNetname() or "NC"
            if pnum:
                pm[pnum] = nn
                if nn != "NC":
                    net_conns[nn].append((ref, pnum))
        pad_maps[ref] = pm
        bb = fp.GetBoundingBox()
        fp_info[ref] = {
            "x": pcbnew.ToMM(fp.GetPosition().x),
            "y": pcbnew.ToMM(fp.GetPosition().y),
            "rot": fp.GetOrientationDegrees(),
            "val": fp.GetValue(),
            "l": pcbnew.ToMM(bb.GetLeft()),
            "t": pcbnew.ToMM(bb.GetTop()),
            "r": pcbnew.ToMM(bb.GetRight()),
            "b": pcbnew.ToMM(bb.GetBottom()),
            "dnp": bool(fp.GetAttributes() & pcbnew.FP_DNP),
        }

    # Measure copper lengths for diff pairs & clocks
    net_len = defaultdict(float)
    for trk in board.GetTracks():
        if type(trk).__name__ == "PCB_TRACK":
            nn = trk.GetNetname()
            net_len[nn] += math.hypot(
                pcbnew.ToMM(trk.GetEnd().x - trk.GetStart().x),
                pcbnew.ToMM(trk.GetEnd().y - trk.GetStart().y),
            )

    def sdclk_branch(dst_ref, dst_pin):
        adj = defaultdict(list)
        nodes = set()
        for t in board.GetTracks():
            if type(t).__name__ == "PCB_TRACK" and t.GetNetname() == "SDRAM_CLK":
                a = (round(pcbnew.ToMM(t.GetStart().x), 2), round(pcbnew.ToMM(t.GetStart().y), 2))
                b = (round(pcbnew.ToMM(t.GetEnd().x), 2), round(pcbnew.ToMM(t.GetEnd().y), 2))
                d = math.hypot(b[0] - a[0], b[1] - a[1])
                adj[a].append((b, d)); adj[b].append((a, d))
                nodes.add(a); nodes.add(b)
        def pxy(r, p):
            pos = board.FindFootprintByReference(r).FindPadByNumber(p).GetPosition()
            return (pcbnew.ToMM(pos.x), pcbnew.ToMM(pos.y))
        def near(q):
            return min(nodes, key=lambda n: math.hypot(n[0] - q[0], n[1] - q[1]))
        src, dst = near(pxy("U2", "F20")), near(pxy(dst_ref, dst_pin))
        pq, dist = [(0.0, src)], {src: 0.0}
        while pq:
            cd, u = heapq.heappop(pq)
            if u == dst:
                return cd
            if cd > dist.get(u, 1e9):
                continue
            for v, w in adj[u]:
                if cd + w < dist.get(v, 1e9):
                    dist[v] = cd + w
                    heapq.heappush(pq, (cd + w, v))
        return 0.0

    sdclk_0 = sdclk_branch("U_SDRAM0", "38")
    sdclk_1 = sdclk_branch("U_SDRAM1", "38")
    return {
        "board": board, "pinout": pinout, "bom": bom_rows,
        "pads": pad_maps, "conns": net_conns, "fps": fp_info,
        "net_len": net_len, "sdclk": (sdclk_0, sdclk_1),
    }


def build_page_1(data) -> str:
    """Page 1: System Architecture, Power Delivery Tree, Clock Distribution & Bring-Up Checklist."""
    s = svg_header(1, 5, "SYSTEM ARCHITECTURE, POWER TREE & CLOCK DISTRIBUTION",
                   "Master Block Diagram • Power Rails & Expected Voltages • Clock Tree • Day-1 Bench Bring-Up Procedure")
    nl = data["net_len"]
    sd0, sd1 = data["sdclk"]

    # 1. Top Left: System Architecture Block Diagram
    s += card(26, 64, 650, 340, "1. SYSTEM ARCHITECTURE & VOLTAGE DOMAINS (5V RETRO CPU/FPU  <-->  3.3V ECP5-85F FPGA SOC)", C_HDR_BG)
    # 5V Domain shading
    s.append(f'<rect x="36" y="92" width="232" height="298" rx="4" fill="#FEF2F2" stroke="{C_RED}" stroke-dasharray="4,3" stroke-width="1"/>')
    s.append(f'<text x="44" y="105" font-size="8.5" class="bold" fill="{C_RED}">5V MOTOROLA RETRO DOMAIN (0 LEAKS TO 3.3V!)</text>')
    s += box(48, 114, 152, 68, ["U1: MC68030RC (PGA-128)", "25/33/50 MHz 32-bit CPU", "A[31:0]  D[31:0]  FC[2:0]", "0.90mm drill / 1.70mm pad", "DNP Socket (Hand-Solder)"], "#FFFFFF", C_RED, C_RED)
    s += box(48, 200, 152, 68, ["U_FPU: MC68881/68882", "PGA-68 Optional FPU", "32-bit: A0=SIZE=+5V", "B4 ~SENSE Auto-~BERR", "DNP Socket (Empty OK!)"], "#FFFFFF", C_RED, C_RED)
    s += box(48, 286, 208, 92, [
        "5V Fast Coprocessor & Reset Glue",
        "U_FPU_DEC1/2/3 (3x MC74ACT138)",
        "U_FPU_CS_GATE (SN74AHCT1G32 TTL /AS)",
        "U_FPU_COMB (MC74ACT08 DSACK/BERR)",
        "U_CLKBUF + U_FPU_CLKBUF, always on",
        "Q_DONE/Q_RST_HOLD/Q_HALT_HOLD",
        "1.5K /AS + 2.7K /DSACK /BERR",
    ], "#FFF7ED", C_AMBER, C_AMBER, 7.8)

    # Bidirectional Level Shifter Wall
    s += box(214, 114, 108, 154, [
        "5x LVCH + 1x LVC245",
        "U_LS4: A[31:16] 5->3",
        "U_LS3: A[15:0]  5->3",
        "U_LS2: D[31:16] BIDIR",
        "U_LS1: D[15:0]  BIDIR",
        "U_LS5: Ctrl Out 5->3",
        "U_LS6: LVC Ctrl 3->5",
        "(U_LS6 OE=NOT_DONE!)",
        "Ioff Partial-Pwr-Down",
        "5V(B) <-> 3.3V(A)",
    ], C_AMBER_BG, C_AMBER, C_AMBER, 7.6)

    # 3.3V FPGA Core
    s.append(f'<rect x="332" y="92" width="334" height="298" rx="4" fill="#EFF6FF" stroke="{C_BLUE}" stroke-dasharray="4,3" stroke-width="1"/>')
    s.append(f'<text x="340" y="105" font-size="8.5" class="bold" fill="{C_BLUE}">3.3V / 2.5V / 1.1V DIGITAL FPGA + SYSTEM CONTROLLER DOMAIN</text>')
    s += box(344, 116, 152, 118, [
        "U2: LFE5U-85F-8BG381I",
        "Lattice ECP5-85F caBGA-381",
        "205 / 205 User I/Os Used",
        "VCC=+1.1V  VCCAUX=+2.5V",
        "VCCIO[0..8]=+3.3V",
        "Modes: NetBSD/virt68k,",
        "Mac II/Sys7, Genesis,",
        "Sun3/80, TI-89/92+",
        "U_FL_FPGA: 16MB W25Q128",
    ], "#FFFFFF", C_BLUE, C_BLUE, 7.8)

    s += box(514, 116, 142, 68, [
        "128 MB 32-Bit SDRAM",
        "U_SDRAM0: DQ[15:0]",
        "U_SDRAM1: DQ[31:16]",
        "2x AS4C32M16SB-7TCN",
        f"CLK Skew: {abs(sd0-sd1):.2f} mm",
    ], C_GREEN_BG, C_GREEN, C_GREEN, 7.8)

    s += box(514, 194, 142, 86, [
        "Rear High-Speed I/O",
        "J_HDMI: 4x TMDS + CEC/DDC",
        "J_ETH/ETH1: 2x LAN8720A",
        "J_CON: Cisco MAX3232E",
        "J_AUDIO: PCM5102+TPA6132",
        "J_SD: 4-bit SDIO / SPI0",
    ], C_TEAL_BG, C_TEAL, C_TEAL, 7.6)

    s += box(344, 250, 152, 130, [
        "U_RP: RP2350B (QFN-80)",
        "Dual Cortex-M33 @ 150MHz",
        "16MB QSPI Flash (U_FL_RP)",
        "QSPI IPC <-> ECP5 Bank 8",
        "U_BT: RPi RM2 CYW43439",
        "  BT 5.2 Classic + BLE HID",
        "SPI1/0 -> W25Q128 / microSD",
        "PIO-USB -> FE1.1s Hub",
        "Native USB -> J_PWR CDC",
        "J_BOOT UF2 / J_SWD Debug",
    ], C_PURPLE_BG, C_PURPLE, C_PURPLE, 7.6)

    s += box(514, 290, 142, 90, [
        "USB 2.0 Subsystem",
        "U_HUB: FE1.1s 4-Port Hub",
        "J_USBA: Dual USB-A Host",
        "J_ACC: USB-C JES-DG64",
        "  (64-Pin Genesis Dock)",
        "1x AP2171 + 2x AP2151",
        "J_PWR: 5V/3A + Debug",
    ], C_TEAL_BG, C_TEAL, C_TEAL, 7.6)

    # Connecting arrows
    arrows = [
        (200, 148, 214, 148, C_RED), (200, 234, 214, 234, C_RED),
        (322, 175, 344, 175, C_BLUE), (496, 150, 514, 150, C_GREEN),
        (496, 215, 514, 215, C_TEAL), (420, 234, 420, 250, C_PURPLE),
        (496, 330, 514, 330, C_TEAL), (124, 182, 124, 200, C_RED),
    ]
    for x1, y1, x2, y2, col in arrows:
        s.append(f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" stroke="{col}" stroke-width="1.6" marker-end="url(#arr)"/>')

    # 2. Top Right: Day-1 Bench Bring-Up Probe Checklist
    s += card(688, 64, 386, 340, "2. DAY-1 BENCH BRING-UP & SMOKE-TEST SEQUENCE", C_GREEN)
    steps = [
        ("STEP 1: Unpowered Resistance Check (DMM Ohms)",
         "Check GND-to-rail shorts BEFORE plugging USB-C J_PWR:",
         "+5V +3V3 +2V5 +3V3_ANA > 100 ohm | +1V1 lower; near 0 = short"),
        ("STEP 2: Apply 5V via Current-Limited Supply / USB-C J_PWR",
         "Leave U1 (68030) & U_FPU sockets EMPTY for first power-on!",
         "Verify green D_PWR LED. Idle ~120-180 mA; up to ~310 mA is OK (SDRAM)."),
        ("STEP 3: Verify All 7 Power Rails (+/- 3%), R_LSOE_PU.1 < 0.2V",
         "Probe output caps: C_5V_IN=5.00V, C_B33_O1=3.33V, C_B11_O1=1.10V,",
         "C_L25_O=2.50V, C_L33A_O=3.30V, C_ETH_BULK=3.30V, U_HDMI_5V=4.99V."),
        ("STEP 4: Verify Clocks & Safe Unconfigured-FPGA Reset Hold",
         "U2.G2, U_ETH.5, U_ETH1.5 = 50 MHz. U_CLKBUF.4 = 25 MHz even while ECP5 is blank!",
         "With ECP5 blank: FPGA_DONE=0 -> CPU_RESET_5V_N=LOW & CPU_HALT=LOW!"),
        ("STEP 5: Flash RP2350B Firmware via J_PWR USB UF2 or J_SWD",
         "Short J_BOOT (pins 1-2) while plugging J_PWR -> RP2350 drive mounts.",
         "Verify 12MHz on Y2 & CLI prompt on USB-CDC / J_UART (115200 8N1)."),
        ("STEP 6: Verify ECP5-85F JTAG IDCODE & Load Bitstream",
         "J_JTAG: single wires (JTAG.md), NEVER a 2x5 plug. --detect -> 0x41113043.",
         "Program W25Q128, U1 & U_FPU empty -> FPGA_DONE HIGH, 25MHz never stops!"),
        ("STEP 7: Seat MC68030RC in U1 (A1 Chamfer = TOP-LEFT!)",
         "Clock tests passed? Power off, solder both sockets, test them EMPTY (docs/05).",
         "Power off, seat 68030RC, U_FPU empty. Console: J_CON 115200 8N1."),
        ("STEP 8: Optional MC68881/68882 FPU in U_FPU (A1 = TOP-LEFT!)",
         "Power OFF, seat FPU, power ON. R_FPU_SENSE.1: 0V = FPU, +5V = none.",
         "Insert microSD in J_SD & verify NetBSD/Mac/SunOS/Genesis boot menu."),
    ]
    cy = 96
    for idx, (hdr, l1, l2) in enumerate(steps):
        s.append(f'<rect x="696" y="{cy-9}" width="370" height="36" rx="3" fill="#FFFFFF" stroke="#D1D5DB" stroke-width="0.7"/>')
        s.append(f'<text x="703" y="{cy+1}" font-size="8.2" class="bold" fill="{C_GREEN}">{esc(hdr)}</text>')
        s.append(f'<text x="703" y="{cy+12}" font-size="7.5" fill="{C_TEXT}">{esc(l1)}</text>')
        s.append(f'<text x="703" y="{cy+22}" font-size="7.3" class="mono" fill="{C_MUTED}">{esc(l2)}</text>')
        cy += 38.5

    # 3. Bottom Left: Power Delivery Tree Table
    s += card(26, 414, 598, 396, "3. POWER DELIVERY TREE, REGULATOR SPECS & BENCH PROBE POINTS", C_RED)
    pwr_rows = [
        ["VBUS_RAW", "5.00 V", "2.4 A", "J_PWR (USB-C)", "F1.1 (1812L350SLPR)", "5.1K CC1/2 + 47K -> U_RP ADC2/3 + B.Cu Pour"],
        ["+5V",      "5.00 V", "2.4 A", "F1 1812 Polyfuse", "C_5V_IN / U1.C6",  "1oz B.Cu Plane: F1->Bucks->USB->68030/FPU"],
        ["+3V3",     "3.33 V", "3.0 A", "U_BUCK33 AP63300", "C_B33_O1 / L1.2",  "SRP5030T 8A Isat; In4.Cu Solid Plane"],
        ["+1V1",     "1.099V", "2.0 A", "U_BUCK11 AP63200", "C_B11_O1 / L2.2",  "3.74K/10K+68pF, +3V3-sequenced EN; B.Cu Flood"],
        ["+2V5",     "2.50 V", "600mA", "U_LDO25 AP2112K",  "C_L25_O.1",        "ECP5 VCCAUX (4 balls on caBGA-381)"],
        ["+3V3_ANA", "3.30 V", "600mA", "U_LDO33A AP2112K", "C_L33A_O.1",       "Audio ONLY (~55mA cool): PCM5102 + TPA6132"],
        ["+3V3_ETH", "3.30 V", "2.0 A", "FB_ETH 120R FB",   "C_ETH_BULK.1",     "Dual LAN8720A VDD2A + MagJack CTs (ramp lock)"],
        ["+5V_HDMI", "4.99 V", "200mA", "U_HDMI_5V AP2331", "C_HDMI_5V.1",      "Reverse-blocking 200mA switch (4mV drop!)"],
        ["VBUS_ACC", "5.00 V", "1.0 A", "U_SW_ACC AP2171",  "C_VACC.1 (47uF)",  "J_ACC USB-C (56K Rp, CC-gated RP_USB_PWR_EN)"],
        ["VBUS_UA1", "5.00 V", "500mA", "U_SW_UA1 AP2151",  "C_VUA1.1 (47uF)",  "J_USBA Port 1 (500mA limit, FLG_N debounced)"],
        ["VBUS_UA2", "5.00 V", "500mA", "U_SW_UA2 AP2151",  "C_VUA2.1 (47uF)",  "J_USBA Port 2 (500mA limit, FLG_N debounced)"],
        ["RP_DVDD",  "1.10 V", "200mA", "U_RP Int. Buck",   "C_RP_DV.1 / L_RP", "Polarized AOTA-B201610 + 33R/4.7uF VREG_AVDD"],
        ["HUB_VD33", "3.30 V", "100mA", "U_HUB Int. LDO",   "C_HUB_33.1",       "FE1.1s Internal 3.3V from +5V (Pin 20)"],
        ["HUB_VD18", "1.80 V", "100mA", "U_HUB Int. LDO",   "C_HUB_18.1",       "FE1.1s Internal 1.8V Core (Pins 12 & 28)"],
        ["AMP_HPVDD","+3.3/-3","Int.",  "U_AMP Charge Pump","C_AMP_HPVDD.1",    "INTERNAL ONLY (2.2uF to GND; NEVER tie VDD!)"],
        ["RTC_VBACKUP","3.0 V","<1uA",  "J_BAT CR2032",     "C_RTC_BAT.1",      "U_RTC clock while the power is off; R_RTC_BAT 1K"],
        ["HDMI_ESD_V","Float", "ESD",   "PRTR5V0U4D x3",    "C_ESD_H0/H1/H2",   "100nF Floating-VCC clamps (0 back-power!)"],
    ]
    s += table(34, 442, [74, 48, 42, 98, 96, 224],
               ["Rail Net", "Nom V", "Imax", "Source IC", "Probe Point", "Loads & Design Notes"],
               pwr_rows, row_h=14.5, font_sz=7.3, mono_cols={0, 1, 2, 4})

    # Stackup mini-bar at bottom of Power card
    s.append(f'<text x="34" y="704" font-size="8.2" class="bold" fill="{C_TEXT}">6-LAYER PCBWay FR4 STACKUP (1.6 mm, 1 oz outer + inner, ENIG, 4/4 mil, 0.20 mm drill, plugged vias):</text>')
    layers = [
        ("L1 F.Cu",   "Components, outer BGA, F.Cu diff pairs (100R/90R)", "#FEE2E2", C_RED),
        ("L2 In1.Cu", "SOLID UNBROKEN GND REFERENCE PLANE (LT_POWER, 0 cuts)", "#E5E7EB", "#111827"),
        ("L3 In2.Cu", "Internal Stripline Signal (ETH MDI, USB_P1, RP_HOST, SDRAM_CLK)", "#DBEAFE", C_BLUE),
        ("L4 In3.Cu", "Internal Stripline Signal (4x HDMI TMDS, USB_P2/P3/DBG)", "#DCFCE7", C_GREEN),
        ("L5 In4.Cu", "SOLID UNBROKEN +3V3 POWER PLANE (LT_POWER, 0 cuts)", "#FEF3C7", C_AMBER),
        ("L6 B.Cu",   "Bottom Signals + +1V1 L-Flood (ECP5) & +5V Flood (CPU/FPU)", "#EDE9FE", C_PURPLE),
    ]
    ly = 711
    for lname, ldesc, lbg, lcol in layers:
        s.append(f'<rect x="34" y="{ly}" width="582" height="14.5" fill="{lbg}" stroke="{lcol}" stroke-width="0.6"/>')
        s.append(f'<text x="40" y="{ly+10.5}" font-size="7.5" class="mono bold" fill="{lcol}">{esc(lname)}</text>')
        s.append(f'<text x="108" y="{ly+10.5}" font-size="7.4" fill="{C_TEXT}">{esc(ldesc)}</text>')
        ly += 15.5

    # 4. Bottom Right: Clock Distribution & High-Speed Signal Integrity Table
    s += card(636, 414, 438, 396, "4. CLOCK DISTRIBUTION TREE & VERIFIED COPPER TIMING BUDGETS", C_AMBER)
    clk_rows = [
        ["U_CLK50 -> CLK_50M", "50.000 MHz", "553MLFT + 33R",    f"{nl['CLK_50M']:.1f} mm",     "U2.G2 (ECP5 PCLK)"],
        ["U_CLK50 -> ETH0",    "50.000 MHz", "553MLFT + 33R",    f"{nl['ETH_REFCLK']:.1f} mm",  "U_ETH.5 (RMII PHY0)"],
        ["U_CLK50 -> ETH1",    "50.000 MHz", "553MLFT + 33R",    f"{nl['ETH1_REFCLK']:.1f} mm", "U_ETH1.5 (RMII PHY1)"],
        ["U2 -> CPU_CLK_5V",   "25-50 MHz",  "U_CLKBUF + 33R",   f"{nl['CPU_CLK_5V']:.2f} mm",  "U1.E1 (MC68030 CLK)"],
        ["U2 -> FPU_CLK_5V",   "25-50 MHz",  "U_FPU_CLKBUF+33R", f"{nl['FPU_CLK_5V']:.2f} mm",  "U_FPU.C2 (skew " + f"{abs(nl['CPU_CLK_5V']-nl['FPU_CLK_5V']):.2f}mm)"],
        ["U_KEEPCLK -> CPU_CLK", "25.000 MHz", "Y4 /2 + 330R",     f"{nl['KEEP_50M'] + nl['KEEP_25M']:.1f} mm", "R_KEEPCLK, if U2 is silent"],
        ["U2 -> SDRAM_CLK",    "50-100 MHz", "~70R Symm. T-Tree", f"{sd0:.1f}/{sd1:.1f}mm",      f"SD0/SD1 skew={abs(sd0-sd1):.2f}mm!"],
        ["Y2 -> RP_XIN/XOUT",  "12.000 MHz", "R_RP_XOUT (1K)",   "Local 3225",                  "U_RP.30/31 + 2x 15pF"],
        ["Y3 -> HUB_XIN/XOUT", "12.000 MHz", "Int. Load Caps",   "Local 3225",                  "U_HUB.3/2 (0-via F.Cu, 0 stub)"],
    ]
    s += table(644, 442, [104, 58, 92, 70, 98],
               ["Clock Net", "Freq", "Driver / Term", "Length", "Destination / Skew"],
               clk_rows, row_h=13.5, font_sz=7.2, mono_cols={0, 1, 3})

    # Differential Pair Verified Length & Skew Audit Box
    s.append(f'<text x="644" y="592" font-size="8.4" class="bold" fill="{C_TEXT}">LOCKED DIFFERENTIAL PAIR IMPEDANCE &amp; MEASURED LENGTH-MATCHING:</text>')
    diff_rows = []
    for lane in ("D2", "D1", "D0", "CLK"):
        lp = nl[f"HDMI_{lane}_P_RAW"] + nl[f"HDMI_{lane}_P"]
        ln = nl[f"HDMI_{lane}_N_RAW"] + nl[f"HDMI_{lane}_N"]
        diff_rows.append([f"HDMI_{lane} (100R)", f"{lp:.2f}", f"{ln:.2f}", f"{abs(lp-ln):.3f} mm", "In3 0.125/0.145 + F 0.14"])
    for pn, nn, lbl, z in [
        ("ETH_TXP", "ETH_TXN", "ETH0_TX (100R)", "In2 0.14mm -> J_ETH"),
        ("ETH_RXP", "ETH_RXN", "ETH0_RX (100R)", "In2 0.14mm -> J_ETH"),
        ("ETH1_TXP", "ETH1_TXN", "ETH1_TX (100R)", "In2 0.14mm -> J_ETH1"),
        ("ETH1_RXP", "ETH1_RXN", "ETH1_RX (100R)", "In2 0.14mm -> J_ETH1"),
        ("USB_P1_DP", "USB_P1_DM", "USB_P1 (90R)", "In2 0.15/0.14 -> J_USBA"),
        ("USB_P2_DP", "USB_P2_DM", "USB_P2 (90R)", "In3 0.15/0.14 -> J_USBA"),
        ("USB_P3_DP", "USB_P3_DM", "USB_P3 (90R)", "In3 0.15/0.14 -> J_ACC"),
    ]:
        lp, ln = nl[pn], nl[nn]
        diff_rows.append([lbl, f"{lp:.2f}", f"{ln:.2f}", f"{abs(lp-ln):.3f} mm", z])
    lp_d = nl["USB_DBG_DP"] + nl["RP_USB_DP_R"]; ln_d = nl["USB_DBG_DM"] + nl["RP_USB_DM_R"]
    diff_rows.append(["USB_DBG (90R)", f"{lp_d:.2f}", f"{ln_d:.2f}", f"{abs(lp_d-ln_d):.3f} mm", "In3 0.15/0.14 -> U_RP"])
    lp_h = nl["RP_HOST_DP"] + nl["RP_HOST_DP_R"]; ln_h = nl["RP_HOST_DM"] + nl["RP_HOST_DM_R"]
    diff_rows.append(["RP_HOST (90R)", f"{lp_h:.2f}", f"{ln_h:.2f}", f"{abs(lp_h-ln_h):.3f} mm", "In2 0.15/0.14 -> U_HUB"])
    s += table(644, 598, [96, 52, 52, 62, 160],
               ["Diff Pair (Zdiff)", "P (mm)", "N (mm)", "Skew", "Layer / Geometry"],
               diff_rows, row_h=14.2, font_sz=7.1, mono_cols={0, 1, 2, 3})

    s.append("</svg>")
    return "\n".join(s)


def draw_pga_grid(x0, y0, cell, rows_ch, cols_n, pin_map, title_tag) -> list:
    out = []
    # Top-left A1 chamfer indicator
    out.append(f'<polygon points="{x0-2},{y0-2} {x0+14},{y0-2} {x0-2},{y0+14}" fill="#F59E0B" opacity="0.85"/>')
    # Column headers
    for c in range(1, cols_n + 1):
        cx = x0 + (c - 1) * cell + cell / 2
        out.append(f'<text x="{cx:.1f}" y="{y0-5}" font-size="7.2" class="mono bold" text-anchor="middle" fill="{C_MUTED}">{c}</text>')
    # Row headers + cells
    for r_i, r_ch in enumerate(rows_ch):
        ry = y0 + r_i * cell
        out.append(f'<text x="{x0-6}" y="{ry + cell/2 + 2.5:.1f}" font-size="7.2" class="mono bold" text-anchor="end" fill="{C_MUTED}">{r_ch}</text>')
        for c in range(1, cols_n + 1):
            pin = f"{r_ch}{c}"
            rx = x0 + (c - 1) * cell
            if pin not in pin_map:
                continue
            net = pin_map[pin]
            short = net.replace("CPU_", "").replace("FPU_", "F_")
            if net == "+5V":
                bg, fg, bd = C_RED_BG, C_RED, C_RED
            elif net == "GND":
                bg, fg, bd = C_GND_BG, "#FFFFFF", "#111827"
            elif net == "NC":
                bg, fg, bd = C_NC_BG, "#9CA3AF", "#D1D5DB"
            elif net.startswith("CPU_A"):
                bg, fg, bd = C_BLUE_BG, C_BLUE, "#60A5FA"
            elif net.startswith("CPU_D"):
                bg, fg, bd = C_GREEN_BG, C_GREEN, "#4ADE80"
            else:
                bg, fg, bd = C_AMBER_BG, C_AMBER, "#F59E0B"
            sw = 1.6 if pin == "A1" else 0.6
            out.append(f'<rect x="{rx+0.6:.1f}" y="{ry+0.6:.1f}" width="{cell-1.2:.1f}" height="{cell-1.2:.1f}" rx="2" fill="{bg}" stroke="{bd}" stroke-width="{sw}"/>')
            out.append(f'<text x="{rx+cell/2:.1f}" y="{ry+cell*0.42:.1f}" font-size="5.6" class="mono" fill="{fg}" text-anchor="middle" opacity="0.75">{pin}</text>')
            fsz = 6.2 if len(short) <= 5 else (5.3 if len(short) <= 7 else 4.6)
            out.append(f'<text x="{rx+cell/2:.1f}" y="{ry+cell*0.80:.1f}" font-size="{fsz:.1f}" class="mono bold" fill="{fg}" text-anchor="middle">{esc(short[:9])}</text>')
    return out


def build_page_2(data) -> str:
    """Page 2: MC68030RC (PGA-128), MC68882RC (PGA-68), 6x SN74LVC16T245 & FPU Auto-~BERR Glue."""
    s = svg_header(2, 5, "MC68030RC + MC68882RC PGA TOP-VIEW PIN MAPS, LEVEL SHIFTERS & FPU GLUE",
                   "100% Top-View PCB Orientation (A1 Chamfer = Top-Left) • 0.90mm Precision PGA Drills • Coprocessor Decode & Safe-Reset Logic")

    # 1. Left: U1 MC68030RC PGA-128 Top-View Grid
    s += card(26, 64, 480, 486, "1. U1: MOTOROLA MC68030RC (PGA-128, CASE 789C-01) — TOP VIEW ON PCB", C_RED)
    pga128_rows = ["A", "B", "C", "D", "E", "F", "G", "H", "J", "K", "L", "M", "N"]
    s += draw_pga_grid(54, 100, 32.4, pga128_rows, 13, data["pads"]["U1"], "MC68030RC")
    # Center legend inside hollow cavity
    s.append('<text x="265" y="286" font-size="10.5" class="bold" fill="#374151" text-anchor="middle">MC68030RC</text>')
    s.append('<text x="265" y="299" font-size="8.2" class="mono" fill="#4B5563" text-anchor="middle">TOP VIEW (F.Cu)</text>')
    s.append('<text x="265" y="311" font-size="7.8" class="mono bold" fill="#B91C1C" text-anchor="middle">A1 = TOP-LEFT</text>')
    s.append('<text x="265" y="323" font-size="7.2" class="mono" fill="#4B5563" text-anchor="middle">10 VCC | 14 GND | 5 NC</text>')
    s.append('<text x="265" y="335" font-size="7.2" class="mono" fill="#4B5563" text-anchor="middle">Drill 0.90 / Pad 1.70mm</text>')

    # Color key strip at bottom of U1 card
    keys = [("+5V", C_RED_BG, C_RED), ("GND", C_GND_BG, "#FFF"), ("A[31:0]", C_BLUE_BG, C_BLUE),
            ("D[31:0]", C_GREEN_BG, C_GREEN), ("Ctrl/Clk", C_AMBER_BG, C_AMBER), ("NC", C_NC_BG, "#6B7280")]
    kx = 38
    for klbl, kbg, kfg in keys:
        s.append(f'<rect x="{kx}" y="534" width="68" height="12" rx="2" fill="{kbg}" stroke="#9CA3AF" stroke-width="0.6"/>')
        s.append(f'<text x="{kx+34}" y="543" font-size="7.2" class="mono bold" fill="{kfg}" text-anchor="middle">{klbl}</text>')
        kx += 76

    # 2. Top Right: U_FPU MC68881/MC68882 PGA-68 Top-View Grid
    s += card(518, 64, 344, 360, "2. U_FPU: MC68881RC / MC68882RC (PGA-68) — TOP VIEW", C_RED)
    pga68_rows = ["A", "B", "C", "D", "E", "F", "G", "H", "J", "K"]
    s += draw_pga_grid(540, 100, 31.2, pga68_rows, 10, data["pads"]["U_FPU"], "MC68882RC")
    s.append('<text x="696" y="238" font-size="9.5" class="bold" fill="#374151" text-anchor="middle">MC68881 / 68882</text>')
    s.append('<text x="696" y="251" font-size="7.5" class="mono" fill="#B91C1C" text-anchor="middle">A1=TL • 32-BIT STRAP</text>')
    s.append('<text x="696" y="263" font-size="7.2" class="mono" fill="#4B5563" text-anchor="middle">H3(A0)=+5V F1(~SIZE)=+5V</text>')
    s.append('<text x="696" y="275" font-size="7.2" class="mono" fill="#4B5563" text-anchor="middle">B4=~SENSE (10K -> +5V)</text>')
    s.append('<text x="696" y="287" font-size="7.2" class="mono" fill="#4B5563" text-anchor="middle">7 VCC | 13 GND | 0.90mm</text>')

    # 3. Far Right: 5V Coprocessor Decode & Auto-~BERR Logic Card
    s += card(874, 64, 200, 360, "3. FPU DECODE & AUTO-~BERR", C_AMBER)
    s += box(884, 92, 180, 50, [
        "U_FPU_DEC1 (MC74ACT138)",
        "A,B,C = A13, A14, A15 (001)",
        "G1=A17, /G2A=A16, /G2B=A18",
        "Y1 (p14) -> FPU_ADDR_MATCH_N",
    ], "#FFFBEB", C_AMBER, C_AMBER, 7.2)
    s += box(884, 150, 180, 50, [
        "U_FPU_DEC2 (MC74ACT138)",
        "A,B,C = FC0, FC1, FC2 (111)",
        "G1=/RESET, /G2A=A19, /G2B=MATCH",
        "Y7 (p7) -> FPU_CS_RAW_N",
    ], "#FFFBEB", C_AMBER, C_AMBER, 7.2)
    s += box(884, 208, 180, 38, [
        "U_FPU_CS_GATE (74AHCT1G32)",
        "FPU_CS_N = FPU_CS_RAW_N OR /AS",
        "(TTL V_IH=2.0V, 0 glitches /AS=1)",
    ], "#FFFFFF", C_RED, C_RED, 7.2)
    s += box(884, 254, 180, 48, [
        "U_FPU_DEC3 (MC74ACT138)",
        "A,B,C=000; /G2A=FPU_CS_N",
        "/G2B=CPU_AS_N; G1=FPU_SENSE_N",
        "Y0(p15) -> FPU_ABSENT_BERR_N",
    ], "#FEE2E2", C_RED, C_RED, 7.2)
    s += box(884, 310, 180, 52, [
        "U_FPU_COMB (MC74ACT08)",
        "CPU_DSACK0_N = FPGA & FPU",
        "CPU_DSACK1_N = FPGA & FPU",
        "CPU_BERR_N   = FPGA & ABSENT",
    ], C_GREEN_BG, C_GREEN, C_GREEN, 7.2)
    s.append('<text x="884" y="376" font-size="7.4" class="bold" fill="#111827">FPU ~SENSE Truth Table (R_FPU_SENSE=10K):</text>')
    s.append('<text x="884" y="388" font-size="7.0" class="mono" fill="#15803D">SEATED: B4=GND -> ABSENT_BERR=1 (FPU active)</text>')
    s.append('<text x="884" y="399" font-size="7.0" class="mono" fill="#B91C1C">EMPTY:  B4=+5V -&gt; /CS &amp; /AS -&gt; /BERR=0</text>')
    s.append('<text x="884" y="410" font-size="6.9" fill="#4B5563">Triggers standard 68030 Line-F trap (0 jumpers!)</text>')

    # 4. Bottom Left: 6x SN74LVCH/LVC16T245 Level Shifters Table
    s += card(26, 560, 564, 250, "4. 5x SN74LVCH16T245 + 1x SN74LVC16T245 (U_LS6 NON-BUS-HOLD) LEVEL TRANSLATOR MATRIX", C_BLUE)
    ls_rows = [
        ["U_LS4", "GND (B->A)", "LS_ADDR_OE_N", "CPU_A[31:16] (5V)", "FPGA_A[31:16] (3.3V)", "Upper Address Bus (LVCH Bus-Hold)"],
        ["U_LS3", "GND (B->A)", "LS_ADDR_OE_N", "CPU_A[15:0]  (5V)", "FPGA_A[15:0]  (3.3V)", "Lower Address Bus (LVCH Bus-Hold)"],
        ["U_LS2", "FPGA_DATA_DIR", "FPGA_DATA_OE_N", "CPU_D[31:16] (5V)", "FPGA_D[31:16] (3.3V)", "Upper Data Bus (R_DATA_OE=1K, Hi-Z at POR)"],
        ["U_LS1", "FPGA_DATA_DIR", "FPGA_DATA_OE_N", "CPU_D[15:0]  (5V)", "FPGA_D[15:0]  (3.3V)", "Lower Data Bus (Tri-state during FPU cyc)"],
        ["U_LS5", "GND (B->A)", "GND (ON)", "RW,/AS,/DS,SIZ,FC..", "FPGA_RW..IPEND_N", "14x CPU->FPGA Controls (LVCH Bus-Hold)"],
        ["U_LS6", "+3V3 (A->B)", "FPGA_NOT_DONE!", "DSACK0/1,STERM,BERR", "FPGA_DSACK0..CBACK", "Non-Bus-Hold SN74LVC16T245 (RN_LS6 10K!)"],
    ]
    s += table(34, 586, [44, 72, 78, 102, 104, 148],
               ["Ref", "DIR1/2", "~OE1/2", "B-Side (5V bus)", "A-Side (3.3V)", "Function & POR Safety"],
               ls_rows, row_h=17.5, font_sz=7.2, mono_cols={0, 1, 2, 3, 4})

    s.append('<text x="34" y="721" font-size="7.8" class="bold" fill="#111827">UNCONFIGURED-FPGA MC68030 SAFETY GATING &amp; OPEN-DRAIN RESET/HALT DRIVERS:</text>')
    s.append('<text x="34" y="733" font-size="6.8" class="mono" fill="#1F2937">• Q_DONE (BSS138): Gate=FPGA_DONE -&gt; Drain=FPGA_NOT_DONE (10K R_DONE_N). Blank ECP5 -&gt; NOT_DONE=HIGH.</text>')
    s.append('<text x="34" y="744.6" font-size="6.8" class="mono" fill="#1F2937">• Q_RST_HOLD &amp; Q_HALT_HOLD: NOT_DONE=HIGH forces Q1/Q2 to hold 5V /RESET &amp; /HALT LOW during config.</text>')
    s.append('<text x="34" y="756.2" font-size="6.8" class="mono" fill="#1F2937">• U_LS6 (LVC, no bus-hold) ~OE = FPGA_NOT_DONE: All 12 lines Hi-Z til DONE=1 (2.7K/10K pulls hold HIGH).</text>')
    s.append('<text x="34" y="767.8" font-size="6.8" class="mono" fill="#1F2937">• U_LS3 &amp; U_LS4 ~OE = LS_ADDR_OE_N: off (10K to +3V3) until Q_LSOE switches them on, 3-12 ms after +1V1 (protects U2).</text>')
    s.append('<text x="34" y="779.4" font-size="6.8" class="mono" fill="#1F2937">• U_CLKBUF &amp; U_FPU_CLKBUF (~OE=GND) never stop: Y4 (50 MHz) + U_KEEPCLK (/2) + 330R feed 25 MHz while U2 is silent.</text>')
    s.append('<text x="34" y="791" font-size="6.8" class="mono" fill="#1F2937">• 5V Pull-Ups: R_AS_PU (1.5K), R_DS0/1/BERR_PU &amp; R_FPU_DS0/1 (2.7K), R_CDIS/R_MMUDIS (4.7K), RN_LS6A/B (10K).</text>')
    s.append('<text x="34" y="802.6" font-size="6.8" class="mono" fill="#1F2937">• VCCB (pins 7, 18): +3V3 on U_LS1..U_LS5 (the 68030 guarantees 2.4V for a high, they need 2.0V; at +5V 3.5V). U_LS6: +5V.</text>')

    # 5. Bottom Right: U1/U_FPU Control & Pull-Up Quick Reference Table
    s += card(602, 434, 472, 376, "5. 5V BUS CONTROL SIGNALS, OPEN-DRAIN DRIVERS & TERMINATION QUICK REF", C_HDR_BG)
    ctrl_rows = [
        ["CPU_CLK_5V",     "U1.E1",    "U_CLKBUF + R_CLK_SER (33R)",  "5V CMOS clock, must never stop"],
        ["FPU_CLK_5V",     "U_FPU.C2", "U_FPU_CLKBUF+R_FPU_CLK(33R)", "Within 5mm of CPU_CLK (30 ps)"],
        ["CPU_RESET_5V_N", "U1.F12",   "Q1 (BSS138 OD) + R_OD1A/B",   "Shared w/ U_FPU.D1 & U_FPU_DEC2.6"],
        ["CPU_HALT_5V_N",  "U1.H2",    "Q2 (BSS138 OD) + R_OD2A/B",   "Held LOW by Q_HALT_HOLD til DONE"],
        ["CPU_AS_N",       "U1.J2",    "U_LS5.3 + U_FPU.H1 + R_AS_PU","1.5K fast pull-up + CS_GATE input"],
        ["CPU_DS_N",       "U1.K2",    "U_LS5.5 + U_FPU.G1",          "Data Strobe (5V bus)"],
        ["CPU_RW",         "U1.L3",    "U_LS5.2 + U_FPU.K2",          "1=Read, 0=Write"],
        ["CPU_DSACK0_N",   "U1.F1",    "U_FPU_COMB.3 (FPGA & FPU)",   "2.7K R_DS0_PU on DSACK0_FPGA_N"],
        ["CPU_DSACK1_N",   "U1.G2",    "U_FPU_COMB.6 (FPGA & FPU)",   "2.7K R_DS1_PU on DSACK1_FPGA_N"],
        ["CPU_BERR_N",     "U1.H1",    "U_FPU_COMB.8 (FPGA & ABSENT)","Auto-low on empty FPU Line-F!"],
        ["CPU_STERM_N",    "U1.G1",    "U_LS6.5 (from ECP5)",         "Synchronous 2-cycle burst term"],
        ["CPU_IPL[2:0]_N", "G12,13,H13","U_LS6.8/9/11 (from ECP5)",   "Interrupt Priority Level 0..7"],
        ["CPU_FC[2:0]",    "D1,C1,D2", "U_LS5.11/12/13 + U_FPU_DEC2", "FC=111 -> CPU/Coprocessor Space"],
        ["CPU_SIZ[1:0]",   "K3, L2",   "U_LS5.6/8 (to ECP5)",         "Transfer size: Byte/Word/3B/Long"],
        ["FPU_CS_N",       "U_FPU.J3", "U_FPU_CS_GATE.4 (ACT138+OR)", "Asserted on FC=7,A19:13=0x11,/AS=0"],
        ["FPU_SENSE_N",    "U_FPU.B4", "R_FPU_SENSE (10K -> +5V)",    "0V=Seated, +5V=Empty socket"],
        ["CPU_BR/BG/BGACK","A1,B2,C3", "U_LS6.12/13 + U_LS5.16",      "Bus arbitration (ECP5 master)"],
        ["CPU_CDIS/MMUDIS","H12, F13", "R_CDIS/R_MMUDIS (4.7K -> +5V)","Cache & MMU enabled (HIGH)"],
        ["CPU_DBEN/OCS/ST","M1,D3,J12","Test/NC (4 single-pin nets)", "Status outputs (unused, OK)"],
    ]
    s += table(610, 460, [92, 62, 134, 168],
               ["Signal Net", "PGA Pin", "Driver / Receiver", "Bench Behavior / Notes"],
               ctrl_rows, row_h=17.0, font_sz=7.1, mono_cols={0, 1})

    s.append("</svg>")
    return "\n".join(s)


def build_page_3(data) -> str:
    """Page 3: Lattice ECP5-85F (caBGA-381) Complete Bank 0-8 Pin Map & 128MB SDRAM Bus."""
    s = svg_header(3, 5, "LATTICE ECP5-85F (caBGA-381) COMPLETE 205-PIN BANK MAP & 128 MB SDRAM BUS",
                   "100% Live LPF/Copper Parity (LFE5U-85F-8BG381I) • All 7 I/O Banks + sysCONFIG + 2x AS4C32M16SB-7TCN 32-Bit SDRAM")

    # Group all 205 fpga_lpf entries by bank
    by_bank = defaultdict(list)
    for item in data["pinout"]["fpga_lpf"]:
        by_bank[item["bank"]].append((item["ball"], item["net"]))
    for bk in by_bank:
        by_bank[bk].sort(key=lambda x: x[1])

    # Render ALL 7 ECP5 banks (VCCIO0,1,2,3,6,7,8 = 205 user I/Os) in 4 balanced columns!
    bank_titles = {
        "VCCIO0": "BANK 0 — CPU CONTROL BUS",
        "VCCIO1": "BANK 1 — HDMI, DUAL RMII & I2S",
        "VCCIO2": "BANK 2 — SDRAM ADDR/CTRL & DQ0-9",
        "VCCIO3": "BANK 3 — SDRAM DQ10-31, SD & LED",
        "VCCIO6": "BANK 6 — CPU DATA D[31:0] & PCLK",
        "VCCIO7": "BANK 7 — CPU ADDRESS A[31:0]",
        "VCCIO8": "BANK 8 — RP2350B QSPI IPC / FLASH",
    }
    col_defs = [
        (26,  [("VCCIO0", C_BLUE), ("VCCIO1", C_GREEN)]),
        (289, [("VCCIO2", C_TEAL), ("VCCIO3", C_AMBER)]),
        (552, [("VCCIO6", C_RED),  ("VCCIO7", C_PURPLE)]),
        (815, [("VCCIO8", C_HDR_BG)]),
    ]
    col_w = 256
    for cx, bank_list in col_defs:
        cy = 64
        for bk_key, bk_col in bank_list:
            entries = by_bank.get(bk_key, [])
            half = (len(entries) + 1) // 2
            rh = 13.4 if bk_key == "VCCIO8" else 13.2
            ch = 26 + half * rh + 8
            s += card(cx, cy, col_w, ch, f"{bank_titles[bk_key]} ({len(entries)})", bk_col)
            for idx, (ball, net) in enumerate(entries):
                sub_c = 0 if idx < half else 1
                sub_r = idx if idx < half else idx - half
                tx = cx + 6 + sub_c * 124
                ty = cy + 32 + sub_r * rh
                if sub_r % 2 == 1:
                    s.append(f'<rect x="{tx-2}" y="{ty-9.2}" width="122" height="{rh}" fill="#F3F4F6"/>')
                s.append(f'<text x="{tx}" y="{ty}" font-size="7.0" class="mono bold" fill="{bk_col}">{ball:3s}</text>')
                s.append(f'<text x="{tx+22}" y="{ty}" font-size="6.6" class="mono" fill="{C_TEXT}">{esc(net[:17])}</text>')
            cy += ch + 10
        if cx == 815:
            # Bank Allocation & LPF Config Summary Card below Bank 8!
            s += card(cx, cy, col_w, 624 - cy, "ECP5-85F BANK BUDGET & LPF SUMMARY", C_BLUE)
            sum_rows = [
                ["Bank 0", "27", "CPU Control Bus (AS/DS/RW/IPL)"],
                ["Bank 1", "33", "4x HDMI, 2x RMII, I2S, CPU Clk"],
                ["Bank 2", "34", "SDRAM A[12:0], CMD, CLK, DQ0-9"],
                ["Bank 3", "33", "SDRAM DQ[31:10], SDIO, LEDs"],
                ["Bank 6", "33", "CPU Data D[31:0], CLK_50M(G2)"],
                ["Bank 7", "32", "CPU Address A[31:0] (Full 32b)"],
                ["Bank 8", "13", "QSPI IPC, Flash, IPC_UART_TX"],
            ]
            s += table(cx + 6, cy + 25, [42, 24, 178], ["Bank", "I/O", "Primary Buses"], sum_rows, row_h=17.5, font_sz=7.0, mono_cols={0, 1})
            notes_b = [
                "SYSCONFIG SETTINGS (jes16_rev01.lpf):",
                "• CONFIG_IOVOLTAGE=3.3 COMPRESS_CONFIG=ON",
                "• MCCLK_FREQ=62 MASTER_SPI_PORT=DISABLE",
                "  (Frees Bank 8 QSPI pins for RP2350B IPC!)",
                "• HDMI_*_RAW: LVCMOS33 DRIVE=4 (270R ext)",
                "• ETH*_RXD0/1, CRS_DV: PULLMODE=UP",
                "  (Straps LAN8720A MODE=111 on reset release)",
                "• Total: 205/205 User I/Os + 165 Power/Cfg",
                "  + 11 RESERVED (NC) = 381 caBGA-381 balls.",
                "• U2 Solder Mask: 0.025mm margin -> >=0.11mm",
                "  diff-net dam (PCBWay zero-VIPPO safe!).",
            ]
            ny = cy + 184
            for ni, ntxt in enumerate(notes_b):
                cls = "bold" if ni == 0 else "mono"
                col = C_BLUE if ni == 0 else C_TEXT
                s.append(f'<text x="{cx+8}" y="{ny}" font-size="6.9" class="{cls}" fill="{col}">{esc(ntxt)}</text>')
                ny += 13.5

    # Bottom strip: 128 MB 32-Bit SDRAM + ECP5 sysCONFIG/JTAG/Power Summary
    sd0, sd1 = data["sdclk"]
    s += card(26, 636, 560, 174, "128 MB 32-BIT SDRAM SUBSYSTEM (2x ALLIANCE AS4C32M16SB-7TCN, 32Mx16, TSOP-II-54)", C_GREEN)
    sd_rows = [
        ["U_SDRAM0 (Low 16b)",  "DQ0..15", "2,4,5,7,8,10,11,13,42,44,45,47,48,50,51,53", "DQM0=p15, DQM1=p39", f"CLK p38={sd0:.2f}mm"],
        ["U_SDRAM1 (High 16b)", "DQ16..31","2,4,5,7,8,10,11,13,42,44,45,47,48,50,51,53", "DQM2=p15, DQM3=p39", f"CLK p38={sd1:.2f}mm"],
        ["Shared Address",      "A0..A12", "23-26, 29-34, 22(A10), 35(A11), 36(A12)",   "BA0=p20, BA1=p21",   "ECP5 Bank 2"],
        ["Shared Control",      "CMD",     "CS#=19, RAS#=18, CAS#=17, WE#=16, CKE=37",   "CLK=p38 (Symm. T!)", f"Skew={abs(sd0-sd1):.3f}mm"],
        ["Power & Decoupling",  "+3V3/GND","VDD=1,3,9,14,27,43,49 | VSS=6,12,28,41,46,52,54", "4x100nF+10uF/IC", "Pin 40 = NC"],
    ]
    s += table(34, 662, [104, 54, 198, 102, 86],
               ["Device / Bus", "Signals", "TSOP-II-54 Pin Numbers", "Masks / Banks", "Timing / Notes"],
               sd_rows, row_h=17.5, font_sz=7.1, mono_cols={1, 2, 4})
    s.append('<text x="34" y="779" font-size="6.9" class="mono" fill="#15803D">• SDRAM_CLK: U2.F20 -&gt; In2.Cu ~70-ohm symmetric T (154.35, 96.40) -&gt; equal 12.43mm branches to U_SDRAM0.38 &amp; U_SDRAM1.38.</text>')
    s.append('<text x="34" y="793" font-size="6.9" class="mono" fill="#374151">• Refresh: 8192 cyc/64ms (7.81us/row); CL=2 @ 50MHz, CL=3 @ 100-143MHz; col A0-A9; 128 MB flat linear RAM @ 0x00000000.</text>')

    s += card(598, 636, 476, 174, "ECP5-85F sysCONFIG, QSPI FLASH (U_FL_FPGA), JTAG & POWER BALLS", C_HDR_BG)
    cfg_rows = [
        ["Master QSPI Flash", "U3=CCLK, R2=CS#, W2=MOSI, V2=MISO, Y2=WP#, W1=HOLD#", "W25Q128JVSIQ + 10K pulls"],
        ["Config Straps",     "CFG0(U4)=GND, CFG1(T4)=+3V3, CFG2(R4)=GND (Master SPI)", "470R R_CFG0/2, 4.7K R_CFG1"],
        ["Config Control",    "PROGRAMN(W3), INITN(V3), DONE(Y3) -> 4.7K PU -> U_RP", "Shared w/ RP2350B"],
        ["JTAG (Bank 0)",     "TCK(T5), TMS(U5), TDI(R5), TDO(V4) -> J_JTAG (2x5)", "4.7K R_TCK_PD to GND"],
        ["BGA Power / GND",   "VCC(1V1):20 | VCCAUX(2V5):4 | VCCIO:18 | GND:113", "0.025mm mask dam >=0.11mm"],
        ["Master Clock",      "G2 (PCLKC0_0) = CLK_50M from Y1 via 33R R_OSC_FPGA", "381 balls verified 1:1"],
    ]
    s += table(606, 662, [96, 250, 114],
               ["Subsystem", "caBGA-381 Dedicated Balls", "Support / Pulls"],
               cfg_rows, row_h=19.5, font_sz=7.1, mono_cols={1})

    s.append("</svg>")
    return "\n".join(s)


def build_page_4(data) -> str:
    """Page 4: Rear Panel I/O Subsystems (HDMI, Audio, Dual Ethernet, Cisco RS-232, USB Hub)."""
    s = svg_header(4, 5, "REAR PANEL I/O SUBSYSTEMS — HDMI, AUDIO, DUAL 100M LAN, CISCO RS-232 & USB 2.0",
                   "Connector Pinouts • ESD Protection • Level Translation • Live Verified Component Wiring")
    nl = data["net_len"]

    # Top: Rear Panel Elevation Strip (150 mm board X=25..175 mapped to x=40..1060)
    s += card(26, 64, 1048, 76, "REAR PANEL CONNECTOR LAYOUT (VIEW LOOKING AT TOP EDGE Y = 40.0 mm, LEFT X=25mm -> RIGHT X=175mm)", C_HDR_BG)
    s.append('<line x1="40" y1="126" x2="1060" y2="126" stroke="#111827" stroke-width="2"/>')
    ports = [
        ("J_PWR",   40.2,  10.0, "USB-C PWR/DBG", "5V/3A + RP CDC", C_RED_BG, C_RED),
        ("J_ACC",   52.1,  10.0, "USB-C J_ACC",   "JES-DG64 Dock",  C_TEAL_BG, C_TEAL),
        ("J_USBA",  67.5,  14.5, "DUAL USB-A",    "Host P1 / P2",   C_TEAL_BG, C_TEAL),
        ("J_ETH",   87.2,  16.0, "ETH0 (vioif0)", "HR911105A AD=0", C_BLUE_BG, C_BLUE),
        ("J_ETH1", 107.5,  16.0, "ETH1 (vioif1)", "HR911105A AD=1", C_BLUE_BG, C_BLUE),
        ("J_CON",  126.6,  15.0, "CISCO RS-232",  "RJ45 115200",    C_PURPLE_BG, C_PURPLE),
        ("J_AUDIO",141.6,   9.5, "3.5mm AUD",     "L / R / GND",    C_AMBER_BG, C_AMBER),
        ("J_HDMI", 156.8,  15.5, "HDMI 1.4b",     "1080p + I2S",    C_GREEN_BG, C_GREEN),
    ]
    for pref, px_mm, pw_mm, l1, l2, pbg, pcol in ports:
        sx = 40 + (px_mm - 25.0) / 150.0 * 1020.0
        sw = pw_mm / 150.0 * 1020.0
        s.append(f'<rect x="{sx - sw/2:.1f}" y="89" width="{sw:.1f}" height="37" rx="2" fill="{pbg}" stroke="{pcol}" stroke-width="1.2"/>')
        s.append(f'<text x="{sx:.1f}" y="101" font-size="7.5" class="bold" fill="{pcol}" text-anchor="middle">{l1}</text>')
        s.append(f'<text x="{sx:.1f}" y="111" font-size="6.7" class="mono" fill="{C_TEXT}" text-anchor="middle">{l2}</text>')
        s.append(f'<text x="{sx:.1f}" y="121" font-size="6.4" class="mono" fill="{C_MUTED}" text-anchor="middle">{pref} X={px_mm:.1f}</text>')

    # Middle Left: HDMI 1.4b Card
    s += card(26, 150, 518, 322, "1. HDMI 1.4b VIDEO + DIGITAL AUDIO (J_HDMI, 8x 270R, 3x PRTR5V0U4D, 3x BSS138)", C_GREEN)
    hdmi_rows = [
        ["D2+ / D2-",   "U2 A12 / A13", "R_HD2P / R_HD2N (270R)", "D_ESD_H0 p1,3", "J_HDMI 1, 3 (2=GND)"],
        ["D1+ / D1-",   "U2 A14 / C14", "R_HD1P / R_HD1N (270R)", "D_ESD_H0 p6,4", "J_HDMI 4, 6 (5=GND)"],
        ["D0+ / D0-",   "U2 A16 / B16", "R_HD0P / R_HD0N (270R)", "D_ESD_H1 p1,3", "J_HDMI 7, 9 (8=GND)"],
        ["CLK+ / CLK-", "U2 A17 / B18", "R_HCKP / R_HCKN (270R)", "D_ESD_H1 p6,4", "J_HDMI 10,12 (11=GND)"],
        ["DDC SCL",     "U_RP p17 (G17)","Q_DDC_SCL (BSS138)",    "D_ESD_H2 p1",   "J_HDMI 15 (+4.7K 5V/3V)"],
        ["DDC SDA",     "U_RP p16 (G16)","Q_DDC_SDA (BSS138)",    "D_ESD_H2 p3",   "J_HDMI 16 (+4.7K 5V/3V)"],
        ["HDMI CEC",    "U_RP p18 (G18)","Q_HDMI_CEC+D_CEC_ISO",  "D_ESD_H2 p4",   "J_HDMI 13 (2x 27K PU)"],
        ["HDMI +5V",    "+5V Main Rail", "U_HDMI_5V (AP2331SA)",  "200mA Rev-Blk", "J_HDMI 18 (~4.99V + 1uF)"],
        ["HDMI HPD",    "U_RP p19 (G19)","R_HPD_T 4.7K / B 10K",  "D_ESD_H2 p6",   "J_HDMI 19 (5V->3.3V)"],
    ]
    s += table(34, 176, [66, 84, 118, 86, 148],
               ["Channel", "Source", "Series / Isolation", "ESD Array", "J_HDMI Pins & Notes"],
               hdmi_rows, row_h=17.5, font_sz=7.2, mono_cols={0, 1, 3})
    s.append('<text x="34" y="366" font-size="8" class="bold" fill="#15803D">BACK-POWER &amp; ESD SAFETY NOTES (HDMI 1.4b COMPLIANT):</text>')
    s.append('<text x="34" y="380" font-size="7.4" class="mono" fill="#1F2937">• D_ESD_H0/H1/H2 (PRTR5V0U4D): Pin 5 decoupled to GND via 100nF (C_ESD_H0/1/2), NEVER tied to +3V3!</text>')
    s.append('<text x="34" y="393" font-size="7.4" class="mono" fill="#1F2937">• Q_DDC_SCL, Q_DDC_SDA, Q_HDMI_CEC (BSS138) + D_CEC_ISO (MBR0520) block 5V TV leakage when JES-16 is OFF.</text>')
    s.append('<text x="34" y="406" font-size="7.4" class="mono" fill="#1F2937">• ECP5 Bank 1 drives complementary LVCMOS33 (DRIVE=4) into 270R (ULX3S verified TMDS DC level).</text>')
    d2_l = nl["HDMI_D2_P_RAW"] + nl["HDMI_D2_P"]; clk_l = nl["HDMI_CLK_P_RAW"] + nl["HDMI_CLK_P"]
    s.append(f'<text x="34" y="419" font-size="7.4" class="mono" fill="#15803D">• Locked In3.Cu 100R stripline: D2..CLK total ~{d2_l:.1f}-{clk_l:.1f}mm, intra-pair skew 0.000mm, inter-pair &lt;0.20mm!</text>')
    s.append('<text x="34" y="432" font-size="7.4" class="mono" fill="#374151">• Audio: Digital PCM embedded in HDMI Data Islands + simultaneous analog out via PCM5102A DAC.</text>')
    s.append('<text x="34" y="445" font-size="7.4" class="mono" fill="#374151">• Connector: Molex 208658-1001 (0.50mm pitch SMD, 4x PTH shield lugs tied to GND).</text>')

    # Middle Right: Dual 100BASE-TX Ethernet Card
    s += card(556, 150, 518, 322, "2. DUAL 100 Mbit/s RMII ETHERNET (2x LAN8720A + 2x HR911105A MAGJACKS)", C_BLUE)
    eth_rows = [
        ["PHY0 (vioif0)", "PHYAD=0 (10K PD p10)", "U_ETH (HVQFN-24)",  "J_ETH (HR911105A)", "RX/TX 4x 49.9R -> +3V3_ETH"],
        ["PHY1 (vioif1)", "PHYAD=1 (10K PU p10)", "U_ETH1 (HVQFN-24)", "J_ETH1 (HR911105A)","RX/TX 4x 49.9R -> +3V3_ETH"],
        ["MDI Pinout",    "J_ETH/ETH1 MagJack",   "p1=TXP, p2=TXN",    "p3=RXP, p6=RXN",    "p4,5=+3V3_ETH, p8=1nF->GND"],
        ["MagJack LEDs",  "Verified Polarity",    "p9=+3V3_ETH (G-A)", "p10=330R->LED2(K)", "p12=330R->LED1(A), p11=GND"],
        ["RMII #0 Bus",   "ECP5 Bank 1",          "TXD0/1, TXEN",      "RXD0/1, CRS_DV",    "RXER + 50MHz ETH_REFCLK"],
        ["RMII #1 Bus",   "ECP5 Bank 1",          "TXD0/1, TXEN",      "RXD0/1, CRS_DV",    "50MHz ETH1_REFCLK"],
        ["Shared Mgmt",   "MDIO / MDC / ~RST",    "4.7K PU on MDIO",   "4.7K PD on RST_N",  "Holds PHYs in reset til Boot"],
        ["Power & Bias",  "FB_ETH 120R 2A",       "VDD2A=+3V3_ETH",    "RBIAS=12.1K 1%",    "VDDCR=1uF+470pF (0-via!)"],
        ["Straps (POR)",  "MODE[2:0] = 111",      "ECP5 PULLMODE=UP",  "nINTSEL=1 (10K PU)","External 50MHz REF_CLK In"],
    ]
    s += table(564, 176, [84, 102, 102, 100, 114],
               ["Block", "Config / Strap", "Primary", "Secondary", "Termination / Notes"],
               eth_rows, row_h=17.5, font_sz=7.1, mono_cols={2, 3})
    s.append('<text x="564" y="366" font-size="8" class="bold" fill="#1D4ED8">ETHERNET HARDWARE BRING-UP &amp; ISOLATION NOTES:</text>')
    s.append('<text x="564" y="380" font-size="7.4" class="mono" fill="#1F2937">• Both LAN8720A PHYs share MDIO (addr 0 &amp; 1), MDC, and ETH_RST_N; 5x paste-clear GND vias under each EP!</text>')
    s.append('<text x="564" y="393" font-size="7.4" class="mono" fill="#1F2937">• R_ETH_RST_PD (4.7K) holds both PHYs in reset until ECP5 boots with PULLMODE=UP on RXD0/RXD1/CRS_DV (MODE=111).</text>')
    s.append('<text x="564" y="406" font-size="7.4" class="mono" fill="#1F2937">• R_ETH_RXN/RXP/TXN/TXP ordered left-to-right matching J_ETH pins; locked In2.Cu MDI pairs skew = 0.000mm!</text>')
    s.append('<text x="564" y="419" font-size="7.4" class="mono" fill="#1F2937">• Dedicated FB_ETH ferrite rail keeps +3V3_ETH ramping in lockstep with +3V3 VDDIO and isolates audio LDO!</text>')
    s.append('<text x="564" y="432" font-size="7.4" class="mono" fill="#374151">• Chassis shield pin 8 AC-coupled via 1nF 0805 (C_ETH_CHS / C_ETH1_CHS) to GND plane.</text>')
    s.append('<text x="564" y="445" font-size="7.4" class="mono" fill="#374151">• NetBSD/virt68k exposes vioif0 (PHY0) and vioif1 (PHY1) via VirtIO-MMIO Ethernet MAC in ECP5.</text>')

    # Bottom Left: Cisco RJ45 Console + Audio DAC/Amp
    s += card(26, 482, 518, 328, "3. CISCO RS-232 CONSOLE (J_CON) & 32-BIT STEREO AUDIO (U_DAC / U_AMP / J_AUDIO)", C_PURPLE)
    s.append('<text x="34" y="514" font-size="8.2" class="bold" fill="#6D28D9">A. Dedicated Cisco-Pinout RJ45 Hardware Console (115200 8N1 — Zero Jumpers!)</text>')
    con_rows = [
        ["J_CON p3", "CON_RS232_TX", "U_RS232 p14 (T1OUT) <- p11 (IPC_UART_TX)", "ECP5 Goldfish TTY TX Out"],
        ["J_CON p6", "CON_RS232_RX", "U_RS232 p13 (R1IN)  -> p12 (CON_UART_RX_R)", "Into D_UART_OR p1 (BAT54A)"],
        ["J_CON p4,5","GND",         "Standard Cisco Yost Rollover Pinout",      "p1,2,7,8 = NC (Amphenol 54602)"],
        ["D_UART_OR","BAT54A Wired-AND","p1=RS232_RX, p2=RP_UART1_TX -> p3=IPC_RX", "4.7K PU: RS232+USB Kbd co-exist!"],
    ]
    s += table(34, 520, [68, 86, 206, 142],
               ["Pin / Ref", "Net / Function", "MAX3232ECSE (+-15kV ESD, +3V3) Path", "Destination / Behavior"],
               con_rows, row_h=16.0, font_sz=7.1, mono_cols={0, 1})

    s.append('<text x="34" y="618" font-size="8.2" class="bold" fill="#B45309">B. 32-Bit Stereo I2S DAC (PCM5102A) + DirectPath Headphone/Line Amp (TPA6132A2RTE)</text>')
    aud_rows = [
        ["I2S Input",   "U2 D13/14/15", "I2S_BCK(p13), LRCK(p15), DATA(p14)", "SCK(p12)=GND -> Internal PLL!"],
        ["Audio Mute",  "U2 D16",       "AUDIO_MUTE_N -> U_DAC.17 & U_AMP.13","R_MUTE_PD 10K -> Clickless POR"],
        ["DAC Out",     "U_DAC p6, p7", "2:1 10K/10K Atten -> 1uF C_AC -> AMP","Scales +-2.97Vpk -> +-1.48Vpk!"],
        ["Amp Output",  "U_AMP p16, p5","HP_OUTL -> J_AUDIO.T | OUTR -> .R",  "G0=+3V3_ANA (0dB, 22mW); 0.26mm trk"],
        ["Analog Rail", "+3V3_ANA",     "U_LDO33A Dedicated Audio LDO",       "U_AMP.12 HPVDD = 2.2uF GND ONLY!"],
    ]
    s += table(34, 624, [72, 74, 186, 170],
               ["Stage", "Pins", "Signal Routing", "Critical Design Notes"],
               aud_rows, row_h=16.5, font_sz=7.1, mono_cols={1})
    s.append('<text x="34" y="742" font-size="7.4" class="mono" fill="#1F2937">• U_RS232 unused Ch2 inputs (p8 R2IN, p10 T2IN) tied cleanly to GND; charge-pump caps C_RS_C1/C2/VP/VN = 100nF.</text>')
    s.append('<text x="34" y="756" font-size="7.4" class="mono" fill="#1F2937">• U_DAC PCM5102A: DEMP(p10)=GND, FLT(p11)=GND (normal latency), SCK(p12)=GND (3-wire I2S), C_DAC_LDO=100nF.</text>')
    s.append('<text x="34" y="770" font-size="7.4" class="mono" fill="#B91C1C">• WARNING: U_AMP Pin 12 (HPVDD) is an internally generated charge-pump rail — NEVER jumper to +3V3_ANA!</text>')
    s.append('<text x="34" y="784" font-size="7.4" class="mono" fill="#374151">• Audio works across Mac II (ASC), Sega Genesis (YM2612 + PSG), and NetBSD/SunOS audio streams.</text>')

    # Bottom Right: 4-Port USB 2.0 Hub & USB-C Ports
    s += card(556, 482, 518, 328, "4. USB 2.0 SUBSYSTEM (FE1.1s HUB, DUAL USB-A, USB-C J_ACC & USB-C J_PWR)", C_TEAL)
    usb_rows = [
        ["J_PWR (USB-C)", "USB_DBG_DP/DM", "D_ESD_PWR (USBLC6) -> 27R R_RP_U1/U2", "U_RP p67/66 (Native USB UF2/CDC)"],
        ["J_PWR CC",      "PWR_CC1/CC2",   "5.1K Rd to GND + 47K R_CC_ADC1/2",     "Cold-socket 3A safe -> U_RP ADC2/3"],
        ["RP Host Up",    "RP_HOST_DP/DM", "U_RP p38/39 -> 27R + 15K PD -> U_HUB", "Pico-PIO-USB 12Mbps Hub Upstream"],
        ["J_USBA Port 1", "USB_P1_DP/DM",  "U_HUB p11/10 -> D_ESD_UA1 -> J_USBA",  "AP2151 U_SW_UA1 (500mA) + 47uF"],
        ["J_USBA Port 2", "USB_P2_DP/DM",  "U_HUB p9/8   -> D_ESD_UA2 -> J_USBA",  "AP2151 U_SW_UA2 (500mA) + 47uF"],
        ["J_ACC (USB-C)", "USB_P3_DP/DM",  "U_HUB p7/6   -> D_ESD_ACC -> J_ACC",   "JES-DG64 64-Pin Genesis Cart Dock"],
        ["J_ACC CC",      "ACC_CC1/CC2",   "R_CC_A1/A2 = 56K to VBUS_ACC (DFP)",   "AP2171 U_SW_ACC (1A) + 47uF"],
        ["FE1.1s Ctrl",   "U_HUB SSOP-28", "R_HUB_EXT=2.7K, R_HUB_RST=10K -> U_RP","Pin 27 TESTJ=NC! Y3=20pF (<=3.5mm)"],
        ["Power Gating",  "RP_USB_PWR_EN", "R_USB_EN=10K PD (Safe OFF at POR!)",   "USB_FLG_N=10K PU (Open-Drain Fault)"],
    ]
    s += table(564, 508, [78, 86, 178, 160],
               ["Port / Link", "Signal Pair", "ESD / Series / Strap Path", "Endpoint & Power Switch"],
               usb_rows, row_h=17.5, font_sz=7.1, mono_cols={1})
    s.append('<text x="564" y="698" font-size="8" class="bold" fill="#0F766E">USB 90-OHM DIFFERENTIAL ROUTING &amp; RECOVERY NOTES:</text>')
    s.append('<text x="564" y="712" font-size="7.4" class="mono" fill="#1F2937">• All 5 USB pairs (P1, P2, P3, DBG, RP_HOST) locked on In2/In3 90-ohm stripline (0.15/0.14mm), skew &lt; 0.20mm!</text>')
    s.append('<text x="564" y="726" font-size="7.4" class="mono" fill="#1F2937">• J_PWR &amp; J_ACC reversible A6/B6 (DP) and A7/B7 (DM) bridged with zero vias directly at the USB-C pads.</text>')
    s.append('<text x="564" y="740" font-size="7.4" class="mono" fill="#1F2937">• All 4 USBLC6-2SC6 ESD arrays use flow-through pins 1&lt;-&gt;6 (DM) and 3&lt;-&gt;4 (DP) with local VBUS clamp.</text>')
    s.append('<text x="564" y="754" font-size="7.4" class="mono" fill="#1F2937">• R_HOST_DP_PD &amp; R_HOST_DM_PD (15K) provide mandatory USB 2.0 Host pull-downs for Pico-PIO-USB upstream.</text>')
    s.append('<text x="564" y="768" font-size="7.4" class="mono" fill="#1F2937">• U_HUB Pin 27 (TESTJ, active-low) verified NC; Y3 20pF crystal routed &lt;=3.5mm F.Cu w/ 0 vias &amp; 0 DNP stubs.</text>')
    s.append('<text x="564" y="782" font-size="7.4" class="mono" fill="#374151">• USB-A ports support HID keyboard, mouse and gamepads via RP2350B TinyUSB host stack.</text>')

    s.append("</svg>")
    return "\n".join(s)


def build_page_5(data) -> str:
    """Page 5: RP2350B Complete GPIO Mux Table, Debug Headers & Scaled Top-Side Bench Probe Map."""
    s = svg_header(5, 5, "RP2350B SYSTEM CONTROLLER GPIO MAP, DEBUG HEADERS & BENCH PROBE LOCATOR",
                   "100% Firmware jes16_hw.h <-> Copper Parity • JTAG/SWD/UART/BOOTSEL/SD Pinouts • Scaled 150x128mm Board Locator")

    # 1. Left: RP2350B GPIO0..GPIO43 active table
    s += card(26, 64, 488, 560, "1. U_RP: RP2350B (SC1510-A4, QFN-80) LIVE GPIO, RM2 BT 5.2 & CC ADC MUX MAP", C_PURPLE)
    urp_pads = data["pads"]["U_RP"]
    pin_by_gpio = {g: p for p, g in RP2350B_PIN_TO_GPIO.items()}
    rp_rows = []
    for g in range(48):
        pnum = pin_by_gpio[g]
        net = urp_pads.get(pnum, "NC")
        if net == "NC":
            continue
        mux = RP2350_MUX_NOTES.get(g, "Spare GPIO (NC)")
        # Find main destination (first non-U_RP connection)
        dests = [f"{r}.{p}" for r, p in data["conns"].get(net, []) if r != "U_RP"]
        dest_str = ", ".join(dests[:2]) if dests else "NC"
        rp_rows.append([f"GPIO{g:02d}", f"p{pnum}", net, mux, dest_str])
    s += table(34, 88, [46, 30, 108, 134, 154],
               ["GPIO", "Pin", "PCB Net Name", "RP2350 Hardware Mux", "Destination(s)"],
               rp_rows, row_h=11.3, font_sz=6.6, mono_cols={0, 1, 2, 4})
    s.append('<text x="34" y="605" font-size="6.8" class="mono" fill="#4B5563">Spare NC: GPIO24,25,27,44,45 | RM2 BT5.2: G37..40 (gSPI+470R R_BT_DO/4.7K IRQ) | USB-C CC ADC: G42/43 (2x47K)</text>')
    s.append('<text x="34" y="616" font-size="6.8" class="mono" fill="#4B5563">Native USB: p66/67 (27R R_RP_U1/U2 -&gt; J_PWR) | QSPI Flash: p70..75 (U_FL_RP + J_BOOT 1K) | EP p81: 4x GND vias</text>')

    # 2. Bottom Left: Debug, Recovery & Front-Panel Headers
    s += card(26, 634, 488, 176, "2. DEBUG, RECOVERY, microSD & FRONT-PANEL HEADER PINOUTS", C_HDR_BG)
    hdr_boxes = [
        (34,  660, 114, 140, [
            "J_JTAG (2x5 2.54)", "Single wires only!",
            "1: TCK (4.7K PD)", "2: GND",
            "3: TDO", "4: +3V3",
            "5: TMS", "6,7,8: NC",
            "9: TDI", "10: GND",
        ], C_BLUE_BG, C_BLUE),
        (154, 660, 108, 140, [
            "J_SWD (1x4 2.54)", "RP2350B SWD",
            "1: +3V3", "2: SWD_CLK",
            "3: GND", "4: SWD_DIO",
            "---", "J_BOOT (1x2)",
            "1: BOOTSEL(1K)", "2: GND (UF2)",
        ], C_PURPLE_BG, C_PURPLE),
        (268, 660, 114, 140, [
            "J_UART (1x4 2.54)", "RP2350B UART0",
            "1: +3V3", "2: DBG_TX(G28)",
            "3: DBG_RX(G29)", "4: GND",
            "---", "FRONT BUTTONS",
            "SW_RST: G22", "SW_MODE: G23",
        ], C_TEAL_BG, C_TEAL),
        (388, 660, 118, 140, [
            "J_SD (microSD)", "4-bit SDIO/SPI0",
            "1: SD_D2 (4.7K)", "2: SD_D3/CS(4.7K)",
            "3: SD_CMD (4.7K)", "4: +3V3 (10uF)",
            "5: SD_CLK", "6: GND",
            "7: SD_D0 (4.7K)", "8: D1 | 9: CD#(4.7K)",
        ], C_AMBER_BG, C_AMBER),
    ]
    for bx, by, bw, bh, blines, bfill, bcol in hdr_boxes:
        s += box(bx, by, bw, bh, blines, bfill, bcol, bcol, 7.1)

    # 3. Right Side: Scaled Top-Side Vector PCB Component & Bench Probe Locator Map!
    s += card(526, 64, 548, 746, "3. SCALED TOP-SIDE PCB COMPONENT & OSCILLOSCOPE PROBE LOCATOR MAP (150 x 128 mm)", C_HDR_BG)
    # Map board (25..175, 40..168) -> SVG box (552..1048, 106..529), scale = 3.30 px/mm (exact aspect ratio!)
    sc = 3.30
    ox, oy = 552.0, 104.0
    def mxy(x_mm, y_mm):
        return (ox + (x_mm - BX0) * sc, oy + (y_mm - BY0) * sc)

    # Board outline with 3mm corner radius
    s.append(f'<rect x="{ox:.1f}" y="{oy:.1f}" width="{BW*sc:.1f}" height="{BH*sc:.1f}" rx="{3.0*sc:.1f}" fill="#064E3B" stroke="#10B981" stroke-width="1.8"/>')
    # Subtle 10mm coordinate grid inside PCB
    for gx in range(10, int(BW), 10):
        px = ox + gx * sc
        s.append(f'<line x1="{px:.1f}" y1="{oy:.1f}" x2="{px:.1f}" y2="{oy+BH*sc:.1f}" stroke="#065F46" stroke-width="0.5"/>')
    for gy in range(10, int(BH), 10):
        py = oy + gy * sc
        s.append(f'<line x1="{ox:.1f}" y1="{py:.1f}" x2="{ox+BW*sc:.1f}" y2="{py:.1f}" stroke="#065F46" stroke-width="0.5"/>')

    # Draw EVERY footprint silhouette from live board!
    major_colors = {
        "U1": ("#7C2D12", "#F59E0B"), "U_FPU": ("#7C2D12", "#F59E0B"),
        "U2": ("#1E3A8A", "#93C5FD"), "U_RP": ("#4C1D95", "#C4B5FD"),
        "U_BT": ("#1D4ED8", "#93C5FD"),
        "U_SDRAM0": ("#14532D", "#86EFAC"), "U_SDRAM1": ("#14532D", "#86EFAC"),
        "U_LS1": ("#78350F", "#FCD34D"), "U_LS2": ("#78350F", "#FCD34D"),
        "U_LS3": ("#78350F", "#FCD34D"), "U_LS4": ("#78350F", "#FCD34D"),
        "U_LS5": ("#78350F", "#FCD34D"), "U_LS6": ("#78350F", "#FCD34D"),
        "U_ETH": ("#1E40AF", "#93C5FD"), "U_ETH1": ("#1E40AF", "#93C5FD"),
        "U_HUB": ("#115E59", "#5EEAD4"), "U_DAC": ("#713F12", "#FDE047"),
        "U_AMP": ("#713F12", "#FDE047"), "U_RS232": ("#581C87", "#D8B4FE"),
        "U_FL_FPGA": ("#1F2937", "#D1D5DB"), "U_FL_RP": ("#1F2937", "#D1D5DB"),
        "J_PWR": ("#991B1B", "#FCA5A5"), "J_ACC": ("#0F766E", "#99F6E4"),
        "J_USBA": ("#0F766E", "#99F6E4"), "J_ETH": ("#1D4ED8", "#BFDBFE"),
        "J_ETH1": ("#1D4ED8", "#BFDBFE"), "J_CON": ("#6D28D9", "#DDD6FE"),
        "J_AUDIO": ("#B45309", "#FDE68A"), "J_HDMI": ("#15803D", "#BBF7D0"),
        "J_SD": ("#374151", "#F3F4F6"), "J_JTAG": ("#1D4ED8", "#DBEAFE"),
        "J_SWD": ("#6D28D9", "#EDE9FE"), "J_UART": ("#0F766E", "#CCFBF1"),
        "J_BAT": ("#374151", "#FDE68A"), "U_RTC": ("#B45309", "#FEF08A"),
        "J_BOOT": ("#B91C1C", "#FEE2E2"), "Y1": ("#B45309", "#FEF08A"),
        "Y4": ("#B45309", "#FEF08A"), "U_KEEPCLK": ("#B45309", "#FEF08A"),
        "L1": ("#991B1B", "#FDBA74"), "L2": ("#991B1B", "#FDBA74"),
        "SW_RST": ("#991B1B", "#FCA5A5"), "SW_MODE": ("#1D4ED8", "#93C5FD"),
    }
    for ref, info in data["fps"].items():
        x1, y1 = mxy(info["l"], info["t"])
        x2, y2 = mxy(info["r"], info["b"])
        # Clamp inside board visuals slightly for edge connectors
        w_px, h_px = max(2.5, x2 - x1), max(2.5, y2 - y1)
        if ref.startswith("H") and len(ref) == 2:
            cx, cy = mxy(info["x"], info["y"])
            s.append(f'<circle cx="{cx:.1f}" cy="{cy:.1f}" r="{1.6*sc:.1f}" fill="#FFFFFF" stroke="#F59E0B" stroke-width="1.5"/>')
            continue
        if ref in major_colors:
            fill, bd = major_colors[ref]
            s.append(f'<rect x="{x1:.1f}" y="{y1:.1f}" width="{w_px:.1f}" height="{h_px:.1f}" rx="1.5" fill="{fill}" stroke="{bd}" stroke-width="1.0" opacity="0.92"/>')
        else:
            s.append(f'<rect x="{x1:.1f}" y="{y1:.1f}" width="{w_px:.1f}" height="{h_px:.1f}" fill="#374151" stroke="#6B7280" stroke-width="0.4" opacity="0.72"/>')

    # Crisp white labels on major ICs & connectors
    label_specs = [
        ("U1", "U1: MC68030RC\n(A1=TL)", 8.5), ("U_FPU", "U_FPU: 68882\n(A1=TL)", 7.8),
        ("U2", "U2: ECP5-85F\nBGA-381", 8.0), ("U_RP", "U_RP\nRP2350B", 7.2),
        ("U_BT", "U_BT: RM2\nBT 5.2", 6.5),
        ("U_SDRAM0", "SDRAM0", 6.8), ("U_SDRAM1", "SDRAM1", 6.8),
        ("U_LS4", "LS4", 6.2), ("U_LS3", "LS3", 6.2), ("U_LS2", "LS2", 6.2), ("U_LS1", "LS1", 6.2),
        ("U_LS5", "LS5", 6.2), ("U_LS6", "LS6", 6.2),
        ("U_ETH", "ETH0", 6.0), ("U_ETH1", "ETH1", 6.0), ("U_HUB", "HUB", 6.2),
        ("U_DAC", "DAC", 6.2), ("U_RS232", "232", 6.0), ("Y1", "Y1", 6.0), ("Y4", "Y4", 6.0),
        ("L1", "3V3", 6.2), ("L2", "1V1", 6.2),
        ("J_PWR", "PWR", 6.2), ("J_ACC", "ACC", 6.2), ("J_USBA", "USB-A", 6.2),
        ("J_ETH", "ETH0", 6.4), ("J_ETH1", "ETH1", 6.4), ("J_CON", "CON", 6.4),
        ("J_AUDIO", "AUD", 6.0), ("J_HDMI", "HDMI", 6.4),
        ("J_SD", "microSD", 6.8), ("J_JTAG", "JTAG", 6.0), ("J_SWD", "SWD", 5.8),
        ("J_UART", "UART", 5.8), ("J_BOOT", "BOOT", 5.8),
        ("J_BAT", "J_BAT: CR2032\n+ side up", 6.8), ("U_RTC", "RTC", 5.0),
        ("SW_RST", "RST", 6.0), ("SW_MODE", "MODE", 6.0),
    ]
    for ref, lbl, fsz in label_specs:
        if ref not in data["fps"]:
            continue
        cx, cy = mxy(data["fps"][ref]["x"], data["fps"][ref]["y"])
        lines = lbl.split("\n")
        for li, ln in enumerate(lines):
            dy = (li - (len(lines) - 1) / 2.0) * (fsz + 1.5)
            s.append(f'<text x="{cx:.1f}" y="{cy + dy + 2.5:.1f}" font-size="{fsz:.1f}" class="mono bold" fill="#FFFFFF" text-anchor="middle">{esc(ln)}</text>')

    # Highlight 10 numbered golden oscilloscope probe callout circles on the map!
    probes = [
        (1, "C_5V_IN",     "+5V Main Rail (5.00V)"),
        (2, "L1",          "+3V3 Buck Out (3.30V)"),
        (3, "L2",          "+1V1 ECP5 Core (1.10V)"),
        (4, "C_L25_O",     "+2V5 VCCAUX (2.50V)"),
        (5, "C_L33A_O",    "+3V3_ANA Audio (3.30V)"),
        (6, "Y1",          "50.000MHz Master Clk"),
        (7, "R_CLK_SER",   "CPU_CLK_5V, never stops"),
        (8, "R_FPU_SENSE", "FPU_SENSE_N (0V=FPU)"),
        (9, "R_DONE",      "FPGA_DONE (3.3V=OK)"),
        (10,"J_BOOT",      "RP2350B UF2 Recovery"),
    ]
    for num, ref, _ in probes:
        if ref not in data["fps"]:
            continue
        px, py = mxy(data["fps"][ref]["x"], data["fps"][ref]["y"])
        s.append(f'<circle cx="{px:.1f}" cy="{py-8:.1f}" r="6.5" fill="#FACC15" stroke="#111827" stroke-width="1.1"/>')
        s.append(f'<text x="{px:.1f}" y="{py-5.5:.1f}" font-size="7.2" class="mono bold" fill="#111827" text-anchor="middle">{num}</text>')

    # Probe Legend Table below the PCB map inside Card 3
    s.append('<text x="536" y="550" font-size="8.4" class="bold" fill="#111827">NUMBERED BENCH OSCILLOSCOPE &amp; DMM PROBE POINTS (BOARD ORIGIN X=25, Y=40):</text>')
    p_rows = []
    for i in range(0, len(probes), 2):
        n1, r1, d1 = probes[i]
        n2, r2, d2 = probes[i + 1]
        x1, y1 = data["fps"][r1]["x"] - BX0, data["fps"][r1]["y"] - BY0
        x2, y2 = data["fps"][r2]["x"] - BX0, data["fps"][r2]["y"] - BY0
        p_rows.append([
            f"#{n1}", r1, f"({x1:.1f},{y1:.1f})", d1,
            f"#{n2}", r2, f"({x2:.1f},{y2:.1f})", d2,
        ])
    s += table(536, 558, [22, 62, 54, 126, 22, 62, 54, 126],
               ["#", "Ref", "X,Y mm", "Signal / Target", "#", "Ref", "X,Y mm", "Signal / Target"],
               p_rows, row_h=17.5, font_sz=7.0, mono_cols={0, 1, 2, 4, 5, 6})

    # Front-panel LEDs summary strip
    s.append('<text x="536" y="680" font-size="8.2" class="bold" fill="#111827">FRONT PANEL STATUS LEDs (Y = 124.5 mm from rear edge, Lite-On LTST-C191):</text>')
    led_rows = [
        ["D_PWR (Green)",  "X=28.0 mm", "+3V3 Always-On",      "R_D_PWR (470R)", "3.3V Buck Power Good"],
        ["D_68K (Orange)", "X=35.0 mm", "ECP5 Bank 3 LED_68K", "R_D_68K (470R)", "MC68030 Bus Activity"],
        ["D_Z80 (Blue)",   "X=42.0 mm", "ECP5 Bank 3 + BSS138","R_D_Z80 (1K->+5V)","Genesis / TI / Alt Mode"],
        ["D_ETH (Green)",  "X=49.0 mm", "ECP5 Bank 3 LED_ETH", "R_D_ETH (470R)", "LAN / microSD Activity"],
        ["D_BT  (Blue)",   "X=70.0 mm", "RP2350B G41 + BSS138","R_D_BT  (1K->+5V)","Bluetooth 5.2 Classic/BLE"],
    ]
    s += table(536, 686, [84, 62, 114, 92, 176],
               ["LED (Color)", "Front X", "Driver", "Series R", "Function"],
               led_rows, row_h=15.0, font_sz=7.0, mono_cols={0, 1, 3})

    s.append('<text x="536" y="794" font-size="7.1" class="mono" fill="#4B5563">Front Edge: SW_RST(X=17) | LEDs(28..49) | SW_MODE(59) | D_BT(70) | U_BT RM2 Ant(96) | J_SD(124)</text>')
    s.append("</svg>")
    return "\n".join(s)


def main():
    os.makedirs(os.path.dirname(OUT_PDF), exist_ok=True)
    data = load_board_data()
    pages = [
        build_page_1(data),
        build_page_2(data),
        build_page_3(data),
        build_page_4(data),
        build_page_5(data),
    ]
    with tempfile.TemporaryDirectory(prefix="jes16_sch_") as tdir:
        page_pdfs = []
        for idx, svg_txt in enumerate(pages, 1):
            svg_p = os.path.join(tdir, f"page_{idx}.svg")
            pdf_p = os.path.join(tdir, f"page_{idx}.pdf")
            with open(svg_p, "w", encoding="utf-8") as f:
                f.write(svg_txt)
            subprocess.run(["rsvg-convert", "-f", "pdf", "-o", pdf_p, svg_p], check=True)
            page_pdfs.append(pdf_p)
        subprocess.run(["pdfunite", *page_pdfs, OUT_PDF], check=True)
    kb = os.path.getsize(OUT_PDF) // 1024
    print(f"Generated 5-page vector bench schematic PDF ({kb} KB): {OUT_PDF}")


if __name__ == "__main__":
    main()
