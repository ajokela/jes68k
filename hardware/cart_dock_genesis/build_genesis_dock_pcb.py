#!/usr/bin/env python3
"""
Programmatic KiCad 10 4-Layer PCB Generator + Specctra DSN/SES Pipeline
for JES-DG64 (Rev 0.1) — Sega Genesis / Mega Drive 64-Pin USB-C Cartridge Reader Dock.

Pairs with JES-16 (jes68k) Rear USB-C J_ACC Host port (or any desktop PC over USB-C),
matching the exact modular dock standard of JES-01's JES-DN72 (NES) & JES-DS50 (SMS).

Board: 118.0 x 68.0 mm, 4-layer (F.Cu / In1.Cu GND / In2.Cu +3V3 / B.Cu)
Single-sided Top-Only SMD for PCBWay Turnkey PCBA + 1 Hand-Soldered 64-Pin 2.54mm
Vertical Genesis Card-Edge Slot (EDAC 345-064-520-201).

Verified 64-Pin Genesis Slot Orientation (Sanni CartReader / PlutieDev / Mega Drive Service Manual):
  - Front of dock (y = BY1, bottom edge) faces user (cartridge front label faces user; USB-C at rear y = BY0).
  - Top/Rear Row (y = cy - 2.54 mm): Side A (A1 Left -> A32 Right: A1=GND, A2=+5V, A18=GND, A31=+5V, A32=GND).
  - Bottom/Front Row (y = cy + 2.54 mm): Side B (B1 Left -> B32 Right: B1=SL1, ..., B31=/TIME, B32=/CART).

Run with KiCad 10's Python:
  /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/Current/bin/python3 \
      hardware/cart_dock_genesis/build_genesis_dock_pcb.py --stage prepare
  /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/Current/bin/python3 \
      hardware/cart_dock_genesis/build_genesis_dock_pcb.py --stage finalize [--ses ...]
"""

import argparse
import csv
import json
import math
import os
from collections import defaultdict
import pcbnew
import wx

wx.DisableAsserts()
_WX_APP = wx.App(False)

FP_DIR = "/Applications/KiCad/KiCad.app/Contents/SharedSupport/footprints"
OUT_DIR = os.path.dirname(os.path.abspath(__file__))
FAB_DIR = os.path.join(OUT_DIR, "fab", "pcbway")

# Board envelope: 118.0 x 68.0 mm (accommodates 109mm US/EU/JP Genesis carts with desktop stability)
BX0, BY0 = 40.0, 50.0
BW, BH = 118.0, 68.0
BX1, BY1 = BX0 + BW, BY0 + BH
CORNER_R = 3.0


def mm(val: float) -> int:
    return pcbnew.FromMM(float(val))


def to_mm(val: int) -> float:
    return pcbnew.ToMM(int(val))


def pt(x_mm: float, y_mm: float) -> pcbnew.VECTOR2I:
    return pcbnew.VECTOR2I(mm(x_mm), mm(y_mm))


# =============================================================================
# 100% VERIFIED 64-PIN SEGA GENESIS / MEGA DRIVE CARTRIDGE SLOT PINOUT
# Verified against Sanni CartReader, PlutieDev, GamesX & Mega Drive Service Manual:
# Looking at the FRONT (label) side of the cartridge:
#   - Side A = Rear/Back Row (A1 Left -> A32 Right)
#   - Side B = Front/Label Row (B1 Left -> B32 Right; B32=/CART is rightmost!)
# =============================================================================
GENESIS_64PIN_NETS = {
    # Side A (Rear Row, A1..A32 Left -> Right)
    "A1": "GND",        "A2": "+5V_CART",  "A3": "MD_VA8",    "A4": "MD_VA11",
    "A5": "MD_VA7",     "A6": "MD_VA12",   "A7": "MD_VA6",    "A8": "MD_VA13",
    "A9": "MD_VA5",     "A10": "MD_VA14",  "A11": "MD_VA4",   "A12": "MD_VA15",
    "A13": "MD_VA3",    "A14": "MD_VA16",  "A15": "MD_VA2",   "A16": "MD_VA17",
    "A17": "MD_VA1",    "A18": "GND",      "A19": "MD_VD7",   "A20": "MD_VD0",
    "A21": "MD_VD8",    "A22": "MD_VD6",   "A23": "MD_VD1",   "A24": "MD_VD9",
    "A25": "MD_VD5",    "A26": "MD_VD2",   "A27": "MD_VD10",  "A28": "MD_VD4",
    "A29": "MD_VD3",    "A30": "MD_VD11",  "A31": "+5V_CART", "A32": "GND",
    # Side B (Front Label Row, B1..B32 Left -> Right)
    "B1": "NC",          "B2": "MD_MRES_N",  "B3": "NC",          "B4": "MD_VA9",
    "B5": "MD_VA10",     "B6": "MD_VA18",    "B7": "MD_VA19",     "B8": "MD_VA20",
    "B9": "MD_VA21",     "B10": "MD_VA22",   "B11": "MD_VA23",    "B12": "NC",
    "B13": "NC",         "B14": "NC",        "B15": "NC",         "B16": "MD_CAS0_N",
    "B17": "MD_CE0_N",   "B18": "MD_AS_N",   "B19": "MD_VCLK",    "B20": "MD_DTACK_N",
    "B21": "MD_CAS2_N",  "B22": "MD_VD15",   "B23": "MD_VD14",    "B24": "MD_VD13",
    "B25": "MD_VD12",    "B26": "MD_ASEL_N", "B27": "MD_VRES_N",  "B28": "MD_LWR_N",
    "B29": "MD_UWR_N",   "B30": "MD_M3_N",   "B31": "MD_TIME_N",  "B32": "MD_CART_N",
}
assert len(GENESIS_64PIN_NETS) == 64

# TI SN74LVCH16T245DGGR (TSSOP-48, Bus-Hold + Ioff T&R, SCES636)
# VCCA = +3V3 (MCU Port A + 1DIR/2DIR/1OE#/2OE#), VCCB = +5V_CART (Cartridge Port B)
LS16T245_CH_PINS = [
    (0, "2", "47"),   (1, "3", "46"),   (2, "5", "44"),   (3, "6", "43"),
    (4, "8", "41"),   (5, "9", "40"),   (6, "11", "38"),  (7, "12", "37"),
    (8, "13", "36"),  (9, "14", "35"),  (10, "16", "33"), (11, "17", "32"),
    (12, "19", "30"), (13, "20", "29"), (14, "22", "27"), (15, "23", "26"),
]
LS16T245_GND_PINS = ["4", "10", "15", "21", "28", "34", "39", "45"]
LS16T245_VCCB_PINS = ["7", "18"]
LS16T245_VCCA_PINS = ["31", "42"]


class GenesisCartDockBuilder:
    def __init__(self):
        self.board = pcbnew.BOARD()
        self.nets = {}
        self.footprints = {}
        self.bom_meta = {}
        self._configure_board()

    def _configure_board(self):
        b = self.board
        b.SetCopperLayerCount(4)
        b.SetLayerName(pcbnew.F_Cu, "F.Cu")
        b.SetLayerName(pcbnew.In1_Cu, "In1.Cu")
        b.SetLayerName(pcbnew.In2_Cu, "In2.Cu")
        b.SetLayerName(pcbnew.B_Cu, "B.Cu")
        # PCB-H4: Mark In1.Cu (GND) & In2.Cu (+3V3) as true LT_POWER reference planes (0 signal splits!)
        b.SetLayerType(pcbnew.In1_Cu, pcbnew.LT_POWER)
        b.SetLayerType(pcbnew.In2_Cu, pcbnew.LT_POWER)

        ds = b.GetDesignSettings()
        # H10: Align Gerber/Drill Aux Origin directly with CPL bottom-left (0, 0) at (BX0, BY1)
        ds.SetAuxOrigin(pt(BX0, BY1))
        ds.SetGridOrigin(pt(BX0, BY1))
        ds.m_TrackMinWidth = mm(0.10)
        ds.m_MinClearance = mm(0.10)
        ds.m_ViasMinSize = mm(0.40)
        ds.m_MinThroughDrill = mm(0.20)
        ds.m_HoleClearance = mm(0.19)
        ds.m_HoleToHoleMin = mm(0.20)
        ds.m_CopperEdgeClearance = mm(0.30)

        nc = ds.m_NetSettings.GetDefaultNetclass()
        nc.SetClearance(mm(0.10))
        nc.SetTrackWidth(mm(0.12))
        nc.SetViaDiameter(mm(0.40))
        nc.SetViaDrill(mm(0.20))

        # Pad-pitch-legal high-current power netclasses (PCBWay 4-layer 4/4 mil standard capability):
        #   - Power5V (0.30mm): +5V_VBUS, +5V_CART (clears 0.50mm TSSOP-48 & USB4105 pitch cleanly!)
        #   - PowerQFN (0.20mm): +1V1, VREG_LX (clears 0.40mm QFN-80 RP2350B pitch cleanly!)
        nc_p5 = pcbnew.NETCLASS("Power5V")
        nc_p5.SetClearance(mm(0.11))
        nc_p5.SetTrackWidth(mm(0.45))
        nc_p5.SetViaDiameter(mm(0.50))
        nc_p5.SetViaDrill(mm(0.25))
        ds.m_NetSettings.SetNetclass("Power5V", nc_p5)
        for p5n in ("+5V_VBUS", "+5V_CART"):
            ds.m_NetSettings.SetNetclassPatternAssignment(p5n, "Power5V")

        nc_pc = pcbnew.NETCLASS("PowerQFN")
        nc_pc.SetClearance(mm(0.10))
        nc_pc.SetTrackWidth(mm(0.20))
        nc_pc.SetViaDiameter(mm(0.40))
        nc_pc.SetViaDrill(mm(0.20))
        ds.m_NetSettings.SetNetclass("PowerQFN", nc_pc)
        for qn in ("+1V1", "VREG_LX"):
            ds.m_NetSettings.SetNetclassPatternAssignment(qn, "PowerQFN")

        tb = b.GetTitleBlock()
        tb.SetTitle("JES-DG64 — Sega Genesis 64-Pin USB-C Cartridge Reader Dock (Rev 0.1)")
        tb.SetCompany("Joki Entertainment Systems")
        tb.SetRevision("0.1")
        tb.SetDate("2026-12-23")
        tb.SetComment(0, "4-Layer PCBWay Turnkey Top-Only SMD + EDAC 345-064-520-201 64-Pin Slot")
        tb.SetComment(1, "Pairs with Model JES-68K (jes68k) Rear USB-C J_ACC Host or Desktop PC")

    def net(self, name: str):
        if name in ("", "NC", None):
            return self.board.GetNetInfo().GetNetItem(0)
        if name not in self.nets:
            ni = pcbnew.NETINFO_ITEM(self.board, name)
            self.board.Add(ni)
            self.nets[name] = ni
        return self.nets[name]

    def add_fp(
        self,
        ref: str,
        lib: str,
        name: str,
        x: float,
        y: float,
        rot: float = 0.0,
        val: str = "",
        mpn: str = "",
        desc: str = "",
        dnp: bool = False,
    ):
        fp = pcbnew.FootprintLoad(os.path.join(FP_DIR, lib), name)
        if fp is None:
            raise RuntimeError(f"Failed to load footprint {lib}:{name}")
        fp.SetReference(ref)
        fp.SetValue(val or name)
        fp.SetPosition(pt(x, y))
        fp.SetOrientationDegrees(rot)
        ref_f = fp.Reference()
        if name.startswith(("C_0", "R_0", "SOT-23", "LED_0603", "L_Cenker", "MountingHole", "QFN-80", "Crystal_")):
            ref_f.SetLayer(pcbnew.F_Fab)
            ref_f.SetTextSize(pcbnew.VECTOR2I(mm(0.5), mm(0.5)))
            ref_f.SetTextThickness(mm(0.10))
        else:
            ref_f.SetTextSize(pcbnew.VECTOR2I(mm(0.8), mm(0.8)))
            ref_f.SetTextThickness(mm(0.14))
        fp.Value().SetVisible(False)
        if dnp:
            fp.SetDNP(True)
            fp.SetExcludedFromPosFiles(True)
        is_smd = bool(fp.GetAttributes() & pcbnew.FP_SMD)
        self.board.Add(fp)
        self.footprints[ref] = fp
        self.bom_meta[ref] = {
            "ref": ref,
            "value": val or name,
            "footprint": name,
            "mpn": mpn,
            "description": desc,
            "dnp": "DNP" if dnp else "POP",
            "mount": "SMT" if is_smd else "THT",
            "x": round(x, 3),
            "y": round(y, 3),
            "rot": round(rot, 1),
        }
        return fp

    def wire(self, ref: str, mapping: dict):
        fp = self.footprints[ref]
        by_num = defaultdict(list)
        for p in fp.Pads():
            by_num[p.GetNumber()].append(p)
        for pin_num, net_name in mapping.items():
            key = str(pin_num)
            if key not in by_num:
                raise KeyError(f"{ref}: pad '{key}' not found in {fp.GetFPIDAsString()}")
            nobj = self.net(net_name)
            for p in by_num[key]:
                p.SetNet(nobj)

    def add_cap(self, ref: str, val: str, x: float, y: float, n1: str, n2: str = "GND", rot: float = 0.0, pkg: str = "0603"):
        mpn_map = {
            ("100nF", "0603"): ("GRM188R71H104KA93D", "C_0603_1608Metric"),
            ("4.7uF", "0603"): ("GRM188R61C475KAAJD", "C_0603_1608Metric"),
            ("15pF", "0603"): ("GRM1885C1H150JA01D", "C_0603_1608Metric"),
            ("10uF", "0805"): ("CL21A106KAYNNNE", "C_0805_2012Metric"),
            ("22uF", "0805"): ("GRM21BR61C226ME44L", "C_0805_2012Metric"),
        }
        mpn, fp_name = mpn_map[(val, pkg)]
        self.add_fp(ref, "Capacitor_SMD.pretty", fp_name, x, y, rot, val=val, mpn=mpn, desc=f"Capacitor {val} {pkg}" + (" or any 22uF X5R 0805, 16 V or more" if val == "22uF" else ""))
        self.wire(ref, {"1": n1, "2": n2})

    def add_res(self, ref: str, val: str, x: float, y: float, n1: str, n2: str, rot: float = 0.0):
        mpn_map = {
            "27R": "RC0603FR-0727RL",
            "33R": "RC0603FR-0733RL",
            "470R": "RC0603FR-07470RL",
            "1K": "RC0603FR-071KL",
            "4.7K": "RC0603FR-074K7L",
            "5.1K": "RC0603FR-075K1L",
            "10K": "RC0603FR-0710KL",
        }
        self.add_fp(ref, "Resistor_SMD.pretty", "R_0603_1608Metric", x, y, rot, val=val, mpn=mpn_map[val], desc=f"Resistor {val} 1% 0603")
        self.wire(ref, {"1": n1, "2": n2})

    def add_genesis_64pin_slot(self, ref: str, cx: float, cy: float):
        """
        Custom parametric footprint for standard 64-pin (2x32) 2.54mm (0.100") Sega Genesis /
        Mega Drive vertical card-edge connector (EDAC 345-064-520-201).
        Row spacing: 5.08mm (0.200").
        CRIT-5 VERIFIED ORIENTATION (cartridge front label facing user at y=BY1):
          - Top/Rear Row (y = -2.54mm): Side A (A1 Left -> A32 Right)
          - Bottom/Front Row (y = +2.54mm): Side B (B1 Left -> B32 Right)
        """
        fp = pcbnew.FOOTPRINT(self.board)
        fp.SetFPID(pcbnew.LIB_ID("JES16_Custom", "Genesis_64Pin_Slot_P2.54mm_Vertical"))
        fp.SetReference(ref)
        fp.SetValue("GENESIS_64PIN_2.54MM")
        fp.SetDNP(True)
        fp.SetExcludedFromPosFiles(True)
        fp.Value().SetVisible(False)
        fp.SetPosition(pt(cx, cy))

        pitch = 2.54
        half_span = 0.5 * 31 * pitch  # 39.37 mm
        row_half = 2.54               # 5.08 mm row-to-row

        for i in range(32):
            # CRIT-5: Pin 1 (A1/B1) on LEFT (-half_span), Pin 32 (A32/B32) on RIGHT (+half_span)
            # matching real Mega Drive / Genesis console slot when cart front label faces user!
            dx = -half_span + i * pitch
            idx = i + 1
            for pnum, dy in [(f"A{idx}", -row_half), (f"B{idx}", +row_half)]:
                pad = pcbnew.PAD(fp)
                pad.SetNumber(pnum)
                pad.SetAttribute(pcbnew.PAD_ATTRIB_PTH)
                pad.SetShape(pcbnew.PAD_SHAPE_RECT if pnum in ("A1", "B1") else pcbnew.PAD_SHAPE_CIRCLE)
                # PCB-H5: 1.10mm drill / 1.80mm pad accommodates EDAC 345-064-520-201 0.89mm diag tails w/ +-0.08mm PTH tol
                pad.SetSize(pcbnew.VECTOR2I(mm(1.80), mm(1.80)))
                pad.SetDrillSize(pcbnew.VECTOR2I(mm(1.10), mm(1.10)))
                pad.SetLayerSet(pcbnew.PAD.PTHMask())
                pad.SetPosition(pt(cx + dx, cy + dy))
                fp.Add(pad)

        # Silkscreen, Fab, and Courtyard matching Sullins EBC32DRMN 88.9 x 9.4 mm housing
        def add_rect(layer, hw, hh, width=0.15):
            pts = [(-hw, -hh), (hw, -hh), (hw, hh), (-hw, hh)]
            for k in range(4):
                s = pcbnew.PCB_SHAPE(fp)
                s.SetShape(pcbnew.SHAPE_T_SEGMENT)
                s.SetLayer(layer)
                s.SetWidth(mm(width))
                x1, y1 = pts[k]
                x2, y2 = pts[(k + 1) % 4]
                s.SetStart(pt(cx + x1, cy + y1))
                s.SetEnd(pt(cx + x2, cy + y2))
                fp.Add(s)

        add_rect(pcbnew.F_SilkS, 44.6, 4.8, 0.16)
        add_rect(pcbnew.F_Fab, 44.5, 4.7, 0.12)
        add_rect(pcbnew.F_CrtYd, 45.2, 5.2, 0.05)

        ref_f = fp.Reference()
        ref_f.SetPosition(pt(cx, cy - 6.6))
        ref_f.SetTextSize(pcbnew.VECTOR2I(mm(0.9), mm(0.9)))
        ref_f.SetTextThickness(mm(0.14))

        self.board.Add(fp)
        self.footprints[ref] = fp
        self.bom_meta[ref] = {
            "ref": ref,
            "value": "GENESIS_64PIN_2.54MM",
            "footprint": "Genesis_64Pin_Slot_P2.54mm_Vertical",
            "mpn": "345-064-520-201",
            "description": "EDAC 64-Pin (2x32) 2.54mm Pitch x 5.08mm Row Vertical Dip-Solder Card-Edge Slot (No Lugs, USER SOLDER)",
            "dnp": "DNP",
            "mount": "THT",
            "x": round(cx, 3),
            "y": round(cy, 3),
            "rot": 0.0,
        }
        return fp

    def draw_board_outline(self):
        r = CORNER_R
        segs = [
            ((BX0 + r, BY0), (BX1 - r, BY0)),
            ((BX1, BY0 + r), (BX1, BY1 - r)),
            ((BX1 - r, BY1), (BX0 + r, BY1)),
            ((BX0, BY1 - r), (BX0, BY0 + r)),
        ]
        for (x1, y1), (x2, y2) in segs:
            s = pcbnew.PCB_SHAPE(self.board)
            s.SetShape(pcbnew.SHAPE_T_SEGMENT)
            s.SetLayer(pcbnew.Edge_Cuts)
            s.SetStart(pt(x1, y1))
            s.SetEnd(pt(x2, y2))
            s.SetWidth(mm(0.15))
            self.board.Add(s)

        corners = [
            (BX0 + r, BY0 + r, 180, 270),
            (BX1 - r, BY0 + r, 270, 360),
            (BX1 - r, BY1 - r, 0, 90),
            (BX0 + r, BY1 - r, 90, 180),
        ]
        for cx, cy, a0, a1 in corners:
            am = 0.5 * (a0 + a1)
            a = pcbnew.PCB_SHAPE(self.board)
            a.SetShape(pcbnew.SHAPE_T_ARC)
            a.SetLayer(pcbnew.Edge_Cuts)
            a.SetArcGeometry(
                pt(cx + r * math.cos(math.radians(a0)), cy + r * math.sin(math.radians(a0))),
                pt(cx + r * math.cos(math.radians(am)), cy + r * math.sin(math.radians(am))),
                pt(cx + r * math.cos(math.radians(a1)), cy + r * math.sin(math.radians(a1))),
            )
            a.SetWidth(mm(0.15))
            self.board.Add(a)

        labels = [
            ("JES-DG64 REV 0.1 — SEGA GENESIS 64-PIN USB-C DOCK", BX0 + BW / 2.0, BY1 - 2.3, 1.0),
            ("CART FRONT LABEL FACING THIS EDGE (B1 LEFT -> B32 RIGHT)", BX0 + BW / 2.0, BY1 - 4.4, 0.80),
            ("https://tinycomputers.io/", 62.0, BY0 + 31.2, 0.90),
            ("A1", BX0 + BW / 2.0 - 39.4, BY0 + 50.0, 0.80),
            ("A32", BX0 + BW / 2.0 + 39.4, BY0 + 50.0, 0.80),
        ]
        for text, lx, ly, sz in labels:
            t = pcbnew.PCB_TEXT(self.board)
            t.SetText(text)
            t.SetLayer(pcbnew.F_SilkS)
            t.SetPosition(pt(lx, ly))
            t.SetTextSize(pcbnew.VECTOR2I(mm(sz), mm(sz)))
            t.SetTextThickness(mm(0.15))
            self.board.Add(t)

        bt = pcbnew.PCB_TEXT(self.board)
        bt.SetText("JES-DG64 REV 0.1  |  https://tinycomputers.io/")
        bt.SetLayer(pcbnew.B_SilkS)
        bt.SetMirrored(True)
        bt.SetPosition(pt(BX0 + BW / 2.0, BY0 + 25.0))
        bt.SetTextSize(pcbnew.VECTOR2I(mm(1.0), mm(1.0)))
        bt.SetTextThickness(mm(0.16))
        self.board.Add(bt)

    def build_design(self):
        self.draw_board_outline()
        cx = BX0 + BW / 2.0  # 99.0 mm

        # 1. 4x M3 Mounting Holes
        for ref, mx, my in [
            ("H1", BX0 + 4.8, BY0 + 4.8), ("H2", BX1 - 4.8, BY0 + 4.8),
            ("H3", BX0 + 4.8, BY1 - 4.8), ("H4", BX1 - 4.8, BY1 - 4.8),
        ]:
            fp = self.add_fp(ref, "MountingHole.pretty", "MountingHole_3.2mm_M3_Pad", mx, my, val="M3", mpn="M3_NPTH_PAD", desc="M3 Mounting Hole", dnp=True)
            for p in fp.Pads():
                p.SetNet(self.net("GND"))

        # 2. Rear-Center USB-C Device Receptacle (J_USB -> plugs into JES-16 J_ACC or PC)
        j_usb_fp = self.add_fp(
            "J_USB", "Connector_USB.pretty", "USB_C_Receptacle_GCT_USB4105-xx-A_16P_TopMnt_Horizontal",
            cx, BY0 + 3.68, 180.0, val="USB4105-GF-A", mpn="USB4105-GF-A",
            desc="USB Type-C 16-Pin Receptacle (Connects to JES-16 J_ACC or Desktop PC)",
        )
        j_usb_fp.Reference().SetPosition(pt(cx - 8.2, BY0 + 4.0))
        j_usb_fp.Reference().SetTextAngleDegrees(0.0)
        self.wire("J_USB", {
            "A1": "GND", "B1": "GND", "A12": "GND", "B12": "GND", "SH": "GND",
            "A4": "+5V_VBUS", "B4": "+5V_VBUS", "A9": "+5V_VBUS", "B9": "+5V_VBUS",
            "A5": "USB_CC1", "B5": "USB_CC2",
            "A6": "USB_DP_CONN", "B6": "USB_DP_CONN", "A7": "USB_DM_CONN", "B7": "USB_DM_CONN",
            "A8": "NC", "B8": "NC",
        })
        self.add_res("R1", "5.1K", cx - 7.5, BY0 + 8.0, "GND", "USB_CC1")
        self.add_res("R2", "5.1K", cx + 7.5, BY0 + 8.0, "USB_CC2", "GND")
        self.add_fp("U3", "Package_TO_SOT_SMD.pretty", "SOT-23-6", cx, BY0 + 10.6, 0.0, val="USBLC6-2SC6", mpn="USBLC6-2SC6", desc="USB 2.0 ESD Protection")
        self.wire("U3", {"1": "USB_DM_CONN", "2": "GND", "3": "USB_DP_CONN", "4": "USB_DP_CONN", "5": "+5V_VBUS", "6": "USB_DM_CONN"})
        self.add_res("R3", "27R", cx - 1.8, BY0 + 14.4, "USB_DM_CONN", "USB_DM", rot=90.0)
        self.add_res("R4", "27R", cx + 0.4, BY0 + 14.4, "USB_DP_CONN", "USB_DP", rot=90.0)

        # 3. 3.3V LDO (U1: AP2112K-3.3) on Rear-Left
        # H5: Cut VBUS input caps C1 & C4 to 4.7uF each (9.4uF total <= 10uF USB 2.0 inrush spec!)
        self.add_fp("U1", "Package_TO_SOT_SMD.pretty", "SOT-23-5", 82.0, BY0 + 6.0, 0.0, val="AP2112K-3.3", mpn="AP2112K-3.3TRG1", desc="3.3V 600mA LDO")
        self.wire("U1", {"1": "+5V_VBUS", "2": "GND", "3": "+5V_VBUS", "4": "NC", "5": "+3V3"})
        self.add_cap("C1", "4.7uF", 82.0, BY0 + 10.5, "+5V_VBUS", "GND")
        self.add_cap("C2", "10uF", 76.0, BY0 + 6.0, "+3V3", "GND", rot=90.0, pkg="0805")
        self.add_cap("C3", "100nF", 76.0, BY0 + 10.5, "+3V3", "GND")

        # 4. Smart 5V 1A Battery-Save-Safe Switched Cart Power (U2: AP2171WG-7) on Rear-Right
        self.add_fp("U2", "Package_TO_SOT_SMD.pretty", "SOT-23-5", 118.0, BY0 + 6.5, 0.0, val="AP2171WG-7", mpn="AP2171WG-7", desc="5V 1A Switched Cart Power (Battery-Save Safe)")
        self.wire("U2", {"1": "+5V_CART", "2": "GND", "3": "CART_FAULT_N", "4": "CART_PWR_EN", "5": "+5V_VBUS"})
        self.add_cap("C4", "4.7uF", 112.5, BY0 + 6.5, "+5V_VBUS", "GND", rot=90.0)
        self.add_cap("C5", "22uF", 124.0, BY0 + 6.5, "+5V_CART", "GND", rot=90.0, pkg="0805")
        self.add_cap("C6", "100nF", 129.0, BY0 + 6.5, "+5V_CART", "GND", rot=90.0)
        self.add_res("R5", "10K", 118.0, BY0 + 11.2, "CART_PWR_EN", "GND")
        self.add_res("R6", "10K", 124.0, BY0 + 11.2, "CART_FAULT_N", "+3V3")

        # 5. Rear-Left BOOTSEL & Rear-Right ACTION Side-Actuated Buttons (Panasonic EVQ-P7A01P facing Y=BY0) + 3 Status LEDs + QSPI Flash (U5)
        self.add_fp("SW1", "Button_Switch_SMD.pretty", "SW_SPST_EVQP7A", 59.0, BY0 + 2.1, 180.0, val="BOOTSEL", mpn="EVQ-P7A01P", desc="BOOTSEL UF2 Side-Push Tactile Switch")
        self.wire("SW1", {"1": "BOOTSEL_BTN_N", "2": "GND"})
        self.add_res("R11", "1K", 66.5, BY0 + 6.8, "QSPI_SS_N", "BOOTSEL_BTN_N")

        self.add_fp("SW2", "Button_Switch_SMD.pretty", "SW_SPST_EVQP7A", 139.0, BY0 + 2.1, 180.0, val="ACTION", mpn="EVQ-P7A01P", desc="Dump / Eject Side-Push Action Switch")
        self.wire("SW2", {"1": "BTN_ACTION_N", "2": "GND"})

        # H9: Drive Green/Red LEDs from 3.3V and Blue Activity LED D2 from +5V_VBUS via 1K + BSS138 N-FET!
        for lref, lx, drv, an, mpn, desc in [
            ("D1", 132.5, "+3V3",        "LED_PWR_A", "LTST-C191KGKT", "Power Green LED"),
            ("D3", 145.5, "LED_ERR_DRV", "LED_ERR_A", "LTST-C191KRKT", "Fault Red LED"),
        ]:
            self.add_fp(lref, "LED_SMD.pretty", "LED_0603_1608Metric", lx, BY0 + 15.0, 0.0, val=lref, mpn=mpn, desc=desc)
            self.wire(lref, {"1": "GND", "2": an})
            self.add_res(f"R_{lref}", "470R", lx, BY0 + 18.0, drv, an)

        self.add_fp("D2", "LED_SMD.pretty", "LED_0603_1608Metric", 139.0, BY0 + 15.0, 0.0, val="D2", mpn="LTST-C191TBKT", desc="Activity Blue LED (+5V_VBUS BSS138 Driver)")
        self.wire("D2", {"1": "LED_ACT_K", "2": "LED_ACT_A"})
        self.add_res("R_D2", "1K", 139.0, BY0 + 18.0, "+5V_VBUS", "LED_ACT_A")
        self.add_fp("Q_D2", "Package_TO_SOT_SMD.pretty", "SOT-23", 139.0, BY0 + 22.0, 0.0, val="BSS138", mpn="BSS138LT1G", desc="+5V_VBUS Low-Side N-FET Driver for Blue Activity LED D2")
        self.wire("Q_D2", {"1": "LED_ACT_DRV", "2": "GND", "3": "LED_ACT_K"})
        self.add_res("R_D2_PD", "10K", 144.5, BY0 + 22.0, "LED_ACT_DRV", "GND")

        self.add_fp("U5", "Package_SO.pretty", "SOIC-8_5.3x5.3mm_P1.27mm", 79.0, BY0 + 20.5, 0.0, val="W25Q32JVSSIQ", mpn="W25Q32JVSSIQ", desc="4MB QSPI Flash for RP2350B")
        self.wire("U5", {
            "1": "QSPI_SS_N", "2": "QSPI_SD1", "3": "QSPI_SD2", "4": "GND",
            "5": "QSPI_SD0", "6": "QSPI_SCLK", "7": "QSPI_SD3", "8": "+3V3",
        })
        self.add_cap("C10", "100nF", 79.0, BY0 + 15.2, "+3V3", "GND")
        self.add_res("R10", "10K", 72.5, BY0 + 20.5, "QSPI_SS_N", "+3V3", rot=90.0)

        # 6. U4: RP2350B (QFN-80, 47/48 GPIOs cleanly mapped for full 64-pin Genesis support!)
        self.add_fp(
            "U4", "Package_DFN_QFN.pretty", "QFN-80-1EP_10x10mm_P0.4mm_EP3.4x3.4mm",
            cx, BY0 + 22.8, 0.0, val="RP2350B", mpn="SC1510-A4",
            desc="RP2350B PIO-Driven Sega Genesis 64-Pin Cartridge Controller",
        )
        # Official RP2350B QFN-80 Pinout (verified against KiCad 10 MCU_RaspberryPi.kicad_sym)
        self.wire("U4", {
            # Power & Core
            "5": "+3V3", "15": "+3V3", "24": "+3V3", "29": "+3V3", "41": "+3V3", "50": "+3V3", "60": "+3V3", "76": "+3V3",
            "59": "+3V3", "61": "VREG_AVDD", "64": "+3V3", "68": "+3V3", "69": "+3V3",
            "10": "+1V1", "32": "+1V1", "51": "+1V1", "65": "+1V1",
            "62": "GND", "63": "VREG_LX", "81": "GND",
            "30": "XIN", "31": "XOUT_R", "33": "SWD_CLK", "34": "SWD_DIO", "35": "RP_RUN",
            "66": "USB_DM", "67": "USB_DP",
            "70": "QSPI_SD3", "71": "QSPI_SCLK", "72": "QSPI_SD0", "73": "QSPI_SD2", "74": "QSPI_SD1", "75": "QSPI_SS_N",
            # GPIO0..7 (pins 77..80, 1..4) -> Low Address / Latch Bus MCU_A[8:1]
            "77": "MCU_A1", "78": "MCU_A2", "79": "MCU_A3", "80": "MCU_A4",
            "1": "MCU_A5", "2": "MCU_A6", "3": "MCU_A7", "4": "MCU_A8",
            # GPIO8..15 (pins 6..9, 11..14) -> Primary Control Outputs
            "6": "MCU_CE0_N", "7": "MCU_CAS0_N", "8": "MCU_AS_N", "9": "MCU_LWR_N",
            "11": "MCU_UWR_N", "12": "MCU_TIME_N", "13": "MCU_VRES_N", "14": "MCU_ASEL_N",
            # GPIO16..23 (pins 16..23) -> Aux Control Out/In + Latch Clocks
            "16": "MCU_VCLK", "17": "MCU_MRES_N", "18": "MCU_CAS2_N", "19": "LATCH_OE_N_3V",
            "20": "MCU_CART_N", "21": "MCU_DTACK_N", "22": "LCLK_M", "23": "LCLK_H",
            # GPIO24..27 (pins 25..28) -> Dock Power/Bus Control
            "25": "DATA_DIR", "26": "CART_OE_N", "27": "CART_PWR_EN", "28": "CART_FAULT_N",
            # GPIO28..31 (pins 36..39) -> UI + 1 spare
            "36": "BTN_ACTION_N", "37": "LED_ACT_DRV", "38": "LED_ERR_DRV", "39": "NC",
            # GPIO32..47 (pins 40, 42..49, 52..58) -> Full 16-Bit Bidirectional Data Bus MCU_D[15:0]!
            "40": "MCU_D0", "42": "MCU_D1", "43": "MCU_D2", "44": "MCU_D3",
            "45": "MCU_D4", "46": "MCU_D5", "47": "MCU_D6", "48": "MCU_D7",
            "49": "MCU_D8", "52": "MCU_D9", "53": "MCU_D10", "54": "MCU_D11",
            "55": "MCU_D12", "56": "MCU_D13", "57": "MCU_D14", "58": "MCU_D15",
        })

        # CRIT-4: RP2350B Polarized VREG Inductor (dot at pad 2, the 1.1 V end; VREG_LX <= 2.5mm from Pin 63, 0 vias!)
        # + Official 33R + 4.7uF VREG_AVDD (Pin 61) RC filter!
        l1_fp = self.add_fp("L1", "Inductor_SMD.pretty", "L_Cenker_CKCS201610", 102.65, 62.80, 180.0, val="3.3uH", mpn="AOTA-B201610S3R3-101-T", desc="RP2350B Official Pico 2 3.3uH 2.4A Shielded VREG Inductor (2016, POLARIZED: dot at pad 2, the 1.1 V end)")
        for lyr in (pcbnew.F_SilkS, pcbnew.F_Fab):
            dot = pcbnew.PCB_SHAPE(l1_fp)
            dot.SetShape(pcbnew.SHAPE_T_CIRCLE)
            dot.SetLayer(lyr)
            dot.SetCenter(pt(101.20, 63.50))
            dot.SetEnd(pt(101.40, 63.50))
            dot.SetWidth(mm(0.20))
            dot.SetFilled(True)
            l1_fp.Add(dot)
        for pad in l1_fp.Pads(): pad.SetSize(pcbnew.VECTOR2I(mm(0.70), mm(1.70)))
        self.wire("L1", {"1": "VREG_LX", "2": "+1V1"})
        self.add_cap("C7", "4.7uF", 102.05, 64.89, "+1V1", "GND")
        self.add_cap("C8", "4.7uF", 102.05, 66.41, "+3V3", "GND")
        self.add_cap("C_AVDD", "4.7uF", 105.40, 66.30, "VREG_AVDD", "GND", rot=90.0)
        self.add_res("R_AVDD", "33R",   cx + 12.0, BY0 + 12.8, "+3V3", "VREG_AVDD")
        self.add_cap("C9", "100nF", cx - 8.5, BY0 + 17.5, "+3V3", "GND", rot=90.0)
        self.add_cap("C11", "4.7uF", cx - 8.5, BY0 + 26.5, "+1V1", "GND", rot=90.0)
        self.add_cap("C12", "100nF", cx + 10.5, BY0 + 26.5, "+3V3", "GND", rot=90.0)

        self.add_fp("Y1", "Crystal.pretty", "Crystal_SMD_3225-4Pin_3.2x2.5mm", cx, BY0 + 31.4, 0.0, val="12.000MHz", mpn="ABM8-272-T3", desc="12MHz Crystal for RP2350B")
        self.wire("Y1", {"1": "XIN", "2": "GND", "3": "XOUT", "4": "GND"})
        self.add_res("R7", "1K", cx + 4.5, BY0 + 31.4, "XOUT_R", "XOUT", rot=90.0)
        self.add_cap("C13", "15pF", cx - 4.8, BY0 + 30.1, "XIN", "GND")
        self.add_cap("C14", "15pF", cx - 4.8, BY0 + 32.8, "XOUT", "GND")
        self.add_res("R8", "10K", cx + 9.5, BY0 + 31.4, "RP_RUN", "+3V3")
        self.add_res("R9", "10K", cx + 15.0, BY0 + 31.4, "CART_OE_N", "+3V3")
        self.add_res("R_LOE", "4.7K", cx + 20.5, BY0 + 31.4, "LATCH_OE_N", "+5V_CART")

        # SWD 1x4 Debug Header (left of U5)
        self.add_fp("J_SWD", "Connector_PinHeader_2.54mm.pretty", "PinHeader_1x04_P2.54mm_Vertical", 56.0, BY0 + 18.0, 0.0, val="SWD_1x4", mpn="61300411121", desc="RP2350B SWD Debug Header (Wurth WR-PHD 1x4 2.54mm)")
        self.wire("J_SWD", {"1": "+3V3", "2": "SWD_CLK", "3": "GND", "4": "SWD_DIO"})

        # 7. Horizontal Level-Shifter & Upper-Address Latch Bank (Y = BY0 + 40.5)
        # TSSOP-48 rotated +90 deg (CCW): Pins 48..25 (Port A = +3V3) sit on TOP facing RP2350B,
        # and Pins 1..24 (Port B = +5V_CART) sit on BOTTOM facing the 64-pin Genesis slot!
        y_ls = BY0 + 40.5
        ls_bank = [
            (
                "U_LS_A", 56.0, "+3V3", "+3V3", "CART_OE_N", "CART_OE_N",
                [
                    ("MD_VA1", "MCU_A1"), ("MD_VA2", "MCU_A2"), ("MD_VA3", "MCU_A3"), ("MD_VA4", "MCU_A4"),
                    ("MD_VA5", "MCU_A5"), ("MD_VA6", "MCU_A6"), ("MD_VA7", "MCU_A7"), ("MD_VA8", "MCU_A8"),
                    ("MD_CE0_N", "MCU_CE0_N"), ("MD_CAS0_N", "MCU_CAS0_N"), ("MD_AS_N", "MCU_AS_N"), ("MD_LWR_N", "MCU_LWR_N"),
                    ("MD_UWR_N", "MCU_UWR_N"), ("MD_TIME_N", "MCU_TIME_N"), ("MD_VRES_N", "MCU_VRES_N"), ("MD_ASEL_N", "MCU_ASEL_N"),
                ],
                "16-Bit Ioff Level Shifter: VA[8:1] + Primary Genesis Control",
            ),
            (
                "U_LS_AUX", 118.0, "+3V3", "GND", "CART_OE_N", "CART_OE_N",
                [
                    # Group 1 (1DIR=+3V3, 3.3V->5V): Aux outputs + LATCH_OE_N
                    ("MD_VCLK", "MCU_VCLK"), ("MD_MRES_N", "MCU_MRES_N"), ("MD_CAS2_N", "MCU_CAS2_N"), ("LATCH_OE_N", "LATCH_OE_N_3V"),
                    ("NC", "GND"), ("NC", "GND"), ("NC", "GND"), ("NC", "GND"),
                    # Group 2 (2DIR=GND, 5V->3.3V): /DTACK sense input (/CART bypasses shifter for unpowered detection!)
                    ("GND", "NC"), ("MD_DTACK_N", "MCU_DTACK_N"),
                    ("GND", "NC"), ("GND", "NC"), ("GND", "NC"), ("GND", "NC"), ("GND", "NC"), ("GND", "NC"),
                ],
                "16-Bit Split-Dir Ioff Level Shifter: Aux Ctrl Out + /DTACK In",
            ),
            (
                "U_LS_D", 138.0, "DATA_DIR", "DATA_DIR", "CART_OE_N", "CART_OE_N",
                [(f"MD_VD{i}", f"MCU_D{i}") for i in range(16)],
                "16-Bit Bidir Ioff Level Shifter: Full Genesis Data Bus VD[15:0]",
            ),
        ]
        for idx, (ref, lx, d1, d2, oe1, oe2, pairs, desc) in enumerate(ls_bank, 1):
            # V4-H4: Use non-bus-hold SN74LVC16T245DGGR on U_LS_AUX so 5V bus-hold (900 uA) never fights R_LOE / R_DTACK_PU!
            ls_mpn = "SN74LVC16T245DGGR" if ref == "U_LS_AUX" else "SN74LVCH16T245DGGR"
            self.add_fp(
                ref, "Package_SO.pretty", "TSSOP-48_6.1x12.5mm_P0.5mm", lx, y_ls, 90.0,
                val=ls_mpn, mpn=ls_mpn, desc=desc,
            )
            pmap = {"1": d1, "24": d2, "48": oe1, "25": oe2}
            for gp in LS16T245_GND_PINS:
                pmap[gp] = "GND"
            for vp in LS16T245_VCCB_PINS:
                pmap[vp] = "+5V_CART"
            for vp in LS16T245_VCCA_PINS:
                pmap[vp] = "+3V3"
            for ch, pb, pa in LS16T245_CH_PINS:
                nb, na = pairs[ch]
                pmap[pb] = nb
                pmap[pa] = na
            self.wire(ref, pmap)
            self.add_cap(f"C_LS{idx}A", "100nF", lx - 4.0, y_ls - 5.8, "+3V3", "GND")
            self.add_cap(f"C_LS{idx}B", "100nF", lx + 4.0, y_ls - 5.8, "+5V_CART", "GND")

        # 2x SN74AHCT574PW 5V TTL-Input Upper Address Latches (VA[16:9] & VA[23:17]+/M3)
        for idx, (ref, lx, lclk, outs, desc) in enumerate([
            (
                "U_LATCH_M", 77.0, "LCLK_M",
                ["MD_VA9", "MD_VA10", "MD_VA11", "MD_VA12", "MD_VA13", "MD_VA14", "MD_VA15", "MD_VA16"],
                "Octal 5V Latch: Genesis Address VA[16:9]. TTL inputs only: AHCT574 or VHCT574, never AHC, VHC, HC, 374, 573. Alternate 74VHCT574AMTCX",
            ),
            (
                "U_LATCH_H", 96.0, "LCLK_H",
                ["MD_VA17", "MD_VA18", "MD_VA19", "MD_VA20", "MD_VA21", "MD_VA22", "MD_VA23", "MD_M3_N_DRV"],
                "Octal 5V Latch: Genesis Address VA[23:17] + /M3 Mode. TTL inputs only: AHCT574 or VHCT574, never AHC, VHC, HC, 374, 573. Alternate 74VHCT574AMTCX",
            ),
        ], 1):
            self.add_fp(
                ref, "Package_SO.pretty", "TSSOP-20_4.4x6.5mm_P0.65mm", lx, y_ls, -90.0,
                val="SN74AHCT574PWR", mpn="SN74AHCT574PWR", desc=desc,
            )
            self.wire(ref, {
                "1": "LATCH_OE_N",
                "2": "MCU_A1", "3": "MCU_A2", "4": "MCU_A3", "5": "MCU_A4",
                "6": "MCU_A5", "7": "MCU_A6", "8": "MCU_A7", "9": "MCU_A8",
                "10": "GND", "11": lclk,
                "12": outs[7], "13": outs[6], "14": outs[5], "15": outs[4],
                "16": outs[3], "17": outs[2], "18": outs[1], "19": outs[0],
                "20": "+5V_CART",
            })
            self.add_cap(f"C_LT{idx}", "100nF", lx, y_ls - 5.8, "+5V_CART", "GND")

        # 1K series protection on /M3 (B30) so SMS/Power Base adapters that ground B30 NEVER short U_LATCH_H!
        self.add_res("R_M3_PROT", "1K", 104.5, y_ls, "MD_M3_N_DRV", "MD_M3_N", rot=90.0)

        # V4-M5: 10K pull-up on MD_DTACK_N (B20) to +5V_CART so standard ROM-only Genesis carts (which leave B20 open)
        # never float U_LS_AUX (SN74LVC16T245DGGR) input at mid-rail!
        self.add_res("R_DTACK_PU", "10K", 119.75, y_ls + 6.7, "MD_DTACK_N", "+5V_CART")

        # Unpowered battery-safe /CART insertion detection (B32 is tied to GND inside Genesis carts):
        # Pulled up to always-on +3V3 via 10K with 1K series protection -> reads LOW before +5V_CART turns on!
        self.add_res("R_CART_PROT", "1K",  148.5, y_ls - 4.0, "MD_CART_N",  "MCU_CART_N", rot=90.0)
        self.add_res("R_CART_DET",  "10K", 148.5, y_ls + 1.5, "MCU_CART_N", "+3V3",       rot=90.0)

        # 8. 64-Pin Sega Genesis Vertical Card-Edge Slot (EDAC 345-064-520-201, Front Center)
        self.add_genesis_64pin_slot("J_CART", cx, BY0 + 56.0)
        self.wire("J_CART", GENESIS_64PIN_NETS)
        self.add_cap("C_SLOT_L", "100nF", BX0 + 9.0, BY0 + 56.0, "+5V_CART", "GND", rot=90.0)
        self.add_cap("C_SLOT_R", "100nF", BX1 - 9.0, BY0 + 56.0, "+5V_CART", "GND", rot=90.0)

    def check_courtyard_overlaps(self):
        boxes = {}
        for ref, fp in self.footprints.items():
            xs, ys = [], []
            for g in fp.GraphicalItems():
                if g.GetLayer() == pcbnew.F_CrtYd:
                    bb = g.GetBoundingBox()
                    xs += [to_mm(bb.GetLeft()), to_mm(bb.GetRight())]
                    ys += [to_mm(bb.GetTop()), to_mm(bb.GetBottom())]
            if not xs:
                for p in fp.Pads():
                    bb = p.GetBoundingBox()
                    xs += [to_mm(bb.GetLeft()), to_mm(bb.GetRight())]
                    ys += [to_mm(bb.GetTop()), to_mm(bb.GetBottom())]
            boxes[ref] = (min(xs), min(ys), max(xs), max(ys))
        refs = sorted(boxes.keys())
        overlaps = []
        for i in range(len(refs)):
            r1 = refs[i]
            x1a, y1a, x1b, y1b = boxes[r1]
            for j in range(i + 1, len(refs)):
                r2 = refs[j]
                x2a, y2a, x2b, y2b = boxes[r2]
                ox = min(x1b, x2b) - max(x1a, x2a)
                oy = min(y1b, y2b) - max(y1a, y2a)
                if ox > 0.05 and oy > 0.05:
                    overlaps.append((r1, r2, round(ox, 2), round(oy, 2)))
        return overlaps

    def add_ep_keepout_and_power_fanout(self, include_keepout: bool = True):
        """
        1. Reserve a tiny B.Cu track-keepout box under U4 EP Pin 81 during prepare so Freerouting
           routes zero traces through our 4 paste-clear EP GND via sites (placed in finalize to keep
           DSN free of via-in-SMD-pad ShapeSearchTree warnings!).
        2. Fan out GND and +3V3 SMD pads with short F.Cu stubs + 0.40/0.20mm through-vias straight
           into the solid In1.Cu (GND) and In2.Cu (+3V3) LT_POWER planes!
        """
        u4 = self.footprints["U4"]
        ux, uy = to_mm(u4.GetPosition().x), to_mm(u4.GetPosition().y)
        if include_keepout:
            ep_p = u4.FindPadByNumber("81")
            if ep_p is not None:
                ep_p.SetNet(self.board.GetNetInfo().GetNetItem(0))
            ko = pcbnew.ZONE(self.board)
            ko.SetIsRuleArea(True)
            ko.SetDoNotAllowTracks(True)
            ko.SetDoNotAllowVias(True)
            ko.SetLayer(pcbnew.B_Cu)
            ol = ko.Outline()
            ol.NewOutline()
            for dx, dy in [(-1.0, -1.0), (1.0, -1.0), (1.0, 1.0), (-1.0, 1.0)]:
                ol.Append(mm(ux + dx), mm(uy + dy))
            self.board.Add(ko)

        # Collect all pad bounding boxes on F.Cu / PTH for strict DRC-safe clearance checking
        all_pads = []
        for fp in self.footprints.values():
            for p in fp.Pads():
                bb = p.GetBoundingBox()
                all_pads.append((
                    to_mm(bb.GetLeft()), to_mm(bb.GetTop()),
                    to_mm(bb.GetRight()), to_mm(bb.GetBottom()),
                    p.GetNetname(), p,
                ))

        placed_vias = []
        placed_segs = []

        # CRIT-4: Lock zero-via F.Cu RP2350B VREG_LX (U4.63 -> L1.1 <= 2.5mm!) + +1V1 (L1.2 -> C7.1)
        # FIRST and register them in placed_segs so the GND/+3V3 fanout keeps >= 0.30mm clearance!
        def pxy(r, p):
            pos = self.footprints[r].FindPadByNumber(str(p)).GetPosition()
            return (to_mm(pos.x), to_mm(pos.y))
        def lock_poly(pts_mm, net_n, w_mm):
            nobj = self.net(net_n)
            for (x1, y1), (x2, y2) in zip(pts_mm, pts_mm[1:]):
                if math.hypot(x2 - x1, y2 - y1) > 1e-4:
                    t = pcbnew.PCB_TRACK(self.board)
                    t.SetStart(pt(x1, y1)); t.SetEnd(pt(x2, y2))
                    t.SetLayer(pcbnew.F_Cu); t.SetWidth(mm(w_mm))
                    t.SetNet(nobj); t.SetLocked(True)
                    self.board.Add(t)
                    placed_segs.append((x1, y1, x2, y2, net_n))
        u4_63 = pxy("U4", "63")
        l1_1 = pxy("L1", "1")
        l1_2 = pxy("L1", "2")
        c7_1 = pxy("C7", "1")
        lock_poly([u4_63, (102.0, 64.35), (103.2, 63.15), l1_1], "VREG_LX", 0.22)
        lock_poly([l1_2, (101.3, 63.9), c7_1], "+1V1", 0.60)

        def dist_pt_rect(px, py, x0, y0, x1, y1):
            cx_c = max(x0, min(px, x1))
            cy_c = max(y0, min(py, y1))
            return math.hypot(px - cx_c, py - cy_c)

        def is_clear(px, py, vx, vy, net_name, own_pad):
            if not (BX0 + 0.85 <= vx <= BX1 - 0.85 and BY0 + 0.85 <= vy <= BY1 - 0.85):
                return False
            if abs(vx - ux) < 1.25 and abs(vy - uy) < 1.25:
                return False
            for ox, oy in placed_vias:
                if math.hypot(vx - ox, vy - oy) < 0.62:
                    return False
            r_via = 0.20 + 0.14
            r_seg = 0.08 + 0.13
            for x0, y0, x1, y1, pnet, pobj in all_pads:
                # Never place a via overlapping ANY pad (even same net -> avoids Freerouting via-in-pad bug!)
                if dist_pt_rect(vx, vy, x0, y0, x1, y1) < r_via:
                    return False
                if pobj == own_pad:
                    continue
                # Check 8 intermediate points along the stub (px,py)->(vx,vy) against every other pad!
                for k in range(1, 9):
                    t = k / 9.0
                    sx = px + (vx - px) * t
                    sy = py + (vy - py) * t
                    if dist_pt_rect(sx, sy, x0, y0, x1, y1) < r_seg:
                        return False
            for (ax, ay, bx, by, snet) in placed_segs:
                if snet == net_name:
                    continue
                # True segment-to-segment and via-to-segment clearance check (prevents any crossing or <0.36mm to via!)
                for k2 in range(0, 9):
                    t2 = k2 / 8.0
                    s2x, s2y = ax + (bx - ax) * t2, ay + (by - ay) * t2
                    if math.hypot(vx - s2x, vy - s2y) < 0.44:
                        return False
                for k1 in range(1, 7):
                    t1 = k1 / 6.0
                    s1x, s1y = px + (vx - px) * t1, py + (vy - py) * t1
                    for k2 in range(0, 7):
                        t2 = k2 / 6.0
                        s2x, s2y = ax + (bx - ax) * t2, ay + (by - ay) * t2
                        if math.hypot(s1x - s2x, s1y - s2y) < 0.30:
                            return False
            return True

        fanned = 0
        for ref, fp in self.footprints.items():
            fx, fy = to_mm(fp.GetPosition().x), to_mm(fp.GetPosition().y)
            for p in fp.Pads():
                if p.GetAttribute() != pcbnew.PAD_ATTRIB_SMD:
                    continue
                nn = p.GetNetname()
                if nn not in ("GND", "+3V3"):
                    continue
                if ref == "U4" and p.GetNumber() == "81":
                    continue  # Gets 4 locked paste-clear EP vias in finalize!
                px, py = to_mm(p.GetPosition().x), to_mm(p.GetPosition().y)
                vx0, vy0 = px - fx, py - fy
                # Use cardinal/pad-axis ray so fine-pitch TSSOP/QFN pins fan straight inward or outward!
                if abs(vx0) >= abs(vy0):
                    ux_d, uy_d = (1.0 if vx0 >= 0 else -1.0), 0.0
                else:
                    ux_d, uy_d = 0.0, (1.0 if vy0 >= 0 else -1.0)
                # For TSSOP-48/TSSOP-20, try inward (180 deg, under IC belly!) and outward (0 deg) FIRST!
                found = None
                for ang_deg in (180, 0, 90, -90, 45, -45, 135, -135):
                    rad = math.radians(ang_deg)
                    ca, sa = math.cos(rad), math.sin(rad)
                    for dist in (1.15, 1.45, 1.75, 0.90, 2.05):
                        tx = px + (ux_d * ca - uy_d * sa) * dist
                        ty = py + (ux_d * sa + uy_d * ca) * dist
                        if is_clear(px, py, tx, ty, nn, p):
                            found = (tx, ty)
                            break
                    if found:
                        break
                if found:
                    tx, ty = found
                    nobj = p.GetNet()
                    trk = pcbnew.PCB_TRACK(self.board)
                    trk.SetStart(pt(px, py))
                    trk.SetEnd(pt(tx, ty))
                    trk.SetLayer(pcbnew.F_Cu)
                    trk.SetWidth(mm(0.14))
                    trk.SetNet(nobj)
                    trk.SetLocked(True)
                    self.board.Add(trk)
                    v = pcbnew.PCB_VIA(self.board)
                    v.SetPosition(pt(tx, ty))
                    v.SetWidth(mm(0.40))
                    v.SetDrill(mm(0.20))
                    v.SetViaType(pcbnew.VIATYPE_THROUGH)
                    v.SetNet(nobj)
                    v.SetLocked(True)
                    self.board.Add(v)
                    placed_vias.append((tx, ty))
                    placed_segs.append((px, py, tx, ty, nn))
                    fanned += 1
        print(f"Fanned out {fanned} GND/+3V3 SMD pads directly to In1.Cu/In2.Cu power planes (+ U4 EP B.Cu keepout + zero-via VREG_LX).")

    def clip_edge_silkscreen(self):
        margin = 0.25
        x_min, x_max = BX0 + margin, BX1 - margin
        y_min, y_max = BY0 + margin, BY1 - margin
        for fp in self.footprints.values():
            for g in fp.GraphicalItems():
                if g.GetLayer() != pcbnew.F_SilkS:
                    continue
                bb = g.GetBoundingBox()
                l, t, r, b = to_mm(bb.GetLeft()), to_mm(bb.GetTop()), to_mm(bb.GetRight()), to_mm(bb.GetBottom())
                if l < x_min or r > x_max or t < y_min or b > y_max:
                    g.SetLayer(pcbnew.F_Fab)

    def add_ep_ground_vias(self):
        """PCB-C2: Place 4x locked paste-clear tented 0.40/0.20mm GND vias inside U4 (RP2350B) EP Pin 81!"""
        fp = self.footprints["U4"]
        cx, cy = to_mm(fp.GetPosition().x), to_mm(fp.GetPosition().y)
        gnd_net = self.net("GND")
        for dx, dy in [(-0.565, -0.565), (-0.565, 0.565), (0.565, -0.565), (0.565, 0.565)]:
            v = pcbnew.PCB_VIA(self.board)
            v.SetPosition(pt(cx + dx, cy + dy))
            v.SetWidth(mm(0.40))
            v.SetDrill(mm(0.20))
            v.SetViaType(pcbnew.VIATYPE_THROUGH)
            v.SetNet(gnd_net)
            v.SetLocked(True)
            self.board.Add(v)
        print("Placed 4 locked paste-clear tented GND vias inside U4 (RP2350B) EP Pin 81.")

    def add_4layer_planes(self, include_bottom_cart_pour: bool = False):
        ins = 0.45
        for net_name, layer in [("GND", pcbnew.In1_Cu), ("+3V3", pcbnew.In2_Cu)]:
            z = pcbnew.ZONE(self.board)
            z.SetNet(self.net(net_name))
            z.SetLayer(layer)
            z.SetMinThickness(mm(0.12))
            z.SetLocalClearance(mm(0.14))
            z.SetThermalReliefGap(mm(0.18))
            z.SetThermalReliefSpokeWidth(mm(0.25))
            z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
            ol = z.Outline()
            ol.NewOutline()
            for vx, vy in [
                (BX0 + ins, BY0 + ins), (BX1 - ins, BY0 + ins),
                (BX1 - ins, BY1 - ins), (BX0 + ins, BY1 - ins),
            ]:
                ol.Append(mm(vx), mm(vy))
            self.board.Add(z)
        if include_bottom_cart_pour:
            # Post-route 1 oz B.Cu reinforcement pour for +5V_CART under J_CART + level shifters!
            z = pcbnew.ZONE(self.board)
            z.SetNet(self.net("+5V_CART"))
            z.SetLayer(pcbnew.B_Cu)
            z.SetAssignedPriority(1)
            z.SetMinThickness(mm(0.15))
            z.SetLocalClearance(mm(0.18))
            z.SetThermalReliefGap(mm(0.22))
            z.SetThermalReliefSpokeWidth(mm(0.28))
            z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
            ol = z.Outline()
            ol.NewOutline()
            for vx, vy in [(BX0 + 10.0, BY0 + 36.0), (BX1 - 10.0, BY0 + 36.0), (BX1 - 10.0, BY1 - 6.0), (BX0 + 10.0, BY1 - 6.0)]:
                ol.Append(mm(vx), mm(vy))
            self.board.Add(z)

    def export_fab(self):
        os.makedirs(FAB_DIR, exist_ok=True)
        groups = defaultdict(list)
        for ref in sorted(self.bom_meta):
            m = self.bom_meta[ref]
            groups[(m["mpn"], m["footprint"], m["value"], m["dnp"], m["description"])].append(ref)

        bom_path = os.path.join(FAB_DIR, "jes_dg64_bom.csv")
        with open(bom_path, "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["Designator", "Qty", "Value", "Footprint", "MPN", "Mount", "Populate", "Description"])
            groups_m = defaultdict(list)
            for ref in sorted(self.bom_meta):
                m = self.bom_meta[ref]
                # M8: Omit mechanical mounting hole drills (H1..H4) from PCBWay procurement BOM!
                if m["mpn"] == "M3_NPTH_PAD":
                    continue
                groups_m[(m["mpn"], m["footprint"], m["value"], m["mount"], m["dnp"], m["description"])].append(ref)
            for (mpn, fp, val, mnt, dnp, desc), refs in sorted(groups_m.items(), key=lambda x: x[1][0]):
                w.writerow([" ".join(refs), len(refs), val, fp, mpn, mnt, dnp, desc])

        # PCB-C3 & PCB-H2: SMT-only Pick-and-Place CPL using KiCad native footprint origins (zero DNP/THT, zero bbox shift!)
        cpl_path = os.path.join(FAB_DIR, "jes_dg64_cpl.csv")
        with open(cpl_path, "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["Designator", "Mid X(mm)", "Mid Y(mm)", "Layer", "Rotation", "Populate"])
            for ref in sorted(self.bom_meta):
                m = self.bom_meta[ref]
                fp = self.footprints[ref]
                if m["dnp"] != "POP" or not (fp.GetAttributes() & pcbnew.FP_SMD):
                    continue
                pos = fp.GetPosition()
                cx_mm, cy_mm = to_mm(pos.x), to_mm(pos.y)
                rot_norm = round(m["rot"] % 360.0, 1)
                w.writerow([ref, round(cx_mm - BX0, 3), round(BY1 - cy_mm, 3), "Top", rot_norm, m["dnp"]])

        return bom_path, cpl_path


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--stage", choices=["prepare", "finalize"], default="prepare")
    ap.add_argument("--ses", default="")
    args = ap.parse_args()

    pcb_path = os.path.join(OUT_DIR, "jes_dg64_cart_dock.kicad_pcb")
    dsn_path = os.path.join(OUT_DIR, "jes_dg64_cart_dock.dsn")

    b = GenesisCartDockBuilder()
    b.build_design()

    overlaps = b.check_courtyard_overlaps()
    if overlaps:
        print(f"WARNING: {len(overlaps)} courtyard overlap(s):")
        for o in overlaps:
            print("  OVERLAP:", o)
    else:
        print("Courtyard collision check: 0 overlaps across all footprints!")

    b.add_ep_keepout_and_power_fanout(include_keepout=(args.stage == "prepare"))
    b.add_4layer_planes(include_bottom_cart_pour=(args.stage == "finalize"))
    if args.stage == "finalize":
        if args.ses and os.path.exists(args.ses):
            pcbnew.ImportSpecctraSES(b.board, args.ses)
            # Clamp any Freerouting QFN neckdown stubs below PCBWay 0.10mm min track width
            clamped = 0
            via_fixed = 0
            for t in b.board.GetTracks():
                tname = type(t).__name__
                if tname == "PCB_TRACK" and t.GetWidth() < mm(0.10):
                    t.SetWidth(mm(0.10))
                    clamped += 1
                elif tname == "PCB_VIA":
                    vw = t.GetWidth(pcbnew.F_Cu)
                    vd = t.GetDrillValue()
                    if vw <= mm(0.45) and (t.GetDrill() <= 0 or t.GetDrill() > mm(0.20) or (vw - vd) < mm(0.20)):
                        t.SetDrill(mm(0.20))
                        if vw < mm(0.40):
                            t.SetWidth(mm(0.40))
                        via_fixed += 1
            if clamped:
                print(f"Clamped {clamped} Freerouting neckdown track(s) to >= 0.10 mm.")
            if via_fixed:
                print(f"Normalized {via_fixed} Freerouting via(s) to >= 0.10 mm annular ring.")
        b.add_ep_ground_vias()
        b.clip_edge_silkscreen()
        pcbnew.ZONE_FILLER(b.board).Fill(b.board.Zones())

    # Export programmatic custom footprint J_CART to project-relative JES16_Custom.pretty + fp-lib-table (0 lib_footprint_issues!)
    custom_dir = os.path.abspath(os.path.join(OUT_DIR, "..", "JES16_Custom.pretty"))
    os.makedirs(custom_dir, exist_ok=True)
    cfp = pcbnew.Cast_to_FOOTPRINT(b.footprints["J_CART"].Duplicate(False))
    cfp.SetOrientationDegrees(0.0)
    cfp.SetPosition(pcbnew.VECTOR2I(0, 0))
    for cp in cfp.Pads():
        cp.SetNet(b.board.GetNetInfo().GetNetItem(0))
    pcbnew.PCB_IO_KICAD_SEXPR().FootprintSave(custom_dir, cfp)
    with open(os.path.join(OUT_DIR, "fp-lib-table"), "w", encoding="utf-8") as f:
        f.write('(fp_lib_table\n  (version 7)\n  (lib (name "JES16_Custom")(type "KiCad")(uri "${KIPRJMOD}/../JES16_Custom.pretty")(options "")(descr "Model JES-68K & JES-DG64 Custom Footprints"))\n)\n')

    pcbnew.SaveBoard(pcb_path, b.board)
    pcbnew.ExportSpecctraDSN(b.board, dsn_path)
    # Sanitize public-repo DSN header (strip local absolute path) and enforce (via_at_smd off)
    dsn_txt = open(dsn_path, "r", encoding="utf-8").read()
    dsn_lines = dsn_txt.splitlines()
    if dsn_lines and dsn_lines[0].startswith("(pcb "):
        dsn_lines[0] = f"(pcb {os.path.basename(dsn_path)}"
    dsn_txt = "\n".join(dsn_lines) + "\n"
    if "(via_at_smd" not in dsn_txt:
        dsn_txt = dsn_txt.replace("    (rule\n", "    (control\n      (via_at_smd off)\n    )\n    (rule\n", 1)
    with open(dsn_path, "w", encoding="utf-8") as f:
        f.write(dsn_txt)
    bom_path, cpl_path = b.export_fab()
    print(f"Saved JES-DG64 4-layer PCB: {pcb_path}")
    print(f"  Components: {len(b.footprints)}, Nets: {len(b.nets)}")
    print(f"Exported Specctra DSN: {dsn_path}")
    print(f"Exported PCBWay BOM: {bom_path}")
    print(f"Exported PCBWay CPL: {cpl_path}")


if __name__ == "__main__":
    main()
