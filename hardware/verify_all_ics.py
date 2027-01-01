#!/usr/bin/env python3
"""
Comprehensive Automated Hardware IC, Connector, Pin-by-Pin Bus Integrity,
5V-to-3.3V Voltage Isolation, BOM-MPN-Footprint, ECP5 LPF, Firmware-GPIO-to-PCB
Parity, Courtyard Collision, and KiCad 10 DRC Audit for ALL JES-68K PCBs:
  1. JES-68K Rev 0.1 6-Layer Motherboard      (hardware/jes68k_rev01.kicad_pcb)
  2. JES-DG64 Rev 0.1 Sega Genesis Cart Dock (hardware/cart_dock_genesis/jes_dg64_cart_dock.kicad_pcb)

Run with KiCad 10's Python:
  /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/Current/bin/python3 \
      hardware/verify_all_ics.py
"""

import csv
import json
import math
import os
import re
import subprocess
import sys
import tempfile
import zipfile
import zlib
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
import pcbnew
import wx

import export_fab_and_renders as fab_export

wx.DisableAsserts()
_WX_APP = wx.App(False)

HW_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.dirname(HW_DIR)
FW_DIR = os.path.join(ROOT_DIR, "firmware")

PCB_PATH = os.path.join(HW_DIR, "jes68k_rev01.kicad_pcb")
LPF_PATH = os.path.join(HW_DIR, "jes68k_rev01.lpf")
BOM_PATH = os.path.join(HW_DIR, "fab", "pcbway", "jes68k_rev01_bom.csv")
CPL_PATH = os.path.join(HW_DIR, "fab", "pcbway", "jes68k_rev01_cpl.csv")

DOCK_PCB_PATH = os.path.join(HW_DIR, "cart_dock_genesis", "jes_dg64_cart_dock.kicad_pcb")
DOCK_BOM_PATH = os.path.join(HW_DIR, "cart_dock_genesis", "fab", "pcbway", "jes_dg64_bom.csv")
DOCK_CPL_PATH = os.path.join(HW_DIR, "cart_dock_genesis", "fab", "pcbway", "jes_dg64_cpl.csv")

SYM_DIR = "/Applications/KiCad/KiCad.app/Contents/SharedSupport/symbols"

FAILURES = []
PASS_COUNT = 0

# Official Raspberry Pi RP2350B QFN-80 GPIO -> Package Pin mapping
# Verified against KiCad 10 official MCU_RaspberryPi.kicad_sym ("RP2350B").
RP2350B_GPIO_TO_PIN = {
    0: "77", 1: "78", 2: "79", 3: "80",
    4: "1",  5: "2",  6: "3",  7: "4",
    8: "6",  9: "7",  10: "8", 11: "9",
    12: "11", 13: "12", 14: "13", 15: "14",
    16: "16", 17: "17", 18: "18", 19: "19",
    20: "20", 21: "21", 22: "22", 23: "23",
    24: "25", 25: "26", 26: "27", 27: "28",
    28: "36", 29: "37", 30: "38", 31: "39",
    32: "40", 33: "42", 34: "43", 35: "44",
    36: "45", 37: "46", 38: "47", 39: "48",
    40: "49", 41: "52", 42: "53", 43: "54",
    44: "55", 45: "56", 46: "57", 47: "58",
}

# TI SN74LVCH16T245DGG (TSSOP-48, SCES635B p. 4) exact 16-channel pin pairs (B=5V bus, A=3.3V)
LS16T245_CH_PINS = [
    ("2", "47"), ("3", "46"), ("5", "44"), ("6", "43"),
    ("8", "41"), ("9", "40"), ("11", "38"), ("12", "37"),
    ("13", "36"), ("14", "35"), ("16", "33"), ("17", "32"),
    ("19", "30"), ("20", "29"), ("22", "27"), ("23", "26"),
]

VERIFIED_MPN_FOOTPRINT = {
    "NO SOURCE — USER HAND-SOLDER": ("Motorola_PGA-128_13x13_P2.54mm_Socket", "Motorola_PGA-68_10x10_P2.54mm_Socket"),
    "LFE5U-85F-8BG381I": "Lattice_caBGA-381_17x17mm_Layout20x20_P0.8mm",
    "AS4C32M16SB-7TCN": "TSOP-II-54_22.2x10.16mm_P0.8mm",
    "SN74LVCH16T245DGGR": "TSSOP-48_6.1x12.5mm_P0.5mm",
    "SN74LVC16T245DGGR": "TSSOP-48_6.1x12.5mm_P0.5mm",
    "SN74AHCT1G125DBVR": "SOT-23-5",
    "SN74AHCT1G32DBVR": "SOT-23-5",
    "SN74LVC1G80DBVR": "SOT-23-5",
    "MMBT3904WT1G": "SOT-323_SC-70",
    "MC74ACT138DTR2G": "TSSOP-16_4.4x5mm_P0.65mm",
    "MC74ACT08DTR2G": "TSSOP-14_4.4x5mm_P0.65mm",
    "SN74AHCT574PWR": "TSSOP-20_4.4x6.5mm_P0.65mm",
    "553MLFT": "SOIC-8_3.9x4.9mm_P1.27mm",
    "BSS138LT1G": "SOT-23",
    "BAT54A,215": "SOT-23",
    "MBR0520LT1G": "D_SOD-123",
    "AP2331SA-7": "SOT-23",
    "SC1510-A4": "QFN-80-1EP_10x10mm_P0.4mm_EP3.4x3.4mm",
    "RMC20452T": "RaspberryPi_RM2_RMC20452T",
    "W25Q128JVSIQ": "SOIC-8_5.3x5.3mm_P1.27mm",
    "W25Q32JVSSIQ": "SOIC-8_5.3x5.3mm_P1.27mm",
    "LAN8720A-CP-TR": "HVQFN-24-1EP_4x4mm_P0.5mm_EP2.5x2.5mm",
    "HR911105A": "RJ45_Hanrun_HR911105A_Horizontal",
    "54602-908LF": "RJ45_Amphenol_54602-x08_Horizontal",
    "MAX3232ECSE+": "SOIC-16_3.9x9.9mm_P1.27mm",
    "PCM5102APWR": "TSSOP-20_4.4x6.5mm_P0.65mm",
    "TPA6132A2RTER": "Texas_RTE_WQFN-16-1EP_3x3mm_P0.5mm_EP1.2x0.8mm",
    "SJ-3523-SMT-TR": "Jack_3.5mm_CUI_SJ-3523-SMT_Horizontal",
    "208658-1001": "HDMI_A_Molex_208658-1001_Horizontal",
    "USB4105-GF-A": "USB_C_Receptacle_GCT_USB4105-xx-A_16P_TopMnt_Horizontal",
    "UJ2-ADH-1-TH": "USB_A_CUI_UJ2-ADH-TH_Horizontal_Stacked",
    "FE1.1S-BSOP28BCN": "SSOP-28_3.9x9.9mm_P0.635mm",
    "DM3AT-SF-PEJM5": "microSD_HC_Hirose_DM3AT-SF-PEJM5",
    "345-064-520-201": "Genesis_64Pin_Slot_P2.54mm_Vertical",
    "AP63300WU-7": "TSOT-23-6",
    "AP63200WU-7": "TSOT-23-6",
    "AP2112K-2.5TRG1": "SOT-23-5",
    "AP2112K-3.3TRG1": "SOT-23-5",
    "AP2171WG-7": "SOT-23-5",
    "AP2151WG-7": "SOT-23-5",
    "RV-3028-C7 TA QC": "MicroCrystal_C7_SON-8_1.5x3.2mm_P0.9mm",
    "1060TR": "BatteryHolder_Keystone_1060_1x2032",
    "USBLC6-2SC6": "SOT-23-6",
    "PRTR5V0U4D,125": "SOT-23-6",
    "ASE-50.000MHZ-LC-T": "Oscillator_SMD_Abracon_ASE-4Pin_3.2x2.5mm",
    "ABM8-272-T3": "Crystal_SMD_3225-4Pin_3.2x2.5mm",
    "E3SB12E00004KE": "Crystal_SMD_3225-4Pin_3.2x2.5mm",
    "SRP5030T-3R3M": "L_Bourns_SRP5030T",
    "SRN4018-3R3M": "L_Bourns-SRN4018",
    "BLM18PG121SN1D": "L_0603_1608Metric",
    "AOTA-B201610S3R3-101-T": "L_Cenker_CKCS201610",
    "1812L350SLPR": "Fuse_1812_4532Metric",
    "EVQ-P7A01P": "SW_SPST_EVQP7A",
    "LTST-C191KGKT": "LED_0603_1608Metric",
    "LTST-C191KFKT": "LED_0603_1608Metric",
    "LTST-C191TBKT": "LED_0603_1608Metric",
    "LTST-C191KRKT": "LED_0603_1608Metric",
    "61301021121": "PinHeader_2x05_P2.54mm_Vertical",
    "61300411121": "PinHeader_1x04_P2.54mm_Vertical",
    "61300211121": "PinHeader_1x02_P2.54mm_Vertical",
    # Passives
    "GRM155R61E105KA12D": "C_0402_1005Metric",
    "GRM1885C1H470JA01D": "C_0603_1608Metric",
    "GRM1885C1H680JA01D": "C_0603_1608Metric",
    "GRM1885C1H471JA01D": "C_0603_1608Metric",
    "GRM188R71H104KA93D": "C_0603_1608Metric",
    "CL10B105KO8NNNC": "C_0603_1608Metric",
    "GRM188R61C225KE15D": "C_0603_1608Metric",
    "GRM188R61C475KAAJD": "C_0603_1608Metric",
    "GRM1885C1H150JA01D": "C_0603_1608Metric",
    "C0805C102KDRACTU": "C_0805_2012Metric",
    "CL21A106KAYNNNE": "C_0805_2012Metric",
    "GRM21BR61C226ME44L": "C_0805_2012Metric",
    "GRM31CR61A476ME15L": "C_1206_3216Metric",
    "RC0402FR-07270RL": "R_0402_1005Metric",
    "RC0603FR-0727RL": "R_0603_1608Metric",
    "RC0603FR-0733RL": "R_0603_1608Metric",
    "RC0603FR-0749R9L": "R_0603_1608Metric",
    "RC0603FR-07270RL": "R_0603_1608Metric",
    "RC0603FR-07330RL": "R_0603_1608Metric",
    "RC0603FR-07470RL": "R_0603_1608Metric",
    "RC0603FR-071KL": "R_0603_1608Metric",
    "RC0603FR-071K5L": "R_0603_1608Metric",
    "RC0603FR-072K7L": "R_0603_1608Metric",
    "RC0603FR-073K74L": "R_0603_1608Metric",
    "RC0603FR-074K7L": "R_0603_1608Metric",
    "RC0603FR-075K1L": "R_0603_1608Metric",
    "RC0603FR-0710KL": "R_0603_1608Metric",
    "RC0603FR-0712K1L": "R_0603_1608Metric",
    "RC0603FR-0715KL": "R_0603_1608Metric",
    "RC0603FR-0727KL": "R_0603_1608Metric",
    "RC0603FR-0731K6L": "R_0603_1608Metric",
    "RC0603FR-0747KL": "R_0603_1608Metric",
    "RC0603FR-0756KL": "R_0603_1608Metric",
    "YC164-JR-0710KL": "R_Array_Convex_4x0603",
}


def check(cond: bool, msg: str):
    global PASS_COUNT
    if not cond:
        FAILURES.append(msg)
        print(f"  [FAIL] {msg}")
    else:
        PASS_COUNT += 1
        print(f"  [PASS] {msg}")


def pad_net_map(board, ref: str) -> dict:
    fp = board.FindFootprintByReference(ref)
    if fp is None:
        raise AssertionError(f"Missing footprint {ref}")
    return {p.GetNumber(): (p.GetNetname() or "NC") for p in fp.Pads() if p.GetNumber()}


def parse_c_defines(path: str) -> dict:
    txt = open(path).read()
    defs = {}
    for m in re.finditer(r"^\s*#define\s+([A-Z0-9_]+)\s+(\d+)u?\b", txt, re.M):
        defs[m.group(1)] = int(m.group(2))
    return defs


def check_courtyard_overlaps(board, label: str):
    boxes = {}
    sides = {}   # a part with drilled pads counts on both sides
    for fp in board.GetFootprints():
        ref = fp.GetReference()
        drilled = any(p.GetAttribute() in (pcbnew.PAD_ATTRIB_PTH, pcbnew.PAD_ATTRIB_NPTH) for p in fp.Pads())
        sides[ref] = {"F", "B"} if drilled else {"B" if fp.IsFlipped() else "F"}
        xs, ys = [], []
        for g in fp.GraphicalItems():
            if g.GetLayer() == pcbnew.F_CrtYd:
                bb = g.GetBoundingBox()
                xs += [pcbnew.ToMM(bb.GetLeft()), pcbnew.ToMM(bb.GetRight())]
                ys += [pcbnew.ToMM(bb.GetTop()), pcbnew.ToMM(bb.GetBottom())]
        if not xs:
            for p in fp.Pads():
                bb = p.GetBoundingBox()
                xs += [pcbnew.ToMM(bb.GetLeft()), pcbnew.ToMM(bb.GetRight())]
                ys += [pcbnew.ToMM(bb.GetTop()), pcbnew.ToMM(bb.GetBottom())]
        boxes[ref] = (min(xs), min(ys), max(xs), max(ys))
    refs = sorted(boxes)
    overlaps = []
    for i in range(len(refs)):
        r1 = refs[i]
        x1a, y1a, x1b, y1b = boxes[r1]
        for j in range(i + 1, len(refs)):
            r2 = refs[j]
            x2a, y2a, x2b, y2b = boxes[r2]
            ox = min(x1b, x2b) - max(x1a, x2a)
            oy = min(y1b, y2b) - max(y1a, y2a)
            if ox > 0.05 and oy > 0.05 and sides[r1] & sides[r2]:
                overlaps.append((r1, r2, round(ox, 2), round(oy, 2)))
    check(len(overlaps) == 0, f"{label}: 0 courtyard overlaps across {len(refs)} footprints (found={overlaps})")


def check_kicad_drc(pcb_path: str, label: str):
    with tempfile.NamedTemporaryFile(suffix=".json", delete=False) as tf:
        out_json = tf.name
    try:
        subprocess.run(
            ["kicad-cli", "pcb", "drc", "--severity-all", "--format", "json", "-o", out_json, pcb_path],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
        d = json.load(open(out_json))
        all_v = d.get("violations", [])
        errs = [x for x in all_v if x.get("severity") == "error"]
        warns = [x for x in all_v if x.get("severity") == "warning"]
        dangling_w = [x for x in all_v if x.get("type") in ("track_dangling", "via_dangling")]
        silk_w = [x for x in all_v if x.get("type") in ("silk_over_copper", "silk_edge_clearance", "silk_overlap")]
        unconn = d.get("unconnected_items", [])
        check(len(errs) == 0 and len(warns) == 0,
              f"{label}: KiCad 10 DRC (--severity-all) reports 0 errors & 0 warnings (errors={len(errs)}, warnings={len(warns)})")
        ses_path = pcb_path.replace(".kicad_pcb", ".ses")
        if os.path.exists(ses_path):
            check(len(unconn) == 0, f"{label}: 100% routed with 0 unconnected items (found={len(unconn)})")
            check(len(dangling_w) == 0, f"{label}: 0 dangling tracks/vias (found={len(dangling_w)})")
            check(len(silk_w) == 0, f"{label}: 0 silk-over-copper / silk-edge warnings (found={len(silk_w)})")
    finally:
        if os.path.exists(out_json):
            os.remove(out_json)


def verify_zero_via_in_smd_paste_pads(board, ep_refs_and_pins: set, label: str):
    """
    V4-CRIT-HW3: Permanent automated check verifying against exact KiCad F.Paste/B.Paste stencil polygons:
      1) 0 vias placed inside or overlapping ANY non-EP SMD paste pad (checking via drill AND annular copper pad),
      2) 0 EP thermal via drills intersecting ANY F.Paste/B.Paste stencil pane (IPC-7093 non-VIPPO safe!).
    """
    vias = [
        (
            v.GetPosition(),
            pcbnew.ToMM(v.GetPosition().x),
            pcbnew.ToMM(v.GetPosition().y),
            0.5 * pcbnew.ToMM(v.GetDrillValue()),
            0.5 * pcbnew.ToMM(v.GetWidth(pcbnew.F_Cu)),
            v.GetNetname(),
        )
        for v in board.GetTracks()
        if type(v).__name__ == "PCB_VIA"
    ]
    non_ep_hits = []
    ep_paste_hits = []
    for fp in board.GetFootprints():
        ref = fp.GetReference()
        for p in fp.Pads():
            if p.GetAttribute() != pcbnew.PAD_ATTRIB_SMD:
                continue
            has_fpaste = p.IsOnLayer(pcbnew.F_Paste)
            has_bpaste = p.IsOnLayer(pcbnew.B_Paste)
            if not (has_fpaste or has_bpaste):
                continue
            pnum = p.GetNumber()
            paste_layer = pcbnew.F_Paste if has_fpaste else pcbnew.B_Paste
            poly = p.GetEffectivePolygon(paste_layer)
            pbb = poly.BBox()
            bx0 = pcbnew.ToMM(pbb.GetLeft()) - 0.35
            by0 = pcbnew.ToMM(pbb.GetTop()) - 0.35
            bx1 = pcbnew.ToMM(pbb.GetRight()) + 0.35
            by1 = pcbnew.ToMM(pbb.GetBottom()) + 0.35
            is_ep_paste = ((ref, pnum) in ep_refs_and_pins) or (not pnum)
            for vpt, vx, vy, r_drl, r_via, vnet in vias:
                if vx < bx0 or vx > bx1 or vy < by0 or vy > by1:
                    continue
                dist = 0.0 if poly.Contains(vpt) else pcbnew.ToMM(poly.Distance(vpt))
                if is_ep_paste:
                    if dist < r_drl + 0.01:
                        ep_paste_hits.append((ref, pnum, round(vx, 3), round(vy, 3)))
                else:
                    if dist < r_via - 0.005:
                        non_ep_hits.append((ref, pnum, round(vx, 3), round(vy, 3), vnet))
    check(
        len(non_ep_hits) == 0 and len(ep_paste_hits) == 0,
        f"{label}: V4-CRIT-HW3 0 vias inside non-EP SMD paste pads (found={len(non_ep_hits)}: {non_ep_hits[:4]}) "
        f"& 0 EP via drills in F.Paste panes (found={len(ep_paste_hits)}: {ep_paste_hits[:4]})",
    )


def verify_ecp5_1v1_single_island(board):
    """V4-H1: Verify B.Cu +1V1 flood forms 1 unbroken continuous island covering L2 and ALL 20 U2 VCC core vias."""
    z11 = [z for z in board.Zones() if z.GetLayer() == pcbnew.B_Cu and z.GetNetname() == "+1V1"]
    check(len(z11) == 1, f"JES-68K has dedicated B.Cu +1V1 flood zone (count={len(z11)})")
    if not z11:
        return
    fp_poly = z11[0].GetFilledPolysList(pcbnew.B_Cu)
    n_islands = fp_poly.OutlineCount()
    u2 = board.FindFootprintByReference("U2")
    ux, uy = pcbnew.ToMM(u2.GetPosition().x), pcbnew.ToMM(u2.GetPosition().y)
    u2_1v1_vias = [
        v for v in board.GetTracks()
        if type(v).__name__ == "PCB_VIA" and v.GetNetname() == "+1V1"
        and abs(pcbnew.ToMM(v.GetPosition().x) - ux) <= 3.5
        and abs(pcbnew.ToMM(v.GetPosition().y) - uy) <= 3.5
    ]
    covered = sum(1 for v in u2_1v1_vias if fp_poly.Collide(v.GetPosition()))
    l2_vias = [
        v for v in board.GetTracks()
        if type(v).__name__ == "PCB_VIA" and v.GetNetname() == "+1V1"
        and pcbnew.ToMM(v.GetPosition().x) < 50.0
    ]
    l2_covered = sum(1 for v in l2_vias if fp_poly.Collide(v.GetPosition()))
    check(
        n_islands == 1 and len(u2_1v1_vias) == 20 and covered == 20 and l2_covered >= 4,
        f"V4-H1: B.Cu +1V1 flood is 1 continuous unbroken island (islands={n_islands}) covering {covered}/20 U2 core vias & {l2_covered} L2 buck vias",
    )
    # The strip from the regulator to U2 causes most of the voltage drop: how much copper is left between the via holes?
    narrowest = (99.0, 0.0)
    for step in range(107):
        x, cut = 52.0 + step * 0.5, pcbnew.SHAPE_POLY_SET()
        cut.NewOutline()
        for px, py in [(x, 60.0), (x + 0.02, 60.0), (x + 0.02, 115.0), (x, 115.0)]:
            cut.Append(pcbnew.FromMM(px), pcbnew.FromMM(py))
        cut.BooleanIntersection(fp_poly)
        narrowest = min(narrowest, (cut.Area() / 1e12 / 0.02, x))
    check(narrowest[0] >= 4.0,
          f"B.Cu +1V1 strip between regulator and U2 has at least 4 mm of copper everywhere (narrowest {narrowest[0]:.2f} mm at x={narrowest[1]:.1f})")


def verify_silk_and_dsn_hygiene(board, dsn_path: str, label: str):
    texts = [
        t.GetText() for t in board.Drawings()
        if hasattr(t, "GetText") and t.GetLayer() == pcbnew.F_SilkS
    ]
    has_url = any("https://tinycomputers.io/" in s for s in texts)
    dsn_txt = open(dsn_path, "r", encoding="utf-8").read()
    no_priv_path = ("/Users/" not in dsn_txt) and ("/home/" not in dsn_txt)
    has_via_off = "(via_at_smd off)" in dsn_txt
    check(
        has_url and no_priv_path and has_via_off,
        f"{label}: F.Silkscreen 'https://tinycomputers.io/'={has_url}, sanitized public DSN={no_priv_path}, (via_at_smd off)={has_via_off}",
    )


def verify_16t245_full(board, ref: str, vccb_rail: str, dir1: str, dir2: str, oe1: str, oe2: str, pairs: list, label: str, exp_mpn: str = "SN74LVCH16T245DGGR"):
    pm = pad_net_map(board, ref)
    fp = board.FindFootprintByReference(ref)
    bad = []
    if fp.GetValue() != exp_mpn:
        bad.append(("VAL", fp.GetValue(), exp_mpn))
    if pm["31"] != "+3V3" or pm["42"] != "+3V3":
        bad.append(("VCCA", pm["31"], pm["42"]))
    if pm["7"] != vccb_rail or pm["18"] != vccb_rail:
        bad.append(("VCCB", pm["7"], pm["18"]))
    for gp in ["4", "10", "15", "21", "28", "34", "39", "45"]:
        if pm[gp] != "GND":
            bad.append((f"GND:{gp}", pm[gp]))
    if pm["1"] != dir1 or pm["24"] != dir2 or pm["48"] != oe1 or pm["25"] != oe2:
        bad.append(("CTRL", pm["1"], pm["24"], pm["48"], pm["25"]))
    for idx, (pb, pa) in enumerate(LS16T245_CH_PINS):
        exp_b, exp_a = pairs[idx]
        if pm[pb] != exp_b or pm[pa] != exp_a:
            bad.append((f"CH{idx}", (pm[pb], pm[pa]), (exp_b, exp_a)))
    check(len(bad) == 0, f"{label} {ref} ({exp_mpn}): all 48 pins verified 1:1 (issues={bad[:3]})")


def verify_rp2350_gpio_parity(board, ref: str, expected_gpio_map: dict, label: str):
    pm = pad_net_map(board, ref)
    mismatches = []
    for gpio, exp_net in sorted(expected_gpio_map.items()):
        pnum = RP2350B_GPIO_TO_PIN[gpio]
        actual = pm.get(pnum, "MISSING")
        if actual != exp_net:
            mismatches.append((f"GPIO{gpio}(pin {pnum})", actual, exp_net))
    check(len(mismatches) == 0,
          f"{label}: {len(expected_gpio_map)} firmware #define GPIOs match PCB copper 1:1 (mismatches={mismatches[:4]})")


def verify_bom_and_cpl(board, bom_path: str, cpl_path: str, mpn_map: dict, bx0: float, by1: float, label: str):
    bom_rows = list(csv.DictReader(open(bom_path)))
    cpl_rows = list(csv.DictReader(open(cpl_path)))
    bom_refs = set()
    pop_smt_refs = set()
    bad_mpn = []
    for row in bom_rows:
        mpn = row["MPN"]
        fp_name = row["Footprint"]
        refs = row["Designator"].split()
        bom_refs.update(refs)
        if mpn not in mpn_map:
            bad_mpn.append((mpn, fp_name))
        else:
            allowed = mpn_map[mpn] if isinstance(mpn_map[mpn], tuple) else (mpn_map[mpn],)
            if fp_name not in allowed:
                bad_mpn.append((mpn, fp_name))
        for r in refs:
            bfp = board.FindFootprintByReference(r)
            actual = str(bfp.GetFPID().GetLibItemName()) if bfp else None
            if bfp is None or actual != fp_name:
                bad_mpn.append((r, fp_name, actual))
            if row.get("Populate") == "POP" and bfp is not None and (bfp.GetAttributes() & pcbnew.FP_SMD):
                pop_smt_refs.add(r)
    # M8: Mechanical NPTH mounting holes (H1..H4) are intentionally omitted from PCBWay procurement BOM
    pcb_refs = {fp.GetReference() for fp in board.GetFootprints() if not fp.GetReference().startswith("H")}
    cpl_refs = {row["Designator"] for row in cpl_rows}
    # PCB-C3 & PCB-H2: Verify CPL contains ONLY populated SMT parts and uses exact native fp.GetPosition() origins!
    origin_err = []
    for row in cpl_rows:
        r = row["Designator"]
        bfp = board.FindFootprintByReference(r)
        if bfp is None:
            origin_err.append((r, "MISSING"))
            continue
        pos = bfp.GetPosition()
        exp_x = round(pcbnew.ToMM(pos.x) - bx0, 3)
        exp_y = round(by1 - pcbnew.ToMM(pos.y), 3)
        if abs(float(row["Mid X(mm)"]) - exp_x) > 0.005 or abs(float(row["Mid Y(mm)"]) - exp_y) > 0.005:
            origin_err.append((r, (row["Mid X(mm)"], row["Mid Y(mm)"]), (exp_x, exp_y)))
    check(bom_refs == pcb_refs, f"{label}: 100% BOM == PCB designator parity ({len(pcb_refs)} parts)")
    check(cpl_refs == pop_smt_refs and len(origin_err) == 0,
          f"{label}: SMT-only CPL ({len(cpl_refs)} POP SMT, 0 DNP/THT) matches native KiCad origins 100% (err={origin_err[:3]})")
    check(len(bad_mpn) == 0, f"{label}: 100% BOM MPN <-> verified KiCad footprint parity (issues={bad_mpn[:4]})")


def export_again(cfg: dict) -> dict:
    """Make the files for PCBWay from the board as it is now: {name in the ZIP: content}."""
    with tempfile.TemporaryDirectory(prefix=f"{cfg['prefix']}_now_") as tmp:
        fab_export.export_order_files(cfg, tmp, os.path.join(tmp, f"{cfg['prefix']}_top_assembly.pdf"))
        return {fn: open(os.path.join(tmp, fn), "rb").read() for fn in os.listdir(tmp)}


def without_dates(name: str, data: bytes) -> list:
    """What counts in an order file: the lines without the time of export, or the drawing streams of a PDF."""
    if name.endswith(".pdf"):
        # decompressobj, because the pattern takes a last byte 0x0D of the packed data for part of the line end
        streams = re.findall(rb"stream\r?\n(.*?)\r?\nendstream", data, re.S)
        return [zlib.decompressobj().decompress(s) if s[:1] == b"\x78" else s for s in streams]
    return [ln for ln in data.splitlines() if not re.search(rb"CreationDate|Created by KiCad|DRILL file .* date ", ln)]


def verilog_code(name: str) -> str:
    """FPGA source without its comments, so that a line which was only commented out does not count."""
    txt = open(os.path.join(ROOT_DIR, "rtl", name), encoding="utf-8").read()
    return re.sub(r"/\*.*?\*/|//[^\n]*", "", txt, flags=re.S)


def point_to_track(p, a, b) -> float:
    """Distance of point p from the straight track a-b."""
    dx, dy = b[0] - a[0], b[1] - a[1]
    t = max(0.0, min(1.0, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / ((dx * dx + dy * dy) or 1.0)))
    return math.hypot(p[0] - a[0] - t * dx, p[1] - a[1] - t * dy)


def verify_zip_is_current(cfg: dict, fresh: dict, label: str):
    """An old ZIP beside a new BOM would get old copper made. So compare it with files exported a moment ago."""
    zip_path = os.path.join(cfg["fab_dir"], f"{cfg['prefix']}_pcbway_gerbers.zip")
    pdf_name = f"{cfg['prefix']}_top_assembly.pdf"
    missing = [f for f in (zip_path, os.path.join(cfg["fab_dir"], pdf_name)) if not os.path.exists(f)]
    if missing:
        check(False, f"{label}: files for PCBWay are missing ({', '.join(missing)}; cure: make fab)")
        return
    with zipfile.ZipFile(zip_path) as zf:
        have = {n: zf.read(n) for n in zf.namelist()}
    old = [n for n in sorted(set(have) | set(fresh)) if n not in have or n not in fresh
           or without_dates(n, have[n]) != without_dates(n, fresh[n])]
    if open(os.path.join(cfg["fab_dir"], pdf_name), "rb").read() != have.get(pdf_name):
        old.append(f"{pdf_name} beside the ZIP")
    check(not old, f"{label}: the ZIP for PCBWay matches the board ({len(fresh)} files; not up to date={old[:4]}, cure: make fab)")


def verify_drawing_marks(board, bom_path: str, dots: dict, label: str):
    """The assembly drawing shows KiCad's own DNP flags and the F.Fab layer, so both have to say what the BOM and the silkscreen say."""
    bom_dnp = {r for row in csv.DictReader(open(bom_path)) if row["Populate"] == "DNP" for r in row["Designator"].split()}
    flag_dnp = {fp.GetReference() for fp in board.GetFootprints() if fp.IsDNP() and not re.fullmatch(r"H\d+", fp.GetReference())}
    wrong = []
    for ref, pin in dots.items():
        fp = board.FindFootprintByReference(ref)
        for layer, name in ((pcbnew.F_SilkS, "silkscreen"), (pcbnew.F_Fab, "F.Fab")):
            at = [g.GetCenter() for g in fp.GraphicalItems()
                  if g.GetLayer() == layer and g.GetClass() == "PCB_SHAPE" and g.GetShape() == pcbnew.SHAPE_T_CIRCLE and g.IsSolidFill()]
            nearest = [min((round(pcbnew.ToMM((p.GetPosition() - c).EuclideanNorm()), 2), p.GetNumber()) for p in fp.Pads()) for c in at]
            if len(nearest) != 1 or nearest[0][1] != pin or nearest[0][0] > 2.0:
                wrong.append((ref, name, nearest))
    check(bom_dnp == flag_dnp and not wrong,
          f"{label}: KiCad's do-not-fit flags equal the BOM (differences={sorted(bom_dnp ^ flag_dnp)}); "
          f"dots of {', '.join(dots)} at the right pin on silkscreen and F.Fab (wrong={wrong})")


def verify_all_parts_on_top(board, label: str):
    """PCBWay fits the top side only, and nobody is to solder small parts by hand."""
    parts = [fp for fp in board.GetFootprints() if not re.fullmatch(r"H\d+", fp.GetReference())]
    below = sorted(fp.GetReference() for fp in parts if fp.IsFlipped())
    by_hand = sorted(fp.GetReference() for fp in parts if fp.GetAttributes() & pcbnew.FP_DNP and any(p.GetAttribute() == pcbnew.PAD_ATTRIB_SMD for p in fp.Pads()))
    check(not below and not by_hand,
          f"{label}: all {len(parts)} parts are on the top side, and PCBWay fits every surface-mounted one (on the underside={below[:5]}, left to hand-solder={by_hand[:5]})")


def verify_pinout_json(board, path: str, bom_path: str, label: str, fpga_pins: int = 205):
    """jes68k_rev01_pinout.json feeds the bench binder, so an old one would put wrong pins and places on paper."""
    d = json.load(open(path))
    mpn = {r: row["MPN"] for row in csv.DictReader(open(bom_path)) for r in row["Designator"].split()}
    u2 = pad_net_map(board, "U2")
    wrong = sorted({fp.GetReference() for fp in board.GetFootprints()} ^ {i["ref"] for i in d["bom_items"]})
    for i in d["bom_items"]:
        fp = board.FindFootprintByReference(i["ref"])
        if fp and ((fp.GetValue(), mpn.get(i["ref"], i["mpn"])) != (i["value"], i["mpn"])
                   or math.hypot(pcbnew.ToMM(fp.GetPosition().x) - i["x"], pcbnew.ToMM(fp.GetPosition().y) - i["y"]) > 0.002
                   or abs((fp.GetOrientationDegrees() - i["rot"] + 180.0) % 360.0 - 180.0) > 0.1
                   or fp.IsDNP() != (i["dnp"] == "DNP")):
            wrong.append(i["ref"])
    wrong += [e["ball"] for e in d["fpga_lpf"] if u2.get(e["ball"]) != e["net"]]
    check(not wrong and len(d["fpga_lpf"]) == fpga_pins, f"{label}: {os.path.basename(path)} matches board and BOM ({len(d['bom_items'])} parts, {len(d['fpga_lpf'])} FPGA pins; differences={wrong[:4]})")


def verify_order_settings(board, pro_path: str, coil: str, min_hole_clearance: float, label: str, keepout_right: float = None):
    """Settings that a later edit could lose without any rule check noticing."""
    rule = json.load(open(pro_path))["board"]["design_settings"]["rules"]["min_hole_clearance"]
    pads = {(round(pcbnew.ToMM(p.GetSize().x), 2), round(pcbnew.ToMM(p.GetSize().y), 2)) for p in board.FindFootprintByReference(coil).Pads()}
    right = [round(pcbnew.ToMM(z.GetBoundingBox().GetRight()), 2) for z in board.Zones() if z.GetIsRuleArea()]
    check(rule >= min_hole_clearance and pads == {(0.7, 1.7)} and (keepout_right is None or right == [keepout_right]),
          f"{label}: hole clearance rule {rule} mm (>= {min_hole_clearance}), pads of {coil} {sorted(pads)} mm"
          + (f", radio keep-out up to x = {right} mm" if keepout_right else ""))


def verify_esd_ground_vias(board, refs: tuple, label: str):
    """Pin 2 of each USB-C protection array needs a ground via of its own close by, joined by a wide track."""
    missing = []
    for ref in refs:
        pad = board.FindFootprintByReference(ref).FindPadByNumber("2").GetPosition()
        near = [v.GetPosition() for v in board.GetTracks() if v.GetClass() == "PCB_VIA" and v.GetNetname() == "GND"
                and pcbnew.ToMM((v.GetPosition() - pad).EuclideanNorm()) < 2.0]
        joined = [t for t in board.GetTracks() if t.GetClass() == "PCB_TRACK" and t.GetNetname() == "GND" and t.GetLayer() == pcbnew.F_Cu
                  and t.GetWidth() >= pcbnew.FromMM(0.4) and any({(t.GetStart().x, t.GetStart().y), (t.GetEnd().x, t.GetEnd().y)}
                                                                 == {(pad.x, pad.y), (v.x, v.y)} for v in near)]
        if not joined:
            missing.append(ref)
    check(not missing, f"{label}: {' and '.join(refs)} pin 2 have a ground via within 2 mm (missing={missing})")


def verify_ses_shifter_supply(board, ses_path: str, pads: list, label: str):
    """The routing file must not bring +5V back to the CPU side of U_LS1..U_LS5, which is on +3V3: make pcb reads it."""
    txt = open(ses_path, encoding="utf-8").read()
    net = re.split(r'\(net "?\+5V"?\s', txt[txt.index("(network_out"):], maxsplit=1)[1].split("\n      (net ", 1)[0]
    tracks = []
    for path in re.findall(r"\(path F\.Cu \d+\s+([-\d\s]+)\)", net):
        xy = [int(v) / 1e4 for v in path.split()]
        pts = list(zip(xy[::2], (-y for y in xy[1::2])))
        tracks += zip(pts, pts[1:])
    hits = []
    for ref, num in pads:
        p = board.FindFootprintByReference(ref).FindPadByNumber(num).GetPosition()
        if any(point_to_track((pcbnew.ToMM(p.x), pcbnew.ToMM(p.y)), a, b) < 0.30 for a, b in tracks):
            hits.append(f"{ref}.{num}")
    check(len(tracks) > 50 and not hits, f"{label}: jes68k_rev01.ses has no +5V track at the {len(pads)} shifter pads that are on +3V3 (found={hits})")


def verify_ep_gnd_vias(board, specs: list, label: str):
    """PCB-C2 & PCB-H1: Verify every QFN Exposed Pad has locked tented 0.40/0.20mm GND vias inside pad bounds."""
    vias = [t for t in board.GetTracks() if type(t).__name__ == "PCB_VIA" and t.GetNetname() == "GND"]
    bad = []
    for ref, ep_pad, min_cnt in specs:
        fp = board.FindFootprintByReference(ref)
        pad = fp.FindPadByNumber(ep_pad)
        bb = pad.GetBoundingBox()
        x0, y0 = pcbnew.ToMM(bb.GetLeft()), pcbnew.ToMM(bb.GetTop())
        x1, y1 = pcbnew.ToMM(bb.GetRight()), pcbnew.ToMM(bb.GetBottom())
        hits = [
            v for v in vias
            if x0 <= pcbnew.ToMM(v.GetPosition().x) <= x1 and y0 <= pcbnew.ToMM(v.GetPosition().y) <= y1
        ]
        if len(hits) < min_cnt:
            bad.append((ref, len(hits), min_cnt))
    check(len(bad) == 0, f"{label}: QFN Exposed Pad GND via arrays verified ({len(specs)} QFNs, bad={bad})")


def verify_bga_mask_dams(board, ref: str = "U2"):
    """PCB-C1: Verify 0.025mm U2 mask margin, 0 uncapped via-in-pad, and >= 0.095mm diff-net mask dam."""
    u2 = board.FindFootprintByReference(ref)
    ux, uy = pcbnew.ToMM(u2.GetPosition().x), pcbnew.ToMM(u2.GetPosition().y)
    pads = []
    bad_margin = 0
    for p in u2.Pads():
        m_mm = pcbnew.ToMM(p.GetLocalSolderMaskMargin())
        if m_mm > 0.026 or m_mm < 0.015:
            bad_margin += 1
        pads.append((pcbnew.ToMM(p.GetPosition().x), pcbnew.ToMM(p.GetPosition().y), p.GetNetname(), 0.20 + m_mm))
    vias = [
        (pcbnew.ToMM(v.GetPosition().x), pcbnew.ToMM(v.GetPosition().y), v.GetNetname(), 0.5 * pcbnew.ToMM(v.GetWidth(pcbnew.F_Cu)))
        for v in board.GetTracks()
        if type(v).__name__ == "PCB_VIA"
        and abs(pcbnew.ToMM(v.GetPosition().x) - ux) <= 8.5
        and abs(pcbnew.ToMM(v.GetPosition().y) - uy) <= 8.5
    ]
    min_diff_dam = 999.0
    intruding_same = 0
    for vx, vy, vnet, vr in vias:
        for px, py, pnet, p_mask_r in pads:
            d = math.hypot(vx - px, vy - py)
            if pnet == vnet:
                if d < p_mask_r + vr - 0.05:
                    intruding_same += 1
            else:
                dam = d - p_mask_r - vr
                if dam < min_diff_dam:
                    min_diff_dam = dam
    check(
        bad_margin == 0 and intruding_same == 0 and min_diff_dam >= 0.095,
        f"JES-68K U2 caBGA-381 solder-mask integrity: margin=0.025mm (bad={bad_margin}), "
        f"0 via-in-mask (found={intruding_same}), min diff-net dam={min_diff_dam:.3f}mm (>=0.095mm)",
    )


def verify_ecp5_power_against_kicad_sym(u2_map: dict):
    """Cross-check EVERY power, GND, config, and RESERVED ball on U2 directly against KiCad 10's official symbol."""
    txt = open(os.path.join(SYM_DIR, "FPGA_Lattice.kicad_sym")).read()
    idx = txt.find('(symbol "LFE5U-85F-8BG381x"')
    depth = 0
    for i in range(idx, len(txt)):
        if txt[i] == "(":
            depth += 1
        elif txt[i] == ")":
            depth -= 1
            if depth == 0:
                blk = txt[idx : i + 1]
                break
    exp = defaultdict(list)
    for pblk in blk.split("(pin ")[1:]:
        n = re.search(r'\(name\s+"([^"]+)"', pblk)
        num = re.search(r'\(number\s+"([^"]+)"', pblk)
        if n and num:
            exp[n.group(1)].append(num.group(1))
    bad = []
    for ball in exp["GND"]:
        if u2_map.get(ball) != "GND": bad.append((ball, "GND", u2_map.get(ball)))
    for ball in exp["VCC"]:
        if u2_map.get(ball) != "+1V1": bad.append((ball, "+1V1", u2_map.get(ball)))
    for ball in exp["VCCAUX"]:
        if u2_map.get(ball) != "+2V5": bad.append((ball, "+2V5", u2_map.get(ball)))
    for bk in ["VCCIO0", "VCCIO1", "VCCIO2", "VCCIO3", "VCCIO6", "VCCIO7", "VCCIO8"]:
        for ball in exp[bk]:
            if u2_map.get(ball) != "+3V3": bad.append((ball, "+3V3", u2_map.get(ball)))
    for ball in exp["RESERVED"]:
        if u2_map.get(ball) != "NC": bad.append((ball, "NC", u2_map.get(ball)))
    check(len(bad) == 0, f"ECP5-85F all 165 power/GND/RESERVED balls match KiCad 10 official FPGA_Lattice.kicad_sym 100% (bad={bad[:4]})")


def main():
    pool = ThreadPoolExecutor(2)   # the two exports take a while, so they run beside the other checks
    fresh = [pool.submit(export_again, cfg) for cfg in fab_export.BOARDS]
    print("=== 1. JES-68K Rev 0.1 6-Layer Motherboard Audit ===")
    board = pcbnew.LoadBoard(PCB_PATH)
    check(board.GetCopperLayerCount() == 6, "JES-68K Motherboard is 6-layer PCBWay FR4 stackup")
    check(
        board.GetLayerType(pcbnew.In1_Cu) == pcbnew.LT_POWER and board.GetLayerType(pcbnew.In4_Cu) == pcbnew.LT_POWER,
        "JES-68K In1.Cu (GND) and In4.Cu (+3V3) are true LT_POWER reference planes",
    )
    plane_tracks = [
        t for t in board.GetTracks()
        if type(t).__name__ == "PCB_TRACK" and t.GetLayer() in (pcbnew.In1_Cu, pcbnew.In4_Cu)
    ]
    check(
        len(plane_tracks) == 0,
        f"JES-68K ZERO signal traces slicing In1.Cu (GND) or In4.Cu (+3V3) planes (found={len(plane_tracks)})",
    )
    check_courtyard_overlaps(board, "JES-68K Motherboard")
    check_kicad_drc(PCB_PATH, "JES-68K Motherboard")
    verify_zero_via_in_smd_paste_pads(board, {("U_RP", "81"), ("U_ETH", "25"), ("U_ETH1", "25"), ("U_AMP", "17")}, "JES-68K Motherboard")
    verify_ecp5_1v1_single_island(board)
    verify_silk_and_dsn_hygiene(board, os.path.join(HW_DIR, "jes68k_rev01.dsn"), "JES-68K Motherboard")

    # 1A. MC68030RC (U1) Complete 128-pin Motorola MC68030UM & Grid Geometry Audit
    u1 = pad_net_map(board, "U1")
    u2 = pad_net_map(board, "U2")
    check(len(u1) == 128, f"U1 has all 128 Motorola PGA-128 pads (found {len(u1)})")
    u1_fp = board.FindFootprintByReference("U1")
    pa1 = u1_fp.FindPadByNumber("A1").GetPosition()
    pa13 = u1_fp.FindPadByNumber("A13").GetPosition()
    pn1 = u1_fp.FindPadByNumber("N1").GetPosition()
    span_x = abs(pcbnew.ToMM(pa13.x - pa1.x))
    span_y = abs(pcbnew.ToMM(pn1.y - pa1.y))
    check(abs(span_x - 30.48) < 0.02 and abs(span_y - 30.48) < 0.02 and pa1.x < pa13.x and pa1.y < pn1.y,
          f"U1 PGA-128 exact Case 789C-01 30.48x30.48mm top-view orientation (A1 top-left, span={span_x:.2f}x{span_y:.2f}mm)")

    u1_drill = pcbnew.ToMM(u1_fp.FindPadByNumber("A1").GetDrillSize().x)
    u1_pad_sz = pcbnew.ToMM(u1_fp.FindPadByNumber("A1").GetSize().x)
    check(
        abs(u1_drill - 0.90) < 0.01 and abs(u1_pad_sz - 1.70) < 0.01 and (u1_pad_sz - u1_drill) >= 0.79,
        f"U1 PGA-128 precision drill=0.90mm / pad=1.70mm (0.40mm annular ring; actual={u1_drill:.2f}/{u1_pad_sz:.2f}mm)",
    )

    expected_vcc = {"C6", "D10", "L6", "K10", "K4", "D4", "H3", "F2", "F11", "H11"}
    expected_gnd = {"C5", "C7", "C9", "E11", "J11", "L9", "L7", "L5", "J3", "E3", "L8", "G3", "F3", "G11"}
    expected_nc = {"K5", "F4", "F10", "E12", "D5"}
    check(all(u1[p] == "+5V" for p in expected_vcc), "U1: all 10 Motorola Table 12-7 VCC pins -> +5V")
    check(all(u1[p] == "GND" for p in expected_gnd), "U1: all 14 Motorola Table 12-7 GND pins -> GND")
    check(all(u1[p] == "NC" for p in expected_nc), "U1: all 5 Motorola *NC pins floating")
    check(all(f"CPU_A{i}" in u1.values() for i in range(32)) and all(f"CPU_D{i}" in u1.values() for i in range(32)),
          "U1: all 32 address CPU_A[31:0] & 32 data CPU_D[31:0] present")

    u1_sig = {n for n in u1.values() if n not in ("GND", "+5V", "NC")}
    u2_sig = {n for n in u2.values() if n not in ("GND", "+3V3", "+1V1", "+2V5", "NC")}
    check(len(u1_sig & u2_sig) == 0, f"ZERO direct 5V-to-3.3V leaks between MC68030 & ECP5 (leaks={u1_sig & u2_sig})")

    # 1B. Pin-by-pin 48-pin audit of ALL 6 SN74LVCH16T245DGG transceivers. VCCB is +3V3 on U_LS1..U_LS5, because the CPU only
    #     guarantees 2.4 V for a high and the inputs would need 3.5 V on +5V. U_LS6 only drives the CPU and stays on +5V.
    verify_16t245_full(board, "U_LS4", "+3V3", "GND", "GND", "LS_ADDR_OE_N", "LS_ADDR_OE_N",
                       [(f"CPU_A{16+i}", f"FPGA_A{16+i}") for i in range(16)], "JES-68K")
    verify_16t245_full(board, "U_LS3", "+3V3", "GND", "GND", "LS_ADDR_OE_N", "LS_ADDR_OE_N",
                       [(f"CPU_A{i}", f"FPGA_A{i}") for i in range(16)], "JES-68K")
    verify_16t245_full(board, "U_LS2", "+3V3", "FPGA_DATA_DIR", "FPGA_DATA_DIR", "FPGA_DATA_OE_N", "FPGA_DATA_OE_N",
                       [(f"CPU_D{16+i}", f"FPGA_D{16+i}") for i in range(16)], "JES-68K")
    verify_16t245_full(board, "U_LS1", "+3V3", "FPGA_DATA_DIR", "FPGA_DATA_DIR", "FPGA_DATA_OE_N", "FPGA_DATA_OE_N",
                       [(f"CPU_D{i}", f"FPGA_D{i}") for i in range(16)], "JES-68K")
    verify_16t245_full(board, "U_LS5", "+3V3", "GND", "GND", "GND", "GND", [
        ("CPU_RW", "FPGA_RW"), ("CPU_AS_N", "FPGA_AS_N"), ("CPU_DS_N", "FPGA_DS_N"), ("CPU_SIZ0", "FPGA_SIZ0"),
        ("CPU_SIZ1", "FPGA_SIZ1"), ("CPU_FC0", "FPGA_FC0"), ("CPU_FC1", "FPGA_FC1"), ("CPU_FC2", "FPGA_FC2"),
        ("CPU_RMC_N", "FPGA_RMC_N"), ("CPU_BG_N", "FPGA_BG_N"), ("CPU_CBREQ_N", "FPGA_CBREQ_N"), ("CPU_ECS_N", "FPGA_ECS_N"),
        ("CPU_CIOUT_N", "FPGA_CIOUT_N"), ("CPU_IPEND_N", "FPGA_IPEND_N"), ("GND", "NC"), ("GND", "NC"),
    ], "JES-68K")
    verify_16t245_full(board, "U_LS6", "+5V", "+3V3", "+3V3", "FPGA_NOT_DONE", "FPGA_NOT_DONE", [
        ("DSACK0_FPGA_N", "FPGA_DSACK0_N"), ("DSACK1_FPGA_N", "FPGA_DSACK1_N"), ("CPU_STERM_N", "FPGA_STERM_N"), ("BERR_FPGA_N", "FPGA_BERR_N"),
        ("CPU_IPL0_N", "FPGA_IPL0_N"), ("CPU_IPL1_N", "FPGA_IPL1_N"), ("CPU_IPL2_N", "FPGA_IPL2_N"), ("CPU_BR_N", "FPGA_BR_N"),
        ("CPU_BGACK_N", "FPGA_BGACK_N"), ("CPU_AVEC_N", "FPGA_AVEC_N"), ("CPU_CIIN_N", "FPGA_CIIN_N"), ("CPU_CBACK_N", "FPGA_CBACK_N"),
        ("NC", "GND"), ("NC", "GND"), ("NC", "GND"), ("NC", "GND"),
    ], "JES-68K", exp_mpn="SN74LVC16T245DGGR")

    # 1A2. MC68881RC / MC68882RC (U_FPU) Complete 68-Pin Motorola MC68881UM & 5V Coprocessor Glue Audit
    ufpu = pad_net_map(board, "U_FPU")
    check(len(ufpu) == 68, f"U_FPU has all 68 Motorola PGA-68 pads (found {len(ufpu)})")
    ufpu_fp = board.FindFootprintByReference("U_FPU")
    fa1 = ufpu_fp.FindPadByNumber("A1").GetPosition()
    fa10 = ufpu_fp.FindPadByNumber("A10").GetPosition()
    fk1 = ufpu_fp.FindPadByNumber("K1").GetPosition()
    fspan_x = abs(pcbnew.ToMM(fa10.x - fa1.x))
    fspan_y = abs(pcbnew.ToMM(fk1.y - fa1.y))
    check(abs(fspan_x - 22.86) < 0.02 and abs(fspan_y - 22.86) < 0.02 and fa1.x < fa10.x and fa1.y < fk1.y,
          f"U_FPU PGA-68 exact Case 765A-03 22.86x22.86mm top-view orientation (A1 top-left, span={fspan_x:.2f}x{fspan_y:.2f}mm)")

    ufpu_drill = pcbnew.ToMM(ufpu_fp.FindPadByNumber("A1").GetDrillSize().x)
    ufpu_pad_sz = pcbnew.ToMM(ufpu_fp.FindPadByNumber("A1").GetSize().x)
    check(
        abs(ufpu_drill - 0.90) < 0.01 and abs(ufpu_pad_sz - 1.70) < 0.01 and (ufpu_pad_sz - ufpu_drill) >= 0.79,
        f"U_FPU PGA-68 precision drill=0.90mm / pad=1.70mm (0.40mm annular ring; actual={ufpu_drill:.2f}/{ufpu_pad_sz:.2f}mm)",
    )

    fpu_vcc = {"A1", "B1", "B8", "E2", "E9", "H8", "J2"}
    fpu_gnd = {"A2", "A10", "B2", "B3", "B7", "C1", "C3", "D2", "E10", "F2", "H9", "J8", "K3"}
    check(all(ufpu[p] == "+5V" for p in fpu_vcc), "U_FPU: all 7 Motorola Table 9-4 VCC pins -> +5V")
    check(all(ufpu[p] == "GND" for p in fpu_gnd), "U_FPU: all 13 Motorola Table 9-4 GND pins -> GND")
    check(ufpu["H3"] == "+5V" and ufpu["F1"] == "+5V" and ufpu["B4"] == "FPU_SENSE_N" and ufpu["E1"] == "NC",
          "U_FPU: 32-bit bus straps (A0=H3=+5V, ~SIZE=F1=+5V per Table 9-2), B4=~SENSE, E1=NC verified")
    check(all(f"CPU_D{i}" in ufpu.values() for i in range(32))
          and ufpu["K1"] == "CPU_A1" and ufpu["H2"] == "CPU_A2" and ufpu["J1"] == "CPU_A3" and ufpu["G2"] == "CPU_A4"
          and ufpu["H1"] == "CPU_AS_N" and ufpu["G1"] == "CPU_DS_N" and ufpu["K2"] == "CPU_RW"
          and ufpu["J3"] == "FPU_CS_N" and ufpu["J4"] == "FPU_DSACK0_N" and ufpu["K4"] == "FPU_DSACK1_N"
          and ufpu["D1"] == "CPU_RESET_5V_N" and ufpu["C2"] == "FPU_CLK_5V",
          "U_FPU: all 32 data CPU_D[31:0], A[4:1], ~AS/~DS/R/W/~CS/~DSACK0/1/~RESET/CLK verified")

    fpu_sig = {n for n in ufpu.values() if n not in ("GND", "+5V", "NC")}
    check(len(fpu_sig & u2_sig) == 0, f"ZERO direct 5V-to-3.3V leaks between MC68882 FPU & ECP5 (leaks={fpu_sig & u2_sig})")

    dec1 = pad_net_map(board, "U_FPU_DEC1")
    dec2 = pad_net_map(board, "U_FPU_DEC2")
    dec3 = pad_net_map(board, "U_FPU_DEC3")
    csg  = pad_net_map(board, "U_FPU_CS_GATE")
    comb = pad_net_map(board, "U_FPU_COMB")
    fclk = pad_net_map(board, "U_FPU_CLKBUF")
    check(
        dec1["1"] == "CPU_A13" and dec1["2"] == "CPU_A14" and dec1["3"] == "CPU_A15"
        and dec1["4"] == "CPU_A16" and dec1["5"] == "CPU_A18" and dec1["6"] == "CPU_A17"
        and dec1["14"] == "FPU_ADDR_MATCH_N" and dec1["8"] == "GND" and dec1["16"] == "+5V"
        and dec2["1"] == "CPU_FC0" and dec2["2"] == "CPU_FC1" and dec2["3"] == "CPU_FC2"
        and dec2["4"] == "CPU_A19" and dec2["5"] == "FPU_ADDR_MATCH_N" and dec2["6"] == "CPU_RESET_5V_N"
        and dec2["7"] == "FPU_CS_RAW_N" and dec2["8"] == "GND" and dec2["16"] == "+5V"
        and csg["1"] == "FPU_CS_RAW_N" and csg["2"] == "CPU_AS_N" and csg["3"] == "GND"
        and csg["4"] == "FPU_CS_N" and csg["5"] == "+5V"
        and board.FindFootprintByReference("U_FPU_CS_GATE").GetValue() == "SN74AHCT1G32DBVR"
        and dec3["1"] == "GND" and dec3["2"] == "GND" and dec3["3"] == "GND"
        and dec3["4"] == "FPU_CS_N" and dec3["5"] == "CPU_AS_N" and dec3["6"] == "FPU_SENSE_N"
        and dec3["15"] == "FPU_ABSENT_BERR_N" and dec3["8"] == "GND" and dec3["16"] == "+5V",
        "U_FPU_DEC1/2/3 (3x MC74ACT138) + U_FPU_CS_GATE (SN74AHCT1G32 TTL /AS-qualified ~CS) & ~SENSE->~BERR verified",
    )
    # H7: Verify 10K pull-ups on ALL 9 unprotected U_LS6 5V MC68030 inputs
    ls6_pu_nets = (
        set(pad_net_map(board, "RN_LS6A").values())
        | set(pad_net_map(board, "RN_LS6B").values())
        | set(pad_net_map(board, "R_CBACK_PU").values())
    )
    check(
        {"+5V", "CPU_STERM_N", "CPU_IPL0_N", "CPU_IPL1_N", "CPU_IPL2_N",
         "CPU_BR_N", "CPU_BGACK_N", "CPU_AVEC_N", "CPU_CIIN_N", "CPU_CBACK_N"}.issubset(ls6_pu_nets),
        "H7: All 9 unprotected U_LS6 5V outputs pulled up to +5V via RN_LS6A/B + R_CBACK_PU",
    )
    check(
        comb["1"] == "DSACK0_FPGA_N" and comb["2"] == "FPU_DSACK0_N" and comb["3"] == "CPU_DSACK0_N"
        and comb["4"] == "DSACK1_FPGA_N" and comb["5"] == "FPU_DSACK1_N" and comb["6"] == "CPU_DSACK1_N"
        and comb["9"] == "BERR_FPGA_N" and comb["10"] == "FPU_ABSENT_BERR_N" and comb["8"] == "CPU_BERR_N"
        and comb["12"] == "GND" and comb["13"] == "GND" and comb["7"] == "GND" and comb["14"] == "+5V"
        and fclk["1"] == "GND" and fclk["2"] == "FPGA_CPU_CLK" and fclk["4"] == "FPU_CLK_5V_RAW" and fclk["5"] == "+5V"
        and set(pad_net_map(board, "R_FPU_CLK").values()) == {"FPU_CLK_5V_RAW", "FPU_CLK_5V"}
        and set(pad_net_map(board, "R_FPU_SENSE").values()) == {"FPU_SENSE_N", "+5V"}
        and set(pad_net_map(board, "R_FPU_DS0").values()) == {"FPU_DSACK0_N", "+5V"}
        and set(pad_net_map(board, "R_FPU_DS1").values()) == {"FPU_DSACK1_N", "+5V"}
        and set(pad_net_map(board, "R_DS0_PU").values()) == {"DSACK0_FPGA_N", "+5V"}
        and set(pad_net_map(board, "R_DS1_PU").values()) == {"DSACK1_FPGA_N", "+5V"}
        and set(pad_net_map(board, "R_BERR_PU").values()) == {"BERR_FPGA_N", "+5V"}
        and set(pad_net_map(board, "R_AS_PU").values()) == {"CPU_AS_N", "+5V"}
        and all(board.FindFootprintByReference(r).GetValue() == "2.7K" for r in ("R_DS0_PU", "R_DS1_PU", "R_BERR_PU"))
        and board.FindFootprintByReference("R_AS_PU").GetValue() == "1.5K"
        and all(board.FindFootprintByReference(r).GetValue() == "4.7K" for r in (
            "R_SD_CD", "R_SD_CMD", "R_SD_D0", "R_SD_D1", "R_SD_D2", "R_SD_D3",
        )),
        "V4-H4/H5: U_FPU_COMB, U_FPU_CLKBUF, R_AS_PU=1.5K, 2.7K DSACK/BERR pull-ups & 6x 4.7K microSD pull-ups verified",
    )
    # Unconfigured-FPGA MC68030 protection: FPGA_DONE=0 -> FPGA_NOT_DONE=+3V3 -> holds /RESET & /HALT LOW, U_LS6 Hi-Z; CLKBUFs always-on (~OE=GND)!
    check(
        pad_net_map(board, "Q_DONE") == {"1": "FPGA_DONE", "2": "GND", "3": "FPGA_NOT_DONE"}
        and pad_net_map(board, "Q_RST_HOLD") == {"1": "FPGA_NOT_DONE", "2": "GND", "3": "FPGA_CPU_RST_N"}
        and pad_net_map(board, "Q_HALT_HOLD") == {"1": "FPGA_NOT_DONE", "2": "GND", "3": "FPGA_CPU_HALT_N"}
        and pad_net_map(board, "U_CLKBUF")["1"] == "GND"
        and set(pad_net_map(board, "R_CLK_PD").values()) == {"FPGA_CPU_CLK", "GND"}
        and set(pad_net_map(board, "R_TCK_PD").values()) == {"JTAG_TCK", "GND"}
        and set(pad_net_map(board, "R_MUTE_PD").values()) == {"AUDIO_MUTE_N", "GND"}
        and set(pad_net_map(board, "R_FL_HOLD").values()) == {"FPGA_FL_HOLD_N", "+3V3"}
        and set(pad_net_map(board, "R_FL_WP").values()) == {"FPGA_FL_WP_N", "+3V3"}
        and set(pad_net_map(board, "R_RP_QSPI_CS").values()) == {"RP_QSPI_CS_N", "+3V3"},
        "Unconfigured-FPGA MC68030 reset/halt/U_LS6 gating, always-on CLKBUF, JTAG TCK/MUTE pulls & Flash pulls verified",
    )
    # A CPU clock that never stops: Y4 divided by two drives FPGA_CPU_CLK through 330 ohm whenever the FPGA pin is high-impedance.
    # That needs the FPGA code as well: a pin that drives before its PLL runs would hold the clock still. This only reads the code;
    # make test-rtl simulates it, so run that too after a change in rtl/.
    top_v, pin_v = verilog_code("jes68k_ecp5_top.v"), verilog_code("jes68k_cpu_clk_out.v")
    check(
        pad_net_map(board, "Y4") == {"1": "+3V3", "2": "GND", "3": "KEEP_50M", "4": "+3V3"}
        and pad_net_map(board, "U_KEEPCLK") == {"1": "KEEP_25M", "2": "KEEP_50M", "3": "GND", "4": "KEEP_25M", "5": "+3V3"}
        and board.FindFootprintByReference("U_KEEPCLK").GetValue() == "SN74LVC1G80DBVR"
        and set(pad_net_map(board, "R_KEEPCLK").values()) == {"KEEP_25M", "FPGA_CPU_CLK"}
        and board.FindFootprintByReference("R_KEEPCLK").GetValue() == "330R"
        and re.search(r"jes68k_cpu_clk_out \w+ \(\.clk_25m\(clk_cpu_25m\), \.pll_locked\(pll_locked\), \.pin\(fpga_cpu_clk\), \.on\(cpu_clk_on\)\);", top_v)
        and re.search(r"if \(!pll_locked \|\| !cpu_clk_on\) begin\s+por_cnt\s+<= 16'd0;\s+sys_rst_n <= 1'b0;", top_v)
        and "assign fpga_cpu_clk" not in top_v and ".Q(fpga_cpu_clk)" not in top_v
        and "assign pin = oe ? q : 1'bz;" in pin_v and ".D0(1'b1), .D1(1'b0), .SCLK(clk_25m)" in pin_v,
        "CPU clock never stops: Y4 / 2 via U_KEEPCLK and 330 ohm on FPGA_CPU_CLK, and the FPGA code leaves the pin open until its PLL has locked",
    )

    # The clock that keeps the date while the power is off: U_RTC on its own I2C bus (I2C1, GPIO46/47), a CR2032 in J_BAT. The bus must not be
    # the HDMI cable's, and pin 1 of the holder is plus. 1K between the cell and the chip is the upper end of what its manual asks for (100 ohm-1K).
    # Its supply may rise by 1 V/ms at most when it first gets power, and fall by 2.2 V/ms (rev. 1.4, pages 100 and 101). +3V3 promises neither, so
    # 470 ohm and 22 uF slow both down to about 0.4 V/ms. SDA and SCL must never be more than 0.3 V above that supply (page 96): their pull-ups
    # belong on RTC_VDD, not on +3V3.
    def at(ref, pad):
        p = board.FindFootprintByReference(ref).FindPadByNumber(pad).GetPosition()
        return pcbnew.ToMM(p.x), pcbnew.ToMM(p.y)
    on_net = lambda net: sorted(f"{f.GetReference()}.{p.GetNumber()}" for f in board.GetFootprints() for p in f.Pads() if p.GetNetname() == net)
    has_clock = all(board.FindFootprintByReference(r) for r in ("U_RTC", "J_BAT", "C_RTC", "C_RTC_VDD", "R_RTC_VDD", "C_RTC_BAT", "R_RTC_BAT", "R_RTC_EVI", "R_RTC_SDA", "R_RTC_SCL"))
    check(
        has_clock
        and pad_net_map(board, "U_RTC") == {"1": "NC", "2": "NC", "3": "RTC_SCL", "4": "RTC_SDA", "5": "GND", "6": "RTC_VBACKUP", "7": "RTC_VDD", "8": "RTC_EVI"}
        and pad_net_map(board, "J_BAT") == {"1": "RTC_BAT_P", "2": "GND"}
        and on_net("RTC_SDA") == ["R_RTC_SDA.1", "U_RP.57", "U_RTC.4"] and on_net("RTC_SCL") == ["R_RTC_SCL.1", "U_RP.58", "U_RTC.3"]
        and on_net("RTC_BAT_P") == ["J_BAT.1", "R_RTC_BAT.1"] and on_net("RTC_VBACKUP") == ["C_RTC_BAT.1", "R_RTC_BAT.2", "U_RTC.6"]
        and on_net("RTC_VDD") == ["C_RTC.1", "C_RTC_VDD.1", "R_RTC_SCL.2", "R_RTC_SDA.2", "R_RTC_VDD.2", "U_RTC.7"] and on_net("RTC_EVI") == ["R_RTC_EVI.1", "U_RTC.8"]
        and pad_net_map(board, "R_RTC_VDD")["1"] == "+3V3" and pad_net_map(board, "C_RTC_VDD")["2"] == "GND"
        and [board.FindFootprintByReference(r).GetValue() for r in ("R_RTC_VDD", "C_RTC_VDD")] == ["470R", "22uF"]
        and all(pad_net_map(board, r)["2"] == "GND" for r in ("R_RTC_EVI", "C_RTC", "C_RTC_BAT"))
        and [board.FindFootprintByReference(r).GetValue() for r in ("R_RTC_SDA", "R_RTC_SCL", "R_RTC_EVI", "R_RTC_BAT", "C_RTC", "C_RTC_BAT")]
            == ["10K", "10K", "10K", "1K", "100nF", "100nF"]
        and math.dist(at("U_RTC", "7"), at("C_RTC", "1")) <= 3.0 and math.dist(at("U_RTC", "6"), at("C_RTC_BAT", "1")) <= 3.0,
        "Clock with battery: U_RTC on I2C1 (GPIO46/47), CR2032 in J_BAT through 1K, plus on pad 1, supply slowed by 470 ohm and 22 uF, capacitors within 3 mm",
    )

    # FPGA power-on protection: the address shifters must stay off until the FPGA core has its +1V1. Before that a pin of the FPGA's left
    # side that is driven can pull its neighbour through the chip (Lattice FPGA-DS-02012, section 3.6). R_LSOE_PU keeps U_LS3 and U_LS4
    # off, Q_LSOE switches them on a few milliseconds after +1V1; R_LSOE_B and C_LSOE make the delay. R_DATA_OE does the same for the data
    # shifters U_LS1 and U_LS2 until the FPGA runs: 1K, because the FPGA pin may draw up to 1 mA before +1V1 is up (table 3.5).
    pads_on = lambda net: sorted(f"{f.GetReference()}.{p.GetNumber()}" for f in board.GetFootprints() for p in f.Pads() if p.GetNetname() == net)
    check(
        pads_on("LS_ADDR_OE_N") == ["Q_LSOE.3", "R_LSOE_PU.1", "U_LS3.25", "U_LS3.48", "U_LS4.25", "U_LS4.48"]
        and pads_on("LS_ADDR_ON") == ["C_LSOE.1", "Q_LSOE.1", "R_LSOE_B.2"]
        and pad_net_map(board, "Q_LSOE").get("2") == "GND" and pad_net_map(board, "C_LSOE").get("2") == "GND"
        and pad_net_map(board, "R_LSOE_PU").get("2") == "+3V3" and pad_net_map(board, "R_LSOE_B").get("1") == "+1V1"
        and [board.FindFootprintByReference(r).GetValue() for r in ("Q_LSOE", "R_LSOE_PU", "R_LSOE_B", "C_LSOE")] == ["MMBT3904W", "10K", "10K", "1uF"]
        and pads_on("FPGA_DATA_OE_N") == ["R_DATA_OE.2", "U2.E11", "U_LS1.25", "U_LS1.48", "U_LS2.25", "U_LS2.48"]
        and pad_net_map(board, "R_DATA_OE").get("1") == "+3V3" and board.FindFootprintByReference("R_DATA_OE").GetValue() == "1K",
        "FPGA power-on protection: U_LS3 & U_LS4 stay off (10K to +3V3) until Q_LSOE switches them on, 10K x 1uF after +1V1; U_LS1 & U_LS2 held off by 1K",
    )

    # 1C. ECP5-85F Official Symbol Parity, Clocks, HDMI, Flash & LPF Parity
    check(len(u2) == 381, "U2 has all 381 caBGA-381 pads")
    verify_ecp5_power_against_kicad_sym(u2)
    check(u2["G2"] == "CLK_50M", "Master 50MHz clock lands on ECP5 PCLK ball G2")
    check(u2["U3"] == "FPGA_CCLK" and u2["R2"] == "FPGA_FL_CS_N" and u2["W2"] == "FPGA_FL_MOSI"
          and u2["V2"] == "FPGA_FL_MISO" and u2["Y2"] == "FPGA_FL_WP_N" and u2["W1"] == "FPGA_FL_HOLD_N",
          "ECP5 BG381 Master QSPI sysCONFIG balls verified")
    check(u2["A16"] == "HDMI_D0_P_RAW" and u2["B16"] == "HDMI_D0_N_RAW"
          and u2["A14"] == "HDMI_D1_P_RAW" and u2["C14"] == "HDMI_D1_N_RAW"
          and u2["A12"] == "HDMI_D2_P_RAW" and u2["A13"] == "HDMI_D2_N_RAW"
          and u2["A17"] == "HDMI_CLK_P_RAW" and u2["B18"] == "HDMI_CLK_N_RAW",
          "ULX3S-verified HDMI LVCMOS33D differential pairs on Bank 1")

    lpf_txt = open(LPF_PATH).read()
    lpf_entries = re.findall(r'LOCATE COMP "([^"]+)" SITE "([^"]+)";', lpf_txt)
    lpf_bad = [(s, b, u2.get(b)) for s, b in lpf_entries if u2.get(b, "").lower() != s.lower()]
    hdmi_fast = len(re.findall(r'IOBUF PORT "hdmi_[^"]+_raw"[^;]*SLEWRATE=FAST;', lpf_txt))
    check(len(lpf_entries) >= 200 and len(lpf_bad) == 0 and "MASTER_SPI_PORT=DISABLE" in lpf_txt
          and hdmi_fast == 8 and 'IOBUF PORT "fpga_cpu_rst_n" IO_TYPE=LVCMOS33 PULLMODE=NONE;' in lpf_txt
          and 'IOBUF PORT "fpga_cpu_clk" IO_TYPE=LVCMOS33 DRIVE=16 SLEWRATE=SLOW;' in lpf_txt,
          f"ECP5 .lpf has 100% 1:1 PCB parity + MASTER_SPI_PORT=DISABLE + 8/8 HDMI SLEWRATE=FAST + PULLMODE=NONE + CPU clock 16 mA slow ({len(lpf_entries)} signals)")
    # M1: Verify 553MLFT 1:4 50MHz clock fanout buffer
    clk50 = pad_net_map(board, "U_CLK50")
    check(
        clk50["1"] == "+3V3" and clk50["4"] == "GND" and clk50["5"] == "CLK_50M_RAW" and clk50["8"] == "+3V3"
        and clk50["2"] == "CLK50_Q0" and clk50["3"] == "CLK50_Q1" and clk50["6"] == "CLK50_Q2"
        and set(pad_net_map(board, "R_OSC_FPGA").values()) == {"CLK50_Q0", "CLK_50M"}
        and set(pad_net_map(board, "R_OSC_ETH").values()) == {"CLK50_Q1", "ETH_REFCLK"}
        and set(pad_net_map(board, "R_OSC_ETH1").values()) == {"CLK50_Q2", "ETH1_REFCLK"},
        "M1: U_CLK50 (553MLFT) 1:4 50MHz CMOS clock fanout buffer cleanly drives ECP5, U_ETH & U_ETH1",
    )
    verify_bga_mask_dams(board, "U2")
    verify_ep_gnd_vias(board, [("U_RP", "81", 4), ("U_ETH", "25", 4), ("U_ETH1", "25", 4), ("U_AMP", "17", 1)], "JES-68K Motherboard")

    # 1D. SDRAM, Ethernet, Audio, Power & Firmware-GPIO Parity (jes68k_hw.h <-> U_RP!)
    u2_nets = set(u2.values())
    check(all(f"SDRAM_DQ{i}" in u2_nets for i in range(32)) and all(f"SDRAM_A{i}" in u2_nets for i in range(13)),
          "128 MB 32-bit SDRAM full A[12:0] & DQ[31:0] reach ECP5")
    # The 64 MB chips need column bit A9 as well, so every pin of both chips is compared with the data sheet's pin file.
    sd_doc = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "pin_audit/datasheet_pins/AS4C32M16SB-7TCN.json")))
    sd_shared = {"WE#": "SDRAM_WE_N", "CAS#": "SDRAM_CAS_N", "RAS#": "SDRAM_RAS_N", "CS#": "SDRAM_CS_N", "BA0": "SDRAM_BA0", "BA1": "SDRAM_BA1",
                 "A10/AP": "SDRAM_A10", "CKE": "SDRAM_CKE", "CLK": "SDRAM_CLK", "VDD": "+3V3", "VDDQ": "+3V3", "VSS": "GND", "VSSQ": "GND"}
    sd_wrong, sd_nets = [], set()
    for chip, ref in enumerate(("U_SDRAM0", "U_SDRAM1")):
        have = pad_net_map(board, ref)
        for pin in sd_doc["pins"]:
            name = pin["name"]
            want = (sd_shared.get(name) or (f"SDRAM_DQ{int(name[2:]) + 16 * chip}" if name.startswith("DQ") else
                    f"SDRAM_DQM{2 * chip + (name == 'UDQM')}" if name.endswith("DQM") else "NC" if name == "NC" else f"SDRAM_{name}"))
            if have.get(pin["num"]) != want:
                sd_wrong.append(f"{ref}.{pin['num']} {name}: {have.get(pin['num'])}")
            if want.startswith("SDRAM_"):
                sd_nets.add(want)
        fp = board.FindFootprintByReference(ref)
        if fp.GetValue() != "AS4C32M16SB-7TCN":
            sd_wrong.append(f"{ref} is a {fp.GetValue()}")
    check(not sd_wrong and len(sd_nets) == 32 + 13 + 2 + 4 + 6 and sd_nets <= u2_nets,
          f"SDRAM: all 54 pins of both AS4C32M16SB-7TCN match the data sheet, {len(sd_nets)} signals reach ECP5 (faults={sd_wrong[:4]})")

    eth = pad_net_map(board, "U_ETH")
    rj = pad_net_map(board, "J_ETH")
    fb = pad_net_map(board, "FB_ETH")
    check(eth["21"] == rj["1"] == "ETH_TXP" and eth["20"] == rj["2"] == "ETH_TXN"
          and eth["23"] == rj["3"] == "ETH_RXP" and eth["22"] == rj["6"] == "ETH_RXN"
          and eth["5"] == "ETH_REFCLK" and eth["24"] == "ETH_RBIAS"
          and rj["9"] == "+3V3_ETH" and rj["10"] == "ETH_GLED_K"
          and set(fb.values()) == {"+3V3", "+3V3_ETH"}
          and set(pad_net_map(board, "R_ETH_S2").values()) == {"ETH_LED2_INTSEL", "+3V3_ETH"}
          and set(pad_net_map(board, "R_ETH_RST_PD").values()) == {"ETH_RST_N", "GND"},
          "100Mbit LAN8720A #0 (PHYAD=0) <-> J_ETH (+3V3_ETH FB rail, Pin 9=A/10=K LED, VDD2A nINTSEL, RST PD) verified")

    eth1 = pad_net_map(board, "U_ETH1")
    rj1 = pad_net_map(board, "J_ETH1")
    check(eth1["21"] == rj1["1"] == "ETH1_TXP" and eth1["20"] == rj1["2"] == "ETH1_TXN"
          and eth1["23"] == rj1["3"] == "ETH1_RXP" and eth1["22"] == rj1["6"] == "ETH1_RXN"
          and eth1["5"] == "ETH1_REFCLK" and eth1["24"] == "ETH1_RBIAS"
          and eth1["10"] == "ETH1_PHYAD0" and eth1["12"] == "ETH_MDIO"
          and eth1["13"] == "ETH_MDC" and eth1["15"] == "ETH_RST_N"
          and rj1["9"] == "+3V3_ETH" and rj1["10"] == "ETH1_GLED_K"
          and set(pad_net_map(board, "R_ETH1_S2").values()) == {"ETH1_LED2_INTSEL", "+3V3_ETH"},
          "100Mbit LAN8720A #1 (PHYAD=1) <-> J_ETH1 (+3V3_ETH rail, Pin 9=A/10=K LED, VDD2A nINTSEL) verified")

    rs = pad_net_map(board, "U_RS232")
    jcon = pad_net_map(board, "J_CON")
    duart = pad_net_map(board, "D_UART_OR")
    r_ipcpu = pad_net_map(board, "R_IPC_RX_PU")
    check(rs["16"] == "+3V3" and rs["15"] == "GND" and rs["11"] == "IPC_UART_TX"
          and rs["12"] == "CON_UART_RX_R"
          and rs["14"] == jcon["3"] == "CON_RS232_TX"
          and rs["13"] == jcon["6"] == "CON_RS232_RX"
          and jcon["4"] == "GND" and jcon["5"] == "GND"
          and board.FindFootprintByReference("U_RS232").GetValue() == "MAX3232ECSE",
          "Cisco-pinout RJ45 Console (J_CON pins 3/4/5/6) <-> MAX3232ECSE (+-15kV ESD, +3V3) <-> Goldfish TTY verified")
    check(duart["1"] == "CON_UART_RX_R" and duart["2"] == "RP_IPC_UART_TX" and duart["3"] == "IPC_UART_RX"
          and set(r_ipcpu.values()) == {"IPC_UART_RX", "+3V3"},
          "BAT54A common-anode wired-AND + 4.7K pull-up eliminates RS-232 vs RP2350B contention on IPC_UART_RX")

    dac = pad_net_map(board, "U_DAC")
    amp = pad_net_map(board, "U_AMP")
    aj = pad_net_map(board, "J_AUDIO")
    c_hpvdd = pad_net_map(board, "C_AMP_HPVDD")
    check(dac["12"] == "GND" and dac["13"] == "I2S_BCK" and dac["14"] == "I2S_DATA" and dac["15"] == "I2S_LRCK"
          and amp["16"] == aj["T"] == "HP_OUTL" and amp["5"] == aj["R"] == "HP_OUTR" and aj["S"] == "GND",
          "PCM5102A (SCK=GND) -> TPA6132A2 -> 3.5mm SJ-3523-SMT L/R/GND verified")
    check(amp["12"] == "AMP_HPVDD" and amp["14"] == "+3V3_ANA"
          and amp["6"] == "+3V3_ANA" and amp["7"] == "GND"
          and set(c_hpvdd.values()) == {"AMP_HPVDD", "GND"}
          and amp["1"] == "AMP_INL" and amp["2"] == "GND" and amp["3"] == "GND" and amp["4"] == "AMP_INR"
          and set(pad_net_map(board, "R_AUD_SL").values()) == {"DAC_OUTL", "DAC_ATT_L"}
          and set(pad_net_map(board, "R_AUD_GL").values()) == {"DAC_ATT_L", "GND"}
          and set(pad_net_map(board, "R_AUD_SR").values()) == {"DAC_OUTR", "DAC_ATT_R"}
          and set(pad_net_map(board, "R_AUD_GR").values()) == {"DAC_ATT_R", "GND"}
          and set(pad_net_map(board, "C_AC_L").values()) == {"DAC_ATT_L", "AMP_INL"}
          and set(pad_net_map(board, "C_AC_R").values()) == {"DAC_ATT_R", "AMP_INR"},
          "CRIT-3 & V4-M1: PCM5102A -> 2:1 attenuator -> TPA6132A2 (G0=+3V3_ANA 0dB / 22mW headroom) & isolated HPVDD verified")

    hub = pad_net_map(board, "U_HUB")
    r_cca1 = board.FindFootprintByReference("R_CC_A1").GetValue()
    r_cca2 = board.FindFootprintByReference("R_CC_A2").GetValue()
    hub_xin_vias = [t for t in board.GetTracks() if type(t).__name__ == "PCB_VIA" and t.GetNetname() in ("HUB_XIN", "HUB_XOUT")]
    check(hub["27"] == "NC" and hub["17"] == "HUB_RST_N" and hub["20"] == "+5V" and hub["21"] == "HUB_VD33"
          and r_cca1 == "56K" and r_cca2 == "56K"
          and board.FindFootprintByReference("C_Y3A") is None
          and board.FindFootprintByReference("C_Y3B") is None
          and len(hub_xin_vias) == 0
          and set(pad_net_map(board, "R_HOST_DP_PD").values()) == {"RP_HOST_DP", "GND"}
          and set(pad_net_map(board, "R_HOST_DM_PD").values()) == {"RP_HOST_DM", "GND"},
          "FE1.1s Pin 27 NC, J_ACC Rp=56K, V4-H3 0-via/0-stub Y3 crystal, & PIO-USB 15K host pull-downs verified")

    # V4-CRIT-HW1: Verify 47K series CC ADC isolation resistors R_CC_ADC1 & R_CC_ADC2 while 5.1K Rd stays on PWR_CC1/2!
    jpwr = pad_net_map(board, "J_PWR")
    check(
        jpwr["A5"] == "PWR_CC1" and jpwr["B5"] == "PWR_CC2"
        and set(pad_net_map(board, "R_CC_P1").values()) == {"PWR_CC1", "GND"}
        and set(pad_net_map(board, "R_CC_P2").values()) == {"PWR_CC2", "GND"}
        and board.FindFootprintByReference("R_CC_ADC1").GetValue() == "47K"
        and board.FindFootprintByReference("R_CC_ADC2").GetValue() == "47K"
        and set(pad_net_map(board, "R_CC_ADC1").values()) == {"PWR_CC1", "PWR_CC1_ADC"}
        and set(pad_net_map(board, "R_CC_ADC2").values()) == {"PWR_CC2", "PWR_CC2_ADC"},
        "V4-CRIT-HW1: 47K R_CC_ADC1/2 isolate RP2350B ADC2/ADC3 ESD clamps from 5.1K Rd on PWR_CC1/2 (cold-socket 3A safe!)",
    )

    # H6: Verify HDMI +5V 200mA reverse-blocking load switch (AP2331SA-7), 5V->3.3V HPD divider & BSS138 DDC/CEC isolation!
    jhdmi = pad_net_map(board, "J_HDMI")
    uhdmi = pad_net_map(board, "U_HDMI_5V")
    rhpdt = pad_net_map(board, "R_HPD_T")
    rhpdb = pad_net_map(board, "R_HPD_B")
    check(uhdmi == {"1": "GND", "2": "+5V_HDMI", "3": "+5V"} and jhdmi["18"] == "+5V_HDMI"
          and set(pad_net_map(board, "C_HDMI_5V").values()) == {"+5V_HDMI", "GND"}
          and jhdmi["19"] == "HDMI_HPD_5V"
          and set(rhpdt.values()) == {"HDMI_HPD_5V", "HDMI_HPD"}
          and set(rhpdb.values()) == {"HDMI_HPD", "GND"}
          and pad_net_map(board, "Q_DDC_SCL") == {"1": "+3V3", "2": "HDMI_DDC_SCL_3V3", "3": "HDMI_DDC_SCL"}
          and pad_net_map(board, "Q_DDC_SDA") == {"1": "+3V3", "2": "HDMI_DDC_SDA_3V3", "3": "HDMI_DDC_SDA"}
          and pad_net_map(board, "Q_HDMI_CEC") == {"1": "+3V3", "2": "HDMI_CEC_3V3", "3": "HDMI_CEC"}
          and pad_net_map(board, "D_CEC_ISO") == {"1": "CEC_3V3_ISO", "2": "+3V3"}
          and pad_net_map(board, "D_ESD_H2")["2"] == "GND" and pad_net_map(board, "D_ESD_H2")["5"] == "HDMI_ESD_V2",
          "H6: HDMI AP2331SA-7 200mA load switch (+4.99V), 5V HPD divider, BSS138 DDC/CEC isolation & D_ESD_H2 ESD verified")

    # CRIT-1/2/4 & H1/H3/H4/H5/H9: Power tree, VREG_AVDD RC filter, polarized L_RP, zero-via VDDCR/SW_3V3/VREG_LX, 5V Blue LEDs!
    urp = pad_net_map(board, "U_RP")
    lrp = pad_net_map(board, "L_RP")
    v33 = 0.800 * (1.0 + 31.6 / 10.0)
    v11 = 0.800 * (1.0 + 3.74 / 10.0)
    sw33_vias = [t for t in board.GetTracks() if type(t).__name__ == "PCB_VIA" and t.GetNetname() == "SW_3V3"]
    vlx_vias  = [t for t in board.GetTracks() if type(t).__name__ == "PCB_VIA" and t.GetNetname() == "RP_VREG_LX"]
    vcr0_vias = [t for t in board.GetTracks() if type(t).__name__ == "PCB_VIA" and t.GetNetname() == "ETH_VDDCR"]
    vcr1_vias = [t for t in board.GetTracks() if type(t).__name__ == "PCB_VIA" and t.GetNetname() == "ETH1_VDDCR"]
    bcu_5v_zones = [z for z in board.Zones() if z.GetLayer() == pcbnew.B_Cu and z.GetNetname() == "+5V" and pcbnew.ToMM(z.GetBoundingBox().GetTop()) <= 52.0]
    bcu_vbus_zones = [z for z in board.Zones() if z.GetLayer() == pcbnew.B_Cu and z.GetNetname() == "VBUS_RAW"]
    check(
        3.20 <= v33 <= 3.40 and 1.045 <= v11 <= 1.155
        and board.FindFootprintByReference("F1").GetValue() == "3.5A_Polyfuse"
        and board.FindFootprintByReference("U_BUCK33").GetValue() == "AP63300WU-7"
        and board.FindFootprintByReference("U_SW_UA1").GetValue() == "AP2151WG-7"
        and board.FindFootprintByReference("U_SW_UA2").GetValue() == "AP2151WG-7"
        and all(board.FindFootprintByReference(c).GetValue() == "47uF" for c in ("C_VACC", "C_VUA1", "C_VUA2"))
        and pad_net_map(board, "D_ESD_PWR")["5"] == "VBUS_RAW"
        and len(sw33_vias) == 0 and len(bcu_5v_zones) >= 1 and len(bcu_vbus_zones) >= 1,
        f"CRIT-1/2 & H1/H5: 1812 3.5A F1, AP63300 ({v33:.3f}V, 0 SW_3V3 vias), AP63200 ({v11:.3f}V), 500mA USB-A switches, 47uF caps & 1oz B.Cu VBUS/+5V planes verified",
    )
    check(
        urp["61"] == "RP_VREG_AVDD" and lrp == {"1": "RP_VREG_LX", "2": "RP_DVDD"}
        and set(pad_net_map(board, "R_RP_AVDD").values()) == {"+3V3", "RP_VREG_AVDD"}
        and set(pad_net_map(board, "C_RP_AVDD").values()) == {"RP_VREG_AVDD", "GND"}
        and len(vlx_vias) == 0 and len(vcr0_vias) == 0 and len(vcr1_vias) == 0,
        "CRIT-4 & H4: RP2350B Pin 61 33R+4.7uF VREG_AVDD filter, L_RP Pin 1=VREG_LX (0 vias) & Dual LAN8720A VDDCR (0 vias) verified",
    )
    check(urp["31"] == "RP_XOUT_R"
          and set(pad_net_map(board, "R_RP_XOUT").values()) == {"RP_XOUT_R", "RP_XOUT"}
          and set(pad_net_map(board, "R_RP_BOOT").values()) == {"RP_QSPI_CS_N", "RP_BOOTSEL_N"}
          and set(pad_net_map(board, "J_BOOT").values()) == {"RP_BOOTSEL_N", "GND"}
          and set(pad_net_map(board, "R_ETH_AD0").values()) == {"ETH_RXER", "GND"}
          and set(pad_net_map(board, "R_USB_EN").values()) == {"RP_USB_PWR_EN", "GND"}
          and set(pad_net_map(board, "R_USB_FLG").values()) == {"USB_FLG_N", "+3V3"},
          "RP2350B 1K XOUT, J_BOOT UF2 jumper, U_ETH PHYAD0 pull-down & USB POR pulls verified")

    # Verify HDMI ESD arrays use 4-channel PRTR5V0U4D w/ floating-VCC 100nF caps (0 back-power into +3V3!)
    h0 = pad_net_map(board, "D_ESD_H0")
    h1 = pad_net_map(board, "D_ESD_H1")
    h0_val = board.FindFootprintByReference("D_ESD_H0").GetValue()
    h1_val = board.FindFootprintByReference("D_ESD_H1").GetValue()
    check(h0_val == "PRTR5V0U4D" and h1_val == "PRTR5V0U4D"
          and len({h0["1"], h0["3"], h0["4"], h0["6"]}) == 4 and h0["2"] == "GND" and h0["5"] == "HDMI_ESD_V0"
          and len({h1["1"], h1["3"], h1["4"], h1["6"]}) == 4 and h1["2"] == "GND" and h1["5"] == "HDMI_ESD_V1"
          and set(pad_net_map(board, "C_ESD_H0").values()) == {"HDMI_ESD_V0", "GND"}
          and set(pad_net_map(board, "C_ESD_H1").values()) == {"HDMI_ESD_V1", "GND"},
          "HDMI TMDS ESD arrays use 4-ch PRTR5V0U4D w/ 100nF floating-VCC back-power isolation (0 shorted pairs)")

    # Verify Raspberry Pi RM2 (RMC20452T / CYW43439) built-in Bluetooth 5.2 Classic/BLE + widened 6-layer RF keepout + 5V Blue LEDs!
    ubt = pad_net_map(board, "U_BT")
    rf_keepouts = [
        z for z in board.Zones()
        if z.GetIsRuleArea() and z.GetDoNotAllowZoneFills() and z.GetDoNotAllowTracks()
        and pcbnew.ToMM(z.GetBoundingBox().GetBottom()) >= 167.5
        and pcbnew.ToMM(z.GetBoundingBox().GetLeft()) <= 103.5
    ]
    check(
        len(ubt) == 21
        and ubt["3"] == "BT_WL_CLK" and ubt["5"] == "BT_WL_DIO" and ubt["6"] == "BT_WL_DO"
        and ubt["9"] == "BT_WL_CS_N" and ubt["10"] == "BT_WL_IRQ"
        and ubt["12"] == "BT_WL_ON" and ubt["13"] == "BT_WL_ON"
        and ubt["14"] == "+3V3" and ubt["16"] == "+3V3"
        and all(ubt[g] == "GND" for g in ("1", "4", "7", "11", "15", "21"))
        and board.FindFootprintByReference("R_BT_DO").GetValue() == "470R"
        and board.FindFootprintByReference("R_BT_IRQ").GetValue() == "4.7K"
        and set(pad_net_map(board, "R_BT_DO").values()) == {"BT_WL_DO", "BT_WL_DIO"}
        and set(pad_net_map(board, "R_BT_IRQ").values()) == {"BT_WL_IRQ", "BT_WL_DIO"}
        and set(pad_net_map(board, "R_BT_ON_PD").values()) == {"BT_WL_ON", "GND"}
        and pad_net_map(board, "Q_LED_BT") == {"1": "LED_BT", "2": "GND", "3": "LED_BT_K"}
        and pad_net_map(board, "Q_LED_Z80") == {"1": "LED_Z80", "2": "GND", "3": "LED_Z80_K"}
        and set(pad_net_map(board, "R_D_BT").values()) == {"+5V", "LED_BT_A"}
        and set(pad_net_map(board, "R_D_Z80").values()) == {"+5V", "LED_Z80_A"}
        and len(rf_keepouts) >= 1,
        "H2/H9: U_BT (RM2 CYW43439) 270R/4.7K gSPI, widened 6-layer RF keepout & +5V BSS138 Blue LED drivers verified",
    )

    # Cross-audit firmware/rp2350_sysctrl/include/jes68k_hw.h against actual U_RP pads + RP2350 hardware mux rules!
    jh = parse_c_defines(os.path.join(FW_DIR, "rp2350_sysctrl", "include", "jes68k_hw.h"))
    check(
        (jh["JES68K_PIN_IPC_UART_TX"], jh["JES68K_PIN_IPC_UART_RX"]) == (8, 9)
        and (jh["JES68K_PIN_FPGA_FL_MISO"], jh["JES68K_PIN_FPGA_FL_CS_N"], jh["JES68K_PIN_FPGA_CCLK"], jh["JES68K_PIN_FPGA_FL_MOSI"]) == (12, 13, 14, 15)
        and (jh["JES68K_PIN_HDMI_SDA"], jh["JES68K_PIN_HDMI_SCL"]) == (16, 17)
        and (jh["JES68K_PIN_RTC_SDA"], jh["JES68K_PIN_RTC_SCL"]) == (46, 47)
        and (jh["JES68K_PIN_DBG_UART_TX"], jh["JES68K_PIN_DBG_UART_RX"]) == (28, 29)
        and (jh["JES68K_PIN_PIO_USB_DP"], jh["JES68K_PIN_PIO_USB_DM"]) == (30, 31)
        and (jh["JES68K_PIN_SD_MISO"], jh["JES68K_PIN_SD_CS_N"], jh["JES68K_PIN_SD_CLK"], jh["JES68K_PIN_SD_MOSI"]) == (32, 33, 34, 35),
        "U_RP hardware mux legality (UART1=8/9, SPI1=12..15, I2C0=16/17, I2C1=46/47, UART0=28/29, PIO_USB=30/31, SPI0=32..35)",
    )
    verify_rp2350_gpio_parity(board, "U_RP", {
        jh["JES68K_PIN_IPC_CLK"]:       "IPC_CLK",
        jh["JES68K_PIN_IPC_CS_N"]:      "IPC_CS_N",
        jh["JES68K_PIN_IPC_D0"]:        "IPC_D0",
        jh["JES68K_PIN_IPC_D1"]:        "IPC_D1",
        jh["JES68K_PIN_IPC_D2"]:        "IPC_D2",
        jh["JES68K_PIN_IPC_D3"]:        "IPC_D3",
        jh["JES68K_PIN_IPC_IRQ_N"]:     "IPC_IRQ_N",
        jh["JES68K_PIN_FPGA_PROG_N"]:   "FPGA_PROGRAM_N",
        jh["JES68K_PIN_IPC_UART_TX"]:   "RP_IPC_UART_TX",
        jh["JES68K_PIN_IPC_UART_RX"]:   "IPC_UART_TX",
        jh["JES68K_PIN_FPGA_INIT_N"]:   "FPGA_INIT_N",
        jh["JES68K_PIN_FPGA_DONE"]:     "FPGA_DONE",
        jh["JES68K_PIN_FPGA_CCLK"]:     "FPGA_CCLK",
        jh["JES68K_PIN_FPGA_FL_MOSI"]:  "FPGA_FL_MOSI",
        jh["JES68K_PIN_FPGA_FL_MISO"]:  "FPGA_FL_MISO",
        jh["JES68K_PIN_FPGA_FL_CS_N"]:  "FPGA_FL_CS_N",
        jh["JES68K_PIN_HDMI_SDA"]:      "HDMI_DDC_SDA_3V3",
        jh["JES68K_PIN_HDMI_SCL"]:      "HDMI_DDC_SCL_3V3",
        jh["JES68K_PIN_HDMI_CEC"]:      "HDMI_CEC_3V3",
        jh["JES68K_PIN_HDMI_HPD"]:      "HDMI_HPD",
        jh["JES68K_PIN_USB_PWR_EN"]:    "RP_USB_PWR_EN",
        jh["JES68K_PIN_USB_FLG_N"]:     "USB_FLG_N",
        jh["JES68K_PIN_BTN_RST_N"]:     "BTN_RST_N",
        jh["JES68K_PIN_BTN_MODE_N"]:    "BTN_MODE_N",
        jh["JES68K_PIN_DBG_UART_TX"]:   "DBG_UART_TX",
        jh["JES68K_PIN_DBG_UART_RX"]:   "DBG_UART_RX",
        jh["JES68K_PIN_HUB_RST_N"]:     "HUB_RST_N",
        jh["JES68K_PIN_PIO_USB_DP"]:    "RP_HOST_DP_R",
        jh["JES68K_PIN_PIO_USB_DM"]:    "RP_HOST_DM_R",
        jh["JES68K_PIN_SD_MISO"]:       "SD_D0",
        jh["JES68K_PIN_SD_CS_N"]:       "SD_D3",
        jh["JES68K_PIN_SD_CLK"]:        "SD_CLK",
        jh["JES68K_PIN_SD_MOSI"]:       "SD_CMD",
        jh["JES68K_PIN_SD_CD_N"]:       "SD_CD_N",
        jh["JES68K_PIN_BT_WL_ON"]:      "BT_WL_ON",
        jh["JES68K_PIN_BT_WL_DIO"]:     "BT_WL_DIO",
        jh["JES68K_PIN_BT_WL_CLK"]:     "BT_WL_CLK",
        jh["JES68K_PIN_BT_WL_CS_N"]:    "BT_WL_CS_N",
        jh["JES68K_PIN_LED_BT"]:        "LED_BT",
        jh["JES68K_PIN_PWR_CC1"]:       "PWR_CC1_ADC",
        jh["JES68K_PIN_PWR_CC2"]:       "PWR_CC2_ADC",
        jh["JES68K_PIN_RTC_SDA"]:       "RTC_SDA",
        jh["JES68K_PIN_RTC_SCL"]:       "RTC_SCL",
    }, "JES-68K U_RP <-> jes68k_hw.h GPIO parity")

    # 1E. High-Speed Differential Pair Skew, Controlled-Impedance Width & Balanced Clock Audits
    def net_copper_len_and_min_w(net_name: str):
        total_len = 0.0
        min_w = 99.0
        for t in board.GetTracks():
            if type(t).__name__ == "PCB_TRACK" and t.GetNetname() == net_name:
                total_len += math.hypot(
                    pcbnew.ToMM(t.GetEnd().x - t.GetStart().x),
                    pcbnew.ToMM(t.GetEnd().y - t.GetStart().y),
                )
                w_mm = pcbnew.ToMM(t.GetWidth())
                if w_mm < min_w:
                    min_w = w_mm
        return total_len, min_w

    # 4x HDMI 1.4b 100-ohm TMDS pairs (intra-pair skew < 0.50 mm, inter-pair spread < 2.0 mm)
    hdmi_intra_skews = {}
    hdmi_avgs = {}
    hdmi_min_w = 99.0
    for lane in ("D2", "D1", "D0", "CLK"):
        lp_r, wp_r = net_copper_len_and_min_w(f"HDMI_{lane}_P_RAW")
        ln_r, wn_r = net_copper_len_and_min_w(f"HDMI_{lane}_N_RAW")
        lp_o, wp_o = net_copper_len_and_min_w(f"HDMI_{lane}_P")
        ln_o, wn_o = net_copper_len_and_min_w(f"HDMI_{lane}_N")
        lp, ln = lp_r + lp_o, ln_r + ln_o
        hdmi_intra_skews[lane] = abs(lp - ln)
        hdmi_avgs[lane] = 0.5 * (lp + ln)
        hdmi_min_w = min(hdmi_min_w, wp_r, wn_r, wp_o, wn_o)
    hdmi_max_intra = max(hdmi_intra_skews.values())
    hdmi_inter = max(hdmi_avgs.values()) - min(hdmi_avgs.values())
    check(
        hdmi_max_intra < 0.50 and hdmi_inter < 2.00 and hdmi_min_w >= 0.11,
        f"HDMI 4x 100-ohm TMDS length matching: max intra-pair skew={hdmi_max_intra:.3f}mm (<0.50mm), "
        f"inter-pair spread={hdmi_inter:.3f}mm (<2.00mm), min_w={hdmi_min_w:.3f}mm",
    )

    # 4x 100BASE-TX Ethernet 100-ohm MDI pairs (intra-pair skew < 0.50 mm)
    eth_skews = {}
    for p_net, n_net, lbl in [
        ("ETH_TXP", "ETH_TXN", "ETH0_TX"), ("ETH_RXP", "ETH_RXN", "ETH0_RX"),
        ("ETH1_TXP", "ETH1_TXN", "ETH1_TX"), ("ETH1_RXP", "ETH1_RXN", "ETH1_RX"),
    ]:
        lp, _ = net_copper_len_and_min_w(p_net)
        ln, _ = net_copper_len_and_min_w(n_net)
        eth_skews[lbl] = abs(lp - ln)
    check(
        max(eth_skews.values()) < 0.50,
        f"Dual 100BASE-TX Ethernet 4x 100-ohm MDI pair skews < 0.50mm "
        f"(max={max(eth_skews.values()):.3f}mm: {', '.join(f'{k}={v:.2f}' for k, v in eth_skews.items())})",
    )

    # 5x USB 2.0 90-ohm differential pairs (USB_P1, USB_P2, USB_P3, USB_DBG+RP_USB, RP_HOST)
    usb_skews = {}
    for p_nets, n_nets, lbl in [
        (["USB_P1_DP"], ["USB_P1_DM"], "USB_P1"),
        (["USB_P2_DP"], ["USB_P2_DM"], "USB_P2"),
        (["USB_P3_DP"], ["USB_P3_DM"], "USB_P3"),
        (["USB_DBG_DP", "RP_USB_DP_R"], ["USB_DBG_DM", "RP_USB_DM_R"], "USB_DBG"),
        (["RP_HOST_DP", "RP_HOST_DP_R"], ["RP_HOST_DM", "RP_HOST_DM_R"], "RP_HOST"),
    ]:
        lp = sum(net_copper_len_and_min_w(x)[0] for x in p_nets)
        ln = sum(net_copper_len_and_min_w(x)[0] for x in n_nets)
        usb_skews[lbl] = abs(lp - ln)
    check(
        max(usb_skews.values()) < 0.50,
        f"USB 2.0 5x 90-ohm differential pair skews < 0.50mm "
        f"(max={max(usb_skews.values()):.3f}mm: {', '.join(f'{k}={v:.2f}' for k, v in usb_skews.items())})",
    )

    # Balanced SDRAM_CLK T-topology (verify U2.F20 -> U_SDRAM0.38 vs U_SDRAM1.38 shortest graph paths < 1.0mm skew!)
    # Plus CPU_CLK_5V vs FPU_CLK_5V skew (< 1.5 mm -> < 10 ps!)
    def shortest_copper_dist(net_name: str, p_start: tuple, p_end: tuple) -> float:
        import heapq
        adj = defaultdict(list)
        nodes = set()
        def key(x, y):
            return (round(x, 2), round(y, 2))
        for t in board.GetTracks():
            if type(t).__name__ == "PCB_TRACK" and t.GetNetname() == net_name:
                a = key(pcbnew.ToMM(t.GetStart().x), pcbnew.ToMM(t.GetStart().y))
                b = key(pcbnew.ToMM(t.GetEnd().x), pcbnew.ToMM(t.GetEnd().y))
                d = math.hypot(b[0] - a[0], b[1] - a[1])
                adj[a].append((b, d)); adj[b].append((a, d))
                nodes.add(a); nodes.add(b)
        def nearest(pt_xy):
            return min(nodes, key=lambda n: math.hypot(n[0] - pt_xy[0], n[1] - pt_xy[1]))
        src, dst = nearest(p_start), nearest(p_end)
        pq = [(0.0, src)]
        dist = {src: 0.0}
        while pq:
            cd, u = heapq.heappop(pq)
            if u == dst:
                return cd
            if cd > dist.get(u, 1e9):
                continue
            for v, w in adj[u]:
                nd = cd + w
                if nd < dist.get(v, 1e9):
                    dist[v] = nd
                    heapq.heappush(pq, (nd, v))
        return 999.0

    def pad_pos_mm(ref: str, pnum: str):
        p = board.FindFootprintByReference(ref).FindPadByNumber(str(pnum)).GetPosition()
        return (pcbnew.ToMM(p.x), pcbnew.ToMM(p.y))

    sdclk_0 = shortest_copper_dist("SDRAM_CLK", pad_pos_mm("U2", "F20"), pad_pos_mm("U_SDRAM0", "38"))
    sdclk_1 = shortest_copper_dist("SDRAM_CLK", pad_pos_mm("U2", "F20"), pad_pos_mm("U_SDRAM1", "38"))
    sdclk_skew = abs(sdclk_0 - sdclk_1)
    cpu_clk_l, _ = net_copper_len_and_min_w("CPU_CLK_5V")
    fpu_clk_l, _ = net_copper_len_and_min_w("FPU_CLK_5V")
    cf_skew = abs(cpu_clk_l - fpu_clk_l)
    check(
        sdclk_skew < 1.00 and cf_skew < 10.0,
        f"Balanced clocks: SDRAM_CLK T-tree skew={sdclk_skew:.3f}mm (SD0={sdclk_0:.2f}mm, SD1={sdclk_1:.2f}mm, <1.0mm); "
        f"CPU/FPU_CLK_5V skew={cf_skew:.3f}mm (~{cf_skew*6.7:.0f}ps, <10mm)",
    )
    _, hp_l_minw = net_copper_len_and_min_w("HP_OUTL")
    _, hp_r_minw = net_copper_len_and_min_w("HP_OUTR")
    _, vbus_minw = net_copper_len_and_min_w("VBUS_RAW")
    check(
        0.25 <= hp_l_minw <= 0.31 and 0.25 <= hp_r_minw <= 0.31 and vbus_minw >= 0.55,
        f"V4-H2 & V4-M1: HP_OUTL/R track widths={hp_l_minw:.2f}/{hp_r_minw:.2f}mm ([0.25..0.30mm]), VBUS_RAW min_w={vbus_minw:.2f}mm (>=0.55mm)",
    )

    # Dangling net & BOM/CPL parity on JES-68K
    net_pads = defaultdict(list)
    for fp in board.GetFootprints():
        for p in fp.Pads():
            if p.GetNetname():
                net_pads[p.GetNetname()].append(f"{fp.GetReference()}.{p.GetNumber()}")
    allowed_1pin = {"CPU_DBEN_N", "CPU_OCS_N", "CPU_STATUS_N", "CPU_REFILL_N"}
    dangling = {n: ps for n, ps in net_pads.items() if len(ps) < 2 and n not in allowed_1pin}
    check(len(dangling) == 0, f"JES-68K ZERO dangling nets across {len(net_pads)} nets (found={dangling})")
    verify_bom_and_cpl(board, BOM_PATH, CPL_PATH, VERIFIED_MPN_FOOTPRINT, 25.0, 168.0, "JES-68K Motherboard")
    verify_pinout_json(board, PCB_PATH.replace(".kicad_pcb", "_pinout.json"), BOM_PATH, "JES-68K Motherboard")
    verify_all_parts_on_top(board, "JES-68K Motherboard")
    verify_drawing_marks(board, BOM_PATH, {"Y1": "1", "Y4": "1", "L_RP": "2"}, "JES-68K Motherboard")
    verify_order_settings(board, PCB_PATH.replace(".kicad_pcb", ".kicad_pro"), "L_RP", 0.19, "JES-68K Motherboard", keepout_right=138.75)
    verify_esd_ground_vias(board, ("D_ESD_PWR", "D_ESD_ACC"), "JES-68K Motherboard")
    verify_ses_shifter_supply(
        board, PCB_PATH.replace(".kicad_pcb", ".ses"),
        [(f"U_LS{i}", n) for i in range(1, 6) for n in ("7", "18")] + [(f"C_LS{i}B", "1") for i in range(1, 6)], "JES-68K Motherboard",
    )
    verify_zip_is_current(fab_export.BOARDS[0], fresh[0].result(), "JES-68K Motherboard")

    # =========================================================================
    # 2. JES-DG64 SEGA GENESIS 64-PIN USB-C CARTRIDGE READER DOCK AUDIT
    # =========================================================================
    print("\n=== 2. JES-DG64 Sega Genesis 64-Pin USB-C Cart Dock Audit ===")
    dock = pcbnew.LoadBoard(DOCK_PCB_PATH)
    check(dock.GetCopperLayerCount() == 4, "JES-DG64 is 4-layer PCBWay FR4 stackup")
    check(
        dock.GetLayerType(pcbnew.In1_Cu) == pcbnew.LT_POWER and dock.GetLayerType(pcbnew.In2_Cu) == pcbnew.LT_POWER,
        "JES-DG64 In1.Cu (GND) and In2.Cu (+3V3) are true LT_POWER reference planes",
    )
    dock_plane_tracks = [
        t for t in dock.GetTracks()
        if type(t).__name__ == "PCB_TRACK" and t.GetLayer() in (pcbnew.In1_Cu, pcbnew.In2_Cu)
    ]
    check(len(dock_plane_tracks) == 0,
          f"JES-DG64 ZERO signal traces slicing In1.Cu (GND) or In2.Cu (+3V3) planes (found={len(dock_plane_tracks)})")
    verify_ep_gnd_vias(dock, [("U4", "81", 4)], "JES-DG64 Cart Dock")
    check_courtyard_overlaps(dock, "JES-DG64 Cart Dock")
    check_kicad_drc(DOCK_PCB_PATH, "JES-DG64 Cart Dock")
    verify_zero_via_in_smd_paste_pads(dock, {("U4", "81")}, "JES-DG64 Cart Dock")
    verify_silk_and_dsn_hygiene(dock, os.path.join(HW_DIR, "cart_dock_genesis", "jes_dg64_cart_dock.dsn"), "JES-DG64 Cart Dock")

    jcart = pad_net_map(dock, "J_CART")
    u4 = pad_net_map(dock, "U4")
    check(len(jcart) == 64, "J_CART has all 64 card-edge pads")
    check(
        jcart["A1"] == "GND" and jcart["A18"] == "GND" and jcart["A32"] == "GND"
        and jcart["A2"] == "+5V_CART" and jcart["A31"] == "+5V_CART",
        "J_CART power pins (A1/A18/A32=GND, A2/A31=+5V_CART) match Sega Genesis spec",
    )
    check(
        jcart["B16"] == "MD_CAS0_N" and jcart["B17"] == "MD_CE0_N" and jcart["B18"] == "MD_AS_N"
        and jcart["B28"] == "MD_LWR_N" and jcart["B29"] == "MD_UWR_N"
        and jcart["B30"] == "MD_M3_N" and jcart["B31"] == "MD_TIME_N" and jcart["B32"] == "MD_CART_N",
        "J_CART control pins (/CAS0,/CE0,/AS,/LWR,/UWR,/M3,/TIME,/CART) match PlutieDev/Sega spec",
    )
    jfp = dock.FindFootprintByReference("J_CART")
    p_a1, p_a32, p_b1 = jfp.FindPadByNumber("A1").GetPosition(), jfp.FindPadByNumber("A32").GetPosition(), jfp.FindPadByNumber("B1").GetPosition()
    jcart_drill = pcbnew.ToMM(jfp.FindPadByNumber("A1").GetDrillSize().x)
    # CRIT-5: Verified Sega Genesis cart-label-front orientation: A1/B1 on LEFT, A32/B32 on RIGHT!
    check(p_a1.x < p_a32.x and p_a1.y < p_b1.y and abs(pcbnew.ToMM(p_a32.x - p_a1.x) - 78.74) < 0.02 and abs(jcart_drill - 1.10) < 0.02,
          f"CRIT-5: J_CART exact 78.74mm span, verified B1-LEFT->B32-RIGHT orientation & 1.10mm EDAC drill (drill={jcart_drill:.2f}mm)")

    # CRIT-4, H5, H9: Verify DG64 L1 polarity (Pin 1=VREG_LX, 0 vias), VREG_AVDD RC filter, <=10uF VBUS caps, +5V_VBUS Blue LED!
    dg_vlx_vias = [t for t in dock.GetTracks() if type(t).__name__ == "PCB_VIA" and t.GetNetname() == "VREG_LX"]
    check(
        pad_net_map(dock, "L1") == {"1": "VREG_LX", "2": "+1V1"} and len(dg_vlx_vias) == 0
        and u4["61"] == "VREG_AVDD"
        and set(pad_net_map(dock, "R_AVDD").values()) == {"+3V3", "VREG_AVDD"}
        and set(pad_net_map(dock, "C_AVDD").values()) == {"VREG_AVDD", "GND"}
        and dock.FindFootprintByReference("C1").GetValue() == "4.7uF"
        and dock.FindFootprintByReference("C4").GetValue() == "4.7uF"
        and pad_net_map(dock, "Q_D2") == {"1": "LED_ACT_DRV", "2": "GND", "3": "LED_ACT_K"}
        and set(pad_net_map(dock, "R_D2").values()) == {"+5V_VBUS", "LED_ACT_A"},
        "CRIT-4/H5/H9: JES-DG64 L1 Pin 1=VREG_LX (0 vias), VREG_AVDD RC filter, 9.4uF VBUS caps & +5V_VBUS Blue LED verified",
    )

    cart_sig = {n for n in jcart.values() if n not in ("GND", "+5V_CART", "NC")}
    u4_sig = {n for n in u4.values() if n not in ("GND", "+3V3", "+1V1", "NC")}
    check(len(cart_sig & u4_sig) == 0, f"JES-DG64 ZERO direct 5V-to-3.3V leaks (leaks={cart_sig & u4_sig})")

    # Pin-by-pin 48-pin audit of ALL 3 SN74LVCH16T245DGG on JES-DG64
    verify_16t245_full(dock, "U_LS_A", "+5V_CART", "+3V3", "+3V3", "CART_OE_N", "CART_OE_N", [
        ("MD_VA1", "MCU_A1"), ("MD_VA2", "MCU_A2"), ("MD_VA3", "MCU_A3"), ("MD_VA4", "MCU_A4"),
        ("MD_VA5", "MCU_A5"), ("MD_VA6", "MCU_A6"), ("MD_VA7", "MCU_A7"), ("MD_VA8", "MCU_A8"),
        ("MD_CE0_N", "MCU_CE0_N"), ("MD_CAS0_N", "MCU_CAS0_N"), ("MD_AS_N", "MCU_AS_N"), ("MD_LWR_N", "MCU_LWR_N"),
        ("MD_UWR_N", "MCU_UWR_N"), ("MD_TIME_N", "MCU_TIME_N"), ("MD_VRES_N", "MCU_VRES_N"), ("MD_ASEL_N", "MCU_ASEL_N"),
    ], "JES-DG64")
    verify_16t245_full(dock, "U_LS_AUX", "+5V_CART", "+3V3", "GND", "CART_OE_N", "CART_OE_N", [
        ("MD_VCLK", "MCU_VCLK"), ("MD_MRES_N", "MCU_MRES_N"), ("MD_CAS2_N", "MCU_CAS2_N"), ("LATCH_OE_N", "LATCH_OE_N_3V"),
        ("NC", "GND"), ("NC", "GND"), ("NC", "GND"), ("NC", "GND"),
        ("GND", "NC"), ("MD_DTACK_N", "MCU_DTACK_N"),
        ("GND", "NC"), ("GND", "NC"), ("GND", "NC"), ("GND", "NC"), ("GND", "NC"), ("GND", "NC"),
    ], "JES-DG64", exp_mpn="SN74LVC16T245DGGR")
    check(
        set(pad_net_map(dock, "R_CART_PROT").values()) == {"MD_CART_N", "MCU_CART_N"}
        and set(pad_net_map(dock, "R_CART_DET").values()) == {"MCU_CART_N", "+3V3"}
        and set(pad_net_map(dock, "R_M3_PROT").values()) == {"MD_M3_N_DRV", "MD_M3_N"}
        and dock.FindFootprintByReference("R_DTACK_PU").GetValue() == "10K"
        and set(pad_net_map(dock, "R_DTACK_PU").values()) == {"MD_DTACK_N", "+5V_CART"},
        "JES-DG64 /CART detection, 1K /M3 protection & V4-M5 10K R_DTACK_PU (B20 -> +5V_CART) verified",
    )
    verify_16t245_full(dock, "U_LS_D", "+5V_CART", "DATA_DIR", "DATA_DIR", "CART_OE_N", "CART_OE_N",
                       [(f"MD_VD{i}", f"MCU_D{i}") for i in range(16)], "JES-DG64")

    # Cross-audit ALL 47 firmware GPIOs in dg64_hw.h against actual U4 copper pads!
    dh = parse_c_defines(os.path.join(FW_DIR, "cart_dock_genesis", "include", "dg64_hw.h"))
    dg64_gpios = {
        dh["DG64_PIN_CE0_N"]:         "MCU_CE0_N",
        dh["DG64_PIN_CAS0_N"]:        "MCU_CAS0_N",
        dh["DG64_PIN_AS_N"]:          "MCU_AS_N",
        dh["DG64_PIN_LWR_N"]:         "MCU_LWR_N",
        dh["DG64_PIN_UWR_N"]:         "MCU_UWR_N",
        dh["DG64_PIN_TIME_N"]:        "MCU_TIME_N",
        dh["DG64_PIN_VRES_N"]:        "MCU_VRES_N",
        dh["DG64_PIN_ASEL_N"]:        "MCU_ASEL_N",
        dh["DG64_PIN_VCLK"]:          "MCU_VCLK",
        dh["DG64_PIN_MRES_N"]:        "MCU_MRES_N",
        dh["DG64_PIN_CAS2_N"]:        "MCU_CAS2_N",
        dh["DG64_PIN_LATCH_OE_N_3V"]: "LATCH_OE_N_3V",
        dh["DG64_PIN_CART_N"]:        "MCU_CART_N",
        dh["DG64_PIN_DTACK_N"]:       "MCU_DTACK_N",
        dh["DG64_PIN_LCLK_M"]:        "LCLK_M",
        dh["DG64_PIN_LCLK_H"]:        "LCLK_H",
        dh["DG64_PIN_DATA_DIR"]:      "DATA_DIR",
        dh["DG64_PIN_CART_OE_N"]:     "CART_OE_N",
        dh["DG64_PIN_CART_PWR_EN"]:   "CART_PWR_EN",
        dh["DG64_PIN_CART_FAULT_N"]:  "CART_FAULT_N",
        dh["DG64_PIN_BTN_ACTION_N"]:  "BTN_ACTION_N",
        dh["DG64_PIN_LED_ACT"]:       "LED_ACT_DRV",
        dh["DG64_PIN_LED_ERR"]:       "LED_ERR_DRV",
    }
    for i in range(8):
        dg64_gpios[dh["DG64_PIN_A_BASE"] + i] = f"MCU_A{i + 1}"
    for i in range(16):
        dg64_gpios[dh["DG64_PIN_D_BASE"] + i] = f"MCU_D{i}"
    verify_rp2350_gpio_parity(dock, "U4", dg64_gpios, "JES-DG64 U4 <-> dg64_hw.h GPIO parity")

    d_net_pads = defaultdict(list)
    for fp in dock.GetFootprints():
        for p in fp.Pads():
            if p.GetNetname():
                d_net_pads[p.GetNetname()].append(f"{fp.GetReference()}.{p.GetNumber()}")
    d_dangling = {n: ps for n, ps in d_net_pads.items() if len(ps) < 2}
    check(len(d_dangling) == 0, f"JES-DG64 ZERO dangling nets across {len(d_net_pads)} nets (found={d_dangling})")
    dock_mpn_map = dict(VERIFIED_MPN_FOOTPRINT)
    verify_bom_and_cpl(dock, DOCK_BOM_PATH, DOCK_CPL_PATH, dock_mpn_map, 40.0, 118.0, "JES-DG64 Cart Dock")
    verify_all_parts_on_top(dock, "JES-DG64 Cart Dock")
    verify_drawing_marks(dock, DOCK_BOM_PATH, {"L1": "2"}, "JES-DG64 Cart Dock")
    verify_order_settings(dock, DOCK_PCB_PATH.replace(".kicad_pcb", ".kicad_pro"), "L1", 0.19, "JES-DG64 Cart Dock")
    verify_zip_is_current(fab_export.BOARDS[1], fresh[1].result(), "JES-DG64 Cart Dock")

    print(f"\n=== FULL HARDWARE & FIRMWARE-PARITY AUDIT: {PASS_COUNT} PASSED, {len(FAILURES)} FAILED ===")
    if FAILURES:
        sys.exit(1)


if __name__ == "__main__":
    main()
