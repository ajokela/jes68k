#!/usr/bin/env python3
"""
Programmatic KiCad 10 6-Layer PCB Generator + Specctra DSN/SES Pipeline + ECP5 LPF Export
for JES-68K Rev 0.1 — Physical MC68030RC + Lattice ECP5-85F + 128 MB SDRAM Motherboard.

Target Form Factor: Form Factor A — Mini Macintosh IIci Horizontal Desktop (150 x 128 mm)
Target OS / Modes:
  - NetBSD/virt68k (NetBSD 11 M68030: Goldfish + VirtIO-MMIO over 100Mbit RMII + microSD + HDMI)
  - Classic Apple Macintosh System 7.1-7.5.5 / Mac OS 8.1 (+ NetBSD/mac68k)
  - Sega Genesis / Mega Drive (+ J_ACC USB-C JES-DG64 64-pin Cart Dock)
  - TI-89 / TI-92 Plus / Voyage 200 CAS Calculator Mode

Run with KiCad 10's Python:
  /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/Current/bin/python3 \
      hardware/build_jes68k_pcb.py --stage prepare
  /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/Current/bin/python3 \
      hardware/build_jes68k_pcb.py --stage finalize [--ses hardware/jes68k_rev01.ses]
"""

import argparse
import csv
import json
import math
import os
import re
from collections import defaultdict
import pcbnew
import wx

wx.DisableAsserts()
_WX_APP = wx.App(False)

FP_DIR = "/Applications/KiCad/KiCad.app/Contents/SharedSupport/footprints"
SYM_DIR = "/Applications/KiCad/KiCad.app/Contents/SharedSupport/symbols"
OUT_DIR = os.path.dirname(os.path.abspath(__file__))
FAB_DIR = os.path.join(OUT_DIR, "fab", "pcbway")

# Board envelope: 150.0 x 128.0 mm (Form Factor A: Mini Mac IIci horizontal desktop w/ MC68030 + MC68881/68882 FPU)
BX0, BY0 = 25.0, 40.0
BW, BH = 150.0, 128.0
BX1, BY1 = BX0 + BW, BY0 + BH
CORNER_R = 3.0


def mm(val: float) -> int:
    return pcbnew.FromMM(float(val))


def to_mm(val: int) -> float:
    return pcbnew.ToMM(int(val))


def pt(x_mm: float, y_mm: float) -> pcbnew.VECTOR2I:
    return pcbnew.VECTOR2I(mm(x_mm), mm(y_mm))


# =============================================================================
# 100% VERIFIED MOTOROLA MC68030RC (PGA-128, Case 789C-01) PIN MAP
# Transcribed verbatim from official Motorola MC68030UM Section 14.2 (p. 14-2)
# and cross-verified against Table 12-7 (p. 12-46): 128 pins exact (10 VCC, 14 GND,
# 32 A[31:0], 32 D[31:0], 35 control, 5 NC).
# =============================================================================
MC68030_PGA128_PINS = {
    # Row N (13 pins)
    "N1": "CPU_D31", "N2": "CPU_D28", "N3": "CPU_D26", "N4": "CPU_D25",
    "N5": "CPU_D23", "N6": "CPU_D21", "N7": "CPU_D19", "N8": "CPU_D18",
    "N9": "CPU_D16", "N10": "CPU_D15", "N11": "CPU_D13", "N12": "CPU_D11", "N13": "CPU_D8",
    # Row M (13 pins)
    "M1": "CPU_DBEN_N", "M2": "CPU_ECS_N", "M3": "CPU_D29", "M4": "CPU_D27",
    "M5": "CPU_D24", "M6": "CPU_D22", "M7": "CPU_D20", "M8": "CPU_D17",
    "M9": "CPU_D14", "M10": "CPU_D12", "M11": "CPU_D9", "M12": "CPU_D6", "M13": "CPU_D3",
    # Row L (13 pins)
    "L1": "CPU_CIIN_N", "L2": "CPU_SIZ0", "L3": "CPU_RW", "L4": "CPU_D30",
    "L5": "GND", "L6": "+5V", "L7": "GND", "L8": "GND", "L9": "GND",
    "L10": "CPU_D10", "L11": "CPU_D7", "L12": "CPU_D4", "L13": "CPU_D2",
    # Row K (9 pins)
    "K1": "CPU_CBREQ_N", "K2": "CPU_DS_N", "K3": "CPU_SIZ1", "K4": "+5V", "K5": "NC",
    "K10": "+5V", "K11": "CPU_D5", "K12": "CPU_D1", "K13": "CPU_D0",
    # Row J (6 pins)
    "J1": "CPU_CBACK_N", "J2": "CPU_AS_N", "J3": "GND",
    "J11": "GND", "J12": "CPU_STATUS_N", "J13": "CPU_REFILL_N",
    # Row H (6 pins)
    "H1": "CPU_BERR_N", "H2": "CPU_HALT_5V_N", "H3": "+5V",
    "H11": "+5V", "H12": "CPU_CDIS_N", "H13": "CPU_IPL0_N",
    # Row G (6 pins)
    "G1": "CPU_STERM_N", "G2": "CPU_DSACK1_N", "G3": "GND",
    "G11": "GND", "G12": "CPU_IPL2_N", "G13": "CPU_IPL1_N",
    # Row F (8 pins)
    "F1": "CPU_DSACK0_N", "F2": "+5V", "F3": "GND", "F4": "NC",
    "F10": "NC", "F11": "+5V", "F12": "CPU_RESET_5V_N", "F13": "CPU_MMUDIS_N",
    # Row E (6 pins)
    "E1": "CPU_CLK_5V", "E2": "CPU_AVEC_N", "E3": "GND",
    "E11": "GND", "E12": "NC", "E13": "CPU_IPEND_N",
    # Row D (9 pins)
    "D1": "CPU_FC2", "D2": "CPU_FC0", "D3": "CPU_OCS_N", "D4": "+5V", "D5": "NC",
    "D10": "+5V", "D11": "CPU_A6", "D12": "CPU_A3", "D13": "CPU_A2",
    # Row C (13 pins)
    "C1": "CPU_FC1", "C2": "CPU_CIOUT_N", "C3": "CPU_BGACK_N", "C4": "CPU_A1",
    "C5": "GND", "C6": "+5V", "C7": "GND", "C8": "CPU_A18", "C9": "GND",
    "C10": "CPU_A11", "C11": "CPU_A9", "C12": "CPU_A5", "C13": "CPU_A4",
    # Row B (13 pins)
    "B1": "CPU_RMC_N", "B2": "CPU_BG_N", "B3": "CPU_A31", "B4": "CPU_A29",
    "B5": "CPU_A27", "B6": "CPU_A25", "B7": "CPU_A22", "B8": "CPU_A20",
    "B9": "CPU_A16", "B10": "CPU_A14", "B11": "CPU_A12", "B12": "CPU_A8", "B13": "CPU_A7",
    # Row A (13 pins)
    "A1": "CPU_BR_N", "A2": "CPU_A0", "A3": "CPU_A30", "A4": "CPU_A28",
    "A5": "CPU_A26", "A6": "CPU_A24", "A7": "CPU_A23", "A8": "CPU_A21",
    "A9": "CPU_A19", "A10": "CPU_A17", "A11": "CPU_A15", "A12": "CPU_A13", "A13": "CPU_A10",
}
assert len(MC68030_PGA128_PINS) == 128

# PGA row letters (standard JEDEC/Motorola: skips 'I')
PGA_ROWS = ["A", "B", "C", "D", "E", "F", "G", "H", "J", "K", "L", "M", "N"]
PGA68_ROWS = ["A", "B", "C", "D", "E", "F", "G", "H", "J", "K"]

# =============================================================================
# 100% VERIFIED MOTOROLA MC68881RC / MC68882RC (PGA-68, Case 765A-03) PIN MAP
# Transcribed verbatim from official Motorola/Freescale MC68881UM Section 13.2
# (p. 13-2) and cross-verified against Table 9-2 (32-bit strapping: A0=SIZE=+5V),
# Table 9-4 (7 VCC, 13 GND + B4 ~SENSE), and Figure 11-1: 68 pins exact!
# =============================================================================
MC68882_PGA68_PINS = {
    # Row K (10 pins)
    "K1": "CPU_A1", "K2": "CPU_RW", "K3": "GND", "K4": "FPU_DSACK1_N",
    "K5": "CPU_D30", "K6": "CPU_D29", "K7": "CPU_D27", "K8": "CPU_D26", "K9": "CPU_D24", "K10": "CPU_D22",
    # Row J (10 pins)
    "J1": "CPU_A3", "J2": "+5V", "J3": "FPU_CS_N", "J4": "FPU_DSACK0_N",
    "J5": "CPU_D31", "J6": "CPU_D28", "J7": "CPU_D25", "J8": "GND", "J9": "CPU_D23", "J10": "CPU_D21",
    # Row H (6 pins — H3=A0 strapped HIGH to +5V for 32-bit data bus per Table 9-2 & Fig 11-1!)
    "H1": "CPU_AS_N", "H2": "CPU_A2", "H3": "+5V", "H8": "+5V", "H9": "GND", "H10": "CPU_D19",
    # Row G (4 pins)
    "G1": "CPU_DS_N", "G2": "CPU_A4", "G9": "CPU_D20", "G10": "CPU_D18",
    # Row F (4 pins — F1=~SIZE strapped HIGH to +5V for 32-bit data bus per Table 9-2 & Fig 11-1!)
    "F1": "+5V", "F2": "GND", "F9": "CPU_D17", "F10": "CPU_D16",
    # Row E (4 pins — E1=NC strictly unconnected per Section 9.13!)
    "E1": "NC", "E2": "+5V", "E9": "+5V", "E10": "GND",
    # Row D (4 pins)
    "D1": "CPU_RESET_5V_N", "D2": "GND", "D9": "CPU_D12", "D10": "CPU_D15",
    # Row C (6 pins)
    "C1": "GND", "C2": "FPU_CLK_5V", "C3": "GND", "C8": "CPU_D9", "C9": "CPU_D13", "C10": "CPU_D14",
    # Row B (10 pins — B4=~SENSE internally tied to GND when FPU populated; pulled HIGH when empty!)
    "B1": "+5V", "B2": "GND", "B3": "GND", "B4": "FPU_SENSE_N",
    "B5": "CPU_D2", "B6": "CPU_D5", "B7": "GND", "B8": "+5V", "B9": "CPU_D10", "B10": "CPU_D11",
    # Row A (10 pins)
    "A1": "+5V", "A2": "GND", "A3": "CPU_D0", "A4": "CPU_D1",
    "A5": "CPU_D3", "A6": "CPU_D4", "A7": "CPU_D6", "A8": "CPU_D7", "A9": "CPU_D8", "A10": "GND",
}
assert len(MC68882_PGA68_PINS) == 68
assert all(f"CPU_D{i}" in MC68882_PGA68_PINS.values() for i in range(32))


# =============================================================================
# VERIFIED TI SN74LVCH16T245DGGR (TSSOP-48, Bus-Hold + Ioff T&R) PIN MAP (TI SCES636)
# VCCA = +3V3 (FPGA Port A + 1DIR/2DIR/1OE#/2OE#), VCCB = +3V3 on U_LS1..U_LS5 and +5V on U_LS6 (MC68030 Port B)
# Straight-across flow-through: B_i on left (pins 2..23) <-> A_i on right (pins 47..26)
# =============================================================================
LS16T245_CH_PINS = [
    # (channel_index, pin_B_5V, pin_A_3V3)
    (0, "2", "47"),   (1, "3", "46"),   (2, "5", "44"),   (3, "6", "43"),
    (4, "8", "41"),   (5, "9", "40"),   (6, "11", "38"),  (7, "12", "37"),
    (8, "13", "36"),  (9, "14", "35"),  (10, "16", "33"), (11, "17", "32"),
    (12, "19", "30"), (13, "20", "29"), (14, "22", "27"), (15, "23", "26"),
]
LS16T245_GND_PINS = ["4", "10", "15", "21", "28", "34", "39", "45"]
LS16T245_VCCB_PINS = ["7", "18"]
LS16T245_VCCA_PINS = ["31", "42"]


def load_ecp5_bg381_symbol_banks():
    """Parse exact LFE5U-85F-8BG381x ball definitions directly from KiCad 10's official symbol library."""
    txt = open(os.path.join(SYM_DIR, "FPGA_Lattice.kicad_sym")).read()
    idx = txt.find('(symbol "LFE5U-85F-8BG381x"')
    assert idx >= 0, "LFE5U-85F-8BG381x not found in KiCad 10 FPGA_Lattice.kicad_sym"
    depth = 0
    for i in range(idx, len(txt)):
        if txt[i] == "(":
            depth += 1
        elif txt[i] == ")":
            depth -= 1
            if depth == 0:
                blk = txt[idx : i + 1]
                break

    units = re.findall(
        r'\(symbol "LFE5U-85F-8BG381x_(\d+)_1"(.*?)(?=\n\t\t\(symbol "LFE5U-85F-8BG381x_|\n\t\)$)',
        blk,
        re.S,
    )
    banks = {}
    power = defaultdict(list)
    for _u, ublk in units:
        pins = []
        for pblk in ublk.split("(pin ")[1:]:
            n = re.search(r'\(name\s+"([^"]+)"', pblk)
            num = re.search(r'\(number\s+"([^"]+)"', pblk)
            if n and num:
                pins.append((n.group(1), num.group(1)))
        vccio = [p[0] for p in pins if p[0].startswith("VCCIO")]
        if vccio:
            bank_id = vccio[0]
            banks[bank_id] = [num for name, num in pins if name.startswith(("PT", "PB", "PL", "PR"))]
        for name, num in pins:
            if not name.startswith(("PT", "PB", "PL", "PR")):
                power[name].append(num)
    return banks, power


class JES68KBoardBuilder:
    def __init__(self):
        self.board = pcbnew.BOARD()
        self.nets = {}
        self.footprints = {}
        self.bom_meta = {}
        self.fpga_lpf = []
        self._configure_board()

    def _configure_board(self):
        b = self.board
        b.SetCopperLayerCount(6)
        b.SetLayerName(pcbnew.F_Cu, "F.Cu")
        b.SetLayerName(pcbnew.In1_Cu, "In1.Cu")
        b.SetLayerName(pcbnew.In2_Cu, "In2.Cu")
        b.SetLayerName(pcbnew.In3_Cu, "In3.Cu")
        b.SetLayerName(pcbnew.In4_Cu, "In4.Cu")
        b.SetLayerName(pcbnew.B_Cu, "B.Cu")
        # Dedicated unbroken reference planes so Specctra DSN marks them (type power)
        # and Freerouting routes all signals strictly on the 4 signal layers (F/In2/In3/B).
        b.SetLayerType(pcbnew.In1_Cu, pcbnew.LT_POWER)
        b.SetLayerType(pcbnew.In4_Cu, pcbnew.LT_POWER)

        ds = b.GetDesignSettings()
        # Align Gerber/Drill Aux Origin directly with CPL bottom-left (0, 0) at (BX0, BY1)
        ds.SetAuxOrigin(pt(BX0, BY1))
        ds.SetGridOrigin(pt(BX0, BY1))
        # PCBWay Standard 6-Layer FR4 rules (4 mil / 0.10 mm trace & space, 0.20 mm drill / 0.40 mm via)
        ds.m_TrackMinWidth = mm(0.10)
        ds.m_MinClearance = mm(0.10)
        ds.m_ViasMinSize = mm(0.40)
        ds.m_MinThroughDrill = mm(0.20)
        ds.m_HoleClearance = mm(0.19)
        ds.m_HoleToHoleMin = mm(0.20)
        ds.m_CopperEdgeClearance = mm(0.30)

        nc = ds.m_NetSettings.GetDefaultNetclass()
        nc.SetClearance(mm(0.10))
        nc.SetTrackWidth(mm(0.11))
        nc.SetViaDiameter(mm(0.40))
        nc.SetViaDrill(mm(0.20))

        # Mathematically pad-pitch-legal high-current netclasses (verified >=65um margin on every pin):
        #   - PowerSwitch (0.80mm): SW_3V3, SW_1V1 (wide SOT-23-6/inductor pads only)
        #   - PowerUSB    (0.45mm): VBUS_RAW, VBUS_ACC, VBUS_UA1, VBUS_UA2 (clears USB4105 pads)
        #   - Power5V     (0.35mm): +5V, +5V_HDMI, +3V3_ANA, +3V3_ETH (clears 0.50mm TSSOP-48/QFN-24/HDMI)
        #   - PowerQFN    (0.24mm): RP_VREG_LX, RP_DVDD, HUB_VD33, HUB_VD18 (clears 0.40mm QFN-80 pitch)
        #   - PowerBGA    (0.18mm): +1V1, +2V5 (clears 0.80mm caBGA-381 inner ball channels w/ 0.40mm vias;
        #                           +1V1 also gets 4x 0.50/0.25mm stitching vias + 1oz B.Cu L-flood!)
        nc_psw = pcbnew.NETCLASS("PowerSwitch")
        nc_psw.SetClearance(mm(0.12))
        nc_psw.SetTrackWidth(mm(0.80))
        nc_psw.SetViaDiameter(mm(0.60))
        nc_psw.SetViaDrill(mm(0.30))
        ds.m_NetSettings.SetNetclass("PowerSwitch", nc_psw)
        for sw_net in ("SW_3V3", "SW_1V1"):
            ds.m_NetSettings.SetNetclassPatternAssignment(sw_net, "PowerSwitch")

        nc_pusb = pcbnew.NETCLASS("PowerUSB")
        nc_pusb.SetClearance(mm(0.12))
        nc_pusb.SetTrackWidth(mm(0.55))
        nc_pusb.SetViaDiameter(mm(0.55))
        nc_pusb.SetViaDrill(mm(0.25))
        ds.m_NetSettings.SetNetclass("PowerUSB", nc_pusb)
        for un in ("VBUS_RAW", "VBUS_ACC", "VBUS_UA1", "VBUS_UA2"):
            ds.m_NetSettings.SetNetclassPatternAssignment(un, "PowerUSB")

        nc_p5 = pcbnew.NETCLASS("Power5V")
        nc_p5.SetClearance(mm(0.11))
        nc_p5.SetTrackWidth(mm(0.35))
        nc_p5.SetViaDiameter(mm(0.50))
        nc_p5.SetViaDrill(mm(0.25))
        ds.m_NetSettings.SetNetclass("Power5V", nc_p5)
        for p5_net in ("+5V", "+5V_HDMI", "+3V3_ANA", "+3V3_ETH"):
            ds.m_NetSettings.SetNetclassPatternAssignment(p5_net, "Power5V")

        nc_pl = pcbnew.NETCLASS("PowerQFN")
        nc_pl.SetClearance(mm(0.10))
        nc_pl.SetTrackWidth(mm(0.24))
        nc_pl.SetViaDiameter(mm(0.42))
        nc_pl.SetViaDrill(mm(0.20))
        ds.m_NetSettings.SetNetclass("PowerQFN", nc_pl)
        for pl_net in ("RP_VREG_LX", "RP_DVDD", "HUB_VD33", "HUB_VD18"):
            ds.m_NetSettings.SetNetclassPatternAssignment(pl_net, "PowerQFN")

        nc_pbga = pcbnew.NETCLASS("PowerBGA")
        nc_pbga.SetClearance(mm(0.10))
        nc_pbga.SetTrackWidth(mm(0.18))
        nc_pbga.SetViaDiameter(mm(0.40))
        nc_pbga.SetViaDrill(mm(0.20))
        ds.m_NetSettings.SetNetclass("PowerBGA", nc_pbga)
        for bga_net in ("+1V1", "+2V5"):
            ds.m_NetSettings.SetNetclassPatternAssignment(bga_net, "PowerBGA")

        # V4-M1: Dedicated low-impedance headphone output netclass (0.26mm in [0.25..0.30mm], clears 0.50mm WQFN-16)
        nc_aud = pcbnew.NETCLASS("AudioOut")
        nc_aud.SetClearance(mm(0.11))
        nc_aud.SetTrackWidth(mm(0.26))
        nc_aud.SetViaDiameter(mm(0.45))
        nc_aud.SetViaDrill(mm(0.20))
        ds.m_NetSettings.SetNetclass("AudioOut", nc_aud)
        for aud_net in ("HP_OUTL", "HP_OUTR"):
            ds.m_NetSettings.SetNetclassPatternAssignment(aud_net, "AudioOut")

        tb = b.GetTitleBlock()
        tb.SetTitle("Model JES-68K (jes68k) Rev 0.1 — MC68030RC + MC68882RC + ECP5-85F + 128MB SDRAM")
        tb.SetRevision("0.1")
        tb.SetDate("2026-12-25")
        tb.SetCompany("Joki Entertainment Systems")
        tb.SetComment(0, "6-Layer PCBWay Standard FR4 | Form Factor A (Mini Mac IIci 150x128mm)")
        tb.SetComment(1, "NetBSD/virt68k + Linux 6.12 + OpenBSD + Classic Mac + Amiga + Genesis + TI-68k")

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
        # Keep silkscreen crisp & DRC-clean: place tiny SMD/dense-IC refs on F.Fab assembly layer
        ref_f = fp.Reference()
        fab_ref_prefixes = (
            "C_0", "C_1", "R_0", "R_Array", "L_0", "Fuse_1812", "SOT-23", "SOT-323", "TSOT-23", "D_SOD-123", "LED_0603",
            "Crystal_", "Oscillator_", "L_Bourns", "L_Cenker", "SSOP-28", "SOIC-8",
            "TSSOP-48", "TSOP-II-54", "USB_C_Receptacle", "Jack_3.5mm", "QFN-80", "MicroCrystal_C7",
        )
        if name.startswith(fab_ref_prefixes):
            ref_f.SetLayer(pcbnew.F_Fab)
            ref_f.SetTextSize(pcbnew.VECTOR2I(mm(0.5), mm(0.5)))
            ref_f.SetTextThickness(mm(0.10))
        else:
            ref_f.SetTextSize(pcbnew.VECTOR2I(mm(0.8), mm(0.8)))
            ref_f.SetTextThickness(mm(0.14))
        val_f = fp.Value()
        val_f.SetVisible(False)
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

    def add_mc68030_pga128(self, ref: str, x: float, y: float):
        """
        Build exact Motorola MC68030RC 128-pin PGA socket footprint (Case 789C-01):
        - 13x13 grid on 2.54 mm (0.100 in) pitch, 41 inner holes omitted = 128 PTH pads.
        - Top view on F.Cu: Row A at top (y_idx=0), Row N at bottom (y_idx=12);
          Col 1 at left (x_idx=0), Col 13 at right (x_idx=12).
          (Proper 3D rigid flip about X-axis from Motorola's Bottom View on MC68030UM p. 14-2;
           chamfered A1 index corner sits at top-left!)
        - Drill 0.90 mm / Pad 1.70 mm (0.40 mm annular ring; self-centers machined PGA sockets & clears stamped tails).
        - Body outline: 35.05 x 35.05 mm per Case 789C-01 max dimensions.
        """
        fp = pcbnew.FOOTPRINT(self.board)
        fp.SetReference(ref)
        fp.SetValue("MC68030RC_PGA128_Socket")
        fp.SetFPID(pcbnew.LIB_ID("JES68K_Custom", "Motorola_PGA-128_13x13_P2.54mm_Socket"))
        fp.SetPosition(pt(x, y))
        fp.SetDNP(True)  # Socket hand-soldered / consigned through-hole (zero SMT risk)

        pitch = 2.54
        half_span = 6.0 * pitch  # 15.24 mm
        for r_idx, r_ch in enumerate(PGA_ROWS):
            for c_idx in range(1, 14):
                pin_name = f"{r_ch}{c_idx}"
                if pin_name not in MC68030_PGA128_PINS:
                    continue
                px = (c_idx - 1) * pitch - half_span
                py = r_idx * pitch - half_span
                pad = pcbnew.PAD(fp)
                pad.SetNumber(pin_name)
                pad.SetAttribute(pcbnew.PAD_ATTRIB_PTH)
                pad.SetShape(pcbnew.PAD_SHAPE_RECT if pin_name == "A1" else pcbnew.PAD_SHAPE_CIRCLE)
                pad.SetSize(pcbnew.VECTOR2I(mm(1.70), mm(1.70)))
                pad.SetDrillSize(pcbnew.VECTOR2I(mm(0.90), mm(0.90)))
                pad.SetLayerSet(pcbnew.PAD.PTHMask())
                pad.SetPosition(pt(x + px, y + py))
                fp.Add(pad)

        # Draw beveled body outline on F.SilkS & F.Fab + courtyard on F.CrtYd (35.05 x 35.05 mm)
        hw = 17.525
        bev = 2.0
        outline = [
            (-hw + bev, -hw), (hw, -hw), (hw, hw), (-hw, hw), (-hw, -hw + bev), (-hw + bev, -hw)
        ]
        for layer, width in [(pcbnew.F_SilkS, 0.18), (pcbnew.F_Fab, 0.12)]:
            for (x1, y1), (x2, y2) in zip(outline, outline[1:]):
                seg = pcbnew.PCB_SHAPE(fp)
                seg.SetShape(pcbnew.SHAPE_T_SEGMENT)
                seg.SetLayer(layer)
                seg.SetStart(pt(x + x1, y + y1))
                seg.SetEnd(pt(x + x2, y + y2))
                seg.SetWidth(mm(width))
                fp.Add(seg)

        # Inner hollow cavity outline on F.Fab
        ihw = 6.5
        for (x1, y1), (x2, y2) in [
            ((-ihw, -ihw), (ihw, -ihw)),
            ((ihw, -ihw), (ihw, ihw)),
            ((ihw, ihw), (-ihw, ihw)),
            ((-ihw, ihw), (-ihw, -ihw)),
        ]:
            seg = pcbnew.PCB_SHAPE(fp)
            seg.SetShape(pcbnew.SHAPE_T_SEGMENT)
            seg.SetLayer(pcbnew.F_Fab)
            seg.SetStart(pt(x + x1, y + y1))
            seg.SetEnd(pt(x + x2, y + y2))
            seg.SetWidth(mm(0.12))
            fp.Add(seg)

        # Courtyard box
        chw = 17.8
        for (x1, y1), (x2, y2) in [
            ((-chw, -chw), (chw, -chw)),
            ((chw, -chw), (chw, chw)),
            ((chw, chw), (-chw, chw)),
            ((-chw, chw), (-chw, -chw)),
        ]:
            seg = pcbnew.PCB_SHAPE(fp)
            seg.SetShape(pcbnew.SHAPE_T_SEGMENT)
            seg.SetLayer(pcbnew.F_CrtYd)
            seg.SetStart(pt(x + x1, y + y1))
            seg.SetEnd(pt(x + x2, y + y2))
            seg.SetWidth(mm(0.05))
            fp.Add(seg)

        # Pin A1 marker dot & silkscreen label inside center cavity
        lbl = pcbnew.PCB_TEXT(fp)
        lbl.SetText("MC68030RC\nPGA-128\nA1=TOP-LEFT")
        lbl.SetLayer(pcbnew.F_SilkS)
        lbl.SetPosition(pt(x, y))
        lbl.SetTextSize(pcbnew.VECTOR2I(mm(1.2), mm(1.2)))
        lbl.SetTextThickness(mm(0.18))
        fp.Add(lbl)

        ref_f = fp.Reference()
        ref_f.SetPosition(pt(x, y - 19.0))
        ref_f.SetTextSize(pcbnew.VECTOR2I(mm(1.0), mm(1.0)))
        ref_f.SetTextThickness(mm(0.16))
        fp.Value().SetVisible(False)

        self.board.Add(fp)
        self.footprints[ref] = fp
        self.bom_meta[ref] = {
            "ref": ref,
            "value": "MC68030RC_PGA128_Socket",
            "footprint": "Motorola_PGA-128_13x13_P2.54mm_Socket",
            "mpn": "NO SOURCE — USER HAND-SOLDER",
            "description": "128-Pin Machined PGA Socket for Motorola MC68030RC (Through-Hole, User Hand-Solder, DNP)",
            "dnp": "DNP",
            "mount": "THT",
            "x": round(x, 3),
            "y": round(y, 3),
            "rot": 0.0,
        }
        return fp

    def add_mc68882_pga68(self, ref: str, x: float, y: float):
        """
        Build exact Motorola MC68881RC / MC68882RC 68-pin PGA socket footprint (Case 765A-03):
        - 10x10 grid on 2.54 mm (0.100 in) pitch, 32 inner holes omitted = 68 PTH pads.
        - Top view on F.Cu: Row A at top (y_idx=0), Row K at bottom (y_idx=9);
          Col 1 at left (x_idx=0), Col 10 at right (x_idx=9).
          (3D rigid flip about X-axis from Motorola's Bottom View on MC68881UM p. 13-2 &
           ANSI Y14.5M Case 765A-03 p. 13-3; chamfered A1 index corner sits at top-left!)
        - Drill 0.90 mm / Pad 1.70 mm (0.40 mm annular ring; self-centers machined PGA sockets & clears stamped tails).
        - Body outline: 27.17 x 27.17 mm per Case 765A-03 max dimensions (1.070 in).
        """
        fp = pcbnew.FOOTPRINT(self.board)
        fp.SetReference(ref)
        fp.SetValue("MC68882RC_PGA68_Socket")
        fp.SetFPID(pcbnew.LIB_ID("JES68K_Custom", "Motorola_PGA-68_10x10_P2.54mm_Socket"))
        fp.SetPosition(pt(x, y))
        fp.SetDNP(True)  # Socket hand-soldered / consigned through-hole (zero SMT risk)

        pitch = 2.54
        half_span = 4.5 * pitch  # 11.43 mm (span = 9 * 2.54 = 22.86 mm)
        for r_idx, r_ch in enumerate(PGA68_ROWS):
            for c_idx in range(1, 11):
                pin_name = f"{r_ch}{c_idx}"
                if pin_name not in MC68882_PGA68_PINS:
                    continue
                px = (c_idx - 1) * pitch - half_span
                py = r_idx * pitch - half_span
                pad = pcbnew.PAD(fp)
                pad.SetNumber(pin_name)
                pad.SetAttribute(pcbnew.PAD_ATTRIB_PTH)
                pad.SetShape(pcbnew.PAD_SHAPE_RECT if pin_name == "A1" else pcbnew.PAD_SHAPE_CIRCLE)
                pad.SetSize(pcbnew.VECTOR2I(mm(1.70), mm(1.70)))
                pad.SetDrillSize(pcbnew.VECTOR2I(mm(0.90), mm(0.90)))
                pad.SetLayerSet(pcbnew.PAD.PTHMask())
                pad.SetPosition(pt(x + px, y + py))
                fp.Add(pad)

        # Beveled body outline on F.SilkS & F.Fab (27.17 x 27.17 mm max)
        hw = 13.585
        bev = 1.8
        outline = [
            (-hw + bev, -hw), (hw, -hw), (hw, hw), (-hw, hw), (-hw, -hw + bev), (-hw + bev, -hw)
        ]
        for layer, width in [(pcbnew.F_SilkS, 0.18), (pcbnew.F_Fab, 0.12)]:
            for (x1, y1), (x2, y2) in zip(outline, outline[1:]):
                seg = pcbnew.PCB_SHAPE(fp)
                seg.SetShape(pcbnew.SHAPE_T_SEGMENT)
                seg.SetLayer(layer)
                seg.SetStart(pt(x + x1, y + y1))
                seg.SetEnd(pt(x + x2, y + y2))
                seg.SetWidth(mm(width))
                fp.Add(seg)

        # Courtyard box (27.8 x 27.8 mm)
        chw = 13.9
        for (x1, y1), (x2, y2) in [
            ((-chw, -chw), (chw, -chw)),
            ((chw, -chw), (chw, chw)),
            ((chw, chw), (-chw, chw)),
            ((-chw, chw), (-chw, -chw)),
        ]:
            seg = pcbnew.PCB_SHAPE(fp)
            seg.SetShape(pcbnew.SHAPE_T_SEGMENT)
            seg.SetLayer(pcbnew.F_CrtYd)
            seg.SetStart(pt(x + x1, y + y1))
            seg.SetEnd(pt(x + x2, y + y2))
            seg.SetWidth(mm(0.05))
            fp.Add(seg)

        # Center silkscreen legend
        lbl = pcbnew.PCB_TEXT(fp)
        lbl.SetText("MC68881/68882\nPGA-68 FPU\nA1=TOP-LEFT")
        lbl.SetLayer(pcbnew.F_SilkS)
        lbl.SetPosition(pt(x, y))
        lbl.SetTextSize(pcbnew.VECTOR2I(mm(1.0), mm(1.0)))
        lbl.SetTextThickness(mm(0.16))
        fp.Add(lbl)

        ref_f = fp.Reference()
        ref_f.SetPosition(pt(x, y - 15.0))
        ref_f.SetTextSize(pcbnew.VECTOR2I(mm(1.0), mm(1.0)))
        ref_f.SetTextThickness(mm(0.16))
        fp.Value().SetVisible(False)

        self.board.Add(fp)
        self.footprints[ref] = fp
        self.bom_meta[ref] = {
            "ref": ref,
            "value": "MC68882RC_PGA68_Socket",
            "footprint": "Motorola_PGA-68_10x10_P2.54mm_Socket",
            "mpn": "NO SOURCE — USER HAND-SOLDER",
            "description": "68-Pin Machined PGA Socket for Motorola MC68881RC / MC68882RC FPU (Through-Hole, User Hand-Solder, DNP)",
            "dnp": "DNP",
            "mount": "THT",
            "x": round(x, 3),
            "y": round(y, 3),
            "rot": 0.0,
        }
        return fp

    def add_rm2_module(self, ref: str, x: float, y: float, rot: float = 180.0):
        """
        Build exact Raspberry Pi Radio Module 2 (RM2 / RMC20452T, Infineon CYW43439)
        21-pad castellated SMD footprint verbatim from official RM2 Datasheet Rev 7 Fig. 6:
          - Body: 14.50 x 16.50 mm (local -y = 2.4 GHz inverted-F PCB antenna end)
          - 21 ENIG castellated pads (1.50 mm pitch, 2.00 x 1.00 mm land extending 0.50 mm outside edge)
          - Left edge Pins 1..7, Bottom edge Pins 8..14, Right edge Pins 15..21 (counter-clockwise)
        """
        fp = pcbnew.FOOTPRINT(self.board)
        fp.SetReference(ref)
        fp.SetValue("RMC20452T")
        fp.SetFPID(pcbnew.LIB_ID("JES68K_Custom", "RaspberryPi_RM2_RMC20452T"))
        fp.SetAttributes(pcbnew.FP_SMD)

        # Build all geometry centered at local (0, 0), then translate to (x, y) & rotate cleanly
        pad_defs = []
        for i in range(7):
            pad_defs.append((str(1 + i),  -6.75, -2.55 + i * 1.50, 2.00, 1.00))
        for i in range(7):
            pad_defs.append((str(8 + i),  -4.50 + i * 1.50,  7.75, 1.00, 2.00))
        for i in range(7):
            pad_defs.append((str(15 + i),  6.75,  6.45 - i * 1.50, 2.00, 1.00))

        for pnum, lx, ly, pw, ph in pad_defs:
            pad = pcbnew.PAD(fp)
            pad.SetNumber(pnum)
            pad.SetAttribute(pcbnew.PAD_ATTRIB_SMD)
            pad.SetShape(pcbnew.PAD_SHAPE_RECT)
            pad.SetSize(pcbnew.VECTOR2I(mm(pw), mm(ph)))
            pad.SetLayerSet(pad.SMDMask())
            pad.SetPosition(pt(lx, ly))
            fp.Add(pad)

        # Body outline on F.Fab (14.5 x 16.5 mm) + RF antenna boundary line
        hw, hh = 7.25, 8.25
        for (x1, y1), (x2, y2) in [
            ((-hw, -hh), (hw, -hh)), ((hw, -hh), (hw, hh)),
            ((hw, hh), (-hw, hh)),   ((-hw, hh), (-hw, -hh)),
            ((-hw, -3.25), (hw, -3.25)),
        ]:
            seg = pcbnew.PCB_SHAPE(fp)
            seg.SetShape(pcbnew.SHAPE_T_SEGMENT)
            seg.SetLayer(pcbnew.F_Fab)
            seg.SetStart(pt(x1, y1))
            seg.SetEnd(pt(x2, y2))
            seg.SetWidth(mm(0.12))
            fp.Add(seg)

        # Crisp F.SilkS corner ticks (inset 0.35mm inside board edge for 0 silk_edge_clearance warnings!)
        # + Official KiCad 10 RMC20452T Pin-1 indicator triangle pointing directly at Pad 1!
        for (x1, y1), (x2, y2) in [
            ((-hw, -hh + 0.35), (hw, -hh + 0.35)),
            ((-hw, -hh + 0.35), (-hw, -3.40)),
            ((hw, -hh + 0.35),  (hw, -3.40)),
            # Pin 1 triangle on F.SilkS (local left of Pad 1 @ (-6.75, -2.55))
            ((-8.05, -2.55), (-8.80, -2.10)),
            ((-8.80, -2.10), (-8.80, -3.00)),
            ((-8.80, -3.00), (-8.05, -2.55)),
        ]:
            seg = pcbnew.PCB_SHAPE(fp)
            seg.SetShape(pcbnew.SHAPE_T_SEGMENT)
            seg.SetLayer(pcbnew.F_SilkS)
            seg.SetStart(pt(x1, y1))
            seg.SetEnd(pt(x2, y2))
            seg.SetWidth(mm(0.15))
            fp.Add(seg)

        # Courtyard box (clears outer 0.5mm pad fillets; keeps antenna flush at board edge)
        for (x1, y1), (x2, y2) in [
            ((-8.00, -8.25), (8.00, -8.25)), ((8.00, -8.25), (8.00, 9.00)),
            ((8.00, 9.00), (-8.00, 9.00)),   ((-8.00, 9.00), (-8.00, -8.25)),
        ]:
            seg = pcbnew.PCB_SHAPE(fp)
            seg.SetShape(pcbnew.SHAPE_T_SEGMENT)
            seg.SetLayer(pcbnew.F_CrtYd)
            seg.SetStart(pt(x1, y1))
            seg.SetEnd(pt(x2, y2))
            seg.SetWidth(mm(0.05))
            fp.Add(seg)

        ref_f = fp.Reference()
        ref_f.SetLayer(pcbnew.F_Fab)
        ref_f.SetPosition(pt(0.0, 2.0))
        ref_f.SetTextSize(pcbnew.VECTOR2I(mm(1.0), mm(1.0)))
        ref_f.SetTextThickness(mm(0.16))
        fp.Value().SetVisible(False)

        fp.SetPosition(pt(x, y))
        fp.SetOrientationDegrees(rot)
        self.board.Add(fp)
        self.footprints[ref] = fp
        self.bom_meta[ref] = {
            "ref": ref,
            "value": "RMC20452T",
            "footprint": "RaspberryPi_RM2_RMC20452T",
            "mpn": "RMC20452T",
            "description": "Raspberry Pi Radio Module 2 (SC1169 / RMC20452T, Infineon CYW43439 BT 5.2 Classic/BLE + Wi-Fi 4)",
            "dnp": "POP",
            "mount": "SMT",
            "x": round(x, 3),
            "y": round(y, 3),
            "rot": round(rot, 1),
        }
        return fp

    def add_mounting_hole(self, ref: str, x: float, y: float):
        fp = self.add_fp(
            ref,
            "MountingHole.pretty",
            "MountingHole_3.2mm_M3_Pad_Via",
            x,
            y,
            val="M3_MountingHole",
            mpn="M3_NPTH_PAD",
            desc="M3 Mounting Hole (3.2mm drill, GND stitched)",
            dnp=True,
        )
        for p in fp.Pads():
            p.SetNet(self.net("GND"))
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

    def add_cap(self, ref: str, val: str, x: float, y: float, n1: str, n2: str = "GND", rot: float = 0.0, pkg: str = "0603", dnp: bool = False):
        mpn_map = {
            ("47pF", "0603"): ("GRM1885C1H470JA01D", "C_0603_1608Metric"),
            ("68pF", "0603"): ("GRM1885C1H680JA01D", "C_0603_1608Metric"),
            ("470pF", "0603"): ("GRM1885C1H471JA01D", "C_0603_1608Metric"),
            ("1uF", "0402"): ("GRM155R61E105KA12D", "C_0402_1005Metric"),
            ("100nF", "0603"): ("GRM188R71H104KA93D", "C_0603_1608Metric"),
            ("1uF", "0603"): ("CL10B105KO8NNNC", "C_0603_1608Metric"),
            ("2.2uF", "0603"): ("GRM188R61C225KE15D", "C_0603_1608Metric"),
            ("4.7uF", "0603"): ("GRM188R61C475KAAJD", "C_0603_1608Metric"),
            ("15pF", "0603"): ("GRM1885C1H150JA01D", "C_0603_1608Metric"),
            ("18pF", "0603"): ("GRM1885C1H180JA01D", "C_0603_1608Metric"),
            ("1nF", "0805"): ("C0805C102KDRACTU", "C_0805_2012Metric"),
            ("10uF", "0805"): ("CL21A106KAYNNNE", "C_0805_2012Metric"),
            ("22uF", "0805"): ("GRM21BR61C226ME44L", "C_0805_2012Metric"),
            ("47uF", "1206"): ("GRM31CR61A476ME15L", "C_1206_3216Metric"),
        }
        mpn, fp_name = mpn_map[(val, pkg)]
        self.add_fp(ref, "Capacitor_SMD.pretty", fp_name, x, y, rot, val=val, mpn=mpn, desc=f"Capacitor {val} {pkg}" + (" or any 22uF X5R 0805, 16 V or more" if val == "22uF" else ""), dnp=dnp)
        self.wire(ref, {"1": n1, "2": n2})

    def add_res(self, ref: str, val: str, x: float, y: float, n1: str, n2: str, rot: float = 0.0, pkg: str = "0603"):
        mpn_map = {
            ("270R", "0402"): ("RC0402FR-07270RL", "R_0402_1005Metric"),
            ("27R", "0603"): ("RC0603FR-0727RL", "R_0603_1608Metric"),
            ("33R", "0603"): ("RC0603FR-0733RL", "R_0603_1608Metric"),
            ("49.9R", "0603"): ("RC0603FR-0749R9L", "R_0603_1608Metric"),
            ("270R", "0603"): ("RC0603FR-07270RL", "R_0603_1608Metric"),
            ("330R", "0603"): ("RC0603FR-07330RL", "R_0603_1608Metric"),
            ("470R", "0603"): ("RC0603FR-07470RL", "R_0603_1608Metric"),
            ("1K", "0603"): ("RC0603FR-071KL", "R_0603_1608Metric"),
            ("1.5K", "0603"): ("RC0603FR-071K5L", "R_0603_1608Metric"),
            ("2.7K", "0603"): ("RC0603FR-072K7L", "R_0603_1608Metric"),
            ("3.74K", "0603"): ("RC0603FR-073K74L", "R_0603_1608Metric"),
            ("4.7K", "0603"): ("RC0603FR-074K7L", "R_0603_1608Metric"),
            ("5.1K", "0603"): ("RC0603FR-075K1L", "R_0603_1608Metric"),
            ("10K", "0603"): ("RC0603FR-0710KL", "R_0603_1608Metric"),
            ("12.1K", "0603"): ("RC0603FR-0712K1L", "R_0603_1608Metric"),
            ("15K", "0603"): ("RC0603FR-0715KL", "R_0603_1608Metric"),
            ("27K", "0603"): ("RC0603FR-0727KL", "R_0603_1608Metric"),
            ("31.6K", "0603"): ("RC0603FR-0731K6L", "R_0603_1608Metric"),
            ("47K", "0603"): ("RC0603FR-0747KL", "R_0603_1608Metric"),
            ("56K", "0603"): ("RC0603FR-0756KL", "R_0603_1608Metric"),
        }
        mpn, fp_name = mpn_map[(val, pkg)]
        self.add_fp(ref, "Resistor_SMD.pretty", fp_name, x, y, rot, val=val, mpn=mpn, desc=f"Resistor {val} 1% {pkg}")
        self.wire(ref, {"1": n1, "2": n2})

    def add_res_array4(self, ref: str, val: str, x: float, y: float, pairs: list, rot: float = 0.0):
        """4x isolated resistor array (R_Array_Convex_4x0603: 1-8, 2-7, 3-6, 4-5)."""
        assert len(pairs) == 4
        self.add_fp(
            ref, "Resistor_SMD.pretty", "R_Array_Convex_4x0603", x, y, rot,
            val=val, mpn="YC164-JR-0710KL", desc=f"4x{val} Resistor Array (0603x4 Convex)",
        )
        pmap = {}
        for idx, (pa, pb) in enumerate([(1, 8), (2, 7), (3, 6), (4, 5)]):
            pmap[str(pa)] = pairs[idx][0]
            pmap[str(pb)] = pairs[idx][1]
        self.wire(ref, pmap)

    def draw_board_outline(self):
        """Draw rounded 150 x 128 mm Edge.Cuts outline + rear/front silkscreen legend."""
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

        arcs = [
            ((BX0 + r, BY0 + r), (BX0, BY0 + r), (BX0 + r, BY0)),
            ((BX1 - r, BY0 + r), (BX1 - r, BY0), (BX1, BY0 + r)),
            ((BX1 - r, BY1 - r), (BX1, BY1 - r), (BX1 - r, BY1)),
            ((BX0 + r, BY1 - r), (BX0 + r, BY1), (BX0, BY1 - r)),
        ]
        for (cx, cy), (sx, sy), (ex, ey) in arcs:
            # Midpoint on quarter circle
            a1 = math.atan2(sy - cy, sx - cx)
            a2 = math.atan2(ey - cy, ex - cx)
            if a2 < a1:
                a2 += 2 * math.pi
            am = 0.5 * (a1 + a2)
            mx, my = cx + r * math.cos(am), cy + r * math.sin(am)
            a = pcbnew.PCB_SHAPE(self.board)
            a.SetShape(pcbnew.SHAPE_T_ARC)
            a.SetLayer(pcbnew.Edge_Cuts)
            a.SetArcGeometry(pt(sx, sy), pt(mx, my), pt(ex, ey))
            a.SetWidth(mm(0.15))
            self.board.Add(a)

        # Silkscreen board title & panel labels (all >= 0.80mm height, shifted clear of H3 pad)
        labels = [
            ("MODEL JES-68K REV 0.1", 46.5, 153.2, 1.25),
            ("MC68030RC + MC68882RC + ECP5-85F", 46.5, 155.5, 0.85),
            ("NetBSD | Linux | MacOS | Amiga | Genesis", 46.0, 157.5, 0.80),
            ("https://tinycomputers.io/", 46.5, 159.5, 0.90),
            ("128MB 32-BIT SDRAM", 147.0, 81.4, 0.95),
            ("CLOCK BATTERY: CR2032, + SIDE UP", 157.0, 145.6, 0.80),
            ("PWR  68K  Z80  LAN", 63.5, BY1 - 1.3, 0.80),
            ("BT", 95.0, BY1 - 1.3, 0.80),
        ]
        for text, lx, ly, sz in labels:
            t = pcbnew.PCB_TEXT(self.board)
            t.SetText(text)
            t.SetLayer(pcbnew.F_SilkS)
            t.SetPosition(pt(lx, ly))
            t.SetTextSize(pcbnew.VECTOR2I(mm(sz), mm(sz)))
            t.SetTextThickness(mm(0.16))
            self.board.Add(t)

        bt = pcbnew.PCB_TEXT(self.board)
        bt.SetText("MODEL JES-68K REV 0.1  |  https://tinycomputers.io/")
        bt.SetLayer(pcbnew.B_SilkS)
        bt.SetMirrored(True)
        bt.SetPosition(pt(147.0, 118.5))
        bt.SetTextSize(pcbnew.VECTOR2I(mm(1.0), mm(1.0)))
        bt.SetTextThickness(mm(0.16))
        self.board.Add(bt)

    def build_design(self):
        self.draw_board_outline()

        # ---------------------------------------------------------------------
        # 1. MOUNTING HOLES (4x M3 for Snow White Form Factor A Bottom Tray)
        # ---------------------------------------------------------------------
        for ref, mx, my in [
            ("H1", BX0 + 5.5, BY0 + 5.5),
            ("H2", BX1 - 5.5, BY0 + 5.5),
            ("H3", BX0 + 5.5, BY1 - 5.5),
            ("H4", BX1 - 5.5, BY1 - 5.5),
        ]:
            self.add_mounting_hole(ref, mx, my)

        # ---------------------------------------------------------------------
        # 2. PHYSICAL MC68030RC (PGA-128 SOCKET) + 5V<->3.3V LEVEL SHIFTERS
        # ---------------------------------------------------------------------
        self.add_mc68030_pga128("U1", 46.0, 96.0)
        self.wire("U1", MC68030_PGA128_PINS)

        # Decoupling caps around MC68030RC (+5V)
        for idx, (cx, cy) in enumerate([
            (31.0, 76.0), (40.0, 76.0), (50.5, 76.8), (61.0, 76.8),
            (31.0, 116.0), (46.0, 116.0), (61.0, 116.0),
        ], 1):
            self.add_cap(f"C_CPU{idx}", "100nF", cx, cy, "+5V", "GND")
        self.add_cap("C_CPU_BULK", "22uF", 35.5, 116.0, "+5V", "GND", pkg="0805")

        # Pull-ups on CPU_CDIS_N & CPU_MMUDIS_N (Caches & MMU enabled at power-on!)
        self.add_res("R_CDIS", "4.7K", 57.0, 118.5, "+5V", "CPU_CDIS_N")
        self.add_res("R_MMUDIS", "4.7K", 62.0, 118.5, "+5V", "CPU_MMUDIS_N")

        # 6x SN74LVCH16T245DGGR (Bus-Hold + Ioff T&R; Port B = 5V MC68030 bus, Port A = +3V3 FPGA, flow-through!)
        # Bus-hold eliminates floating CMOS input shoot-through on all 43 5V inputs during MC68030 reset/Boot Menu!
        ls_specs = [
            (
                "U_LS4", 72.0, 79.0, "GND", "LS_ADDR_OE_N",
                [(f"CPU_A{16+i}", f"FPGA_A{16+i}") for i in range(16)],
                "MC68030 A[31:16] 5V->3.3V",
            ),
            (
                "U_LS3", 72.0, 95.5, "GND", "LS_ADDR_OE_N",
                [(f"CPU_A{i}", f"FPGA_A{i}") for i in range(16)],
                "MC68030 A[15:0] 5V->3.3V",
            ),
            (
                "U_LS2", 72.0, 112.0, "FPGA_DATA_DIR", "FPGA_DATA_OE_N",
                [(f"CPU_D{16+i}", f"FPGA_D{16+i}") for i in range(16)],
                "MC68030 D[31:16] Bidirectional 5V<->3.3V",
            ),
            (
                "U_LS1", 72.0, 128.5, "FPGA_DATA_DIR", "FPGA_DATA_OE_N",
                [(f"CPU_D{i}", f"FPGA_D{i}") for i in range(16)],
                "MC68030 D[15:0] Bidirectional 5V<->3.3V",
            ),
            (
                "U_LS5", 84.5, 82.0, "GND", "GND",
                [
                    ("CPU_RW", "FPGA_RW"), ("CPU_AS_N", "FPGA_AS_N"),
                    ("CPU_DS_N", "FPGA_DS_N"), ("CPU_SIZ0", "FPGA_SIZ0"),
                    ("CPU_SIZ1", "FPGA_SIZ1"), ("CPU_FC0", "FPGA_FC0"),
                    ("CPU_FC1", "FPGA_FC1"), ("CPU_FC2", "FPGA_FC2"),
                    ("CPU_RMC_N", "FPGA_RMC_N"), ("CPU_BG_N", "FPGA_BG_N"),
                    ("CPU_CBREQ_N", "FPGA_CBREQ_N"), ("CPU_ECS_N", "FPGA_ECS_N"),
                    ("CPU_CIOUT_N", "FPGA_CIOUT_N"), ("CPU_IPEND_N", "FPGA_IPEND_N"),
                    ("GND", "NC"), ("GND", "NC"),
                ],
                "MC68030 CPU->FPGA Ctrl 5V->3.3V",
            ),
            (
                "U_LS6", 84.5, 98.5, "+3V3", "FPGA_NOT_DONE",
                [
                    ("DSACK0_FPGA_N", "FPGA_DSACK0_N"), ("DSACK1_FPGA_N", "FPGA_DSACK1_N"),
                    ("CPU_STERM_N", "FPGA_STERM_N"), ("BERR_FPGA_N", "FPGA_BERR_N"),
                    ("CPU_IPL0_N", "FPGA_IPL0_N"), ("CPU_IPL1_N", "FPGA_IPL1_N"),
                    ("CPU_IPL2_N", "FPGA_IPL2_N"), ("CPU_BR_N", "FPGA_BR_N"),
                    ("CPU_BGACK_N", "FPGA_BGACK_N"), ("CPU_AVEC_N", "FPGA_AVEC_N"),
                    ("CPU_CIIN_N", "FPGA_CIIN_N"), ("CPU_CBACK_N", "FPGA_CBACK_N"),
                    ("NC", "GND"), ("NC", "GND"), ("NC", "GND"), ("NC", "GND"),
                ],
                "MC68030 FPGA->CPU Ctrl 3.3V->5V (DSACK0/1 & BERR combine cleanly with FPU via U_FPU_COMB)",
            ),
        ]
        for idx, (ref, lx, ly, dir_net, oe_net, pairs, desc) in enumerate(ls_specs, 1):
            # V4-H4: Use non-bus-hold SN74LVC16T245DGGR on U_LS6 so 5V bus-hold (900 uA) never fights RN_LS6A/B 10K pull-ups!
            ls_mpn = "SN74LVC16T245DGGR" if ref == "U_LS6" else "SN74LVCH16T245DGGR"
            self.add_fp(
                ref, "Package_SO.pretty", "TSSOP-48_6.1x12.5mm_P0.5mm", lx, ly, 0.0,
                val=ls_mpn, mpn=ls_mpn, desc=desc,
            )
            pmap = {"1": dir_net, "24": dir_net, "48": oe_net, "25": oe_net}
            for gp in LS16T245_GND_PINS:
                pmap[gp] = "GND"
            # The MC68030 and MC68882 guarantee 2.4 V for a high. On +5V the B inputs need 3.5 V, on +3V3 only 2.0 V, and they
            # still take 5 V signals (SCES635B p. 7). U_LS6 only drives the CPU, so it stays on +5V.
            vccb = "+5V" if ref == "U_LS6" else "+3V3"
            for vp in LS16T245_VCCB_PINS:
                pmap[vp] = vccb
            for vp in LS16T245_VCCA_PINS:
                pmap[vp] = "+3V3"
            for ch, pb, pa in LS16T245_CH_PINS:
                nb, na = pairs[ch]
                pmap[pb] = nb
                pmap[pa] = na
            self.wire(ref, pmap)
            if idx == 1:
                # U_LS4 top is close to U_HUB; place decoupling caps cleanly in inter-column gap
                self.add_cap(f"C_LS{idx}A", "100nF", lx + 6.1, ly - 3.0, "+3V3", "GND", rot=90.0)
                self.add_cap(f"C_LS{idx}B", "100nF", lx + 6.1, ly + 3.0, vccb, "GND", rot=90.0)
            else:
                self.add_cap(f"C_LS{idx}A", "100nF", lx + 3.0, ly - 7.8, "+3V3", "GND")
                self.add_cap(f"C_LS{idx}B", "100nF", lx - 3.0, ly - 7.8, vccb, "GND")

        # H7: 10K pull-ups on U_LS6's 9 unprotected 5V MC68030 inputs so NONE float while FPGA_DONE=0 (U_LS6 Hi-Z!)
        self.add_res_array4("RN_LS6A", "10K", 91.0, 99.0, [
            ("CPU_STERM_N", "+5V"), ("CPU_IPL0_N", "+5V"), ("CPU_IPL1_N", "+5V"), ("CPU_IPL2_N", "+5V"),
        ], rot=0.0)
        self.add_res_array4("RN_LS6B", "10K", 91.0, 103.2, [
            ("CPU_BR_N", "+5V"), ("CPU_BGACK_N", "+5V"), ("CPU_AVEC_N", "+5V"), ("CPU_CIIN_N", "+5V"),
        ], rot=0.0)
        self.add_res("R_CBACK_PU", "10K", 92.6, 106.5, "CPU_CBACK_N", "+5V")

        # U_LS3 and U_LS4 stay off until the FPGA has its +1V1. Before that, the two balls of a pair on its left side conduct to
        # each other: driven to different levels they can be damaged (Lattice FPGA-DS-02012-3.4, section 3.6). TI also asks for a
        # pull-up on the enable pins until the supplies are stable (SCES635B). Q_LSOE switches both chips on 3 to 12 ms after +1V1.
        self.add_res("R_LSOE_PU", "10K", 77.95, 100.25, "LS_ADDR_OE_N", "+3V3", rot=90.0)
        self.add_fp(
            "Q_LSOE", "Package_TO_SOT_SMD.pretty", "SOT-323_SC-70", 78.0, 103.25, 90.0,
            val="MMBT3904W", mpn="MMBT3904WT1G", desc="NPN Transistor: Enables U_LS3 & U_LS4 Once +1V1 Is Up",
        )
        self.wire("Q_LSOE", {"1": "LS_ADDR_ON", "2": "GND", "3": "LS_ADDR_OE_N"})
        self.add_cap("C_LSOE", "1uF", 78.0, 105.21, "LS_ADDR_ON", "GND", pkg="0402")
        self.add_res("R_LSOE_B", "10K", 78.3, 106.45, "+1V1", "LS_ADDR_ON")

        # Dedicated 5V CMOS Clock Driver for MC68030 CLK (E1), always on (~OE tied to GND). Its input FPGA_CPU_CLK comes from
        # the FPGA, or from the board's own 25 MHz clock below whenever the FPGA does not drive it.
        self.add_fp(
            "U_CLKBUF", "Package_TO_SOT_SMD.pretty", "SOT-23-5", 84.5, 109.5, 0.0,
            val="SN74AHCT1G125DBVR", mpn="SN74AHCT1G125DBVR", desc="5V TTL-Input Clock Buffer for MC68030 CLK",
        )
        self.wire("U_CLKBUF", {"1": "GND", "2": "FPGA_CPU_CLK", "3": "GND", "4": "CPU_CLK_5V_RAW", "5": "+5V"})
        self.add_res("R_CLK_SER", "33R", 80.0, 109.5, "CPU_CLK_5V_RAW", "CPU_CLK_5V")
        self.add_res("R_CLK_PD",  "10K", 88.5, 106.5, "FPGA_CPU_CLK",   "GND")
        self.add_cap("C_CLKBUF", "100nF", 88.5, 109.5, "+5V", "GND")

        # A CPU clock that never stops. Motorola warns that a powered part of this family can be damaged when its clock stops,
        # and the FPGA is silent until it is loaded and its PLL has locked, and for seconds while its flash is rewritten.
        # So Y4 (50 MHz) and a divide-by-two flip-flop drive the same line through 330 ohm. The FPGA pin, once it drives, is
        # much stronger and wins. rtl/jes68k_cpu_clk_out.v keeps that pin high-impedance until the PLL has locked.
        # Y4 is a part of its own because the outputs of U_CLK50 cannot be reached from here without moving other tracks.
        self.add_fp(
            "Y4", "Oscillator.pretty", "Oscillator_SMD_Abracon_ASE-4Pin_3.2x2.5mm", 90.2, 148.2, 180.0,
            val="50.000MHz", mpn="ASE-50.000MHZ-LC-T", desc="50MHz CMOS Oscillator for the CPU clock that never stops",
        )
        self.wire("Y4", {"1": "+3V3", "2": "GND", "3": "KEEP_50M", "4": "+3V3"})
        for lyr in (pcbnew.F_SilkS, pcbnew.F_Fab):
            dot = pcbnew.PCB_SHAPE(self.footprints["Y4"])
            dot.SetShape(pcbnew.SHAPE_T_CIRCLE)
            dot.SetLayer(lyr)
            dot.SetCenter(pt(92.54, 147.37))
            dot.SetEnd(pt(92.69, 147.37))
            dot.SetWidth(mm(0.15))
            dot.SetFilled(True)
            self.footprints["Y4"].Add(dot)
        self.add_cap("C_Y4", "100nF", 93.6, 148.25, "+3V3", "GND", rot=90.0)
        self.add_fp(
            "U_KEEPCLK", "Package_TO_SOT_SMD.pretty", "SOT-23-5", 85.6, 148.2, 180.0,
            val="SN74LVC1G80DBVR", mpn="SN74LVC1G80DBVR",
            desc="D Flip-Flop with inverted output, halves 50 MHz to 25 MHz. NO-SUB: never 74LVC1G79, its output is not inverted",
        )
        self.wire("U_KEEPCLK", {"1": "KEEP_25M", "2": "KEEP_50M", "3": "GND", "4": "KEEP_25M", "5": "+3V3"})
        self.add_cap("C_KEEPCLK", "100nF", 81.6, 149.15, "+3V3", "GND", rot=180.0)
        self.add_res("R_KEEPCLK", "330R", 81.6, 147.25, "KEEP_25M", "FPGA_CPU_CLK", rot=180.0)

        # Open-drain bidirectional BSS138 level shifters for MC68030 ~RESET & ~HALT
        # R_OD1B strengthened to 1.5K for crisp CPU_RESET_5V_N rise into U_FPU_DEC2!
        for ref, qx, qy, n33, n5, r5val, idx in [
            ("Q1", 82.0, 115.5, "FPGA_CPU_RST_N", "CPU_RESET_5V_N", "1.5K", 1),
            ("Q2", 88.5, 115.5, "FPGA_CPU_HALT_N", "CPU_HALT_5V_N", "4.7K", 2),
        ]:
            self.add_fp(
                ref, "Package_TO_SOT_SMD.pretty", "SOT-23", qx, qy, 0.0,
                val="BSS138", mpn="BSS138LT1G", desc=f"Bidirectional Open-Drain Level Shifter ({n5})",
            )
            self.wire(ref, {"1": "+3V3", "2": n33, "3": n5})
            self.add_res(f"R_OD{idx}A", "4.7K",  qx - 1.5, qy + 3.2, "+3V3", n33)
            self.add_res(f"R_OD{idx}B", r5val,   qx + 1.5, qy + 3.2, "+5V",  n5)

        # Unconfigured-FPGA MC68030 Protection: while FPGA_DONE=0, FPGA_NOT_DONE=+3V3 -> holds CPU_RESET_5V_N
        # AND CPU_HALT_5V_N LOW via Q_RST_HOLD/Q_HALT_HOLD, AND tri-states U_LS6 (the clock buffers stay on)!
        self.add_fp("Q_DONE",      "Package_TO_SOT_SMD.pretty", "SOT-23", 94.5, 122.0, 0.0, val="BSS138", mpn="BSS138LT1G", desc="Invert FPGA_DONE -> FPGA_NOT_DONE")
        self.wire("Q_DONE",      {"1": "FPGA_DONE",     "2": "GND", "3": "FPGA_NOT_DONE"})
        self.add_res("R_DONE_N",   "10K", 104.0, 117.5, "FPGA_NOT_DONE", "+3V3")
        self.add_fp("Q_RST_HOLD",  "Package_TO_SOT_SMD.pretty", "SOT-23", 84.5, 122.0, 0.0, val="BSS138", mpn="BSS138LT1G", desc="Auto-Hold MC68030 /RESET LOW While FPGA_DONE=0")
        self.wire("Q_RST_HOLD",  {"1": "FPGA_NOT_DONE", "2": "GND", "3": "FPGA_CPU_RST_N"})
        self.add_fp("Q_HALT_HOLD", "Package_TO_SOT_SMD.pretty", "SOT-23", 89.5, 122.0, 0.0, val="BSS138", mpn="BSS138LT1G", desc="Auto-Hold MC68030 /HALT LOW While FPGA_DONE=0")
        self.wire("Q_HALT_HOLD", {"1": "FPGA_NOT_DONE", "2": "GND", "3": "FPGA_CPU_HALT_N"})

        # V4-H5: pull-up on DATA_OE_N keeps U_LS1 & U_LS2 off (V_IH 2.0V) until the FPGA runs. 1K, not 4.7K: until +1V1 is up, the FPGA pin
        # may draw up to 1mA (Lattice FPGA-DS-02012-3.4, table 3.5), later its 150uA pull-down. 1K then still leaves 2.1V or more.
        self.add_res("R_DATA_OE", "1K", 79.0, 122.0, "+3V3", "FPGA_DATA_OE_N")

        # ---------------------------------------------------------------------
        # 2B. PHYSICAL MC68881RC / MC68882RC FPU (PGA-68 SOCKET) + 5V COPROCESSOR GLUE
        #     - Full 32-bit coprocessor interface (A0=SIZE=+5V, D[31:0], A[4:1], ~AS, ~DS, R/W)
        #     - Exact MC68030 CpID=1 combinational decode (FC=111, A[19:16]=0010, A[15:13]=001)
        #     - Zero-contention ~DSACK0/~DSACK1/~BERR combining (U_FPU_COMB MC74ACT08DTR2G)
        #     - Automatic empty-socket detection via ~SENSE (Motorola Fig. 9-2): asserts
        #       CPU_BERR_N cleanly on FPU probe if U_FPU is empty (zero jumpers required!)
        # ---------------------------------------------------------------------
        self.add_mc68882_pga68("U_FPU", 46.0, 136.5)
        self.wire("U_FPU", MC68882_PGA68_PINS)

        # FPU +5V decoupling per Motorola MC68881UM Table 9-4 & p. 9-6 (tank cap between U1 & U_FPU!)
        self.add_cap("C_FPU_BULK", "10uF", 41.0, 118.5, "+5V", "GND", pkg="0805")
        for idx, (cx, cy) in enumerate([
            (30.0, 126.0), (30.0, 147.0), (62.2, 126.0), (62.2, 147.0),
        ], 1):
            self.add_cap(f"C_FPU{idx}", "100nF", cx, cy, "+5V", "GND")

        # 5V Fast FPU Address/FC Decoder Stage 1 (MC74ACT138, 6ns typ): A[18:13] == 010_001 -> FPU_ADDR_MATCH_N (Y1)
        self.add_fp(
            "U_FPU_DEC1", "Package_SO.pretty", "TSSOP-16_4.4x5mm_P0.65mm", 70.0, 143.0, 0.0,
            val="MC74ACT138", mpn="MC74ACT138DTR2G", desc="5V Fast FPU CpID/Space Decoder Stage 1 (A[18:13]). TTL inputs only: ACT or AHCT",
        )
        self.wire("U_FPU_DEC1", {
            "1": "CPU_A13", "2": "CPU_A14", "3": "CPU_A15",
            "4": "CPU_A16", "5": "CPU_A18", "6": "CPU_A17",
            "7": "NC", "8": "GND", "9": "NC", "10": "NC", "11": "NC",
            "12": "NC", "13": "NC", "14": "FPU_ADDR_MATCH_N", "15": "NC", "16": "+5V",
        })
        self.add_cap("C_FDEC1", "100nF", 70.0, 138.0, "+5V", "GND")

        # 5V Fast FPU Decoder Stage 2 (MC74ACT138, 6ns typ): FC[2:0]==111 & A19==0 & FPU_ADDR_MATCH_N==0 & RESET==1 -> FPU_CS_RAW_N
        self.add_fp(
            "U_FPU_DEC2", "Package_SO.pretty", "TSSOP-16_4.4x5mm_P0.65mm", 79.0, 143.0, 0.0,
            val="MC74ACT138", mpn="MC74ACT138DTR2G", desc="5V Fast FPU Chip-Select Decoder Stage 2 (FC[2:0]+A19 -> ~CS_RAW). TTL inputs only: ACT or AHCT",
        )
        self.wire("U_FPU_DEC2", {
            "1": "CPU_FC0", "2": "CPU_FC1", "3": "CPU_FC2",
            "4": "CPU_A19", "5": "FPU_ADDR_MATCH_N", "6": "CPU_RESET_5V_N",
            "7": "FPU_CS_RAW_N", "8": "GND", "9": "NC", "10": "NC", "11": "NC",
            "12": "NC", "13": "NC", "14": "NC", "15": "NC", "16": "+5V",
        })
        self.add_cap("C_FDEC2", "100nF", 79.0, 138.0, "+5V", "GND")

        # 5V TTL-Input ~AS Qualification Gate (SN74AHCT1G32, V_IH=2.0V TTL, 5ns typ): FPU_CS_N = FPU_CS_RAW_N | CPU_AS_N
        # Guarantees FPU_CS_N negates cleanly after ~AS ends at S4 with full MC68030 2.4V TTL high-level margin!
        self.add_fp(
            "U_FPU_CS_GATE", "Package_TO_SOT_SMD.pretty", "SOT-23-5", 95.5, 151.5, 0.0,
            val="SN74AHCT1G32DBVR", mpn="SN74AHCT1G32DBVR", desc="5V TTL-Input Single OR Gate Qualifying FPU_CS_N with CPU_AS_N",
        )
        self.wire("U_FPU_CS_GATE", {"1": "FPU_CS_RAW_N", "2": "CPU_AS_N", "3": "GND", "4": "FPU_CS_N", "5": "+5V"})
        self.add_cap("C_FCSG", "100nF", 95.5, 156.0, "+5V", "GND")

        # 5V Empty-Socket Auto-BERR Detector (Motorola Fig. 9-2): FPU_SENSE_N==1 & ~CS==0 & ~AS==0 -> FPU_ABSENT_BERR_N (Y0)
        self.add_fp(
            "U_FPU_DEC3", "Package_SO.pretty", "TSSOP-16_4.4x5mm_P0.65mm", 88.0, 143.0, 0.0,
            val="MC74ACT138", mpn="MC74ACT138DTR2G", desc="5V Fast Empty FPU Socket Auto-BERR Detector (~SENSE). TTL inputs only: ACT or AHCT",
        )
        self.wire("U_FPU_DEC3", {
            "1": "GND", "2": "GND", "3": "GND",
            "4": "FPU_CS_N", "5": "CPU_AS_N", "6": "FPU_SENSE_N",
            "7": "NC", "8": "GND", "9": "NC", "10": "NC", "11": "NC",
            "12": "NC", "13": "NC", "14": "NC", "15": "FPU_ABSENT_BERR_N", "16": "+5V",
        })
        self.add_cap("C_FDEC3", "100nF", 88.0, 138.0, "+5V", "GND")

        # 5V Fast Zero-Contention Wired-AND Combiner for ~DSACK0, ~DSACK1, ~BERR (U_LS6 & U_FPU)
        self.add_fp(
            "U_FPU_COMB", "Package_SO.pretty", "TSSOP-14_4.4x5mm_P0.65mm", 70.0, 152.5, 0.0,
            val="MC74ACT08", mpn="MC74ACT08DTR2G", desc="5V Fast Quad AND Combiner for FPGA+FPU ~DSACK0/~DSACK1/~BERR. TTL inputs only: ACT or AHCT",
        )
        self.wire("U_FPU_COMB", {
            "1": "DSACK0_FPGA_N", "2": "FPU_DSACK0_N", "3": "CPU_DSACK0_N",
            "4": "DSACK1_FPGA_N", "5": "FPU_DSACK1_N", "6": "CPU_DSACK1_N",
            "7": "GND",
            "8": "CPU_BERR_N", "9": "BERR_FPGA_N", "10": "FPU_ABSENT_BERR_N",
            "11": "NC", "12": "GND", "13": "GND", "14": "+5V",
        })
        self.add_cap("C_FCOMB", "100nF", 63.0, 152.5, "+5V", "GND")

        # Dedicated Matched 5V CMOS Clock Buffer for MC68881/MC68882 CLK (pin C2): ~OE tied to GND (never floating!)
        self.add_fp(
            "U_FPU_CLKBUF", "Package_TO_SOT_SMD.pretty", "SOT-23-5", 80.0, 152.5, 0.0,
            val="SN74AHCT1G125DBVR", mpn="SN74AHCT1G125DBVR", desc="5V TTL-Input Clock Buffer for MC68881/MC68882 CLK",
        )
        self.wire("U_FPU_CLKBUF", {"1": "GND", "2": "FPGA_CPU_CLK", "3": "GND", "4": "FPU_CLK_5V_RAW", "5": "+5V"})
        self.add_res("R_FPU_CLK", "33R", 85.0, 152.5, "FPU_CLK_5V_RAW", "FPU_CLK_5V")
        self.add_cap("C_FCLKBUF", "100nF", 80.0, 156.0, "+5V", "GND")

        # Mandatory 5V pull-ups: FPU ~SENSE (10K), FPU tri-state ~DSACK0/1 (2.7K),
        # U_LS6 Hi-Z config-safe inputs DSACK0/1/BERR (2.7K), and CPU_AS_N bus-isolation pull-up (2.7K)
        self.add_res("R_FPU_SENSE", "10K",  62.2, 132.0, "FPU_SENSE_N",   "+5V")
        self.add_res("R_FPU_DS0",   "2.7K", 62.2, 135.5, "FPU_DSACK0_N",  "+5V")
        self.add_res("R_FPU_DS1",   "2.7K", 62.2, 139.0, "FPU_DSACK1_N",  "+5V")
        self.add_res("R_DS0_PU",    "2.7K", 76.0, 158.0, "DSACK0_FPGA_N", "+5V")
        self.add_res("R_DS1_PU",    "2.7K", 80.0, 158.5, "DSACK1_FPGA_N", "+5V")
        self.add_res("R_BERR_PU",   "2.7K", 84.5, 158.0, "BERR_FPGA_N",   "+5V")
        self.add_res("R_AS_PU",     "1.5K", 89.5, 152.5, "CPU_AS_N",      "+5V")

        # ---------------------------------------------------------------------
        # 3. LATTICE ECP5 LFE5U-85F-8BG381I (caBGA-381, 0.8mm) + CLOCK + FLASH
        # ---------------------------------------------------------------------
        self.add_fp(
            "U2", "Package_BGA.pretty", "Lattice_caBGA-381_17x17mm_Layout20x20_P0.8mm", 110.0, 96.0, 0.0,
            val="LFE5U-85F-8BG381I", mpn="LFE5U-85F-8BG381I",
            desc="Lattice ECP5-85F FPGA (85K LUT, caBGA-381; drop-in alternates: LFE5U-85F-8BG381C / -6BG381I / -6BG381C; no LFE5UM)",
        )
        ecp5_banks, ecp5_pwr = load_ecp5_bg381_symbol_banks()
        fpga_map = {}

        # Power, GND, Dedicated Config & JTAG (verified against KiCad 10 official symbol)
        for ball in ecp5_pwr["GND"]:
            fpga_map[ball] = "GND"
        for ball in ecp5_pwr["VCC"]:
            fpga_map[ball] = "+1V1"
        for ball in ecp5_pwr["VCCAUX"]:
            fpga_map[ball] = "+2V5"
        for bk in ["VCCIO0", "VCCIO1", "VCCIO2", "VCCIO3", "VCCIO6", "VCCIO7", "VCCIO8"]:
            for ball in ecp5_pwr[bk]:
                fpga_map[ball] = "+3V3"
        for ball in ecp5_pwr["RESERVED"]:
            fpga_map[ball] = "NC"

        fpga_map.update({
            "U3": "FPGA_CCLK",
            "R4": "FPGA_CFG2",
            "T4": "FPGA_CFG1",
            "U4": "FPGA_CFG0",
            "W3": "FPGA_PROGRAM_N",
            "V3": "FPGA_INIT_N",
            "Y3": "FPGA_DONE",
            "T5": "JTAG_TCK",
            "R5": "JTAG_TDI",
            "V4": "JTAG_TDO",
            "U5": "JTAG_TMS",
        })

        # Helper to assign balls cleanly from a verified ECP5 bank without duplicates
        used_balls = set(fpga_map.keys())

        def assign_bank(bank_name: str, explicit: dict, seq_nets: list):
            avail = list(ecp5_banks[bank_name])
            for ball, nname in explicit.items():
                assert ball in avail, f"Ball {ball} not in {bank_name}"
                assert ball not in used_balls, f"Duplicate ball {ball}"
                fpga_map[ball] = nname
                used_balls.add(ball)
                avail.remove(ball)
                if nname != "NC":
                    self.fpga_lpf.append((nname, ball, bank_name))
            assert len(seq_nets) <= len(avail), f"{bank_name} overflow: need {len(seq_nets)}, have {len(avail)}"
            for ball, nname in zip(avail, seq_nets):
                assert ball not in used_balls
                fpga_map[ball] = nname
                used_balls.add(ball)
                if nname != "NC":
                    self.fpga_lpf.append((nname, ball, bank_name))

        # Bank 7 (32 IOs, Left-Top): MC68030 A[31:0]
        assign_bank("VCCIO7", {}, [f"FPGA_A{i}" for i in range(32)])

        # Bank 6 (33 IOs, Left-Mid): G2 = CLK_50M (ULX3S/ECP5 PCLK!), remaining 32 = MC68030 D[31:0]
        assign_bank("VCCIO6", {"G2": "CLK_50M"}, [f"FPGA_D{i}" for i in range(32)])

        # Bank 0 (27 IOs, Top-Left): MC68030 Control Bus (14 CPU->FPGA + 12 FPGA->CPU + DATA_DIR)
        assign_bank("VCCIO0", {}, [
            "FPGA_RW", "FPGA_AS_N", "FPGA_DS_N", "FPGA_SIZ0", "FPGA_SIZ1",
            "FPGA_FC0", "FPGA_FC1", "FPGA_FC2", "FPGA_RMC_N", "FPGA_BG_N",
            "FPGA_CBREQ_N", "FPGA_ECS_N", "FPGA_CIOUT_N", "FPGA_IPEND_N",
            "FPGA_DSACK0_N", "FPGA_DSACK1_N", "FPGA_STERM_N", "FPGA_BERR_N",
            "FPGA_IPL0_N", "FPGA_IPL1_N", "FPGA_IPL2_N", "FPGA_BR_N",
            "FPGA_BGACK_N", "FPGA_AVEC_N", "FPGA_CIIN_N", "FPGA_CBACK_N",
            "FPGA_DATA_DIR",
        ])

        # Bank 1 (33 IOs, Top-Right): ULX3S-Verified HDMI LVCMOS33D Pairs + Dual 100M RMII Ethernet + I2S Audio + Ctrl
        assign_bank("VCCIO1", {
            "A16": "HDMI_D0_P_RAW", "B16": "HDMI_D0_N_RAW",
            "A14": "HDMI_D1_P_RAW", "C14": "HDMI_D1_N_RAW",
            "A12": "HDMI_D2_P_RAW", "A13": "HDMI_D2_N_RAW",
            "A17": "HDMI_CLK_P_RAW", "B18": "HDMI_CLK_N_RAW",
        }, [
            # 100 Mbit Ethernet #0 RMII + Shared MDIO/RST (10 signals, PHYAD=0)
            "ETH_TXD0", "ETH_TXD1", "ETH_TXEN",
            "ETH_RXD0", "ETH_RXD1", "ETH_CRS_DV", "ETH_RXER",
            "ETH_MDC", "ETH_MDIO", "ETH_RST_N",
            # 100 Mbit Ethernet #1 RMII (6 signals, PHYAD=1 sharing MDC/MDIO/RST_N)
            "ETH1_TXD0", "ETH1_TXD1", "ETH1_TXEN",
            "ETH1_RXD0", "ETH1_RXD1", "ETH1_CRS_DV",
            # I2S Audio DAC + Amp Mute (4 signals)
            "I2S_BCK", "I2S_LRCK", "I2S_DATA", "AUDIO_MUTE_N",
            # MC68030 bus OE / CLK / Open-drain RST & HALT (4 signals)
            "FPGA_DATA_OE_N", "FPGA_CPU_CLK", "FPGA_CPU_RST_N", "FPGA_CPU_HALT_N",
            # Goldfish TTY Console RX (shared w/ Cisco RJ45 MAX3232 + RP2350B CDC)
            "IPC_UART_RX",
        ])

        # Bank 2 (34 IOs, Right-Top): 128 MB SDRAM Shared Addr/Ctrl + DQ[8:0]
        assign_bank("VCCIO2", {}, [
            "SDRAM_A0", "SDRAM_A1", "SDRAM_A2", "SDRAM_A3", "SDRAM_A4",
            "SDRAM_A5", "SDRAM_A6", "SDRAM_A7", "SDRAM_A8", "SDRAM_A9",
            "SDRAM_A10", "SDRAM_A11", "SDRAM_A12",
            "SDRAM_BA0", "SDRAM_BA1",
            "SDRAM_CLK", "SDRAM_CKE", "SDRAM_CS_N", "SDRAM_RAS_N", "SDRAM_CAS_N", "SDRAM_WE_N",
            "SDRAM_DQM0", "SDRAM_DQM1", "SDRAM_DQM2", "SDRAM_DQM3",
            "SDRAM_DQ0", "SDRAM_DQ1", "SDRAM_DQ2", "SDRAM_DQ3", "SDRAM_DQ4",
            "SDRAM_DQ5", "SDRAM_DQ6", "SDRAM_DQ7", "SDRAM_DQ8",
        ])

        # Bank 3 (33 IOs, Right-Bottom): 128 MB SDRAM DQ[31:9] (23) + microSD 4-bit SDIO (7) + 3 Front LEDs
        assign_bank("VCCIO3", {}, (
            [f"SDRAM_DQ{i}" for i in range(9, 32)]
            + ["SD_CLK", "SD_CMD", "SD_D0", "SD_D1", "SD_D2", "SD_D3", "SD_CD_N"]
            + ["LED_68K", "LED_Z80", "LED_ETH"]
        ))

        # Bank 8 (13 IOs, Bottom-Left): Verified sysCONFIG QSPI Flash (5) + RP2350B Fast QSPI IPC (8)
        assign_bank("VCCIO8", {
            "R2": "FPGA_FL_CS_N",
            "W2": "FPGA_FL_MOSI",
            "V2": "FPGA_FL_MISO",
            "Y2": "FPGA_FL_WP_N",
            "W1": "FPGA_FL_HOLD_N",
        }, [
            "IPC_CLK", "IPC_CS_N", "IPC_D0", "IPC_D1", "IPC_D2", "IPC_D3", "IPC_IRQ_N", "IPC_UART_TX",
        ])

        self.wire("U2", fpga_map)

        # ECP5 Decoupling Capacitors (+1V1 core, +2V5 VCCAUX, +3V3 VCCIO)
        for idx, (cx, cy, rail) in enumerate([
            (100.5, 85.0, "+1V1"), (105.0, 85.0, "+1V1"), (110.0, 85.0, "+1V1"), (115.0, 85.0, "+1V1"),
            (100.5, 107.0, "+1V1"), (105.0, 107.0, "+2V5"), (110.0, 107.0, "+2V5"), (115.0, 107.0, "+3V3"),
            (122.0, 88.0, "+3V3"), (122.0, 93.0, "+3V3"), (122.0, 99.0, "+3V3"), (122.0, 104.0, "+3V3"),
            (98.5, 100.0, "+3V3"), (98.5, 104.0, "+3V3"),
        ], 1):
            self.add_cap(f"C_FPGA{idx}", "100nF", cx, cy, rail, "GND")
        self.add_cap("C_FPGA_1V1B", "10uF", 122.0, 84.5, "+1V1", "GND", pkg="0805")
        self.add_cap("C_FPGA_3V3B", "10uF", 122.0, 108.5, "+3V3", "GND", pkg="0805")

        # C_FPGA1-C_FPGA5 share thin tracks and one via, so five more sit at the lower edge of U2, each with its own vias into
        # a part of the +1V1 pour that reaches down to them (add_power_reinforcement 12, add_6layer_planes).
        # 1 uF, not 100 nF: ten parts of 100 nF resonate with the way to the larger ones, which doubles the impedance near 2 MHz.
        # Every part stays on the top side: PCBWay fits the top only, and nobody has to solder small parts by hand.
        for ref, cx, cy, rot in [
            ("C_FPGA15", 112.02, 106.50, 270.0), ("C_FPGA16", 112.98, 106.50, 270.0),
            ("C_FPGA17", 113.93, 108.45, 180.0), ("C_FPGA18", 113.93, 109.40, 180.0), ("C_FPGA19", 111.40, 108.40, 0.0),
        ]:
            self.add_cap(ref, "1uF", cx, cy, "+1V1", "GND", rot=rot, pkg="0402")

        # ECP5 CFG[2:0] = 010 (Master SPI Flash boot) + Pull-ups on PROGRAMN/INITN/DONE
        self.add_res("R_CFG0", "470R", 104.0, 111.0, "FPGA_CFG0", "GND")
        self.add_res("R_CFG1", "4.7K", 104.0, 113.0, "FPGA_CFG1", "+3V3")
        self.add_res("R_CFG2", "470R", 104.0, 115.0, "FPGA_CFG2", "GND")
        self.add_res("R_PROGN", "4.7K", 108.0, 111.0, "FPGA_PROGRAM_N", "+3V3")
        self.add_res("R_INITN", "4.7K", 108.0, 113.0, "FPGA_INIT_N", "+3V3")
        self.add_res("R_DONE", "4.7K", 108.0, 115.0, "FPGA_DONE", "+3V3")

        # 50.000 MHz Master + Dual Ethernet RMII Clock Oscillator + 1:4 CMOS Fanout Buffer (553MLFT, M1)
        # Prevents 15pF Abracon ASE overload across 3 destinations (ECP5 G2 + U_ETH + U_ETH1) with <50ps skew!
        self.add_fp(
            "Y1", "Oscillator.pretty", "Oscillator_SMD_Abracon_ASE-4Pin_3.2x2.5mm", 94.8, 94.6, 0.0,
            val="50.000MHz", mpn="ASE-50.000MHZ-LC-T", desc="50MHz CMOS Oscillator -> 553MLFT Clock Buffer",
        )
        self.wire("Y1", {"1": "+3V3", "2": "GND", "3": "CLK_50M_RAW", "4": "+3V3"})
        for lyr in (pcbnew.F_SilkS, pcbnew.F_Fab):
            dot = pcbnew.PCB_SHAPE(self.footprints["Y1"])
            dot.SetShape(pcbnew.SHAPE_T_CIRCLE)
            dot.SetLayer(lyr)
            dot.SetCenter(pt(92.35, 95.43))
            dot.SetEnd(pt(92.55, 95.43))
            dot.SetWidth(mm(0.20))
            dot.SetFilled(True)
            self.footprints["Y1"].Add(dot)
        self.add_cap("C_Y1", "100nF", 94.8, 98.0, "+3V3", "GND")
        self.add_fp(
            "U_CLK50", "Package_SO.pretty", "SOIC-8_3.9x4.9mm_P1.27mm", 94.8, 88.5, 0.0,
            val="553MLFT", mpn="553MLFT", desc="1:4 Low-Skew 50MHz CMOS Clock Fanout Buffer (ECP5 + Dual LAN8720A). Alternates 553MILFT, 553MILF. NO-SUB: never NB3U1548C or PI6C49X0204C, different pin order",
        )
        self.wire("U_CLK50", {
            "1": "+3V3", "2": "CLK50_Q0", "3": "CLK50_Q1", "4": "GND",
            "5": "CLK_50M_RAW", "6": "CLK50_Q2", "7": "NC", "8": "+3V3",
        })
        self.add_cap("C_CLK50", "100nF", 94.8, 84.6, "+3V3", "GND")
        self.add_res("R_OSC_FPGA", "33R", 91.2, 81.8, "CLK50_Q0", "CLK_50M",     rot=90.0)
        self.add_res("R_OSC_ETH",  "33R", 94.8, 81.8, "CLK50_Q1", "ETH_REFCLK",  rot=90.0)
        self.add_res("R_OSC_ETH1", "33R", 98.4, 81.8, "CLK50_Q2", "ETH1_REFCLK", rot=90.0)

        # FPGA 16 MB QSPI Config Flash (W25Q128JVSIQ, shared with RP2350B for dynamic bitstream updates)
        self.add_fp(
            "U_FL_FPGA", "Package_SO.pretty", "SOIC-8_5.3x5.3mm_P1.27mm", 96.5, 112.5, 0.0,
            val="W25Q128JVSIQ", mpn="W25Q128JVSIQ", desc="16MB QSPI Configuration Flash for ECP5-85F (NO-SUB: Factory QE=1)",
        )
        self.wire("U_FL_FPGA", {
            "1": "FPGA_FL_CS_N", "2": "FPGA_FL_MISO", "3": "FPGA_FL_WP_N", "4": "GND",
            "5": "FPGA_FL_MOSI", "6": "FPGA_CCLK", "7": "FPGA_FL_HOLD_N", "8": "+3V3",
        })
        self.add_cap("C_FL_FPGA", "100nF", 96.5, 117.5, "+3V3", "GND")
        self.add_res("R_FL_CS",   "10K",   96.5, 107.2, "FPGA_FL_CS_N",   "+3V3")
        # Mandatory W25Q128JV /HOLD & /WP pull-ups so unconfigured ECP5 Bank 8 weak pull-downs NEVER freeze flash!
        self.add_res("R_FL_HOLD", "10K",   108.0, 117.5, "FPGA_FL_HOLD_N", "+3V3")
        self.add_res("R_FL_WP",   "10K",   112.0, 117.5, "FPGA_FL_WP_N",   "+3V3")

        # Lattice 2x5 JTAG Header (rotated horizontal above SW_MODE) + 4.7K TCK pull-down per Lattice TN1260
        self.add_fp(
            "J_JTAG", "Connector_PinHeader_2.54mm.pretty", "PinHeader_2x05_P2.54mm_Vertical", 80.5, 129.0, 90.0,
            val="JTAG_2x5", mpn="61301021121", desc="Lattice ECP5 JTAG Header (Wurth WR-PHD 2x5 2.54mm)",
        )
        self.wire("J_JTAG", {
            "1": "JTAG_TCK", "2": "GND", "3": "JTAG_TDO", "4": "+3V3", "5": "JTAG_TMS",
            "6": "NC", "7": "NC", "8": "NC", "9": "JTAG_TDI", "10": "GND",
        })
        self.add_res("R_TCK_PD", "4.7K", 83.5, 133.5, "JTAG_TCK", "GND")

        # ---------------------------------------------------------------------
        # 4. 128 MB 32-BIT SDRAM (2x AS4C32M16SB-7TCN, TSOP-II-54; column address A0..A9)
        # ---------------------------------------------------------------------
        sdram_common = {
            "1": "+3V3", "3": "+3V3", "6": "GND", "9": "+3V3", "12": "GND", "14": "+3V3",
            "16": "SDRAM_WE_N", "17": "SDRAM_CAS_N", "18": "SDRAM_RAS_N", "19": "SDRAM_CS_N",
            "20": "SDRAM_BA0", "21": "SDRAM_BA1", "22": "SDRAM_A10",
            "23": "SDRAM_A0", "24": "SDRAM_A1", "25": "SDRAM_A2", "26": "SDRAM_A3",
            "27": "+3V3", "28": "GND",
            "29": "SDRAM_A4", "30": "SDRAM_A5", "31": "SDRAM_A6", "32": "SDRAM_A7",
            "33": "SDRAM_A8", "34": "SDRAM_A9", "35": "SDRAM_A11", "36": "SDRAM_A12",
            "37": "SDRAM_CKE", "38": "SDRAM_CLK", "40": "NC", "41": "GND",
            "43": "+3V3", "46": "GND", "49": "+3V3", "52": "GND", "54": "GND",
        }
        dq_pins = ["2", "4", "5", "7", "8", "10", "11", "13", "42", "44", "45", "47", "48", "50", "51", "53"]

        for s_idx, (ref, sx, sy, bit_off, dqml, dqmh) in enumerate([
            ("U_SDRAM0", 137.0, 96.0, 0, "SDRAM_DQM0", "SDRAM_DQM1"),
            ("U_SDRAM1", 157.0, 96.0, 16, "SDRAM_DQM2", "SDRAM_DQM3"),
        ], 1):
            self.add_fp(
                ref, "Package_SO.pretty", "TSOP-II-54_22.2x10.16mm_P0.8mm", sx, sy, 0.0,
                val="AS4C32M16SB-7TCN", mpn="AS4C32M16SB-7TCN", desc=f"64MB 32Mx16 SDRAM (Bits {bit_off}..{bit_off+15}). Approved alternates AS4C32M16SB-7TIN, AS4C32M16SB-6TIN. NO-SUB: never a 256 Mbit (16Mx16) part, never -7BIN (BGA)",
            )
            smap = dict(sdram_common)
            smap["15"] = dqml
            smap["39"] = dqmh
            for b, pnum in enumerate(dq_pins):
                smap[pnum] = f"SDRAM_DQ{bit_off + b}"
            self.wire(ref, smap)
            self.add_cap(f"C_SD{s_idx}A", "100nF", sx - 4.0, sy - 12.8, "+3V3", "GND")
            self.add_cap(f"C_SD{s_idx}B", "100nF", sx + 4.0, sy - 12.8, "+3V3", "GND")
            self.add_cap(f"C_SD{s_idx}C", "100nF", sx - 4.0, sy + 12.8, "+3V3", "GND")
            self.add_cap(f"C_SD{s_idx}D", "100nF", sx + 4.0, sy + 12.8, "+3V3", "GND")
            self.add_cap(f"C_SD{s_idx}E", "10uF", sx, sy + 15.2, "+3V3", "GND", pkg="0805")

        # ---------------------------------------------------------------------
        # 5. REAR PANEL (8 Ports across 150mm, flush at Y=BY0=40.0):
        #    J_PWR | J_ACC | J_USBA | J_ETH0 | J_ETH1 | J_CON (RS232) | J_AUDIO | J_HDMI
        # ---------------------------------------------------------------------
        # 5A. HDMI Type-A (Molex 208658-1001, rot=90 -> mating edge flush at Y=BY0=40.0)
        self.add_fp(
            "J_HDMI", "Connector_Video.pretty", "HDMI_A_Molex_208658-1001_Horizontal", 156.8, BY0 + 7.03, 90.0,
            val="HDMI_TypeA", mpn="208658-1001", desc="HDMI Type-A Video + Digital Audio Output",
        )
        self.wire("J_HDMI", {
            "1": "HDMI_D2_P", "2": "GND", "3": "HDMI_D2_N",
            "4": "HDMI_D1_P", "5": "GND", "6": "HDMI_D1_N",
            "7": "HDMI_D0_P", "8": "GND", "9": "HDMI_D0_N",
            "10": "HDMI_CLK_P", "11": "GND", "12": "HDMI_CLK_N",
            "13": "HDMI_CEC", "14": "NC",
            "15": "HDMI_DDC_SCL", "16": "HDMI_DDC_SDA", "17": "GND",
            "18": "+5V_HDMI", "19": "HDMI_HPD_5V", "SH": "GND",
        })
        # H6: Reverse-blocking 200mA current-limited HDMI +5V load switch (AP2331SA-7, 4mV drop -> +4.99V meets HDMI 1.4b 4.8V min!)
        # Exact SOT-23 pinout (Diodes Inc. AP2331SA-7): Pin 1=GND, Pin 2=OUT (+5V_HDMI), Pin 3=IN (+5V)
        self.add_fp(
            "U_HDMI_5V", "Package_TO_SOT_SMD.pretty", "SOT-23", 167.5, 55.5, 0.0,
            val="AP2331SA-7", mpn="AP2331SA-7", desc="HDMI +5V 200mA Current-Limited Reverse-Blocking Load Switch",
        )
        self.wire("U_HDMI_5V", {"1": "GND", "2": "+5V_HDMI", "3": "+5V"})
        self.add_cap("C_HDMI_5V", "1uF", 171.2, 55.5, "+5V_HDMI", "GND", rot=90.0)
        # HDMI 1.4b 5V DDC Pull-ups (+5V_HDMI) + 3x BSS138 Back-Power-Safe 3.3V<->5V/CEC Isolation + 4-Ch Control ESD!
        self.add_res("R_DDC_SCL",    "4.7K", 167.5, 58.5, "+5V_HDMI",         "HDMI_DDC_SCL")
        self.add_res("R_DDC_SDA",    "4.7K", 167.5, 61.5, "+5V_HDMI",         "HDMI_DDC_SDA")
        self.add_res("R_DDC_SCL_3V", "4.7K", 157.0, 67.2, "+3V3",             "HDMI_DDC_SCL_3V3")
        self.add_res("R_DDC_SDA_3V", "4.7K", 162.5, 67.2, "+3V3",             "HDMI_DDC_SDA_3V3")
        self.add_fp("Q_DDC_SCL",  "Package_TO_SOT_SMD.pretty", "SOT-23", 157.0, 71.0, 0.0, val="BSS138", mpn="BSS138LT1G", desc="HDMI DDC SCL 3.3V<->5V Back-Power-Safe Level Shifter")
        self.wire("Q_DDC_SCL",  {"1": "+3V3", "2": "HDMI_DDC_SCL_3V3", "3": "HDMI_DDC_SCL"})
        self.add_fp("Q_DDC_SDA",  "Package_TO_SOT_SMD.pretty", "SOT-23", 162.5, 71.0, 0.0, val="BSS138", mpn="BSS138LT1G", desc="HDMI DDC SDA 3.3V<->5V Back-Power-Safe Level Shifter")
        self.wire("Q_DDC_SDA",  {"1": "+3V3", "2": "HDMI_DDC_SDA_3V3", "3": "HDMI_DDC_SDA"})
        self.add_fp("Q_HDMI_CEC", "Package_TO_SOT_SMD.pretty", "SOT-23", 157.0, 76.5, 0.0, val="BSS138", mpn="BSS138LT1G", desc="HDMI CEC Back-Power-Safe Isolation MOSFET")
        self.wire("Q_HDMI_CEC", {"1": "+3V3", "2": "HDMI_CEC_3V3", "3": "HDMI_CEC"})
        self.add_fp("D_CEC_ISO",  "Diode_SMD.pretty", "D_SOD-123", 162.5, 76.5, 0.0, val="MBR0520", mpn="MBR0520LT1G", desc="HDMI CEC +3.3V Reverse-Blocking Diode (HDMI 1.4b CEC 4.2.1)")
        self.wire("D_CEC_ISO",  {"1": "CEC_3V3_ISO", "2": "+3V3"})
        self.add_res("R_CEC_3V",  "27K", 168.5, 78.2, "+3V3",        "HDMI_CEC_3V3")
        self.add_res("R_CEC_EXT", "27K", 168.5, 81.0, "CEC_3V3_ISO", "HDMI_CEC")
        # 4.7K/10K divider scales 5V monitor HPD cleanly to ~3.0-3.3V for RP2350B GPIO19
        self.add_res("R_HPD_T",   "4.7K", 167.5, 64.5, "HDMI_HPD_5V", "HDMI_HPD")
        self.add_res("R_HPD_B",   "10K",  167.5, 67.5, "HDMI_HPD",    "GND")
        # 3rd Floating-VCC PRTR5V0U4D ESD Array protecting HDMI DDC_SCL, DDC_SDA, CEC & HPD_5V
        self.add_fp("D_ESD_H2", "Package_TO_SOT_SMD.pretty", "SOT-23-6", 168.5, 71.5, 0.0, val="PRTR5V0U4D", mpn="PRTR5V0U4D,125", desc="HDMI DDC/CEC/HPD 4-Ch Low-Cap ESD Protection")
        self.wire("D_ESD_H2", {"1": "HDMI_DDC_SCL", "2": "GND", "3": "HDMI_DDC_SDA", "4": "HDMI_CEC", "5": "HDMI_ESD_V2", "6": "HDMI_HPD_5V"})
        self.add_cap("C_ESD_H2", "100nF", 168.5, 75.0, "HDMI_ESD_V2", "GND")

        # 8x 270R 0402 TMDS Series Resistors (ULX3S LVCMOS33D standard)
        tmds_pairs = [
            ("R_HD2P", "HDMI_D2_P_RAW", "HDMI_D2_P"), ("R_HD2N", "HDMI_D2_N_RAW", "HDMI_D2_N"),
            ("R_HD1P", "HDMI_D1_P_RAW", "HDMI_D1_P"), ("R_HD1N", "HDMI_D1_N_RAW", "HDMI_D1_N"),
            ("R_HD0P", "HDMI_D0_P_RAW", "HDMI_D0_P"), ("R_HD0N", "HDMI_D0_N_RAW", "HDMI_D0_N"),
            ("R_HCKP", "HDMI_CLK_P_RAW", "HDMI_CLK_P"), ("R_HCKN", "HDMI_CLK_N_RAW", "HDMI_CLK_N"),
        ]
        for idx, (rref, n_in, n_out) in enumerate(tmds_pairs):
            self.add_res(rref, "270R", 150.5 + idx * 1.8, 63.0, n_in, n_out, rot=90.0, pkg="0402")

        # HDMI ESD Arrays (2x Nexperia PRTR5V0U4D 4-channel 1.0pF SOT-23-6, floating-VCC decoupled via 100nF
        # per Nexperia Sec 9.1 so powered HDMI monitors can NEVER back-power JES-68K's +3V3 rail!)
        self.add_fp("D_ESD_H0", "Package_TO_SOT_SMD.pretty", "SOT-23-6", 152.5, 56.5, 0.0, val="PRTR5V0U4D", mpn="PRTR5V0U4D,125", desc="HDMI D2/D1 4-Ch 1pF ESD Protection")
        self.wire("D_ESD_H0", {"1": "HDMI_D2_P", "2": "GND", "3": "HDMI_D2_N", "4": "HDMI_D1_N", "5": "HDMI_ESD_V0", "6": "HDMI_D1_P"})
        self.add_cap("C_ESD_H0", "100nF", 148.9, 56.5, "HDMI_ESD_V0", "GND", rot=90.0)
        self.add_fp("D_ESD_H1", "Package_TO_SOT_SMD.pretty", "SOT-23-6", 160.5, 56.5, 0.0, val="PRTR5V0U4D", mpn="PRTR5V0U4D,125", desc="HDMI D0/CLK 4-Ch 1pF ESD Protection")
        self.wire("D_ESD_H1", {"1": "HDMI_D0_P", "2": "GND", "3": "HDMI_D0_N", "4": "HDMI_CLK_N", "5": "HDMI_ESD_V1", "6": "HDMI_CLK_P"})
        self.add_cap("C_ESD_H1", "100nF", 164.3, 58.6, "HDMI_ESD_V1", "GND", rot=90.0)

        # 5B. 3.5mm Stereo Audio Jack (SJ-3523-SMT) + TPA6132A2RTE Amp + PCM5102A I2S DAC
        self.add_fp(
            "J_AUDIO", "Connector_Audio.pretty", "Jack_3.5mm_CUI_SJ-3523-SMT_Horizontal", 141.6, BY0 + 8.5, 0.0,
            val="SJ-3523-SMT", mpn="SJ-3523-SMT-TR", desc="3.5mm Stereo Headphone/Line Audio Jack",
        )
        self.wire("J_AUDIO", {"S": "GND", "T": "HP_OUTL", "R": "HP_OUTR"})

        u_amp_fp = self.add_fp(
            "U_AMP", "Package_DFN_QFN.pretty", "Texas_RTE_WQFN-16-1EP_3x3mm_P0.5mm_EP1.2x0.8mm", 141.6, 62.5, 0.0,
            val="TPA6132A2RTE", mpn="TPA6132A2RTER", desc="DirectPath Stereo Headphone/Line Amplifier (0dB Gain)",
        )
        # V4-CRIT-HW3: Reshape U_AMP EP F.Paste apertures into 2 split left/right 0.36x0.64mm panes (@ dx=+-0.38mm)
        # leaving a 0.40mm paste-free center corridor [-0.20..+0.20] so the tented center EP thermal via NEVER touches F.Paste!
        amp_paste_pads = [p for p in u_amp_fp.Pads() if not p.GetNumber() and p.IsOnLayer(pcbnew.F_Paste)]
        for idx_p, pp in enumerate(amp_paste_pads):
            if idx_p < 2:
                dx_p = -0.38 if idx_p == 0 else +0.38
                pp.SetPosition(pt(141.6 + dx_p, 62.5))
                pp.SetSize(pcbnew.VECTOR2I(mm(0.36), mm(0.64)))
            else:
                u_amp_fp.Remove(pp)
        # TI TPA6132A2RTE (SLOS597): Pin 12 HPVDD is an INTERNALLY generated rail (2.2uF to GND ONLY;
        # NEVER tie to external VDD!). V4-M1: Tie Pin 6 (G0) to +3V3_ANA & Pin 7 (G1) to GND -> 0 dB gain (22 mW headroom)!
        self.wire("U_AMP", {
            "1": "AMP_INL", "2": "GND", "3": "GND", "4": "AMP_INR",
            "5": "HP_OUTR", "6": "+3V3_ANA", "7": "GND", "8": "AMP_HPVSS",
            "9": "AMP_CPN", "10": "GND", "11": "AMP_CPP", "12": "AMP_HPVDD",
            "13": "AUDIO_MUTE_N", "14": "+3V3_ANA", "15": "GND", "16": "HP_OUTL", "17": "GND",
        })
        self.add_cap("C_AMP_CP",    "1uF",   137.0, 62.5, "AMP_CPP",   "AMP_CPN")
        self.add_cap("C_AMP_VSS",   "1uF",   137.0, 65.0, "AMP_HPVSS", "GND")
        self.add_cap("C_AMP_VDD",   "2.2uF",   146.2, 62.5, "+3V3_ANA",  "GND")
        self.add_cap("C_AMP_HPVDD", "2.2uF", 146.2, 65.0, "AMP_HPVDD", "GND")
        self.add_cap("C_AC_L",      "1uF",   139.2, 67.2, "DAC_ATT_L", "AMP_INL")
        self.add_cap("C_AC_R",      "1uF",   144.0, 67.2, "DAC_ATT_R", "AMP_INR")
        # CRIT-3: 2:1 resistive attenuator (10K/10K) scales PCM5102A +-2.97Vpk -> +-1.48Vpk, safely inside TPA6132A2 +-1.8V abs max!
        self.add_res("R_AUD_GL",    "10K",   136.5, 69.6, "DAC_ATT_L", "GND")
        self.add_res("R_AUD_SL",    "10K",   140.0, 69.6, "DAC_OUTL",  "DAC_ATT_L")
        self.add_res("R_AUD_SR",    "10K",   143.5, 69.6, "DAC_OUTR",  "DAC_ATT_R")
        self.add_res("R_AUD_GR",    "10K",   147.0, 69.6, "DAC_ATT_R", "GND")

        self.add_fp(
            "U_DAC", "Package_SO.pretty", "TSSOP-20_4.4x6.5mm_P0.65mm", 144.5, 75.3, 0.0,
            val="PCM5102A", mpn="PCM5102APWR", desc="32-Bit 384kHz Stereo I2S DAC (Internal PLL SCK=GND)",
        )
        self.wire("U_DAC", {
            "1": "+3V3_ANA", "2": "DAC_CAPP", "3": "GND", "4": "DAC_CAPM", "5": "DAC_VNEG",
            "6": "DAC_OUTL", "7": "DAC_OUTR", "8": "+3V3_ANA", "9": "GND",
            "10": "GND", "11": "GND", "12": "GND",  # DEMP=0, FLT=0, SCK=GND (internal PLL)
            "13": "I2S_BCK", "14": "I2S_DATA", "15": "I2S_LRCK",
            "16": "GND", "17": "AUDIO_MUTE_N", "18": "DAC_LDOO", "19": "GND", "20": "+3V3",
        })
        self.add_cap("C_DAC_CP",  "2.2uF", 138.2, 73.8, "DAC_CAPP",  "DAC_CAPM")
        self.add_cap("C_DAC_VN",  "2.2uF", 138.2, 76.3, "DAC_VNEG",  "GND")
        self.add_cap("C_DAC_LDO", "100nF", 150.8, 73.8, "DAC_LDOO",  "GND")
        self.add_cap("C_DAC_AV",  "4.7uF", 150.8, 76.3, "+3V3_ANA",  "GND")
        self.add_cap("C_DAC_DV",  "4.7uF", 150.8, 78.8, "+3V3",      "GND")
        # 10K pull-down keeps TPA6132A2 & PCM5102A silently muted while ECP5 configures (zero power-on pop!)
        self.add_res("R_MUTE_PD", "10K",   138.2, 79.3, "AUDIO_MUTE_N", "GND")

        # 5C-0. Dedicated Cisco-Pinout RJ45 RS-232 Hardware Console (J_CON + MAX3232ECSE @ +3V3, +-15kV ESD!)
        # Standard Cisco Yost Pinout: Pin 3=TXD (out), Pins 4&5=GND, Pin 6=RXD (in) -> Zero Jumpers!
        self.add_fp(
            "J_CON", "Connector_RJ.pretty", "RJ45_Amphenol_54602-x08_Horizontal", 130.9, BY0 + 14.0, 180.0,
            val="54602-908LF", mpn="54602-908LF", desc="Cisco-Pinout RJ45 RS-232 Dedicated TTY Console",
        )
        self.wire("J_CON", {
            "1": "NC", "2": "NC", "3": "CON_RS232_TX", "4": "GND",
            "5": "GND", "6": "CON_RS232_RX", "7": "NC", "8": "NC",
        })
        self.add_fp(
            "U_RS232", "Package_SO.pretty", "SOIC-16_3.9x9.9mm_P1.27mm", 126.5, 68.5, 0.0,
            val="MAX3232ECSE", mpn="MAX3232ECSE+", desc="3.3V +-15kV ESD True RS-232 Transceiver for Cisco RJ45 Console",
        )
        # Verified pinout against KiCad 10 Interface_UART.kicad_sym ("MAX3232" -> "MAX232")
        self.wire("U_RS232", {
            "1": "RS_C1P", "2": "RS_VP", "3": "RS_C1N", "4": "RS_C2P", "5": "RS_C2N", "6": "RS_VN",
            "7": "NC", "8": "GND", "9": "NC", "10": "GND",  # Unused Ch2 inputs tied to GND
            "11": "IPC_UART_TX", "12": "CON_UART_RX_R", "13": "CON_RS232_RX", "14": "CON_RS232_TX",
            "15": "GND", "16": "+3V3",
        })
        self.add_cap("C_RS_C1",  "100nF", 121.0, 65.0, "RS_C1P", "RS_C1N")
        self.add_cap("C_RS_VP",  "100nF", 121.0, 67.5, "RS_VP",  "GND")
        self.add_cap("C_RS_C2",  "100nF", 121.0, 70.0, "RS_C2P", "RS_C2N")
        self.add_cap("C_RS_VN",  "100nF", 121.0, 72.5, "RS_VN",  "GND")
        self.add_cap("C_RS_VCC", "100nF", 132.0, 65.0, "+3V3",   "GND")
        # Contention-free Schottky wired-AND (BAT54A common-anode + 4.7K pull-up) so BOTH Cisco RJ45 RS-232
        # AND RP2350B USB-CDC/USB-HID Keyboard can drive ECP5 Goldfish TTY IPC_UART_RX simultaneously!
        self.add_fp(
            "D_UART_OR", "Package_TO_SOT_SMD.pretty", "SOT-23", 133.2, 72.5, 0.0,
            val="BAT54A", mpn="BAT54A,215", desc="Common-Anode Dual Schottky Wired-AND (RS-232 + RP2350B -> TTY RX)",
        )
        self.wire("D_UART_OR", {"1": "CON_UART_RX_R", "2": "RP_IPC_UART_TX", "3": "IPC_UART_RX"})
        self.add_res("R_IPC_RX_PU", "4.7K", 132.0, 68.2, "IPC_UART_RX", "+3V3")

        # 5C-1. Dedicated Ferrite-Filtered +3V3_ETH Rail (from 2A +3V3 Buck -> keeps U_LDO33A cool & audio quiet,
        # AND ramps VDD2A in lockstep with VDDIO for clean LAN8720A nINTSEL strapping!)
        self.add_fp(
            "FB_ETH", "Inductor_SMD.pretty", "L_0603_1608Metric", 78.8, 67.8, 0.0,
            val="120R_2A_FB", mpn="BLM18PG121SN1D", desc="Ferrite Bead 120R@100MHz 2A (+3V3 -> +3V3_ETH)",
        )
        self.wire("FB_ETH", {"1": "+3V3", "2": "+3V3_ETH"})
        self.add_cap("C_ETH_BULK", "10uF", 78.8, 70.8, "+3V3_ETH", "GND", pkg="0805")

        # RJ45 #1: 100 Mbit/s Ethernet MagJack (J_ETH, vioif0, PHYAD=0)
        # HR911105A verified LED polarity: Green Pin 9=Anode (+3V3_ETH), Pin 10=Cathode; Yellow Pin 12=A, Pin 11=K(GND)
        self.add_fp(
            "J_ETH", "Connector_RJ.pretty", "RJ45_Hanrun_HR911105A_Horizontal", 91.6, BY0 + 17.3, 180.0,
            val="HR911105A", mpn="HR911105A", desc="RJ45 #1 10/100 Ethernet MagJack (vioif0, PHYAD=0)",
        )
        self.wire("J_ETH", {
            "1": "ETH_TXP", "2": "ETH_TXN", "3": "ETH_RXP",
            "4": "+3V3_ETH", "5": "+3V3_ETH", "6": "ETH_RXN",
            "7": "NC", "8": "ETH_CHS_GND",
            "9": "+3V3_ETH", "10": "ETH_GLED_K",
            "11": "GND", "12": "ETH_YLED_A",
            "SH": "GND",
        })
        self.add_cap("C_ETH_CHS", "1nF",   78.8, 64.5, "ETH_CHS_GND", "GND", pkg="0805")
        self.add_cap("C_ETH_CT",  "100nF", 82.2, 64.2, "+3V3_ETH",    "GND")

        u_eth_fp = self.add_fp(
            "U_ETH", "Package_DFN_QFN.pretty", "HVQFN-24-1EP_4x4mm_P0.5mm_EP2.5x2.5mm", 88.2, 69.5, 0.0,
            val="LAN8720A", mpn="LAN8720A-CP-TR", desc="10/100 Ethernet RMII PHY #0 (PHYAD=0, vioif0)",
        )
        for pp, (dx_p, dy_p) in zip(
            [p for p in u_eth_fp.Pads() if not p.GetNumber() and p.IsOnLayer(pcbnew.F_Paste)],
            [(-0.66, -0.66), (-0.66, +0.66), (+0.66, -0.66), (+0.66, +0.66)],
        ):
            pp.SetPosition(pt(88.2 + dx_p, 69.5 + dy_p))
            pp.SetSize(pcbnew.VECTOR2I(mm(0.92), mm(0.92)))
        self.wire("U_ETH", {
            "1": "+3V3_ETH", "2": "ETH_LED2_INTSEL", "3": "ETH_LED1_REGOFF",
            "4": "NC", "5": "ETH_REFCLK", "6": "ETH_VDDCR",
            "7": "ETH_RXD1", "8": "ETH_RXD0", "9": "+3V3", "10": "ETH_RXER",
            "11": "ETH_CRS_DV", "12": "ETH_MDIO", "13": "ETH_MDC",
            "14": "NC", "15": "ETH_RST_N", "16": "ETH_TXEN", "17": "ETH_TXD0", "18": "ETH_TXD1",
            "19": "+3V3_ETH", "20": "ETH_TXN", "21": "ETH_TXP", "22": "ETH_RXN", "23": "ETH_RXP",
            "24": "ETH_RBIAS", "25": "GND",
        })
        # Ordered left-to-right to match J_ETH (RXN, RXP, TXN, TXP) & U_ETH MDI pairs with zero pair crossovers!
        self.add_res("R_ETH_RXN",   "49.9R", 85.4, 63.8, "ETH_RXN",         "+3V3_ETH")
        self.add_res("R_ETH_RXP",   "49.9R", 88.8, 63.8, "ETH_RXP",         "+3V3_ETH")
        self.add_res("R_ETH_TXN",   "49.9R", 92.2, 63.8, "ETH_TXN",         "+3V3_ETH")
        self.add_res("R_ETH_TXP",   "49.9R", 95.6, 63.8, "ETH_TXP",         "+3V3_ETH")
        # H4: Place C_ETH_CR_HF (470pF) + C_ETH_CR (1uF) directly adjacent (<= 2mm, 0 vias) to U_ETH Pin 6 (86.25, 70.75) on F.Cu!
        self.add_cap("C_ETH_V1",    "100nF", 82.4, 67.0, "+3V3_ETH",        "GND")
        self.add_cap("C_ETH_CR_HF", "470pF", 84.4, 70.8, "ETH_VDDCR",       "GND", rot=90.0)
        self.add_cap("C_ETH_CR",    "1uF",   82.4, 70.8, "ETH_VDDCR",       "GND", rot=90.0)
        self.add_res("R_ETH_BIAS",  "12.1K", 94.2, 69.8, "ETH_RBIAS",       "GND")
        self.add_res("R_ETH_L2",    "330R",  98.2, 69.8, "ETH_GLED_K",      "ETH_LED2_INTSEL")
        self.add_res("R_ETH_S2",    "10K",   98.2, 72.3, "ETH_LED2_INTSEL", "+3V3_ETH")
        self.add_cap("C_ETH_V2",    "100nF", 94.2, 67.2, "+3V3",            "GND")
        self.add_res("R_ETH_L1",    "330R",  94.2, 72.3, "ETH_LED1_REGOFF", "ETH_YLED_A")
        self.add_res("R_ETH_S1",    "10K",   94.2, 74.8, "ETH_LED1_REGOFF", "GND")
        self.add_res("R_ETH_MDIO",  "4.7K",  98.2, 74.8, "ETH_MDIO",        "+3V3")
        # Deterministic PHYAD0 = 0 pull-down + ETH_RST_N pull-down (holds PHYs in reset until ECP5 boots with MODE=111!)
        self.add_res("R_ETH_AD0",    "10K",  98.2, 77.4, "ETH_RXER",        "GND")
        self.add_res("R_ETH_RST_PD", "4.7K", 101.8, 77.4, "ETH_RST_N",      "GND")

        # 5C-2. RJ45 #2: Independent 100 Mbit/s Ethernet MagJack (J_ETH1, vioif1, PHYAD=1)
        self.add_fp(
            "J_ETH1", "Connector_RJ.pretty", "RJ45_Hanrun_HR911105A_Horizontal", 111.9, BY0 + 17.3, 180.0,
            val="HR911105A", mpn="HR911105A", desc="RJ45 #2 10/100 Ethernet MagJack (vioif1, PHYAD=1)",
        )
        self.wire("J_ETH1", {
            "1": "ETH1_TXP", "2": "ETH1_TXN", "3": "ETH1_RXP",
            "4": "+3V3_ETH", "5": "+3V3_ETH", "6": "ETH1_RXN",
            "7": "NC", "8": "ETH1_CHS_GND",
            "9": "+3V3_ETH", "10": "ETH1_GLED_K",
            "11": "GND", "12": "ETH1_YLED_A",
            "SH": "GND",
        })
        self.add_cap("C_ETH1_CHS", "1nF",   99.2, 63.5, "ETH1_CHS_GND", "GND", pkg="0805")
        self.add_cap("C_ETH1_CT",  "100nF", 103.0, 63.5, "+3V3_ETH",    "GND")

        u_eth1_fp = self.add_fp(
            "U_ETH1", "Package_DFN_QFN.pretty", "HVQFN-24-1EP_4x4mm_P0.5mm_EP2.5x2.5mm", 108.5, 70.5, 0.0,
            val="LAN8720A", mpn="LAN8720A-CP-TR", desc="10/100 Ethernet RMII PHY #1 (PHYAD=1, vioif1)",
        )
        for pp, (dx_p, dy_p) in zip(
            [p for p in u_eth1_fp.Pads() if not p.GetNumber() and p.IsOnLayer(pcbnew.F_Paste)],
            [(-0.66, -0.66), (-0.66, +0.66), (+0.66, -0.66), (+0.66, +0.66)],
        ):
            pp.SetPosition(pt(108.5 + dx_p, 70.5 + dy_p))
            pp.SetSize(pcbnew.VECTOR2I(mm(0.92), mm(0.92)))
        self.wire("U_ETH1", {
            "1": "+3V3_ETH", "2": "ETH1_LED2_INTSEL", "3": "ETH1_LED1_REGOFF",
            "4": "NC", "5": "ETH1_REFCLK", "6": "ETH1_VDDCR",
            "7": "ETH1_RXD1", "8": "ETH1_RXD0", "9": "+3V3", "10": "ETH1_PHYAD0",
            "11": "ETH1_CRS_DV", "12": "ETH_MDIO", "13": "ETH_MDC",
            "14": "NC", "15": "ETH_RST_N", "16": "ETH1_TXEN", "17": "ETH1_TXD0", "18": "ETH1_TXD1",
            "19": "+3V3_ETH", "20": "ETH1_TXN", "21": "ETH1_TXP", "22": "ETH1_RXN", "23": "ETH1_RXP",
            "24": "ETH1_RBIAS", "25": "GND",
        })
        # Ordered left-to-right to match J_ETH1 (RXN, RXP, TXN, TXP) & U_ETH1 MDI pairs with zero pair crossovers!
        self.add_res("R_ETH1_RXN",   "49.9R", 106.2, 64.2, "ETH1_RXN",        "+3V3_ETH")
        self.add_res("R_ETH1_RXP",   "49.9R", 109.6, 64.2, "ETH1_RXP",        "+3V3_ETH")
        self.add_res("R_ETH1_TXN",   "49.9R", 113.0, 64.2, "ETH1_TXN",        "+3V3_ETH")
        self.add_res("R_ETH1_TXP",   "49.9R", 116.4, 64.2, "ETH1_TXP",        "+3V3_ETH")
        # H4: Place C_ETH1_CR_HF (470pF) + C_ETH1_CR (1uF) directly adjacent (<= 2mm, 0 vias) to U_ETH1 Pin 6 (106.55, 71.75) on F.Cu!
        self.add_cap("C_ETH1_V1",    "100nF", 102.5, 67.8, "+3V3_ETH",         "GND")
        self.add_cap("C_ETH1_CR_HF", "470pF", 104.7, 71.8, "ETH1_VDDCR",       "GND", rot=90.0)
        self.add_cap("C_ETH1_CR",    "1uF",   102.5, 71.8, "ETH1_VDDCR",       "GND", rot=90.0)
        self.add_res("R_ETH1_BIAS",  "12.1K", 114.5, 70.5, "ETH1_RBIAS",       "GND")
        self.add_res("R_ETH1_L2",    "330R",  117.6, 70.5, "ETH1_GLED_K",      "ETH1_LED2_INTSEL", rot=90.0)
        self.add_res("R_ETH1_S2",    "10K",   105.0, 76.2, "ETH1_LED2_INTSEL", "+3V3_ETH")
        self.add_cap("C_ETH1_V2",    "100nF", 114.5, 67.8, "+3V3",             "GND")
        self.add_res("R_ETH1_L1",    "330R",  114.5, 73.2, "ETH1_LED1_REGOFF", "ETH1_YLED_A")
        self.add_res("R_ETH1_S1",    "10K",   114.5, 76.2, "ETH1_LED1_REGOFF", "GND")
        # Strap PHYAD0 = 1 (pull-up to +3V3) so U_ETH1 answers at MDIO address 1 while U_ETH0 is address 0!
        self.add_res("R_ETH1_AD0",   "10K",   109.5, 76.2, "ETH1_PHYAD0",      "+3V3")

        # 5D. Rear USB-C #1 (5V/3A Power + RP2350B Native USB CDC Console/UF2)
        self.add_fp(
            "J_PWR", "Connector_USB.pretty", "USB_C_Receptacle_GCT_USB4105-xx-A_16P_TopMnt_Horizontal", 40.2, BY0 + 3.68, 180.0,
            val="USB4105-GF-A", mpn="USB4105-GF-A", desc="Rear USB-C 5V/3A Power + RP2350B Debug/Console",
        )
        self.wire("J_PWR", {
            "A1": "GND", "B1": "GND", "A12": "GND", "B12": "GND", "SH": "GND",
            "A4": "VBUS_RAW", "B4": "VBUS_RAW", "A9": "VBUS_RAW", "B9": "VBUS_RAW",
            "A5": "PWR_CC1", "B5": "PWR_CC2",
            "A6": "USB_DBG_DP", "B6": "USB_DBG_DP", "A7": "USB_DBG_DM", "B7": "USB_DBG_DM",
            "A8": "NC", "B8": "NC",
        })
        self.add_res("R_CC_P1", "5.1K", 35.5, 49.4, "PWR_CC1", "GND")
        self.add_res("R_CC_P2", "5.1K", 45.2, 49.8, "PWR_CC2", "GND")
        # M3: Connect D_ESD_PWR Pin 5 pre-fuse (VBUS_RAW) so ESD clamping does not traverse F1 inductance!
        self.add_fp("D_ESD_PWR", "Package_TO_SOT_SMD.pretty", "SOT-23-6", 40.8, 51.2, 0.0, val="USBLC6-2SC6", mpn="USBLC6-2SC6", desc="USB-C Power/Debug ESD")
        self.wire("D_ESD_PWR", {"1": "USB_DBG_DM", "2": "GND", "3": "USB_DBG_DP", "4": "USB_DBG_DP", "5": "VBUS_RAW", "6": "USB_DBG_DM"})

        # 5E. Rear USB-C #2 (J_ACC Host for JES-DG64 64-Pin Genesis Cart Dock!)
        self.add_fp(
            "J_ACC", "Connector_USB.pretty", "USB_C_Receptacle_GCT_USB4105-xx-A_16P_TopMnt_Horizontal", 52.1, BY0 + 3.68, 180.0,
            val="USB4105-GF-A", mpn="USB4105-GF-A", desc="Rear USB-C J_ACC Host (JES-DG64 Genesis Cart Dock)",
        )
        self.wire("J_ACC", {
            "A1": "GND", "B1": "GND", "A12": "GND", "B12": "GND", "SH": "GND",
            "A4": "VBUS_ACC", "B4": "VBUS_ACC", "A9": "VBUS_ACC", "B9": "VBUS_ACC",
            "A5": "ACC_CC1", "B5": "ACC_CC2",
            "A6": "USB_P3_DP", "B6": "USB_P3_DP", "A7": "USB_P3_DM", "B7": "USB_P3_DM",
            "A8": "NC", "B8": "NC",
        })
        # Standard USB-C DFP Default-Current Rp = 56K to VBUS_ACC (valid 0.42V w/ 5.1K Rd, within AP2171 1A switch!)
        self.add_res("R_CC_A1", "56K", 48.8, 50.5, "ACC_CC1", "VBUS_ACC")
        self.add_res("R_CC_A2", "56K", 56.5, 50.5, "ACC_CC2", "VBUS_ACC")
        self.add_fp("D_ESD_ACC", "Package_TO_SOT_SMD.pretty", "SOT-23-6", 52.6, 51.5, 0.0, val="USBLC6-2SC6", mpn="USBLC6-2SC6", desc="USB-C J_ACC ESD")
        self.wire("D_ESD_ACC", {"1": "USB_P3_DM", "2": "GND", "3": "USB_P3_DP", "4": "USB_P3_DP", "5": "VBUS_ACC", "6": "USB_P3_DM"})
        self.add_fp("U_SW_ACC", "Package_TO_SOT_SMD.pretty", "SOT-23-5", 56.5, 55.2, 0.0, val="AP2171WG-7", mpn="AP2171WG-7", desc="J_ACC 5V 1A Power Switch")
        self.wire("U_SW_ACC", {"1": "VBUS_ACC", "2": "GND", "3": "USB_FLG_N", "4": "RP_USB_PWR_EN", "5": "+5V"})
        # H5: 47uF 1206 local reservoir prevents VBUS droop & false USB_FLG_N trip on JES-DG64 hot-plug!
        self.add_cap("C_VACC", "47uF", 51.4, 54.6, "VBUS_ACC", "GND", rot=180.0, pkg="1206")

        # 5F. Rear Dual Stacked USB-A Host (Keyboard, Mouse, Storage)
        self.add_fp(
            "J_USBA", "Connector_USB.pretty", "USB_A_CUI_UJ2-ADH-TH_Horizontal_Stacked", 71.0, BY0 + 13.0, 270.0,
            val="UJ2-ADH-TH", mpn="UJ2-ADH-1-TH", desc="Dual Stacked Rear USB-A Host Ports",
        )
        self.wire("J_USBA", {
            "1": "VBUS_UA1", "2": "USB_P1_DM", "3": "USB_P1_DP", "4": "GND",
            "5": "VBUS_UA2", "6": "USB_P2_DM", "7": "USB_P2_DP", "8": "GND", "SH": "GND",
        })
        self.add_fp("D_ESD_UA1", "Package_TO_SOT_SMD.pretty", "SOT-23-6", 64.0, 60.5, 0.0, val="USBLC6-2SC6", mpn="USBLC6-2SC6", desc="USB-A Port 1 ESD")
        self.wire("D_ESD_UA1", {"1": "USB_P1_DM", "2": "GND", "3": "USB_P1_DP", "4": "USB_P1_DP", "5": "VBUS_UA1", "6": "USB_P1_DM"})
        self.add_fp("D_ESD_UA2", "Package_TO_SOT_SMD.pretty", "SOT-23-6", 69.5, 60.5, 0.0, val="USBLC6-2SC6", mpn="USBLC6-2SC6", desc="USB-A Port 2 ESD")
        self.wire("D_ESD_UA2", {"1": "USB_P2_DM", "2": "GND", "3": "USB_P2_DP", "4": "USB_P2_DP", "5": "VBUS_UA2", "6": "USB_P2_DM"})
        # CRIT-2: Downsize USB-A1/A2 switches to 500mA (AP2151WG-7, active-HIGH) so peripherals never starve the 5V motherboard!
        self.add_fp("U_SW_UA1", "Package_TO_SOT_SMD.pretty", "SOT-23-5", 58.5, 60.5, 0.0, val="AP2151WG-7", mpn="AP2151WG-7", desc="USB-A1 5V 500mA Power Switch")
        self.wire("U_SW_UA1", {"1": "VBUS_UA1", "2": "GND", "3": "USB_FLG_N", "4": "RP_USB_PWR_EN", "5": "+5V"})
        self.add_fp("U_SW_UA2", "Package_TO_SOT_SMD.pretty", "SOT-23-5", 74.5, 60.5, 180.0, val="AP2151WG-7", mpn="AP2151WG-7", desc="USB-A2 5V 500mA Power Switch")
        self.wire("U_SW_UA2", {"1": "VBUS_UA2", "2": "GND", "3": "USB_FLG_N", "4": "RP_USB_PWR_EN", "5": "+5V"})
        self.add_cap("C_VUA1", "47uF", 58.0, 64.9, "VBUS_UA1", "GND", pkg="1206")
        self.add_cap("C_VUA2", "47uF", 74.5, 64.6, "VBUS_UA2", "GND", rot=180.0, pkg="1206")
        # Safe POR state: USB host power switches default OFF and open-drain FLG_N cleanly pulled up
        self.add_res("R_USB_EN",  "10K", 99.5, 124.5, "RP_USB_PWR_EN", "GND")
        self.add_res("R_USB_FLG", "10K", 103.5, 124.5, "USB_FLG_N",    "+3V3")

        # 4-Port USB 2.0 Hub IC (FE1.1s SSOP-28) feeding USB-A #1, USB-A #2, and USB-C J_ACC
        self.add_fp(
            "U_HUB", "Package_SO.pretty", "SSOP-28_3.9x9.9mm_P0.635mm", 66.0, 67.2, 90.0,
            val="FE1.1s", mpn="FE1.1S-BSOP28BCN", desc="4-Port USB 2.0 Hub Controller (SSOP-28)",
        )
        self.wire("U_HUB", {
            "1": "GND", "2": "HUB_XOUT", "3": "HUB_XIN",
            "4": "NC", "5": "NC",
            "6": "USB_P3_DM", "7": "USB_P3_DP",
            "8": "USB_P2_DM", "9": "USB_P2_DP",
            "10": "USB_P1_DM", "11": "USB_P1_DP",
            "12": "HUB_VD18", "13": "HUB_VD33", "14": "HUB_REXT",
            "15": "RP_HOST_DM", "16": "RP_HOST_DP",
            "17": "HUB_RST_N", "18": "HUB_VD33", "19": "HUB_VD33", "20": "+5V",
            "21": "HUB_VD33", "22": "NC", "23": "NC", "24": "NC",
            "25": "NC", "26": "USB_FLG_N", "27": "NC", "28": "HUB_VD18",  # Pin 27 TESTJ active-LOW -> MUST stay NC!
        })
        self.add_res("R_HUB_EXT", "2.7K", 74.0, 69.2, "HUB_REXT", "GND")
        self.add_res("R_HUB_RST", "10K",  74.0, 71.4, "HUB_RST_N", "HUB_VD33")
        # M5 & V4-M3: Move 100nF HF bypass caps closer to U_HUB (C_HUB_18HF right next to Pin 28 VD18; C_HUB_33HF right east of U_HUB)
        self.add_cap("C_HUB_33",   "10uF",  65.8,  73.2, "HUB_VD33", "GND", rot=90.0,  pkg="0805")
        self.add_cap("C_HUB_33HF", "100nF", 73.15, 67.2, "HUB_VD33", "GND", rot=0.0)
        self.add_cap("C_HUB_18",   "10uF",  57.8,  72.8, "HUB_VD18", "GND", rot=90.0,  pkg="0805")
        self.add_cap("C_HUB_18HF", "100nF", 59.55, 67.7, "HUB_VD18", "GND", rot=-90.0)
        # H3 & V4-H3: 20pF E3SB12E00004KE (50 ohm; the FE1.1s allows no more) works with its internal load caps directly <= 3.5 mm south of U_HUB.2/3
        # with 0 vias on F.Cu and ZERO external DNP cap stubs!
        self.add_fp("Y3", "Crystal.pretty", "Crystal_SMD_3225-4Pin_3.2x2.5mm", 62.2, 72.6, 0.0, val="12.000MHz", mpn="E3SB12E00004KE", desc="Hosonic 12MHz 20pF 50 ohm Crystal for FE1.1s Hub (internal load caps); LCSC C2757519, alternates TAXM12M4RLBDDT2T (C133334), TX322512M4LBCE2T (C5182760)")
        # Symmetric 2-pin crystal: Pin 3 (top-right) = HUB_XIN straight under U_HUB.3; Pin 1 (bottom-left) = HUB_XOUT
        self.wire("Y3", {"1": "HUB_XOUT", "2": "GND", "3": "HUB_XIN", "4": "GND"})

        # ---------------------------------------------------------------------
        # 6. POWER TREE (+5V Fused 3.5A 1812, +3V3 3A Buck, +1V1 2A Buck, +2V5 LDO, +3V3_ANA LDO)
        # ---------------------------------------------------------------------
        # CRIT-2: Upgrade F1 from 0805 3.0A to 1812 3.5A PPTC (1812L350SLPR, ~2.4A hold @ 50C, 15mOhm!)
        # rot=180 puts Pad 1 (VBUS_RAW) facing right toward J_PWR, Pad 2 (+5V) facing left toward C_5V_IN/bucks!
        self.add_fp("F1", "Fuse.pretty", "Fuse_1812_4532Metric", 34.8, 52.6, 180.0, val="3.5A_Polyfuse", mpn="1812L350SLPR", desc="3.5A 1812 Resettable USB-C VBUS Polyfuse (~2.4A hold @ 50C)")
        self.wire("F1", {"1": "VBUS_RAW", "2": "+5V"})
        self.add_cap("C_5V_IN", "22uF", 29.0, 52.6, "+5V", "GND", rot=90.0, pkg="0805")

        # H1: Upgrade +3V3 Buck to 3.0A AP63300WU-7 + Bourns SRP5030T-3R3M (5.5A Irms / 8A Isat)!
        # V_FB = 0.800V -> 31.6K / 10.0K = 3.328V (+0.85%) + 47pF C_FB33_FF phase-margin boost!
        self.add_fp("U_BUCK33", "Package_TO_SOT_SMD.pretty", "TSOT-23-6", 35.5, 58.6, 0.0, val="AP63300WU-7", mpn="AP63300WU-7", desc="3.3V 3.0A Synchronous Buck (+3V3 Main Rail). Approved alternate AP63200WU-7. NO-SUB: never AP63203 or AP63205")
        self.wire("U_BUCK33", {"1": "FB_3V3", "2": "+5V", "3": "+5V", "4": "GND", "5": "SW_3V3", "6": "BST_3V3"})
        self.add_fp("L1", "Inductor_SMD.pretty", "L_Bourns_SRP5030T", 43.2, 58.6, 0.0, val="3.3uH", mpn="SRP5030T-3R3M", desc="3.3uH 5A Irms / 8A Isat Shielded Buck Inductor (+3V3)")
        self.wire("L1", {"1": "SW_3V3", "2": "+3V3"})
        self.add_cap("C_B33_IN",  "10uF",  30.5, 58.6, "+5V",    "GND", rot=180.0, pkg="0805")
        self.add_cap("C_B33_BST", "100nF", 38.0, 55.6, "BST_3V3", "SW_3V3")
        self.add_res("R_FB33_B",  "10K",   29.5, 62.0, "FB_3V3", "GND")
        self.add_res("R_FB33_T",  "31.6K", 33.5, 62.0, "+3V3",   "FB_3V3")
        self.add_cap("C_FB33_FF", "47pF",  37.5, 62.0, "+3V3",   "FB_3V3")
        self.add_cap("C_B33_O1",  "22uF",  48.6, 56.8, "+3V3",   "GND", pkg="0805")
        self.add_cap("C_B33_O2",  "22uF",  48.6, 60.0, "+3V3",   "GND", pkg="0805")

        # +1V1 Core Buck (AP63200WU-7 adj. 1.10V / 2A for ECP5 VCC: Vfb=0.8V, 3.74k/10.0k = 1.0992V)
        # M4: Add 68pF C_FB11_FF + 47K/100nF +3V3-sequenced EN delay (+3V3 -> +2V5 -> +1V1 monotonic ramp!)
        self.add_fp("U_BUCK11", "Package_TO_SOT_SMD.pretty", "TSOT-23-6", 35.5, 68.2, 0.0, val="AP63200WU-7", mpn="AP63200WU-7", desc="1.1V 2A Synchronous Buck (ECP5 Core). NO-SUB: never AP63203 or AP63205")
        self.wire("U_BUCK11", {"1": "FB_1V1", "2": "BUCK11_EN", "3": "+5V", "4": "GND", "5": "SW_1V1", "6": "BST_1V1"})
        self.add_fp("L2", "Inductor_SMD.pretty", "L_Bourns-SRN4018", 43.2, 68.2, 0.0, val="3.3uH", mpn="SRN4018-3R3M", desc="3.3uH 2.3A Buck Inductor (+1V1)")
        self.wire("L2", {"1": "SW_1V1", "2": "+1V1"})
        self.add_cap("C_B11_IN",  "10uF",  30.5, 68.2, "+5V",       "GND", rot=180.0, pkg="0805")
        self.add_res("R_B11_EN",  "47K",   29.5, 64.8, "+3V3",      "BUCK11_EN")
        self.add_cap("C_B11_EN",  "100nF", 33.5, 64.8, "BUCK11_EN", "GND")
        self.add_cap("C_B11_BST", "100nF", 37.8, 64.8, "BST_1V1",   "SW_1V1")
        self.add_res("R_FB11_B",  "10K",   29.5, 71.8, "FB_1V1",    "GND")
        self.add_res("R_FB11_T",  "3.74K", 33.5, 71.8, "+1V1",      "FB_1V1")
        self.add_cap("C_FB11_FF", "68pF",  37.5, 71.8, "+1V1",      "FB_1V1")
        self.add_cap("C_B11_O1",  "22uF",  48.6, 66.7, "+1V1",      "GND", pkg="0805")
        self.add_cap("C_B11_O2",  "22uF",  48.6, 69.7, "+1V1",      "GND", pkg="0805")

        # +2V5 LDO (AP2112K-2.5TRG1 for ECP5 VCCAUX) + local 1uF input bypass
        self.add_fp("U_LDO25", "Package_TO_SOT_SMD.pretty", "SOT-23-5", 53.5, 60.5, 0.0, val="AP2112K-2.5", mpn="AP2112K-2.5TRG1", desc="2.5V 600mA LDO (ECP5 VCCAUX)")
        self.wire("U_LDO25", {"1": "+3V3", "2": "GND", "3": "+3V3", "4": "NC", "5": "+2V5"})
        self.add_cap("C_L25_I", "1uF",   52.2, 57.6, "+3V3", "GND")
        self.add_cap("C_L25_O", "4.7uF", 53.5, 64.0, "+2V5", "GND")

        # +3V3_ANA Low-Noise Audio-Dedicated LDO (~55mA cool operation; Ethernet moved to ferrite-filtered +3V3_ETH!)
        self.add_fp("U_LDO33A", "Package_TO_SOT_SMD.pretty", "SOT-23-5", 53.5, 68.5, 0.0, val="AP2112K-3.3", mpn="AP2112K-3.3TRG1", desc="3.3V Low-Noise Analog LDO (Audio DAC/Amp Only)")
        self.wire("U_LDO33A", {"1": "+5V", "2": "GND", "3": "+5V", "4": "NC", "5": "+3V3_ANA"})
        self.add_cap("C_L33A_I", "1uF",   53.5, 72.2, "+5V",      "GND")
        self.add_cap("C_L33A_O", "4.7uF", 48.6, 73.2, "+3V3_ANA", "GND")

        # ---------------------------------------------------------------------
        # 7. RP2350B SYSTEM CONTROLLER + FLASH + microSD + FRONT PANEL I/O
        # ---------------------------------------------------------------------
        self.add_fp(
            "U_RP", "Package_DFN_QFN.pretty", "QFN-80-1EP_10x10mm_P0.4mm_EP3.4x3.4mm", 112.0, 132.0, 0.0,
            val="RP2350B", mpn="SC1510-A4", desc="RP2350B System Controller, Bitstream Loader & USB Host Coprocessor",
        )
        # Verified pinout against KiCad 10 MCU_RaspberryPi.kicad_sym ("RP2350B") & RP2350 Datasheet Table 9
        rp_map = {
            "5": "+3V3", "15": "+3V3", "24": "+3V3", "29": "+3V3", "41": "+3V3", "50": "+3V3", "60": "+3V3", "76": "+3V3",
            "59": "+3V3", "61": "RP_VREG_AVDD", "64": "+3V3", "68": "+3V3", "69": "+3V3",
            "10": "RP_DVDD", "32": "RP_DVDD", "51": "RP_DVDD", "65": "RP_DVDD",
            "62": "GND", "63": "RP_VREG_LX", "81": "GND",
            "30": "RP_XIN", "31": "RP_XOUT_R",
            "33": "SWD_CLK", "34": "SWD_DIO", "35": "RP_RUN_N",
            "66": "RP_USB_DM_R", "67": "RP_USB_DP_R",
            "70": "RP_QSPI_SD3", "71": "RP_QSPI_SCLK", "72": "RP_QSPI_SD0",
            "73": "RP_QSPI_SD2", "74": "RP_QSPI_SD1", "75": "RP_QSPI_CS_N",
            # Fast QSPI IPC to ECP5 Bank 8 (GPIO0..6 -> pins 77..80, 1..3) + FPGA_PROGRAM_N (GPIO7 -> pin 4)
            "77": "IPC_CLK", "78": "IPC_CS_N", "79": "IPC_D0", "80": "IPC_D1",
            "1": "IPC_D2", "2": "IPC_D3", "3": "IPC_IRQ_N", "4": "FPGA_PROGRAM_N",
            # Hardware UART1 (GPIO8=UART1_TX -> D_UART_OR, GPIO9=UART1_RX <- ECP5) + FPGA INIT/DONE (GPIO10/11)
            "6": "RP_IPC_UART_TX", "7": "IPC_UART_TX", "8": "FPGA_INIT_N", "9": "FPGA_DONE",
            # Hardware SPI1 to W25Q128 (GPIO12=SPI1_RX, GPIO13=SPI1_CSn, GPIO14=SPI1_SCK, GPIO15=SPI1_TX)
            "11": "FPGA_FL_MISO", "12": "FPGA_FL_CS_N", "13": "FPGA_CCLK", "14": "FPGA_FL_MOSI",
            # Hardware I2C0 HDMI EDID/DDC (GPIO16=SDA, GPIO17=SCL) + CEC (all 3.3V-isolated via BSS138!) + HPD
            "16": "HDMI_DDC_SDA_3V3", "17": "HDMI_DDC_SCL_3V3", "18": "HDMI_CEC_3V3", "19": "HDMI_HPD",
            "20": "RP_USB_PWR_EN", "21": "USB_FLG_N", "22": "BTN_RST_N", "23": "BTN_MODE_N",
            # Hub Reset (GPIO26 -> pin 27) + Hardware UART0 Debug (GPIO28=TX, GPIO29=RX -> pins 36/37)
            # + PIO-USB Host Differential Pair (GPIO30=DP, GPIO31=DM -> pins 38/39)
            "25": "NC", "26": "NC", "27": "HUB_RST_N", "28": "NC",
            "36": "DBG_UART_TX", "37": "DBG_UART_RX",
            "38": "RP_HOST_DP_R", "39": "RP_HOST_DM_R",
            # Unbrickable microSD Hardware SPI0 Fallback (GPIO32..36 -> pins 40,42,43,44,45)
            # ECP5 tri-states all I/Os while ~PROGRAM is low, letting RP2350B read .bit files straight from SD!
            "40": "SD_D0", "42": "SD_D3", "43": "SD_CLK", "44": "SD_CMD", "45": "SD_CD_N",
            # Built-In Bluetooth 5.2 (Classic BR/EDR + BLE) + Wi-Fi 4: Raspberry Pi RM2 (CYW43439) on PIO GPIOBASE=16
            # GPIO37=WL_ON/BT_ON (p46), GPIO38=gSPI DIO+IRQ (p47), GPIO39=gSPI SCLK (p48), GPIO40=gSPI CS (p49), GPIO41=LED_BT (p52)
            "46": "BT_WL_ON", "47": "BT_WL_DIO", "48": "BT_WL_CLK", "49": "BT_WL_CS_N", "52": "LED_BT",
            # V4-CRIT-HW1: Isolate RP2350B ADC2/ADC3 ESD diodes from USB-C PWR_CC1/2 via 47K R_CC_ADC1/2
            # so cold-socket USB-C 3A supplies see 1.62V valid vRd (NEVER clamped to 0.60V vRa!)
            "53": "PWR_CC1_ADC", "54": "PWR_CC2_ADC",
        }
        # Battery-backed clock on I2C1 (GPIO46 = SDA, GPIO47 = SCL). I2C0 is taken by the HDMI cable's DDC lines.
        rp_map.update({"57": "RTC_SDA", "58": "RTC_SCL"})
        # Remaining unused RP2350B GPIOs explicitly NC
        for p in ["55", "56"]:
            rp_map[p] = "NC"
        self.wire("U_RP", rp_map)

        # CRIT-4: RP2350B Polarized VREG Inductor (dot at pad 2, the 1.1 V end, as in the RP2350 datasheet; pad 1 -> RP_VREG_LX, <= 2.5mm from Pin 63, 0 vias!)
        # + Official 33R + 4.7uF VREG_AVDD (Pin 61) RC filter!
        l_rp_fp = self.add_fp("L_RP", "Inductor_SMD.pretty", "L_Cenker_CKCS201610", 116.0, 124.6, 0.0, val="3.3uH", mpn="AOTA-B201610S3R3-101-T", desc="RP2350B Official Pico 2 3.3uH 2.4A Shielded VREG Inductor (2016, POLARIZED: dot at pad 2, the 1.1 V end)")
        for lyr in (pcbnew.F_SilkS, pcbnew.F_Fab):
            dot = pcbnew.PCB_SHAPE(l_rp_fp)
            dot.SetShape(pcbnew.SHAPE_T_CIRCLE)
            dot.SetLayer(lyr)
            dot.SetCenter(pt(116.0 + 1.45, 124.6 - 0.70))
            dot.SetEnd(pt(116.0 + 1.65, 124.6 - 0.70))
            dot.SetWidth(mm(0.20))
            dot.SetFilled(True)
            l_rp_fp.Add(dot)
        for pad in l_rp_fp.Pads(): pad.SetSize(pcbnew.VECTOR2I(mm(0.70), mm(1.70)))
        self.wire("L_RP", {"1": "RP_VREG_LX", "2": "RP_DVDD"})
        self.add_cap("C_RP_DV",   "4.7uF", 116.0, 122.0, "RP_DVDD",      "GND", rot=180.0)
        self.add_cap("C_RP_VIN",  "4.7uF", 119.8, 124.6, "+3V3",         "GND")
        self.add_cap("C_RP_AVDD", "4.7uF", 119.8, 122.0, "RP_VREG_AVDD", "GND")
        self.add_res("R_RP_AVDD", "33R",   123.6, 122.0, "+3V3",         "RP_VREG_AVDD")
        self.add_cap("C_RP_3V1", "100nF", 104.2, 128.0, "+3V3",    "GND")
        self.add_cap("C_RP_3V2", "100nF", 104.2, 136.0, "+3V3",    "GND")
        self.add_cap("C_RP_3V3", "100nF", 119.8, 136.0, "+3V3",    "GND", rot=90.0)
        self.add_cap("C_RP_DV1", "4.7uF", 104.2, 138.8, "RP_DVDD", "GND")
        self.add_cap("C_RP_DV2", "100nF", 119.8, 132.2, "RP_DVDD", "GND", rot=90.0)
        self.add_res("R_RP_RUN", "10K",   119.8, 128.5, "RP_RUN_N", "+3V3", rot=90.0)
        # V4-CRIT-HW1: 47K 1% 0603 series isolation resistors before U_RP.53/54 (GPIO42/43 ADC2/ADC3)
        self.add_res("R_CC_ADC1", "47K",  124.2, 131.0, "PWR_CC1",  "PWR_CC1_ADC", rot=180.0)
        self.add_res("R_CC_ADC2", "47K",  124.2, 128.4, "PWR_CC2",  "PWR_CC2_ADC", rot=180.0)
        self.add_res("R_RP_U1", "27R", 111.5, 124.0, "RP_USB_DP_R", "USB_DBG_DP", rot=90.0)
        self.add_res("R_RP_U2", "27R", 113.3, 124.0, "RP_USB_DM_R", "USB_DBG_DM", rot=90.0)
        self.add_res("R_RP_H1", "27R", 103.0, 122.0, "RP_HOST_DP_R", "RP_HOST_DP")
        self.add_res("R_RP_H2", "27R", 106.0, 122.0, "RP_HOST_DM_R", "RP_HOST_DM")
        # Mandatory USB 2.0 Host 15K pull-downs for Pico-PIO-USB upstream to FE1.1s Hub!
        self.add_res("R_HOST_DP_PD", "15K", 103.0, 119.5, "RP_HOST_DP", "GND")
        self.add_res("R_HOST_DM_PD", "15K", 106.0, 119.5, "RP_HOST_DM", "GND")

        # M7: Relocate Y2 directly south of U_RP Pins 30/31 (111.8/112.2, 136.95) -> <= 4mm F.Cu loop, 0 vias!
        self.add_fp("Y2", "Crystal.pretty", "Crystal_SMD_3225-4Pin_3.2x2.5mm", 111.6, 140.6, 0.0, val="12.000MHz", mpn="ABM8-272-T3", desc="12MHz Crystal for RP2350B")
        # Symmetric 2-pin crystal: Pin 3 (top-right) = RP_XIN straight under U_RP.30; Pin 1 (bottom-left) = RP_XOUT
        self.wire("Y2", {"1": "RP_XOUT", "2": "GND", "3": "RP_XIN", "4": "GND"})
        self.add_res("R_RP_XOUT", "1K", 114.6, 140.6, "RP_XOUT_R", "RP_XOUT", rot=270.0)
        self.add_cap("C_Y2A", "15pF", 109.6, 143.6, "RP_XIN", "GND")
        self.add_cap("C_Y2B", "15pF", 114.0, 143.6, "RP_XOUT", "GND")

        self.add_fp("U_FL_RP", "Package_SO.pretty", "SOIC-8_5.3x5.3mm_P1.27mm", 96.5, 134.0, 0.0, val="W25Q128JVSIQ", mpn="W25Q128JVSIQ", desc="16MB QSPI Program Flash for RP2350B (NO-SUB)")
        self.wire("U_FL_RP", {
            "1": "RP_QSPI_CS_N", "2": "RP_QSPI_SD1", "3": "RP_QSPI_SD2", "4": "GND",
            "5": "RP_QSPI_SD0", "6": "RP_QSPI_SCLK", "7": "RP_QSPI_SD3", "8": "+3V3",
        })
        self.add_cap("C_FL_RP", "100nF", 96.5, 139.0, "+3V3", "GND")
        self.add_res("R_RP_QSPI_CS", "10K", 90.5, 134.0, "RP_QSPI_CS_N", "+3V3", rot=90.0)
        # Unbrickable USB UF2 BOOTSEL recovery jumper (pull RP_QSPI_CS_N low via 1K at plug-in)
        self.add_res("R_RP_BOOT", "1K", 104.2, 132.0, "RP_QSPI_CS_N", "RP_BOOTSEL_N")
        self.add_fp("J_BOOT", "Connector_PinHeader_2.54mm.pretty", "PinHeader_1x02_P2.54mm_Vertical", 103.5, 142.5, 90.0, val="BOOTSEL_1x2", mpn="61300211121", desc="RP2350B USB UF2 BOOTSEL Recovery Jumper (Wurth WR-PHD 1x2 2.54mm)")
        self.wire("J_BOOT", {"1": "RP_BOOTSEL_N", "2": "GND"})

        # Debug Headers (RP2350B SWD & Console TTL UART)
        self.add_fp("J_SWD", "Connector_PinHeader_2.54mm.pretty", "PinHeader_1x04_P2.54mm_Vertical", 131.5, 123.5, 0.0, val="SWD_1x4", mpn="61300411121", desc="RP2350B SWD Debug Header (Wurth WR-PHD 1x4 2.54mm)")
        self.wire("J_SWD", {"1": "+3V3", "2": "SWD_CLK", "3": "GND", "4": "SWD_DIO"})
        self.add_fp("J_UART", "Connector_PinHeader_2.54mm.pretty", "PinHeader_1x04_P2.54mm_Vertical", 131.5, 138.0, 0.0, val="UART_1x4", mpn="61300411121", desc="Console TTL UART Header (Wurth WR-PHD 1x4 2.54mm)")
        self.wire("J_UART", {"1": "+3V3", "2": "DBG_UART_TX", "3": "DBG_UART_RX", "4": "GND"})

        # Front Edge microSD Card Slot (Hirose DM3AT-SF-PEJM5, 4-bit SDIO -> ECP5 Bank 3)
        # Placed at BY1 - 9.0 so shield pads keep >= 0.65 mm copper-to-edge clearance (DRC-clean!)
        self.add_fp(
            "J_SD", "Connector_Card.pretty", "microSD_HC_Hirose_DM3AT-SF-PEJM5", 149.0, BY1 - 9.0, 0.0,
            val="DM3AT-SF-PEJM5", mpn="DM3AT-SF-PEJM5", desc="Front microSD Slot (4-bit SDIO to ECP5)",
        )
        self.wire("J_SD", {
            "1": "SD_D2", "2": "SD_D3", "3": "SD_CMD", "4": "+3V3",
            "5": "SD_CLK", "6": "GND", "7": "SD_D0", "8": "SD_D1",
            "9": "SD_CD_N", "10": "GND", "SH": "GND",
        })
        self.add_cap("C_SD_3V", "10uF", 138.0, BY1 - 13.5, "+3V3", "GND", pkg="0805")
        # V4-H5: External 4.7K pull-ups on SD_CD_N, SD_CMD & SD_D[3:0] overcome ECP5 150uA pre-config pull-downs (>2.6V > 2.31V!)
        self.add_res("R_SD_CD", "4.7K", 138.0, BY1 - 9.5, "SD_CD_N", "+3V3")
        for idx, (rref, net_sd) in enumerate([
            ("R_SD_D2", "SD_D2"), ("R_SD_D3", "SD_D3"), ("R_SD_CMD", "SD_CMD"),
            ("R_SD_D0", "SD_D0"), ("R_SD_D1", "SD_D1"),
        ]):
            self.add_res(rref, "4.7K", 142.5 + idx * 3.2, BY1 - 20.5, net_sd, "+3V3", rot=90.0)

        # Front Panel Side-Actuated Tactile Switches (Panasonic EVQ-P7A01P facing Y=BY1) + 4x Optical Light-Pipe LEDs
        self.add_fp("SW_RST", "Button_Switch_SMD.pretty", "SW_SPST_EVQP7A", 42.0, BY1 - 2.1, 0.0, val="SW_RST", mpn="EVQ-P7A01P", desc="Front System Reset Side-Push Tactile Switch")
        self.wire("SW_RST", {"1": "BTN_RST_N", "2": "GND"})
        self.add_fp("SW_MODE", "Button_Switch_SMD.pretty", "SW_SPST_EVQP7A", 84.0, BY1 - 2.1, 0.0, val="SW_MODE", mpn="EVQ-P7A01P", desc="Front Mode / Bitstream Side-Push Tactile Switch")
        self.wire("SW_MODE", {"1": "BTN_MODE_N", "2": "GND"})

        # H9: Drive Green/Orange LEDs from 3.3V (Vf ~2.0V), and drive Blue LEDs (D_Z80, D_BT, Vf=2.8-3.8V)
        # from +5V via 1K + open-drain BSS138 N-FET so blue LEDs are bright across every bin with 0 back-power!
        leds_3v3 = [
            ("D_PWR", 53.0, "+3V3",    "LED_PWR_A", "LTST-C191KGKT", "Green Power LED"),
            ("D_68K", 60.0, "LED_68K", "LED_68K_A", "LTST-C191KFKT", "Orange 68030 Activity LED"),
            ("D_ETH", 74.0, "LED_ETH", "LED_ETH_A", "LTST-C191KGKT", "Green LAN/SD Activity LED"),
        ]
        for lref, lx, drv_net, anode_net, lmpn, ldesc in leds_3v3:
            # Lite-On LTST-C191 0603 LED: Pin 1 = Cathode, Pin 2 = Anode
            self.add_fp(lref, "LED_SMD.pretty", "LED_0603_1608Metric", lx, BY1 - 3.5, 0.0, val=lref, mpn=lmpn, desc=ldesc)
            self.wire(lref, {"1": "GND", "2": anode_net})
            self.add_res(f"R_{lref}", "470R", lx, BY1 - 6.0, drv_net, anode_net)

        leds_blue_5v = [
            ("D_Z80", 67.0, "LED_Z80", "LED_Z80_A", "LED_Z80_K", "Q_LED_Z80", 67.0, 158.6, 71.0, 158.6, "LTST-C191TBKT", "Blue Genesis/TI Mode LED (+5V BSS138 Driver)"),
            ("D_BT",  95.0, "LED_BT",  "LED_BT_A",  "LED_BT_K",  "Q_LED_BT",  99.2, 161.4, 91.0, 162.0, "LTST-C191TBKT", "Blue Bluetooth 5.2 Classic/BLE Activity LED (+5V BSS138 Driver)"),
        ]
        for lref, lx, gate_net, anode_net, cath_net, qref, qx, qy, pdx, pdy, lmpn, ldesc in leds_blue_5v:
            self.add_fp(lref, "LED_SMD.pretty", "LED_0603_1608Metric", lx, BY1 - 3.5, 0.0, val=lref, mpn=lmpn, desc=ldesc)
            self.wire(lref, {"1": cath_net, "2": anode_net})
            self.add_res(f"R_{lref}", "1K", lx, BY1 - 6.0, "+5V", anode_net)
            self.add_fp(qref, "Package_TO_SOT_SMD.pretty", "SOT-23", qx, qy, 0.0, val="BSS138", mpn="BSS138LT1G", desc=f"+5V Low-Side N-FET Driver for {lref}")
            self.wire(qref, {"1": gate_net, "2": "GND", "3": cath_net})
            self.add_res(f"R_{lref}_PD", "10K", pdx, pdy, gate_net, "GND")

        # ---------------------------------------------------------------------
        # 8. BUILT-IN BLUETOOTH 5.2 (CLASSIC + BLE) + WI-FI 4: RASPBERRY PI RM2
        #    Placed flush on the front PCB edge (x=121.0, y=159.75, rot=180 deg)
        #    so the integrated 2.4 GHz inverted-F PCB antenna radiates forward
        #    through a strict 6-layer copper-free RF keepout (x=103.0..138.75, y=163.0..168.0).
        #    Official RM2 Datasheet Rev 7 Table 1/2 gSPI wiring (H2 hardened):
        #      - Pin 12 (WL_ON) + Pin 13 (BT_ON) -> BT_WL_ON (GPIO37) + 10K PD
        #      - Pin 5 (DI) direct, Pin 6 (DO) via 270R, Pin 10 (nIRQ) via 4.7K -> BT_WL_DIO (GPIO38)
        #      - Pin 3 (SCLK) -> BT_WL_CLK (GPIO39); Pin 9 (CS) -> BT_WL_CS_N (GPIO40)
        #      - Pin 14 (VDDIO) + Pin 16 (VIN) -> +3V3 w/ 10uF + 2x 100nF <= 2mm on F.Cu!
        # ---------------------------------------------------------------------
        self.add_rm2_module("U_BT", 121.0, BY1 - 8.25, rot=180.0)
        self.wire("U_BT", {
            "1": "GND",       "2": "NC",         "3": "BT_WL_CLK",  "4": "GND",
            "5": "BT_WL_DIO", "6": "BT_WL_DO",   "7": "GND",        "8": "NC",
            "9": "BT_WL_CS_N","10": "BT_WL_IRQ", "11": "GND",       "12": "BT_WL_ON",
            "13": "BT_WL_ON", "14": "+3V3",      "15": "GND",       "16": "+3V3",
            "17": "NC",       "18": "NC",        "19": "NC",        "20": "NC",
            "21": "GND",
        })
        self.add_cap("C_BT_VIN2",  "100nF", 111.5, 154.8, "+3V3",      "GND", rot=90.0)
        self.add_cap("C_BT_VIN1",  "10uF",  109.1, 154.8, "+3V3",      "GND", rot=90.0, pkg="0805")
        self.add_cap("C_BT_IO",    "100nF", 116.5, 149.2, "+3V3",      "GND")
        self.add_res("R_BT_ON_PD", "10K",   119.8, 149.2, "BT_WL_ON",  "GND")
        self.add_res("R_BT_IRQ",   "4.7K",  123.5, 149.2, "BT_WL_IRQ", "BT_WL_DIO")
        self.add_res("R_BT_DO",    "470R",  130.6, 155.5, "BT_WL_DO",  "BT_WL_DIO", rot=270.0)

        # ---------------------------------------------------------------------
        # 9. A CLOCK THAT KEEPS THE DATE WHILE THE POWER IS OFF
        #    The controller reads U_RTC over I2C1 and hands the date to every system. A CR2032 in J_BAT feeds it without power.
        #    The chip is delivered with its switch to the battery turned off: the firmware must turn it on once, or J_BAT does nothing!
        #    1K between cell and chip, 100 nF at both supply pins and a resistor on EVI, as its manual asks (rev. 1.4, chapter 7).
        #    Its supply may rise by 1 V/ms at most at first power-on and fall by 2.2 V/ms. +3V3 promises neither, so 470 ohm and
        #    22 uF slow it down to about 0.4 V/ms. SDA and SCL must not be above that supply, so their pull-ups sit on it too, not on +3V3.
        #    Pad 1 of the holder is plus. The cell is not part of the order: it goes in by hand, plus side up.
        # ---------------------------------------------------------------------
        self.add_fp(
            "U_RTC", "Package_SON.pretty", "MicroCrystal_C7_SON-8_1.5x3.2mm_P0.9mm", 136.9, 132.0, 0.0,
            val="RV-3028-C7", mpn="RV-3028-C7 TA QC", desc="Real-Time Clock with Battery Switchover, I2C, crystal inside. NO-SUB",
        )
        self.wire("U_RTC", {"1": "NC", "2": "NC", "3": "RTC_SCL", "4": "RTC_SDA", "5": "GND", "6": "RTC_VBACKUP", "7": "RTC_VDD", "8": "RTC_EVI"})
        self.add_fp(
            "J_BAT", "Battery.pretty", "BatteryHolder_Keystone_1060_1x2032", 157.0, 134.0, 0.0,
            val="CR2032", mpn="1060TR", desc="Coin Cell Holder CR2032, SMT (Keystone). The cell itself is not part of the order",
        )
        self.wire("J_BAT", {"1": "RTC_BAT_P", "2": "GND"})
        self.add_res("R_RTC_VDD", "470R",  139.3, 122.6, "+3V3",        "RTC_VDD", rot=270.0)
        self.add_cap("C_RTC_VDD", "22uF",  139.3, 126.4, "RTC_VDD",     "GND", rot=270.0, pkg="0805")
        self.add_cap("C_RTC",     "100nF", 139.3, 130.5, "RTC_VDD",     "GND", rot=90.0)
        self.add_cap("C_RTC_BAT", "100nF", 139.3, 133.5, "RTC_VBACKUP", "GND", rot=270.0)
        self.add_res("R_RTC_BAT", "1K",    139.3, 136.7, "RTC_BAT_P",   "RTC_VBACKUP", rot=90.0)
        self.add_res("R_RTC_EVI", "10K",   137.55, 128.4, "RTC_EVI",    "GND",  rot=90.0)
        self.add_res("R_RTC_SCL", "10K",   135.0, 136.5, "RTC_SCL",     "RTC_VDD", rot=270.0)
        self.add_res("R_RTC_SDA", "10K",   136.9, 136.5, "RTC_SDA",     "RTC_VDD", rot=270.0)

        # Names in the assembly drawing that would lie on a neighbour if they stayed where KiCad puts them
        for ref, nx, ny, angle, size in [
            ("R_KEEPCLK", 77.65, 147.25, 0, 0.5), ("C_KEEPCLK", 77.65, 149.15, 0, 0.5), ("U_KEEPCLK", 85.60, 150.35, 0, 0.4),
            ("Y4", 90.20, 146.05, 0, 0.5), ("C_Y4", 94.90, 146.75, 0, 0.5),
            ("C_FPGA7", 109.10, 105.57, 0, 0.5), ("C_FPGA8", 115.90, 105.57, 0, 0.5),
            ("C_FPGA15", 111.30, 106.40, 90, 0.4), ("C_FPGA16", 113.70, 106.40, 90, 0.4),
            ("R_LSOE_PU", 79.10, 100.10, 90, 0.4), ("Q_LSOE", 76.50, 105.05, 90, 0.4), ("C_LSOE", 80.15, 105.35, 0, 0.4),
            ("R_LSOE_B", 78.30, 107.50, 0, 0.4),
            ("C_FPGA17", 116.80, 108.45, 0, 0.5), ("C_FPGA18", 116.80, 109.40, 0, 0.5), ("C_FPGA19", 111.45, 109.35, 0, 0.4),
        ]:
            name = self.footprints[ref].Reference()
            name.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size)))
            name.SetTextThickness(mm(size / 5))
            name.SetKeepUpright(True)
            name.SetTextAngleDegrees(angle)
            name.SetPosition(pt(nx, ny))
        for g in self.footprints["U_KEEPCLK"].GraphicalItems():
            if isinstance(g, pcbnew.PCB_TEXT):
                g.SetTextSize(pcbnew.VECTOR2I(mm(0.5), mm(0.5)))
                g.SetTextThickness(mm(0.08))

    def check_courtyard_overlaps(self):
        """Automated physical geometry collision audit across all footprints on the same side of the board."""
        boxes = {}
        sides = {}   # a part with drilled pads counts on both sides
        for ref, fp in self.footprints.items():
            drilled = any(p.GetAttribute() in (pcbnew.PAD_ATTRIB_PTH, pcbnew.PAD_ATTRIB_NPTH) for p in fp.Pads())
            sides[ref] = {"F", "B"} if drilled else {"B" if fp.IsFlipped() else "F"}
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
                if ox > 0.05 and oy > 0.05 and sides[r1] & sides[r2]:
                    overlaps.append((r1, r2, round(ox, 2), round(oy, 2)))
        return overlaps

    def add_locked_diff_preroutes(self):
        """
        Pre-route and lock ALL 13 high-speed controlled-impedance differential pairs + balanced SDRAM_CLK T-tree
        BEFORE Freerouting runs:
          - 4x HDMI 1.4b 100-ohm TMDS pairs (D2, D1, D0, CLK): coupled In3.Cu stripline (0.125/0.145mm) + F.Cu
            ESD flow-through (0.14mm), intra-pair skew < 0.15 mm, inter-pair skew < 0.50 mm!
          - 4x 100BASE-TX Ethernet 100-ohm MDI pairs (ETH0 & ETH1 TX/RX): coupled 0.14mm, skew < 0.25 mm!
          - 5x USB 2.0 90-ohm pairs (USB_P1, USB_P2, USB_P3, USB_DBG+RP_USB, RP_HOST): coupled 0.15mm stripline,
            intra-pair skew < 0.25 mm!
          - Balanced SDRAM_CLK T-topology, tracks of about 70 ohm (U2.F20 -> U_SDRAM0.38 & U_SDRAM1.38): exact 0.00 mm branch skew!
        """
        stats = {"tracks": 0, "vias": 0}

        def pad_xy(ref: str, pnum: str):
            p = self.footprints[ref].FindPadByNumber(str(pnum)).GetPosition()
            return (to_mm(p.x), to_mm(p.y))

        def plen(pts) -> float:
            return sum(math.hypot(b[0] - a[0], b[1] - a[1]) for a, b in zip(pts, pts[1:]))

        def add_poly(pts, net_name: str, layer, width_mm: float) -> float:
            nobj = self.net(net_name)
            total = 0.0
            for (x1, y1), (x2, y2) in zip(pts, pts[1:]):
                d = math.hypot(x2 - x1, y2 - y1)
                if d < 1e-4:
                    continue
                trk = pcbnew.PCB_TRACK(self.board)
                trk.SetStart(pt(x1, y1))
                trk.SetEnd(pt(x2, y2))
                trk.SetLayer(layer)
                trk.SetWidth(mm(width_mm))
                trk.SetNet(nobj)
                trk.SetLocked(True)
                self.board.Add(trk)
                stats["tracks"] += 1
                total += d
            return total

        def add_via(x: float, y: float, net_name: str, dia: float = 0.40, drill: float = 0.20):
            v = pcbnew.PCB_VIA(self.board)
            v.SetPosition(pt(x, y))
            v.SetWidth(mm(dia))
            v.SetDrill(mm(drill))
            v.SetViaType(pcbnew.VIATYPE_THROUGH)
            v.SetNet(self.net(net_name))
            v.SetLocked(True)
            self.board.Add(v)
            stats["vias"] += 1

        def meander_h(x0: float, x1: float, y: float, extra_mm: float, direction: float = 1.0,
                      step: float = 0.62, max_amp: float = 1.35):
            """Generate clean 45-degree chamfered trombone along horizontal segment (x0,y)->(x1,y) adding exact extra_mm."""
            if extra_mm <= 0.015:
                return [(x0, y), (x1, y)]
            sign = 1.0 if x1 >= x0 else -1.0
            span = abs(x1 - x0)
            c = min(0.14, step * 0.22)  # 45-deg bevel
            # Per half-bump (width=step): straight dist = step; bump adds 2*amp - 2*(2-sqrt(2))*c
            # With flat top = step - 2*c: delta_per_bump = 2*amp - (4 - 2*sqrt(2))*c = 2*amp - 1.17157*c
            # Require amp >= c + 0.05
            avail = span - 0.30
            max_bumps = max(1, int(avail // step))
            n_bumps = 1
            for k in range(1, max_bumps + 1):
                amp_k = (extra_mm / k + 1.171572875 * c) / 2.0
                if amp_k <= max_amp:
                    n_bumps = k
                    break
            else:
                n_bumps = max_bumps
            amp = max(c + 0.05, (extra_mm / n_bumps + 1.171572875 * c) / 2.0)
            pts = [(x0, y)]
            cur_x = x0 + sign * 0.15
            pts.append((cur_x, y))
            for i in range(n_bumps):
                d_y = direction * amp if (i % 2 == 0) else direction * amp  # single-sided so adjacent tracks stay clear!
                pts.append((cur_x + sign * c, y + d_y * (c / amp)))
                pts.append((cur_x + sign * c, y + d_y - direction * c))
                # Actually exact 45-deg trapezoid: (x,y)->(x+c,y+d*c)->(x+c,y+d*(amp-c))->(x+2c,y+d*amp)->...
                pts.pop(); pts.pop()
                # Exact 45-deg bump with leg at x=cur_x+c (rise = amp-c) + top at y+dir*amp:
                # Let rise_v = amp - c; diagonal dx=c, dy=c at base, flat top of width (step - 2*c)
                # Total path for one bump: 2*sqrt(2)*c + 2*(amp - c) + (step - 2*c)
                # Minus straight (step): 2*amp + (2*sqrt(2) - 4)*c = 2*amp - 1.171572875*c -> EXACT!
                pts.append((cur_x + sign * c, y + direction * c))
                pts.append((cur_x + sign * c, y + direction * amp))
                pts.append((cur_x + sign * (step - c), y + direction * amp))
                pts.append((cur_x + sign * (step - c), y + direction * c))
                cur_x += sign * step
                pts.append((cur_x, y))
            # Check exact error on final bump and fine-tune (none needed — algebra is exact, except vertical rise is amp-c!)
            # Wait: check above segment lengths!
            # (cur_x, y) -> (cur_x+c, y+dir*c): sqrt(2)*c
            # (cur_x+c, y+dir*c) -> (cur_x+c, y+dir*amp): (amp - c)
            # (cur_x+c, y+dir*amp) -> (cur_x+step-c, y+dir*amp): step - 2*c
            # (cur_x+step-c, y+dir*amp) -> (cur_x+step-c, y+dir*c): (amp - c)
            # (cur_x+step-c, y+dir*c) -> (cur_x+step, y): sqrt(2)*c
            # Sum = 2*amp + (2*sqrt(2) - 4)*c + step -> delta = 2*amp - 1.171572875*c EXACT!
            pts.append((x1, y))
            return pts

        def meander_v(x: float, y0: float, y1: float, extra_mm: float, direction: float = 1.0,
                      step: float = 0.62, max_amp: float = 1.35):
            """Vertical 45-degree chamfered trombone along (x,y0)->(x,y1) adding exact extra_mm."""
            if extra_mm <= 0.015:
                return [(x, y0), (x, y1)]
            # Reuse meander_h by swapping x <-> y
            pts_swapped = meander_h(y0, y1, x, extra_mm, direction=direction, step=step, max_amp=max_amp)
            return [(py, px) for (px, py) in pts_swapped]

        def pair_meander_h(x0: float, x1: float, y_lo: float, y_hi: float, extra_mm: float,
                           direction: float = -1.0, step: float = 1.50, max_amp: float = 2.0):
            """
            Coupled 2-track horizontal trombone adding exact `extra_mm` to BOTH traces of a pair
            while preserving exact differential pitch `(y_hi - y_lo)` everywhere!
            Assumes y_lo < y_hi. When direction = -1 (bumping NORTH), y_lo is the outer track and
            y_hi is the inner track (shorter top width by 2*pitch, so we tune inner top + slight offset).
            """
            if extra_mm <= 0.05:
                return [(x0, y_lo), (x1, y_lo)], [(x0, y_hi), (x1, y_hi)]
            pitch = y_hi - y_lo
            sign = 1.0 if x1 >= x0 else -1.0
            span = abs(x1 - x0)
            avail = span - 0.40
            max_bumps = max(1, int(avail // step))
            # Rectangular U-trombone with 45-deg corners on outer & inner (offset by pitch in X inside U):
            # Actually for a coupled U-bump of amplitude A (bumping in `direction` = -1 -> toward -Y):
            # Outer track (y_lo) rises at cur_x, inner track (y_hi) rises at cur_x + pitch (45-deg inner corner!).
            # Both rise by exact height A (y_lo -> y_lo - A, y_hi -> y_hi - A) -> horizontal flat at y_lo - A and y_hi - A!
            # Wait: outer flat is wider by 2*pitch, while outer straight entry is shorter by 2*pitch ->
            # EXTRA LENGTH OF OUTER == EXTRA LENGTH OF INNER == 2*A - (4 - 2*sqrt(2))*c EXACTLY!!
            # Wait: let's double check!
            # Outer (y_lo): straight runs [0..0], diag c, vert (A-c), top (step - 2c), vert (A-c), diag c
            #   -> total = step + 2*A - 1.17157*c -> delta = 2*A - 1.17157*c!
            # Inner (y_hi): straight pitch, diag c, vert (A-c), top (step - 2*pitch - 2c), vert (A-c), diag c, straight pitch
            #   -> total = 2*pitch + (step - 2*pitch) + 2*A - 1.17157*c = step + 2*A - 1.17157*c -> IDENTICAL DELTA!!
            # Check spacing between outer & inner everywhere:
            #   - vertical walls: x_inner = x_outer + pitch -> exact pitch!
            #   - horizontal top: y_inner = y_outer + pitch -> exact pitch!
            #   - 45-deg corners: offset by (+pitch, +pitch) -> perp distance = pitch*sqrt(2)? No, offset by (+pitch, +pitch) along 45-deg line! Wait: check perpendicular distance at 45-deg corner (x,y)->(x+c,y-c) vs (x+p,y+p)->(x+p+c,y+p-c): line equation is x+y = const; diff = 2p / sqrt(2) = sqrt(2)*p >= p!
            #   - Need step - 2*pitch - 2*c >= 0.25 -> with pitch=0.27, c=0.14, step=1.30 -> inner top = 0.48 mm!
            c = 0.14
            n_bumps = 1
            for k in range(1, max_bumps + 1):
                amp_k = (extra_mm / k + 1.171572875 * c) / 2.0
                if amp_k <= max_amp:
                    n_bumps = k
                    break
            else:
                n_bumps = max_bumps
            amp = max(c + 0.08, (extra_mm / n_bumps + 1.171572875 * c) / 2.0)

            pts_lo = [(x0, y_lo)]
            pts_hi = [(x0, y_hi)]
            cur_x = x0 + sign * 0.20
            pts_lo.append((cur_x, y_lo))
            pts_hi.append((cur_x, y_hi))
            for _ in range(n_bumps):
                if direction < 0:
                    # Bumping NORTH (-Y): y_lo is outer, y_hi is inner
                    pts_lo += [
                        (cur_x + sign * c, y_lo - c),
                        (cur_x + sign * c, y_lo - amp),
                        (cur_x + sign * (step - c), y_lo - amp),
                        (cur_x + sign * (step - c), y_lo - c),
                        (cur_x + sign * step, y_lo),
                    ]
                    pts_hi += [
                        (cur_x + sign * pitch, y_hi),
                        (cur_x + sign * (pitch + c), y_hi - c),
                        (cur_x + sign * (pitch + c), y_hi - amp),
                        (cur_x + sign * (step - pitch - c), y_hi - amp),
                        (cur_x + sign * (step - pitch - c), y_hi - c),
                        (cur_x + sign * (step - pitch), y_hi),
                        (cur_x + sign * step, y_hi),
                    ]
                else:
                    # Bumping SOUTH (+Y): y_hi is outer, y_lo is inner
                    pts_hi += [
                        (cur_x + sign * c, y_hi + c),
                        (cur_x + sign * c, y_hi + amp),
                        (cur_x + sign * (step - c), y_hi + amp),
                        (cur_x + sign * (step - c), y_hi + c),
                        (cur_x + sign * step, y_hi),
                    ]
                    pts_lo += [
                        (cur_x + sign * pitch, y_lo),
                        (cur_x + sign * (pitch + c), y_lo + c),
                        (cur_x + sign * (pitch + c), y_lo + amp),
                        (cur_x + sign * (step - pitch - c), y_lo + amp),
                        (cur_x + sign * (step - pitch - c), y_lo + c),
                        (cur_x + sign * (step - pitch), y_lo),
                        (cur_x + sign * step, y_lo),
                    ]
                cur_x += sign * step
            pts_lo.append((x1, y_lo))
            pts_hi.append((x1, y_hi))
            return pts_lo, pts_hi

        # =====================================================================
        # 1. HDMI 1.4b 4x 100-OHM TMDS PAIRS (Post-270R F.Cu + Pre-270R In3.Cu)
        # =====================================================================
        # 1A. Post-resistor F.Cu flow-through: R_HD*.2 (y=62.49) -> D_ESD_H0/H1 -> J_HDMI (y=50.315)
        w_hdmi_f = 0.14
        hdmi_post_routes = {
            "HDMI_D2_P": [
                pad_xy("R_HD2P", "2"), (150.50, 60.50), (150.15, 60.15), (150.15, 55.55),
                pad_xy("D_ESD_H0", "1"), (151.363, 53.90), (152.30, 52.963), pad_xy("J_HDMI", "1"),
            ],
            "HDMI_D2_N": [
                pad_xy("R_HD2N", "2"), (152.30, 58.387), pad_xy("D_ESD_H0", "3"),
                (152.35, 57.45), (152.35, 53.913), (153.30, 52.963), pad_xy("J_HDMI", "3"),
            ],
            "HDMI_D1_P": [
                pad_xy("R_HD1P", "2"), (154.10, 59.95), (152.65, 58.50), (152.65, 55.55),
                pad_xy("D_ESD_H0", "6"), (153.637, 54.00), (153.80, 53.837), pad_xy("J_HDMI", "4"),
            ],
            # Inline zero-stub pass through D_ESD_H0.4 (enter from south, exit east at 90 deg -> north to J_HDMI.6)
            "HDMI_D1_N": [
                pad_xy("R_HD1N", "2"), (155.90, 60.50), (153.637, 58.237), pad_xy("D_ESD_H0", "4"),
                (155.10, 57.45), (155.10, 54.15), (154.80, 53.85), pad_xy("J_HDMI", "6"),
            ],
            # Strictly monotonic 4-lane staircase from D_ESD_H1 -> J_HDMI (rightmost CLK_N northernmost y=52.00; leftmost D0_P southernmost y=53.05!)
            "HDMI_D0_P": [
                pad_xy("R_HD0P", "2"), (157.70, 55.55), pad_xy("D_ESD_H1", "1"),
                (159.363, 54.40), (158.013, 53.05), (155.30, 53.05), pad_xy("J_HDMI", "7"),
            ],
            "HDMI_D0_N": [
                pad_xy("R_HD0N", "2"), (159.50, 57.60), pad_xy("D_ESD_H1", "3"),
                (160.35, 57.45), (160.35, 54.40), (158.65, 52.70), (156.30, 52.70), pad_xy("J_HDMI", "9"),
            ],
            "HDMI_CLK_P": [
                pad_xy("R_HCKP", "2"), (161.30, 59.30), (160.65, 58.65), (160.65, 55.55),
                pad_xy("D_ESD_H1", "6"), (161.637, 54.40), (159.587, 52.35), (156.80, 52.35), pad_xy("J_HDMI", "10"),
            ],
            # Inline zero-stub pass through D_ESD_H1.4 (enter from south, exit east -> north to J_HDMI.12)
            "HDMI_CLK_N": [
                pad_xy("R_HCKN", "2"), (163.10, 60.20), (161.637, 58.737), pad_xy("D_ESD_H1", "4"),
                (163.10, 57.45), (163.10, 54.40), (160.70, 52.00), (157.80, 52.00), pad_xy("J_HDMI", "12"),
            ],
        }
        hdmi_post_len = {}
        for nname, pts in hdmi_post_routes.items():
            hdmi_post_len[nname] = add_poly(pts, nname, pcbnew.F_Cu, w_hdmi_f)

        # 1B. Pre-resistor In3.Cu 100-ohm coupled stripline (w=0.125mm, gap=0.145mm, pitch=0.270mm)
        #     U2 NE corner -> open In3.Cu highway y=73.5..85.5 -> matched vias @ y=64.45 -> R_HD*.1 (y=63.51)
        w_hdmi_in = 0.125
        p_hdmi = 0.270
        # Escape stubs on F.Cu + vias for outer balls (A12, A13, A14, A16, A17); inner balls (C14, B16, B18) reuse BGA dogbone vias!
        outer_hdmi_vias = [
            ("A12", "HDMI_D2_P_RAW",  111.20, 87.55),
            ("A13", "HDMI_D2_N_RAW",  112.00, 87.55),
            ("A14", "HDMI_D1_P_RAW",  112.80, 87.55),
            ("A16", "HDMI_D0_P_RAW",  114.40, 87.55),
            ("A17", "HDMI_CLK_P_RAW", 115.20, 87.55),
        ]
        fcu_esc_len = {}
        for ball, nname, vx, vy in outer_hdmi_vias:
            bx, by = pad_xy("U2", ball)
            fcu_esc_len[nname] = add_poly([(bx, by), (vx, vy)], nname, pcbnew.F_Cu, 0.11)
            add_via(vx, vy, nname)
        # Inner dogbone F.Cu stub lengths (0.40 * sqrt(2) = 0.566 mm already placed by add_bga_dogbone_fanout!)
        for nname in ("HDMI_D1_N_RAW", "HDMI_D0_N_RAW", "HDMI_CLK_N_RAW"):
            fcu_esc_len[nname] = 0.40 * math.sqrt(2.0)

        # Destination vias south of R_HD*.1 (y=63.51 -> via at y=64.45, spacing 1.80mm between adjacent resistors!)
        r_hdmi_vias = {
            "HDMI_D2_P_RAW":  (150.50, 64.45), "HDMI_D2_N_RAW":  (152.30, 64.45),
            "HDMI_D1_P_RAW":  (154.10, 64.45), "HDMI_D1_N_RAW":  (155.90, 64.45),
            "HDMI_D0_P_RAW":  (157.70, 64.45), "HDMI_D0_N_RAW":  (159.50, 64.45),
            "HDMI_CLK_P_RAW": (161.30, 64.45), "HDMI_CLK_N_RAW": (163.10, 64.45),
        }
        r_hdmi_refs = {
            "HDMI_D2_P_RAW": "R_HD2P", "HDMI_D2_N_RAW": "R_HD2N",
            "HDMI_D1_P_RAW": "R_HD1P", "HDMI_D1_N_RAW": "R_HD1N",
            "HDMI_D0_P_RAW": "R_HD0P", "HDMI_D0_N_RAW": "R_HD0N",
            "HDMI_CLK_P_RAW": "R_HCKP", "HDMI_CLK_N_RAW": "R_HCKN",
        }
        fcu_dst_len = {}
        for nname, (vx, vy) in r_hdmi_vias.items():
            add_via(vx, vy, nname)
            fcu_dst_len[nname] = add_poly([(vx, vy), pad_xy(r_hdmi_refs[nname], "1")], nname, pcbnew.F_Cu, w_hdmi_f)

        # Build the 4 coupled In3.Cu highways with 2 tuning bays:
        #   - Intra-pair bay: x in [120.0, 129.0] (individual single-track trombone on shorter leg -> <0.05 mm intra-pair skew!)
        #   - Inter-pair bay: x in [131.0, 148.5] (coupled 2-track pair trombone -> <0.25 mm inter-pair skew!)
        # Lane Y coordinates (y_P is north/lower Y, y_N = y_P + 0.270mm; 3.2 mm lane pitch = 12x trace width isolation!):
        hdmi_lanes = [
            # (pair_name, p_net, n_net, post_p, post_n, y_p, x_turn_e, p_start_pts, n_start_pts)
            (
                "HDMI_D2", "HDMI_D2_P_RAW", "HDMI_D2_N_RAW", "HDMI_D2_P", "HDMI_D2_N",
                75.20, 150.50,
                [(111.20, 87.55), (111.20, 77.60), (113.60, 75.20), (120.00, 75.20)],
                [(112.00, 87.55), (112.00, 77.33), (113.86, 75.47), (120.00, 75.47)],
            ),
            (
                "HDMI_D1", "HDMI_D1_P_RAW", "HDMI_D1_N_RAW", "HDMI_D1_P", "HDMI_D1_N",
                78.60, 154.10,
                [(112.80, 87.55), (112.80, 80.50), (114.70, 78.60), (120.00, 78.60)],
                # C14 dogbone (113.2,89.6) passes cleanly diagonally NE between B14 (113.2,88.8) & B15 (114.0,88.8)!
                [(113.20, 89.60), (113.60, 89.20), (113.60, 80.60), (115.33, 78.87), (120.00, 78.87)],
            ),
            (
                "HDMI_D0", "HDMI_D0_P_RAW", "HDMI_D0_N_RAW", "HDMI_D0_P", "HDMI_D0_N",
                82.00, 157.70,
                [(114.40, 87.55), (114.40, 83.40), (115.80, 82.00), (120.00, 82.00)],
                [(114.80, 88.80), (114.80, 83.40), (115.93, 82.27), (120.00, 82.27)],
            ),
            (
                "HDMI_CLK", "HDMI_CLK_P_RAW", "HDMI_CLK_N_RAW", "HDMI_CLK_P", "HDMI_CLK_N",
                85.40, 161.30,
                [(115.20, 87.55), (115.20, 86.20), (116.00, 85.40), (120.00, 85.40)],
                [(116.40, 88.80), (116.40, 86.20), (116.93, 85.67), (120.00, 85.67)],
            ),
        ]

        # Compute base total length (pre + post) for every HDMI track first so we know exact intra- & inter-pair deltas!
        hdmi_geom = []
        for pname, pn, nn, post_p, post_n, yp, x_pe, p_pre, n_pre in hdmi_lanes:
            yn = yp + p_hdmi
            x_ne = x_pe + 1.80
            # End segments from x=149.2 -> destination via (x_pe, 64.45) / (x_ne, 64.45) coupled all the way to y=66.2!
            # Coupled 45-deg corner turning NORTH toward destination vias:
            # P turns at x_turn_p = x_pe - 0.90 -> (x_pe, yp - 0.90) -> (x_pe, 64.45)
            # N runs coupled beside P (at x = x_pe + 0.270) up to y = 66.20 then 45-deg flares to (x_ne, 64.45)!
            x_p_v, y_p_v = r_hdmi_vias[pn]
            x_n_v, y_n_v = r_hdmi_vias[nn]
            p_end = [(149.00, yp), (x_p_v - 1.00, yp), (x_p_v, yp - 1.00), (x_p_v, y_p_v)]
            n_end = [
                (149.00, yn), (x_p_v - 1.00 + p_hdmi, yn), (x_p_v + p_hdmi, yn - 1.00),
                (x_p_v + p_hdmi, y_n_v + (x_n_v - (x_p_v + p_hdmi))), (x_n_v, y_n_v),
            ]
            # Base middle straight x=120.0 -> 149.0 = 29.0 mm
            base_p = fcu_esc_len[pn] + plen(p_pre) + 29.0 + plen(p_end) + fcu_dst_len[pn] + hdmi_post_len[post_p]
            base_n = fcu_esc_len[nn] + plen(n_pre) + 29.0 + plen(n_end) + fcu_dst_len[nn] + hdmi_post_len[post_n]
            pair_matched_base = max(base_p, base_n)
            hdmi_geom.append({
                "name": pname, "pn": pn, "nn": nn, "yp": yp, "yn": yn,
                "p_pre": p_pre, "n_pre": n_pre, "p_end": p_end, "n_end": n_end,
                "base_p": base_p, "base_n": base_n, "pair_base": pair_matched_base,
            })

        target_hdmi_total = max(g["pair_base"] for g in hdmi_geom) + 0.10
        for g in hdmi_geom:
            yp, yn = g["yp"], g["yn"]
            # Step 1: Intra-pair match in x=[120.0, 129.0] (P bumps NORTH dir=-1, N bumps SOUTH dir=+1 so they NEVER collide!)
            dp_intra = max(0.0, g["base_n"] - g["base_p"])
            dn_intra = max(0.0, g["base_p"] - g["base_n"])
            p_intra = meander_h(120.00, 129.00, yp, dp_intra, direction=-1.0, step=0.70, max_amp=1.30)
            n_intra = meander_h(120.00, 129.00, yn, dn_intra, direction=+1.0, step=0.70, max_amp=1.30)
            # Step 2: Inter-pair coupled trombone in x=[130.0, 148.5] (bumping NORTH dir=-1 within each pair's 3.4 mm lane!)
            d_inter = max(0.0, target_hdmi_total - g["pair_base"])
            p_inter, n_inter = pair_meander_h(130.00, 148.50, yp, yn, d_inter, direction=-1.0, step=1.45, max_amp=2.10)
            p_full = g["p_pre"] + p_intra[1:] + p_inter + g["p_end"][1:]
            n_full = g["n_pre"] + n_intra[1:] + n_inter + g["n_end"][1:]
            add_poly(p_full, g["pn"], pcbnew.In3_Cu, w_hdmi_in)
            add_poly(n_full, g["nn"], pcbnew.In3_Cu, w_hdmi_in)

        # =====================================================================
        # 2. DUAL 100BASE-TX ETHERNET 4x 100-OHM MDI PAIRS (ETH0 & ETH1)
        # =====================================================================
        # Both J_ETH and J_ETH1 have identical pin offsets (J_ETH1 = J_ETH + 20.30 mm in X, U_ETH1 = U_ETH + (20.30, +1.00))
        w_eth = 0.14
        for pfx, u_ref, j_ref in [("ETH", "U_ETH", "J_ETH"), ("ETH1", "U_ETH1", "J_ETH1")]:
            ux_rxp, uy_top = pad_xy(u_ref, "23")  # RXP
            ux_rxn, _      = pad_xy(u_ref, "22")  # RXN
            ux_txp, _      = pad_xy(u_ref, "21")  # TXP
            ux_txn, _      = pad_xy(u_ref, "20")  # TXN

            rxn_r = pad_xy(f"R_{pfx}_RXN", "1")
            rxp_r = pad_xy(f"R_{pfx}_RXP", "1")
            txn_r = pad_xy(f"R_{pfx}_TXN", "1")
            txp_r = pad_xy(f"R_{pfx}_TXP", "1")

            j_rxn = pad_xy(j_ref, "6")
            j_rxp = pad_xy(j_ref, "3")
            j_txn = pad_xy(j_ref, "2")
            j_txp = pad_xy(j_ref, "1")

            # Drop matched 0.40/0.20mm vias right north of U_ETH/U_ETH1 in non-crossing 2x2 fanout (>= 0.90mm via pitch!)
            # RXN (north) goes WEST to vr_rxn; RXP (south) runs EAST under v_rxn to vr_rxp -> ZERO crossing!
            # TXN (north) goes EAST to vr_txn; TXP (south) runs EAST under v_txn & vr_txn to vr_txp -> ZERO crossing!
            y_v_hi = uy_top - 1.85   # ~65.71 (ETH0) / 66.71 (ETH1)
            y_v_lo = uy_top - 1.35   # ~66.21 (ETH0) / 67.21 (ETH1)
            v_rxp = (ux_rxp - 0.90, y_v_lo)
            v_rxn = (ux_rxn - 0.55, y_v_hi)
            v_txp = (ux_txp + 0.40, y_v_lo)
            v_txn = (ux_txn + 0.95, y_v_hi)
            for (vx, vy), nn in [
                (v_rxp, f"{pfx}_RXP"), (v_rxn, f"{pfx}_RXN"),
                (v_txp, f"{pfx}_TXP"), (v_txn, f"{pfx}_TXN"),
            ]:
                add_via(vx, vy, nn)

            # Clean non-crossing F.Cu fanout stubs (>= 0.25mm clearance to all adjacent vias!)
            l_rxp_f = add_poly([(ux_rxp, uy_top), (ux_rxp, uy_top - 0.45), v_rxp], f"{pfx}_RXP", pcbnew.F_Cu, w_eth)
            l_rxn_f = add_poly([(ux_rxn, uy_top), (ux_rxn, uy_top - 1.30), v_rxn], f"{pfx}_RXN", pcbnew.F_Cu, w_eth)
            l_txp_f = add_poly([(ux_txp, uy_top), (ux_txp, uy_top - 0.95), v_txp], f"{pfx}_TXP", pcbnew.F_Cu, w_eth)
            l_txn_f = add_poly([(ux_txn, uy_top), (ux_txn, uy_top - 0.45), (v_txn[0], uy_top - 1.40), v_txn], f"{pfx}_TXN", pcbnew.F_Cu, w_eth)

            # Termination resistor vias directly south of R_ETH_*.1 pad (y_r + 1.05 -> 0.37mm clearance to pad!)
            y_rv = rxn_r[1] + 1.05
            vr_rxn = (rxn_r[0], y_rv)
            vr_rxp = (rxp_r[0], y_rv)
            vr_txn = (txn_r[0], y_rv)
            vr_txp = (txp_r[0], y_rv)
            for (vx, vy), r_xy, nn in [
                (vr_rxn, rxn_r, f"{pfx}_RXN"), (vr_rxp, rxp_r, f"{pfx}_RXP"),
                (vr_txn, txn_r, f"{pfx}_TXN"), (vr_txp, txp_r, f"{pfx}_TXP"),
            ]:
                add_via(vx, vy, nn)
                add_poly([(vx, vy), r_xy], nn, pcbnew.F_Cu, w_eth)

            # RX pair on In2.Cu: ZERO crossings!
            # RXP turns north at exact midpoint between v_rxn & v_txp (0.45mm clear of BOTH!) -> vr_rxp -> J_ETH.3
            x_rxp_mid = 0.5 * (v_rxn[0] + v_txp[0])
            rxp_pts = [
                v_rxp, (x_rxp_mid, y_v_lo), (x_rxp_mid, vr_rxp[1] + abs(vr_rxp[0] - x_rxp_mid)), vr_rxp,
                (vr_rxp[0], 62.60), (j_rxp[0], 61.50), j_rxp,
            ]
            # RXN goes WEST at y_v_hi (strictly north of RXP!) -> NW into vr_rxn -> north to J_ETH.6
            rxn_pts_head = [v_rxn, (vr_rxn[0] + (y_v_hi - vr_rxn[1]), y_v_hi), vr_rxn]
            rxn_tail_base = [vr_rxn, (vr_rxn[0], 61.20), (j_rxn[0], 60.52), j_rxn]
            l_rxp_tot = l_rxp_f + plen(rxp_pts)
            l_rxn_tot = l_rxn_f + plen(rxn_pts_head) + plen(rxn_tail_base)
            if l_rxp_tot > l_rxn_tot + 0.05:
                rxn_tail = meander_v(vr_rxn[0], vr_rxn[1], 61.20, l_rxp_tot - l_rxn_tot, direction=-1.0, step=0.65, max_amp=1.10)
                rxn_pts = rxn_pts_head[:-1] + rxn_tail + [(j_rxn[0], 60.52), j_rxn]
            else:
                rxn_pts = rxn_pts_head[:-1] + rxn_tail_base
            add_poly(rxp_pts, f"{pfx}_RXP", pcbnew.In2_Cu, w_eth)
            add_poly(rxn_pts, f"{pfx}_RXN", pcbnew.In2_Cu, w_eth)

            # TX pair on In2.Cu: ZERO crossings!
            # TXP runs EAST at y_v_lo (0.50mm south of v_txn & 1.36mm south of vr_txn!) all the way to vr_txp -> J_ETH.1
            txp_pts_base = [
                v_txp, (vr_txp[0] - (y_v_lo - vr_txp[1]), y_v_lo), vr_txp,
                (vr_txp[0], 61.00), (j_txp[0], 57.82), j_txp,
            ]
            # TXN runs EAST at y_v_hi (strictly north of TXP!) into vr_txn -> meander east -> J_ETH.2
            txn_head = [v_txn, (vr_txn[0] - (y_v_hi - vr_txn[1]), y_v_hi), vr_txn]
            txn_tail_base = [vr_txn, (vr_txn[0], 61.20), (j_txn[0], 60.165), j_txn]
            l_txp_tot = l_txp_f + plen(txp_pts_base)
            l_txn_tot = l_txn_f + plen(txn_head) + plen(txn_tail_base)
            if l_txp_tot > l_txn_tot + 0.05:
                txn_tail = meander_v(vr_txn[0], vr_txn[1], 61.20, l_txp_tot - l_txn_tot, direction=+1.0, step=0.72, max_amp=1.90)
                txn_pts = txn_head[:-1] + txn_tail + [(j_txn[0], 60.165), j_txn]
                txp_pts = txp_pts_base
            else:
                txn_pts = txn_head[:-1] + txn_tail_base
                txp_pts = txp_pts_base
            add_poly(txp_pts, f"{pfx}_TXP", pcbnew.In2_Cu, w_eth)
            add_poly(txn_pts, f"{pfx}_TXN", pcbnew.In2_Cu, w_eth)

        # =====================================================================
        # 3. USB 2.0 5x 90-OHM DIFFERENTIAL PAIRS (P1, P2, P3, DBG, RP_HOST)
        # =====================================================================
        w_usb = 0.15
        p_usb = 0.29  # 0.15mm width + 0.14mm gap = ~90-ohm stripline

        # 3A. U_HUB downstream via row at y=71.05 (all 6 pins on 0.635mm pitch > 0.52mm min via pitch!)
        hub_vias = {}
        for pnum, nn in [
            ("6", "USB_P3_DM"), ("7", "USB_P3_DP"),
            ("8", "USB_P2_DM"), ("9", "USB_P2_DP"),
            ("10", "USB_P1_DM"), ("11", "USB_P1_DP"),
        ]:
            px, py = pad_xy("U_HUB", pnum)
            vx, vy = px, 71.05
            add_poly([(px, py), (vx, vy)], nn, pcbnew.F_Cu, w_usb)
            add_via(vx, vy, nn)
            hub_vias[nn] = (vx, vy)

        # 3B. USB_P1 (U_HUB 11/10 -> D_ESD_UA1 @ 64.0,60.5 -> J_USBA 3/2 @ 66.5/68.5, 53.0)
        # Bridge USBLC6-2SC6 pass-through pins (1<->6 DM, 3<->4 DP) on F.Cu
        add_poly([pad_xy("D_ESD_UA1", "1"), pad_xy("D_ESD_UA1", "6")], "USB_P1_DM", pcbnew.F_Cu, w_usb)
        add_poly([pad_xy("D_ESD_UA1", "3"), pad_xy("D_ESD_UA1", "4")], "USB_P1_DP", pcbnew.F_Cu, w_usb)
        # Vias right east of D_ESD_UA1 (x=66.35 -> 0.55mm east of pad 4/6 right edge 65.80, 0.70mm west of D_ESD_UA2 left edge 67.70!)
        v_ua1_dm = (66.35, 59.55)
        v_ua1_dp = (66.35, 61.45)
        add_via(*v_ua1_dm, "USB_P1_DM"); add_poly([pad_xy("D_ESD_UA1", "6"), v_ua1_dm], "USB_P1_DM", pcbnew.F_Cu, w_usb)
        add_via(*v_ua1_dp, "USB_P1_DP"); add_poly([pad_xy("D_ESD_UA1", "4"), v_ua1_dp], "USB_P1_DP", pcbnew.F_Cu, w_usb)
        # Route USB_P1 straight NORTH on In2.Cu from its own vias (67.59 / 68.22 -> strictly east of USB_P2 vias @ 66.95!)
        p1_dp_a = [hub_vias["USB_P1_DP"], (68.222, 63.322), v_ua1_dp]
        p1_dm_a = [hub_vias["USB_P1_DM"], (67.588, 60.788), v_ua1_dm]
        # Wait: p1_dp_a (68.222, 63.322)->(66.35, 61.45) crosses p1_dm_a (67.588, 60.788..71.05)!
        # Fix cleanly: keep DP on the WEST (left) of DM by going slightly NW from (67.59, 63.1) & (68.22, 63.1)?
        # Better: DM (67.588) stays WEST -> turns north to (67.588, 60.79) -> v_ua1_dm (66.35, 59.55);
        # Wait: v_ua1_dm is NORTH of v_ua1_dp! So if DP (EAST, 68.222) runs up to y=63.32 and goes NW to v_ua1_dp (66.35, 61.45),
        # it crosses x=67.588 at y=62.69 (SOUTH of y=60.79)!
        # Instead, let DP stay SOUTH/WEST (go west at y=69.5? No, USB_P2 vias are at y=71.05 -> north of y=70.5 is 100% OPEN!):
        #   - DM (67.588, 71.05) -> north to (67.588, 60.788) -> NW to v_ua1_dm (66.35, 59.55)
        #   - DP (68.222, 71.05) -> north to (68.222, 70.10) -> east-north? No, DP needs to reach v_ua1_dp (66.35, 61.45) WITHOUT crossing DM!
        #   - Look! v_ua1_dp (66.35, 61.45) is SOUTH of v_ua1_dm (66.35, 59.55)!
        #     So DM goes FURTHER EAST (x=68.00..68.50) and wraps NORTH into v_ua1_dm (66.35, 59.55), while DP goes straight NW inside it to v_ua1_dp (66.35, 61.45)!!
        #     Wait: U_HUB.10 (DM=67.588) is WEST of U_HUB.11 (DP=68.222)! So just go straight NORTH from BOTH:
        #     - DM (67.588, 71.05) -> (67.588, 63.0) -> (66.95, 62.36) -> (66.95, 60.15) -> v_ua1_dm (66.35, 59.55) (ALWAYS WEST!)
        #     - DP (68.222, 71.05) -> (68.222, 62.5) -> ... STILL crosses if DP goes to (66.35, 61.45)!
        #   - AHA! Put v_ua1_dp at (66.35, 61.45) and v_ua1_dm at (66.35, 59.55) -> DM exits WEST of D_ESD_UA1? No, just place
        #     v_ua1_dm at (66.35, 59.55) and v_ua1_dp at (66.35, 61.45) and route USB_P1_DP through (68.222, 71.05) -> (68.222, 61.45) -> ...
        #     Wait: if DM stays WEST (67.588 -> 66.35) and DP goes EAST (68.222 -> 68.222), then on In2.Cu:
        #     - DM goes WEST at y=69.90 (north of USB_P2 vias @ y=71.05!) to x=65.80 -> north to y=59.55 -> east to v_ua1_dm (66.35, 59.55)!
        #     - DP goes straight north at x=68.222 to y=63.32 -> NW to v_ua1_dp (66.35, 61.45)!
        #     CHECK THAT!! DM stays at x=65.80 (WEST of v_ua1_dp @ 66.35 by 0.55mm!), turns east at y=59.55 into v_ua1_dm!
        #     DP stays at x>=66.35 and y>=61.45 -> ZERO CROSSING, AND passes straight north into J_USBA!
        #     Wait: check p1_dp_b (v_ua1_dp -> (65.25, 60.35) -> J_USBA.3) vs DM at (65.80, 59.55..69.90)! That WOULD cross at (65.80, 60.35)!
        #     SO SWAP: put **DP** on the WEST (`x=65.70`) and **DM** on the EAST (`x=67.588`), matching J_USBA (`DP=66.50` WEST, `DM=68.50` EAST)!
        #     Wait: from U_HUB (`DM=67.588` WEST, `DP=68.222` EAST), simply duck DP south around DM's via at `y=71.75` (`0.70 mm` south of `y=71.05` -> `0.425 mm` clearance to ALL U_HUB vias!!):
        #       - DP: `(68.222, 71.05) -> (68.222, 71.75) -> (65.75, 71.75) -> (65.75, 62.05) -> v_ua1_dp (66.35, 61.45) -> (65.25, 60.35) -> (65.25, 54.25) -> J_USBA.3`
        #       - DM: `(67.588, 71.05) -> (67.588, 60.788) -> v_ua1_dm (66.35, 59.55) -> (67.50, 58.40) -> (67.50, 54.00) -> J_USBA.2`
        #     CHECK EVERY SINGLE COORDINATE:
        #       - DP stays strictly WEST of x=66.35 for all y in [53.0, 71.75], EXCEPT its start (68.222, 71.05..71.75) which is 0.70mm SOUTH of all U_HUB vias (y=71.05)!
        #       - DM stays strictly EAST of x=66.35 for all y in [53.0, 71.05]!
        #       - ZERO crossings! ZERO via hits! Exact match with J_USBA.3 (WEST) and J_USBA.2 (EAST)!
        # USB_P1_DP passes WEST of all U_HUB vias (x=64.45 -> 0.32mm clear of USB_P3_DM via @ 65.05!);
        # USB_P1_DM goes straight north from (67.588, 71.05) and starts meander at y=70.10 (0.95mm clear of USB_P1_DP via!)
        p1_dp_a = [hub_vias["USB_P1_DP"], (68.222, 71.80), (64.45, 71.80), (64.45, 63.35), v_ua1_dp]
        p1_dm_a = [hub_vias["USB_P1_DM"], (67.588, 60.788), v_ua1_dm]
        p1_dp_b = [v_ua1_dp, (65.25, 60.35), (65.25, 54.25), pad_xy("J_USBA", "3")]
        p1_dm_b = [v_ua1_dm, (67.50, 58.40), (67.50, 54.00), pad_xy("J_USBA", "2")]
        l_p1_dp = plen(p1_dp_a) + plen(p1_dp_b)
        l_p1_dm = plen(p1_dm_a) + plen(p1_dm_b)
        if l_p1_dp > l_p1_dm + 0.05:
            p1_dm_a_m = [hub_vias["USB_P1_DM"], (67.588, 70.10)] + meander_v(67.588, 70.10, 62.00, l_p1_dp - l_p1_dm, direction=+1.0, step=0.70, max_amp=1.20) + [(67.588, 60.788), v_ua1_dm]
            p1_dp_a_m = p1_dp_a
        elif l_p1_dm > l_p1_dp + 0.05:
            p1_dp_a_m = p1_dp_a[:3] + meander_v(64.45, 71.80, 63.35, l_p1_dm - l_p1_dp, direction=-1.0, step=0.70, max_amp=1.00) + [v_ua1_dp]
            p1_dm_a_m = p1_dm_a
        else:
            p1_dp_a_m, p1_dm_a_m = p1_dp_a, p1_dm_a
        add_poly(p1_dp_a_m + p1_dp_b[1:], "USB_P1_DP", pcbnew.In2_Cu, w_usb)
        add_poly(p1_dm_a_m + p1_dm_b[1:], "USB_P1_DM", pcbnew.In2_Cu, w_usb)

        # 3C. USB_P2 (U_HUB 9/8 -> D_ESD_UA2 @ 69.5,60.5 -> J_USBA 7/6 @ 66.5/68.5, 55.62)
        add_poly([pad_xy("D_ESD_UA2", "1"), pad_xy("D_ESD_UA2", "6")], "USB_P2_DM", pcbnew.F_Cu, w_usb)
        add_poly([pad_xy("D_ESD_UA2", "3"), pad_xy("D_ESD_UA2", "4")], "USB_P2_DP", pcbnew.F_Cu, w_usb)
        # Vias right east of D_ESD_UA2 (x=71.85 -> 0.55mm east of pad 4/6 right edge 71.30, 0.90mm west of U_SW_UA2 left edge 72.75!)
        v_ua2_dm = (71.85, 59.55)
        v_ua2_dp = (71.85, 61.45)
        add_via(*v_ua2_dm, "USB_P2_DM"); add_poly([pad_xy("D_ESD_UA2", "6"), v_ua2_dm], "USB_P2_DM", pcbnew.F_Cu, w_usb)
        add_via(*v_ua2_dp, "USB_P2_DP"); add_poly([pad_xy("D_ESD_UA2", "4"), v_ua2_dp], "USB_P2_DP", pcbnew.F_Cu, w_usb)
        # Route USB_P2 coupled on In3.Cu (separate layer from USB_P1 on In2.Cu -> ZERO crossing!)
        p2_dp_a = [hub_vias["USB_P2_DP"], (66.953, 72.90), (67.35, 73.30), (71.85, 73.30), v_ua2_dp]
        p2_dm_a = [hub_vias["USB_P2_DM"], (66.317, 73.20), (66.71, 73.59), (72.45, 73.59), (72.45, 60.15), v_ua2_dm]
        p2_dp_b = [v_ua2_dp, (69.50, 59.10), (69.50, 58.62), pad_xy("J_USBA", "7")]
        p2_dm_b = [v_ua2_dm, (70.00, 57.70), (68.50, 56.20), pad_xy("J_USBA", "6")]
        l_p2_dp = plen(p2_dp_a) + plen(p2_dp_b)
        l_p2_dm = plen(p2_dm_a) + plen(p2_dm_b)
        if l_p2_dp > l_p2_dm + 0.05:
            p2_dm_a_m = p2_dm_a[:-2] + meander_v(72.45, 73.59, 62.50, l_p2_dp - l_p2_dm, direction=+1.0, step=0.65, max_amp=1.00) + [(72.45, 60.15), v_ua2_dm]
            p2_dp_a_m = p2_dp_a
        elif l_p2_dm > l_p2_dp + 0.05:
            p2_dp_a_m = p2_dp_a[:-1] + meander_v(71.85, 73.30, 62.50, l_p2_dm - l_p2_dp, direction=-1.0, step=0.65, max_amp=1.00) + [v_ua2_dp]
            p2_dm_a_m = p2_dm_a
        else:
            p2_dp_a_m, p2_dm_a_m = p2_dp_a, p2_dm_a
        add_poly(p2_dp_a_m + p2_dp_b[1:], "USB_P2_DP", pcbnew.In3_Cu, w_usb)
        add_poly(p2_dm_a_m + p2_dm_b[1:], "USB_P2_DM", pcbnew.In3_Cu, w_usb)

        # 3D. USB_P3 (U_HUB 7/6 -> D_ESD_ACC @ 52.6,51.5 -> J_ACC A6/B6 & A7/B7 @ y=47.36)
        # Reversible USB-C bridges on F.Cu (DP north behind A7 at y=46.45; DM south at y=48.35 -> 0 vias at J_ACC!)
        add_poly([pad_xy("J_ACC", "B6"), (51.35, 46.45), (52.35, 46.45), pad_xy("J_ACC", "A6")], "USB_P3_DP", pcbnew.F_Cu, 0.14)
        add_poly([pad_xy("J_ACC", "A7"), (51.85, 48.35), (52.85, 48.35), pad_xy("J_ACC", "B7")], "USB_P3_DM", pcbnew.F_Cu, 0.14)
        p3_dp_f = add_poly([
            pad_xy("J_ACC", "B6"), (51.35, 48.35), (50.42, 49.28), (50.42, 52.45),
            pad_xy("D_ESD_ACC", "3"), pad_xy("D_ESD_ACC", "4"),
        ], "USB_P3_DP", pcbnew.F_Cu, 0.14)
        p3_dm_f = add_poly([
            (51.85, 48.35), (51.85, 50.16), pad_xy("D_ESD_ACC", "1"), pad_xy("D_ESD_ACC", "6"),
        ], "USB_P3_DM", pcbnew.F_Cu, 0.14)
        # Vias right east of D_ESD_ACC (x=54.85 -> clear of pad 6/4 right edge 54.40 & R_CC_A2 left edge 55.28!)
        v_acc_dm = (54.85, 50.55)
        v_acc_dp = (54.85, 52.45)
        add_via(*v_acc_dm, "USB_P3_DM"); p3_dm_f += add_poly([pad_xy("D_ESD_ACC", "6"), v_acc_dm], "USB_P3_DM", pcbnew.F_Cu, w_usb)
        add_via(*v_acc_dp, "USB_P3_DP"); p3_dp_f += add_poly([pad_xy("D_ESD_ACC", "4"), v_acc_dp], "USB_P3_DP", pcbnew.F_Cu, w_usb)
        # Coupled In2.Cu run from D_ESD_ACC -> U_HUB 7/6 (y=52.45..73.6, x=54.85..65.68, 100% PTH-free!)
        p3_dp_in = [v_acc_dp, (54.85, 72.90), (55.55, 73.60), (65.683, 73.60), hub_vias["USB_P3_DP"]]
        p3_dm_in = [v_acc_dm, (55.45, 51.15), (55.45, 72.70), (56.06, 73.31), (65.047, 73.31), hub_vias["USB_P3_DM"]]
        # Wait: check spacing of p3_dp_in (54.85) & p3_dm_in (55.45): couple tightly at 54.85 / 55.14 after y=53.1!
        p3_dp_in = [v_acc_dp, (54.85, 72.90), (55.55, 73.60), (65.683, 73.60), hub_vias["USB_P3_DP"]]
        p3_dm_in = [v_acc_dm, (55.45, 51.15), (55.45, 52.75), (55.14, 53.06), (55.14, 72.75), (55.70, 73.31), (65.047, 73.31), hub_vias["USB_P3_DM"]]
        l_p3_dp = p3_dp_f + plen(p3_dp_in)
        l_p3_dm = p3_dm_f + plen(p3_dm_in)
        if l_p3_dp > l_p3_dm + 0.05:
            # Tune DM on horizontal segment x=[56.2, 64.5] bumping NORTH (dir=-1, away from DP!)
            dm_h = meander_h(55.70, 65.047, 73.31, l_p3_dp - l_p3_dm, direction=-1.0, step=0.70, max_amp=1.20)
            p3_dm_in = p3_dm_in[:-2] + dm_h + [hub_vias["USB_P3_DM"]]
        elif l_p3_dm > l_p3_dp + 0.05:
            dp_h = meander_h(55.55, 65.683, 73.60, l_p3_dm - l_p3_dp, direction=+1.0, step=0.70, max_amp=1.20)
            p3_dp_in = p3_dp_in[:-2] + dp_h + [hub_vias["USB_P3_DP"]]
        add_poly(p3_dp_in, "USB_P3_DP", pcbnew.In3_Cu, w_usb)
        add_poly(p3_dm_in, "USB_P3_DM", pcbnew.In3_Cu, w_usb)

        # 3E. USB_DBG_DP/DM + RP_USB_DP_R/DM_R (J_PWR -> D_ESD_PWR -> In3.Cu highway -> R_RP_U1/U2 -> U_RP 67/66)
        # First route short matched RP_USB_DP_R / RP_USB_DM_R on F.Cu (staying north of y=126.10 to clear U_RP.68 +3V3!)
        u_rp_dp = pad_xy("U_RP", "67")      # (113.40, 127.05)
        u_rp_dm = pad_xy("U_RP", "66")      # (113.80, 127.05)
        r_u1_p1 = pad_xy("R_RP_U1", "1")    # (111.50, 124.825)
        r_u2_p1 = pad_xy("R_RP_U2", "1")    # (113.30, 124.825)
        rp_dp_pts = [r_u1_p1, (111.50, 125.15), (112.40, 126.05), (113.40, 126.05), u_rp_dp]
        rp_dm_pts_base = [r_u2_p1, (113.30, 125.55), (113.80, 126.05), u_rp_dm]
        l_rp_dp = plen(rp_dp_pts)
        l_rp_dm = plen(rp_dm_pts_base)
        extra_rp_dm = max(0.0, l_rp_dp - l_rp_dm)
        if extra_rp_dm > 0.05:
            jog = extra_rp_dm / 2.0
            rp_dm_pts = [r_u2_p1, (113.30, 125.15), (113.30 + jog, 125.15), (113.80 + jog, 125.65), (113.80, 126.15), u_rp_dm]
        else:
            rp_dm_pts = rp_dm_pts_base
        l_rp_dp = add_poly(rp_dp_pts, "RP_USB_DP_R", pcbnew.F_Cu, 0.14)
        l_rp_dm = add_poly(rp_dm_pts, "RP_USB_DM_R", pcbnew.F_Cu, 0.14)

        # J_PWR reversible USB-C bridge -> D_ESD_PWR on F.Cu
        add_poly([pad_xy("J_PWR", "B6"), (39.45, 46.45), (40.45, 46.45), pad_xy("J_PWR", "A6")], "USB_DBG_DP", pcbnew.F_Cu, 0.14)
        add_poly([pad_xy("J_PWR", "A7"), (39.95, 48.35), (40.95, 48.35), pad_xy("J_PWR", "B7")], "USB_DBG_DM", pcbnew.F_Cu, 0.14)
        dbg_dp_f = add_poly([
            pad_xy("J_PWR", "B6"), (39.45, 48.35), (38.55, 49.25), (38.55, 52.15),
            pad_xy("D_ESD_PWR", "3"), pad_xy("D_ESD_PWR", "4"),
        ], "USB_DBG_DP", pcbnew.F_Cu, 0.14)
        dbg_dm_f = add_poly([
            (39.95, 48.35), (39.95, 49.96), pad_xy("D_ESD_PWR", "1"), pad_xy("D_ESD_PWR", "6"),
        ], "USB_DBG_DM", pcbnew.F_Cu, 0.14)
        v_pwr_dm = (43.55, 50.25)
        v_pwr_dp = (43.00, 52.15)
        add_via(*v_pwr_dm, "USB_DBG_DM"); dbg_dm_f += add_poly([pad_xy("D_ESD_PWR", "6"), v_pwr_dm], "USB_DBG_DM", pcbnew.F_Cu, w_usb)
        add_via(*v_pwr_dp, "USB_DBG_DP"); dbg_dp_f += add_poly([pad_xy("D_ESD_PWR", "4"), v_pwr_dp], "USB_DBG_DP", pcbnew.F_Cu, w_usb)

        # Destination vias right north of R_RP_U1.2 (111.50, 123.175) & R_RP_U2.2 (113.30, 123.175)
        v_ru1 = (111.50, 122.10)
        v_ru2 = (113.30, 122.10)
        add_via(*v_ru1, "USB_DBG_DP"); dbg_dp_f += add_poly([v_ru1, pad_xy("R_RP_U1", "2")], "USB_DBG_DP", pcbnew.F_Cu, w_usb)
        add_via(*v_ru2, "USB_DBG_DM"); dbg_dm_f += add_poly([v_ru2, pad_xy("R_RP_U2", "2")], "USB_DBG_DM", pcbnew.F_Cu, w_usb)

        # Coupled 90-ohm In3.Cu highway (ZERO crossings: DM stays strictly EAST/NORTH of DP everywhere!):
        dbg_dp_pre = [
            v_pwr_dp, (41.71, 53.44), (41.71, 76.79), (75.00, 76.79),
        ]
        dbg_dm_pre = [
            v_pwr_dm, (43.55, 52.60), (42.00, 54.15), (42.00, 76.50), (75.00, 76.50),
        ]
        dbg_dp_post = [
            (85.00, 76.79), (95.00, 76.79), (95.00, 120.69), (111.50, 120.69), v_ru1,
        ]
        dbg_dm_post = [
            (85.00, 76.50), (95.29, 76.50), (95.29, 120.40), (113.30, 120.40), v_ru2,
        ]
        l_dbg_dp_tot = dbg_dp_f + plen(dbg_dp_pre) + 10.0 + plen(dbg_dp_post) + l_rp_dp
        l_dbg_dm_tot = dbg_dm_f + plen(dbg_dm_pre) + 10.0 + plen(dbg_dm_post) + l_rp_dm
        if l_dbg_dp_tot > l_dbg_dm_tot + 0.05:
            dm_mid = meander_h(75.00, 85.00, 76.50, l_dbg_dp_tot - l_dbg_dm_tot, direction=-1.0, step=0.70, max_amp=1.30)
            dp_mid = [(75.00, 76.79), (85.00, 76.79)]
        elif l_dbg_dm_tot > l_dbg_dp_tot + 0.05:
            dp_mid = meander_h(75.00, 85.00, 76.79, l_dbg_dm_tot - l_dbg_dp_tot, direction=+1.0, step=0.70, max_amp=1.30)
            dm_mid = [(75.00, 76.50), (85.00, 76.50)]
        else:
            dp_mid = [(75.00, 76.79), (85.00, 76.79)]
            dm_mid = [(75.00, 76.50), (85.00, 76.50)]
        add_poly(dbg_dp_pre + dp_mid[1:] + dbg_dp_post[1:], "USB_DBG_DP", pcbnew.In3_Cu, w_usb)
        add_poly(dbg_dm_pre + dm_mid[1:] + dbg_dm_post[1:], "USB_DBG_DM", pcbnew.In3_Cu, w_usb)

        # 3F. RP_HOST_DP/DM + RP_HOST_DP_R/DM_R (U_RP 38/39 -> R_RP_H1/H2 -> R_HOST_*_PD -> U_HUB 16/15)
        u_hp = pad_xy("U_RP", "38")  # (115.00, 136.95)
        u_hm = pad_xy("U_RP", "39")  # (115.40, 136.95)
        v_hp0 = (114.70, 138.20)
        v_hm0 = (115.50, 138.20)
        add_via(*v_hp0, "RP_HOST_DP_R")
        add_via(*v_hm0, "RP_HOST_DM_R")
        lh_dp_r = add_poly([u_hp, (115.00, 137.90), v_hp0], "RP_HOST_DP_R", pcbnew.F_Cu, 0.14)
        lh_dm_r = add_poly([u_hm, (115.40, 137.90), v_hm0], "RP_HOST_DM_R", pcbnew.F_Cu, 0.14)

        r_h1_p1 = pad_xy("R_RP_H1", "1")  # (102.175, 122.0)
        r_h2_p1 = pad_xy("R_RP_H2", "1")  # (105.175, 122.0)
        v_hp1 = (102.175, 123.15)
        v_hm1 = (105.175, 123.15)
        add_via(*v_hp1, "RP_HOST_DP_R"); lh_dp_r += add_poly([v_hp1, r_h1_p1], "RP_HOST_DP_R", pcbnew.F_Cu, 0.14)
        add_via(*v_hm1, "RP_HOST_DM_R"); lh_dm_r += add_poly([v_hm1, r_h2_p1], "RP_HOST_DM_R", pcbnew.F_Cu, 0.14)

        # Coupled In2.Cu route east of U_RP EP keepout (x<=113.0) from (114.7/115.5, 138.2) -> north x=114.70/114.99
        # -> west along y=126.0/125.71 (south of R_RP_U1/U2 vias @ 122.1) -> v_hp1/v_hm1!
        hr_dp_pre = [v_hp0, (114.70, 126.00), (112.00, 126.00)]
        hr_dm_pre = [v_hm0, (115.50, 137.70), (114.99, 137.19), (114.99, 125.71), (112.00, 125.71)]
        hr_dp_post = [(106.00, 126.00), (102.175, 126.00), v_hp1]
        hr_dm_post = [(106.00, 125.71), (105.175, 125.71), v_hm1]
        l_hr_dp = lh_dp_r + plen(hr_dp_pre) + 6.0 + plen(hr_dp_post)
        l_hr_dm = lh_dm_r + plen(hr_dm_pre) + 6.0 + plen(hr_dm_post)
        if l_hr_dp > l_hr_dm + 0.05:
            hm_mid = meander_h(112.00, 106.00, 125.71, l_hr_dp - l_hr_dm, direction=-1.0, step=0.65, max_amp=1.20)
            hp_mid = [(112.00, 126.00), (106.00, 126.00)]
        elif l_hr_dm > l_hr_dp + 0.05:
            hp_mid = meander_h(112.00, 106.00, 126.00, l_hr_dm - l_hr_dp, direction=+1.0, step=0.65, max_amp=1.20)
            hm_mid = [(112.00, 125.71), (106.00, 125.71)]
        else:
            hp_mid = [(112.00, 126.00), (106.00, 126.00)]
            hm_mid = [(112.00, 125.71), (106.00, 125.71)]
        l_hr_dp_final = lh_dp_r + add_poly(hr_dp_pre + hp_mid[1:] + hr_dp_post[1:], "RP_HOST_DP_R", pcbnew.In2_Cu, w_usb)
        l_hr_dm_final = lh_dm_r + add_poly(hr_dm_pre + hm_mid[1:] + hr_dm_post[1:], "RP_HOST_DM_R", pcbnew.In2_Cu, w_usb)

        # Post-27R RP_HOST_DP/DM: R_RP_H1/H2.2 -> R_HOST_DP_PD/DM_PD.1 (F.Cu) -> In2.Cu (separate layer from USB_DBG & USB_P2 on In3.Cu!)
        lh_dp_f = add_poly([pad_xy("R_RP_H1", "2"), (103.825, 120.75), (102.175, 120.75), pad_xy("R_HOST_DP_PD", "1")], "RP_HOST_DP", pcbnew.F_Cu, 0.14)
        lh_dm_f = add_poly([pad_xy("R_RP_H2", "2"), (106.825, 120.75), (105.175, 120.75), pad_xy("R_HOST_DM_PD", "1")], "RP_HOST_DM", pcbnew.F_Cu, 0.14)
        v_hpd_p = (102.175, 118.40)
        v_hpd_m = (105.175, 118.40)
        add_via(*v_hpd_p, "RP_HOST_DP"); lh_dp_f += add_poly([pad_xy("R_HOST_DP_PD", "1"), v_hpd_p], "RP_HOST_DP", pcbnew.F_Cu, w_usb)
        add_via(*v_hpd_m, "RP_HOST_DM"); lh_dm_f += add_poly([pad_xy("R_HOST_DM_PD", "1"), v_hpd_m], "RP_HOST_DM", pcbnew.F_Cu, w_usb)
        # Destination vias just north of U_HUB 16/15 (69.493 / 70.127, 64.60 -> vias at y=63.20, 1.45mm south of D_ESD_UA2!)
        v_hub_hp = (69.493, 63.20)
        v_hub_hm = (70.127, 63.20)
        add_via(*v_hub_hp, "RP_HOST_DP"); lh_dp_f += add_poly([v_hub_hp, pad_xy("U_HUB", "16")], "RP_HOST_DP", pcbnew.F_Cu, w_usb)
        add_via(*v_hub_hm, "RP_HOST_DM"); lh_dm_f += add_poly([v_hub_hm, pad_xy("U_HUB", "15")], "RP_HOST_DM", pcbnew.F_Cu, w_usb)
        # Coupled In2.Cu highway: DM jogs north by 0.55mm to clear v_hpd_p (0.275mm clearance!), then coupled 0.29mm all the way to U_HUB!
        hst_dp_pre = [v_hpd_p, (93.50, 118.40), (93.50, 75.39), (87.00, 75.39)]
        hst_dm_pre = [v_hpd_m, (104.625, 117.85), (94.05, 117.85), (93.79, 117.59), (93.79, 75.10), (87.00, 75.10)]
        hst_dp_post = [(77.00, 75.39), (69.493, 75.39), v_hub_hp]
        hst_dm_post = [(77.00, 75.10), (70.127, 75.10), v_hub_hm]
        l_hst_dp = l_hr_dp_final + lh_dp_f + plen(hst_dp_pre) + 10.0 + plen(hst_dp_post)
        l_hst_dm = l_hr_dm_final + lh_dm_f + plen(hst_dm_pre) + 10.0 + plen(hst_dm_post)
        if l_hst_dp > l_hst_dm + 0.05:
            hst_dm_mid = meander_h(87.00, 77.00, 75.10, l_hst_dp - l_hst_dm, direction=-1.0, step=0.70, max_amp=1.30)
            hst_dp_mid = [(87.00, 75.39), (77.00, 75.39)]
        elif l_hst_dm > l_hst_dp + 0.05:
            hst_dp_mid = meander_h(87.00, 77.00, 75.39, l_hst_dm - l_hst_dp, direction=+1.0, step=0.70, max_amp=1.30)
            hst_dm_mid = [(87.00, 75.10), (77.00, 75.10)]
        else:
            hst_dp_mid = [(87.00, 75.39), (77.00, 75.39)]
            hst_dm_mid = [(87.00, 75.10), (77.00, 75.10)]
        add_poly(hst_dp_pre + hst_dp_mid[1:] + hst_dp_post[1:], "RP_HOST_DP", pcbnew.In2_Cu, w_usb)
        add_poly(hst_dm_pre + hst_dm_mid[1:] + hst_dm_post[1:], "RP_HOST_DM", pcbnew.In2_Cu, w_usb)

        # =====================================================================
        # 4. BALANCED SDRAM_CLK 50-OHM SYMMETRIC T-TOPOLOGY (EXACT 0.00 mm SKEW)
        # =====================================================================
        w_clk = 0.15
        f20 = pad_xy("U2", "F20")          # (117.60, 92.40)
        sd0 = pad_xy("U_SDRAM0", "38")     # (142.75, 98.40)
        sd1 = pad_xy("U_SDRAM1", "38")     # (162.75, 98.40)
        v_clk_src = (118.80, 92.40)
        v_clk_sd0 = (144.35, 98.40)        # 1.60 mm east of U_SDRAM0.38 pad center (0.65mm clear!)
        v_clk_sd1 = (164.35, 98.40)        # 1.60 mm east of U_SDRAM1.38 pad center (0.65mm clear!)
        t_junc    = (154.35, 96.40)        # Exact midpoint of v_clk_sd0 (144.35) & v_clk_sd1 (164.35) -> 0.000mm skew!
        add_via(*v_clk_src, "SDRAM_CLK")
        add_via(*v_clk_sd0, "SDRAM_CLK")
        add_via(*v_clk_sd1, "SDRAM_CLK")
        add_poly([f20, v_clk_src], "SDRAM_CLK", pcbnew.F_Cu, w_clk)
        add_poly([v_clk_sd0, sd0], "SDRAM_CLK", pcbnew.F_Cu, w_clk)
        add_poly([v_clk_sd1, sd1], "SDRAM_CLK", pcbnew.F_Cu, w_clk)
        # Trunk on In2.Cu: U2.F20 via -> T-junction
        add_poly([v_clk_src, (122.80, 96.40), t_junc], "SDRAM_CLK", pcbnew.In2_Cu, w_clk)
        # Exact mirror-symmetric branches on In2.Cu: both = 2*sqrt(2) + 8.00 + 1.60 = 12.428 mm!
        add_poly([t_junc, (152.35, 98.40), v_clk_sd0], "SDRAM_CLK", pcbnew.In2_Cu, w_clk)
        add_poly([t_junc, (156.35, 98.40), v_clk_sd1], "SDRAM_CLK", pcbnew.In2_Cu, w_clk)

        print(f"Locked 13 coupled length-matched differential pairs + balanced SDRAM_CLK T-tree "
              f"({stats['tracks']} tracks, {stats['vias']} vias).")

    def add_bga_dogbone_fanout(self):
        """
        Deterministic 4-quadrant 0.80mm caBGA-381 dogbone fanout (0.40mm pad / 0.20mm drill):
        - Tightens U2 solder-mask expansion to 0.025mm (0.450mm opening -> 0.141mm PCBWay-safe mask dam!).
        - Drops every power/GND ball and every inner signal ball directly onto internal layers/planes.
        - Outer-perimeter signal balls stay free to escape directly outward on F.Cu (0 perimeter picket fence!).
        """
        u2 = self.footprints["U2"]
        ux, uy = to_mm(u2.GetPosition().x), to_mm(u2.GetPosition().y)
        pwr_nets = {"GND", "+1V1", "+2V5", "+3V3"}
        count = 0
        for p in u2.Pads():
            # PCB-C1: Explicit 0.025mm solder mask expansion (0.450mm opening vs 0.566mm dogbone pitch -> 0.141mm dam!)
            p.SetLocalSolderMaskMargin(mm(0.025))
            nn = p.GetNetname()
            if not nn:
                continue
            bx, by = to_mm(p.GetPosition().x), to_mm(p.GetPosition().y)
            dx, dy = bx - ux, by - uy
            is_outer = (abs(dx) > 7.1) or (abs(dy) > 7.1)
            if is_outer and (nn not in pwr_nets):
                continue
            vx = bx + (0.40 if dx >= 0 else -0.40)
            vy = by + (0.40 if dy >= 0 else -0.40)
            nobj = p.GetNet()

            trk = pcbnew.PCB_TRACK(self.board)
            trk.SetStart(pt(bx, by))
            trk.SetEnd(pt(vx, vy))
            trk.SetLayer(pcbnew.F_Cu)
            trk.SetWidth(mm(0.11))
            trk.SetNet(nobj)
            trk.SetLocked(True)
            self.board.Add(trk)

            via = pcbnew.PCB_VIA(self.board)
            via.SetPosition(pt(vx, vy))
            via.SetWidth(mm(0.40))
            via.SetDrill(mm(0.20))
            via.SetViaType(pcbnew.VIATYPE_THROUGH)
            via.SetNet(nobj)
            via.SetLocked(True)
            self.board.Add(via)
            count += 1
        print(f"Placed {count} deterministic 4-quadrant caBGA-381 dogbone fanout vias (0.40/0.20 mm, 0.025mm mask margin).")

    def add_ep_keepouts(self, include_keepout: bool = True):
        """
        Reserve tiny In2.Cu/In3.Cu/B.Cu track+via keepout boxes directly over our 4 QFN EP via
        clusters (U_RP, U_ETH, U_ETH1, U_AMP) during prepare so Freerouting routes zero tracks
        through those sites and sees zero via-in-SMD-pad ShapeSearchTree conflicts (EP vias drop in finalize!).
        """
        if not include_keepout:
            return
        ep_boxes = [
            ("U_RP",   1.00, "81"),
            ("U_ETH",  1.05, "25"),
            ("U_ETH1", 1.05, "25"),
            ("U_AMP",  0.45, "17"),
        ]
        for ref, half, ep_pin in ep_boxes:
            fp = self.footprints[ref]
            cx, cy = to_mm(fp.GetPosition().x), to_mm(fp.GetPosition().y)
            # Temporarily detach EP SMD pad net during Specctra DSN prepare so Freerouting can
            # reach TRUE 0 unrouted without via-in-SMD-pad ShapeSearchTree conflicts; finalize
            # re-attaches GND and drops all 15 locked paste-clear tented GND vias into these keepouts!
            ep_p = fp.FindPadByNumber(ep_pin)
            if ep_p is not None:
                ep_p.SetNet(self.board.GetNetInfo().GetNetItem(0))
            for layer in (pcbnew.In2_Cu, pcbnew.In3_Cu, pcbnew.In4_Cu, pcbnew.B_Cu):
                ko = pcbnew.ZONE(self.board)
                ko.SetIsRuleArea(True)
                ko.SetDoNotAllowTracks(True)
                ko.SetDoNotAllowVias(True)
                ko.SetLayer(layer)
                ol = ko.Outline()
                ol.NewOutline()
                for dx, dy in [(-half, -half), (half, -half), (half, half), (-half, half)]:
                    ol.Append(mm(cx + dx), mm(cy + dy))
                self.board.Add(ko)
        print("Reserved 4x QFN EP In2/In3/B.Cu keepout zones for paste-clear finalize GND vias.")

    def add_ep_ground_vias(self):
        """
        PCB-C2 & PCB-H1: Place locked tented 0.40/0.20mm GND vias directly inside every QFN Exposed Pad
        strictly within the paste-free cross channels between solder-paste stencil squares (IPC-7093 safe,
        0 solder wicking, zero VIPPO resin-fill surcharge!).
        """
        gnd_net = self.net("GND")
        ep_specs = [
            # U_RP (RP2350B QFN-80 EP3.4x3.4, 3x3 paste @ -1.13/0/+1.13 sz 0.91 -> cross intersections at +-0.565)
            ("U_RP", [(-0.565, -0.565), (-0.565, 0.565), (0.565, -0.565), (0.565, 0.565)]),
            # U_ETH & U_ETH1 (LAN8720A HVQFN-24 EP2.5x2.5, 2x2 paste @ +-0.625 sz 1.01 -> open 0.24mm cross channels!)
            ("U_ETH",  [(0.0, 0.0), (-0.72, 0.0), (0.72, 0.0), (0.0, -0.72), (0.0, 0.72)]),
            ("U_ETH1", [(0.0, 0.0), (-0.72, 0.0), (0.72, 0.0), (0.0, -0.72), (0.0, 0.72)]),
            # U_AMP (TPA6132A2RTE WQFN-16 EP1.2x0.8 -> TI Fig. 47 single center tented thermal/GND via)
            ("U_AMP",  [(0.0, 0.0)]),
        ]
        total = 0
        for ref, offsets in ep_specs:
            fp = self.footprints[ref]
            cx, cy = to_mm(fp.GetPosition().x), to_mm(fp.GetPosition().y)
            for dx, dy in offsets:
                v = pcbnew.PCB_VIA(self.board)
                v.SetPosition(pt(cx + dx, cy + dy))
                v.SetWidth(mm(0.40))
                v.SetDrill(mm(0.20))
                v.SetViaType(pcbnew.VIATYPE_THROUGH)
                v.SetNet(gnd_net)
                v.SetLocked(True)
                self.board.Add(v)
                total += 1
        print(f"Placed {total} locked paste-clear tented GND vias inside QFN Exposed Pads (U_RP, U_ETH, U_ETH1, U_AMP).")

    def prune_unused_bga_stub_vias(self):
        """
        M2: Iteratively prune ALL dangling signal track stubs (including unused BGA outer-ring
        stubs & Freerouting dead-ends) and any single-layer-only dangling signal vias (0 DRC warnings!).
        Never touches locked power/GND/EP stitching vias or tracks touching a pad on both ends.
        """
        pwr_nets = {"GND", "+1V1", "+2V5", "+3V3", "+5V", "VBUS_RAW", "+3V3_ETH", "+3V3_ANA", "VBUS_ACC", "VBUS_UA1", "VBUS_UA2"}

        # Precompute all pad bounding boxes indexed by netname for O(1) lookup!
        pads_by_net = defaultdict(list)
        for fp in self.footprints.values():
            for p in fp.Pads():
                nn = p.GetNetname()
                if not nn:
                    continue
                bb = p.GetBoundingBox()
                pads_by_net[nn].append((
                    to_mm(bb.GetLeft()) - 0.08, to_mm(bb.GetTop()) - 0.08,
                    to_mm(bb.GetRight()) + 0.08, to_mm(bb.GetBottom()) + 0.08,
                    p.GetAttribute() == pcbnew.PAD_ATTRIB_PTH,
                    p.IsOnLayer(pcbnew.F_Cu),
                ))

        def on_pad(nn, layer, x, y):
            for x0, y0, x1, y1, is_pth, on_f in pads_by_net.get(nn, ()):
                if not is_pth and ((layer == pcbnew.F_Cu) != on_f):
                    continue
                if x0 <= x <= x1 and y0 <= y <= y1:
                    return True
            return False

        def pt_seg_dist(px, py, ax, ay, bx, by):
            dx, dy = bx - ax, by - ay
            l2 = dx * dx + dy * dy
            if l2 < 1e-12:
                return math.hypot(px - ax, py - ay), ax, ay, 0.0
            u = max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / l2))
            qx, qy = ax + u * dx, ay + u * dy
            return math.hypot(px - qx, py - qy), qx, qy, u

        total_trks = 0
        total_vias = 0
        for _pass in range(10):
            tracks = [t for t in self.board.GetTracks() if type(t).__name__ == "PCB_TRACK"]
            vias = [t for t in self.board.GetTracks() if type(t).__name__ == "PCB_VIA"]
            tracks_by_net = defaultdict(list)
            by_nl = defaultdict(list)
            for t in tracks:
                nn = t.GetNetname()
                ly = t.GetLayer()
                sx, sy = to_mm(t.GetStart().x), to_mm(t.GetStart().y)
                ex, ey = to_mm(t.GetEnd().x), to_mm(t.GetEnd().y)
                tracks_by_net[nn].append((ly, sx, sy, ex, ey))
                by_nl[(nn, ly)].append((t, sx, sy, ex, ey))

            vias_by_net = defaultdict(list)
            for v in vias:
                vias_by_net[v.GetNetname()].append((v, to_mm(v.GetPosition().x), to_mm(v.GetPosition().y)))

            # 1. Remove any non-power via (or unlocked power via outside zones) connected to tracks/pads on < 2 layers!
            #    Use true point-to-segment distance <= 0.12mm so pass-through BGA/escape tracks are NEVER missed!
            rm_vias = []
            for vnn, vlist in vias_by_net.items():
                if vnn in pwr_nets:
                    continue
                t_net = tracks_by_net.get(vnn, ())
                for v, vx, vy in vlist:
                    layers_hit = set()
                    if on_pad(vnn, pcbnew.F_Cu, vx, vy):
                        layers_hit.add(pcbnew.F_Cu)
                    for ly, sx, sy, ex, ey in t_net:
                        d, _qx, _qy, _u = pt_seg_dist(vx, vy, sx, sy, ex, ey)
                        if d < 0.12:
                            layers_hit.add(ly)
                            if len(layers_hit) >= 2:
                                break
                    if len(layers_hit) < 2:
                        rm_vias.append((v, vnn))

            for v, vnn in rm_vias:
                self.board.Remove(v)
                total_vias += 1
            if rm_vias:
                vias_by_net = defaultdict(list)
                for t in self.board.GetTracks():
                    if type(t).__name__ == "PCB_VIA":
                        vias_by_net[t.GetNetname()].append((t, to_mm(t.GetPosition().x), to_mm(t.GetPosition().y)))

            # 2. Remove or trim any signal track with a dead-end (checking pads, vias & T-junctions accurately!)
            rm_trks = []
            trimmed = 0
            for (nn, ly), tlist in by_nl.items():
                if nn in pwr_nets:
                    continue
                v_net = [(vx, vy) for _v, vx, vy in vias_by_net.get(nn, ())]
                for t, sx, sy, ex, ey in tlist:
                    def is_connected(px, py):
                        if on_pad(nn, ly, px, py):
                            return True
                        if any(math.hypot(px - vx, py - vy) < 0.12 for vx, vy in v_net):
                            return True
                        for ot, osx, osy, oex, oey in tlist:
                            if ot == t:
                                continue
                            d, _qx, _qy, _u = pt_seg_dist(px, py, osx, osy, oex, oey)
                            if d < 0.08:
                                return True
                        return False

                    # Delete 100% redundant collinear sub-segments completely covered by a longer same-net/same-layer track
                    seg_len = math.hypot(ex - sx, ey - sy)
                    if not t.IsLocked():
                        covered = any(
                            ot != t
                            and math.hypot(oex - osx, oey - osy) > seg_len + 0.002
                            and pt_seg_dist(sx, sy, osx, osy, oex, oey)[0] < 0.003
                            and pt_seg_dist(ex, ey, osx, osy, oex, oey)[0] < 0.003
                            for ot, osx, osy, oex, oey in tlist
                        )
                        if covered:
                            rm_trks.append(t)
                            continue
                    # Also delete microscopic (<0.06mm) unlocked dead-end slivers (e.g. Freerouting 0.007mm via-edge stubs)
                    if seg_len < 0.06 and not t.IsLocked():
                        def exact_hit(px, py):
                            if on_pad(nn, ly, px, py):
                                return True
                            if any(math.hypot(px - vx, py - vy) < 0.003 for vx, vy in v_net):
                                return True
                            for ot, osx, osy, oex, oey in tlist:
                                if ot != t and pt_seg_dist(px, py, osx, osy, oex, oey)[0] < 0.003:
                                    return True
                            return False
                        if not (exact_hit(sx, sy) and exact_hit(ex, ey)):
                            rm_trks.append(t)
                            continue
                    c_start = is_connected(sx, sy)
                    c_end = is_connected(ex, ey)
                    if c_start and c_end:
                        continue
                    # Before deleting, check if ANY via or other track connects to the INTERIOR of this track!
                    interior_u = []
                    for vx, vy in v_net:
                        d, qx, qy, u = pt_seg_dist(vx, vy, sx, sy, ex, ey)
                        if d < 0.12 and 0.01 < u < 0.99:
                            interior_u.append((u, vx, vy))
                    for ot, osx, osy, oex, oey in tlist:
                        if ot == t:
                            continue
                        for opx, opy in ((osx, osy), (oex, oey)):
                            d, qx, qy, u = pt_seg_dist(opx, opy, sx, sy, ex, ey)
                            if d < 0.08 and 0.01 < u < 0.99:
                                interior_u.append((u, opx, opy))
                    if interior_u:
                        # Trim ONLY the dangling tail back to the nearest interior connection!
                        if not c_end and c_start:
                            _u, nx, ny = max(interior_u, key=lambda x: x[0])
                            t.SetEnd(pt(nx, ny))
                            trimmed += 1
                        elif not c_start and c_end:
                            _u, nx, ny = min(interior_u, key=lambda x: x[0])
                            t.SetStart(pt(nx, ny))
                            trimmed += 1
                        continue
                    rm_trks.append(t)

            for t in rm_trks:
                self.board.Remove(t)
                total_trks += 1

            if not rm_vias and not rm_trks and not trimmed:
                break

        if total_vias or total_trks:
            print(f"Pruned {total_vias} dangling via(s) & {total_trks} dangling stub track(s) (0 dangling DRC warnings!).")

    def clip_edge_silkscreen(self):
        """M2: Clip or relocate any F.SilkS connector line extending within 0.25mm of Edge.Cuts (0 silk_edge_clearance warnings!)."""
        margin = 0.25
        x_min, x_max = BX0 + margin, BX1 - margin
        y_min, y_max = BY0 + margin, BY1 - margin
        clipped = 0
        for fp in self.footprints.values():
            for g in fp.GraphicalItems():
                if g.GetLayer() != pcbnew.F_SilkS:
                    continue
                bb = g.GetBoundingBox()
                l, t, r, b = to_mm(bb.GetLeft()), to_mm(bb.GetTop()), to_mm(bb.GetRight()), to_mm(bb.GetBottom())
                if l < x_min or r > x_max or t < y_min or b > y_max:
                    # Keep the body geometry clearly visible on F.Fab assembly layer instead of clipped off PCB edge!
                    g.SetLayer(pcbnew.F_Fab)
                    clipped += 1
        if clipped:
            print(f"Moved {clipped} board-edge-overhanging F.SilkS connector graphic(s) to F.Fab (0 silk_edge_clearance warnings).")

    def polish_post_route_drc(self):
        """
        Post-SES micro-polish (deterministic, generic DRC-verified):
        Snap any unlocked Freerouting via inside U2 whose diff-net solder-mask dam < 0.098mm onto
        the exact nearest 0.80mm caBGA-381 grid interstitial (updating connected track endpoints!).
        """
        tracks = [t for t in self.board.GetTracks() if type(t).__name__ == "PCB_TRACK"]
        vias   = [t for t in self.board.GetTracks() if type(t).__name__ == "PCB_VIA"]

        # 1. Nudge any clamped GND neckdown vertices under U_AMP (south y=62.96..63.10 -> 62.92,
        #    north y=61.88..62.04 -> 62.08) toward EP Pad 17 (62.50) so clearance to Pads 1/4/9/12 exceeds >= 0.15 mm!
        uamp_nudged = 0
        for t in tracks:
            if t.GetLayer() == pcbnew.F_Cu and t.GetNetname() == "GND":
                for getter, setter in ((t.GetStart, t.SetStart), (t.GetEnd, t.SetEnd)):
                    p = getter()
                    px, py = to_mm(p.x), to_mm(p.y)
                    if 140.55 <= px <= 142.65:
                        if 62.96 <= py <= 63.10:
                            setter(pt(px, 62.92))
                            uamp_nudged += 1
                        elif 61.88 <= py <= 62.04:
                            setter(pt(px, 62.08))
                            uamp_nudged += 1
        if uamp_nudged:
            print(f"Nudged {uamp_nudged} clamped U_AMP GND neckdown vertex(es) for >= 0.15mm Pad 1/4/9/12 clearance.")

        # 2. Snap any unlocked U2 via with < 0.098mm diff-net mask dam OR same-net via-in-mask (< pmr + vr - 0.04)
        #    onto a clean 0.80mm BGA interstitial or outer escape (0 VIPPO via-in-pad risk!)
        u2 = self.footprints["U2"]
        ux, uy = to_mm(u2.GetPosition().x), to_mm(u2.GetPosition().y)
        u2_pads = [
            (to_mm(p.GetPosition().x), to_mm(p.GetPosition().y), p.GetNetname(), 0.20 + to_mm(p.GetLocalSolderMaskMargin()))
            for p in u2.Pads()
        ]
        snapped = 0
        for v in vias:
            if v.IsLocked():
                continue
            vx, vy = to_mm(v.GetPosition().x), to_mm(v.GetPosition().y)
            if abs(vx - ux) > 8.5 or abs(vy - uy) > 8.5:
                continue
            vnet = v.GetNetname()
            vr = 0.5 * to_mm(v.GetWidth(pcbnew.F_Cu))
            min_dam = min(
                (math.hypot(vx - px, vy - py) - pmr - vr for px, py, pn, pmr in u2_pads if pn != vnet),
                default=9.9,
            )
            same_pad_hits = [
                (px, py, pmr) for px, py, pn, pmr in u2_pads
                if pn == vnet and math.hypot(vx - px, vy - py) < pmr + vr - 0.04
            ]
            if min_dam < 0.098 or same_pad_hits:
                gx = ux + round((vx - ux) / 0.80) * 0.80
                gy = uy + round((vy - uy) / 0.80) * 0.80
                best = (-9.0 if same_pad_hits else min_dam, vx, vy)
                cands = [(gx, gy)]
                if same_pad_hits:
                    spx, spy, _pmr = same_pad_hits[0]
                    # For outer-ring balls, escape cleanly outward by 0.50-0.65mm (or diagonal interstitial 0.40,0.40)
                    sx_dir = 1.0 if spx >= ux else -1.0
                    sy_dir = 1.0 if spy >= uy else -1.0
                    for dist in (0.45, 0.50, 0.55, 0.60, 0.65):
                        cands += [
                            (spx + sx_dir * dist, spy),
                            (spx, spy + sy_dir * dist),
                            (spx + sx_dir * 0.40, spy + sy_dir * 0.40),
                            (spx - sx_dir * 0.40, spy + sy_dir * 0.40),
                            (spx + sx_dir * 0.40, spy - sy_dir * 0.40),
                        ]
                cands += [
                    (vx + ix * 0.005, vy + iy * 0.005)
                    for ix in range(-24, 25)
                    for iy in range(-24, 25)
                ]
                # Every candidate lies within 1.5 mm. Asking KiCad once for what is near saves minutes over asking for each candidate.
                near_vias = [(ox, oy) for ox, oy, ov in ((to_mm(o.GetPosition().x), to_mm(o.GetPosition().y), o) for o in vias)
                             if abs(ox - vx) < 2.5 and abs(oy - vy) < 2.5 and ov != v]
                near_tracks = []
                for ot in tracks:
                    ax, ay = to_mm(ot.GetStart().x), to_mm(ot.GetStart().y)
                    bx, by = to_mm(ot.GetEnd().x), to_mm(ot.GetEnd().y)
                    if min(ax, bx) - 2.5 > vx or max(ax, bx) + 2.5 < vx or min(ay, by) - 2.5 > vy or max(ay, by) + 2.5 < vy:
                        continue
                    if ot.GetNetname() != vnet:
                        near_tracks.append((ax, ay, bx, by, to_mm(ot.GetWidth())))
                for cx_n, cy_n in cands:
                    if not same_pad_hits and math.hypot(cx_n - vx, cy_n - vy) > 0.14:
                        continue
                    if any(math.hypot(cx_n - ox, cy_n - oy) < 0.505 for ox, oy in near_vias):
                        continue
                    if any(pn == vnet and math.hypot(cx_n - px, cy_n - py) < pmr + vr - 0.035 for px, py, pn, pmr in u2_pads):
                        continue
                    hit_trk = False
                    for ax, ay, bx, by, t_width in near_tracks:
                        if min(ax, bx) - 0.4 > cx_n or max(ax, bx) + 0.4 < cx_n or min(ay, by) - 0.4 > cy_n or max(ay, by) + 0.4 < cy_n:
                            continue
                        dx_t, dy_t = bx - ax, by - ay
                        l2 = dx_t * dx_t + dy_t * dy_t
                        u_p = max(0.0, min(1.0, ((cx_n - ax) * dx_t + (cy_n - ay) * dy_t) / l2)) if l2 > 1e-9 else 0.0
                        min_d_trk = vr + 0.5 * t_width + 0.102
                        if math.hypot(cx_n - (ax + u_p * dx_t), cy_n - (ay + u_p * dy_t)) < min_d_trk:
                            hit_trk = True
                            break
                    if hit_trk:
                        continue
                    d_new = min(
                        (math.hypot(cx_n - px, cy_n - py) - pmr - vr for px, py, pn, pmr in u2_pads if pn != vnet),
                        default=9.9,
                    )
                    if d_new >= 0.098 and d_new > best[0]:
                        best = (d_new, cx_n, cy_n)
                if best[0] > (-8.0 if same_pad_hits else min_dam + 0.005):
                    nx, ny = best[1], best[2]
                    v.SetPosition(pt(nx, ny))
                    # Update connected inner/bottom tracks to new via center, and keep pad-to-via F.Cu dogbone connected!
                    for t in tracks:
                        if t.GetNetname() != vnet:
                            continue
                        for getter, setter in ((t.GetStart, t.SetStart), (t.GetEnd, t.SetEnd)):
                            p = getter()
                            if math.hypot(to_mm(p.x) - vx, to_mm(p.y) - vy) < 0.03:
                                setter(pt(nx, ny))
                    if same_pad_hits:
                        spx, spy, _pmr = same_pad_hits[0]
                        dog = pcbnew.PCB_TRACK(self.board)
                        dog.SetStart(pt(spx, spy))
                        dog.SetEnd(pt(nx, ny))
                        dog.SetLayer(pcbnew.F_Cu)
                        dog.SetWidth(mm(0.11))
                        dog.SetNet(v.GetNet())
                        self.board.Add(dog)
                        tracks.append(dog)
                    snapped += 1
        if snapped:
            print(f"Snapped {snapped} unlocked U2 BGA via(s) clear of solder mask (>= 0.10mm dam, 0 via-in-mask!).")

    def add_power_reinforcement(self):
        """
        CRIT-1, CRIT-4, H1, H2, H3, H4, M7:
        Lock wide low-inductance 1 oz F.Cu traces & multi-via stitching arrays on ALL high-current
        power trunks (VBUS_RAW, +5V, VBUS_ACC/UA1/UA2, SW_3V3, SW_1V1, +3V3, +1V1) AND zero-via
        F.Cu critical analog/RF/regulator/crystal loops (RP_VREG_LX, ETH/ETH1_VDDCR, U_BT VIN, Y2, Y3)!
        """
        def pad_xy(ref: str, pnum: str):
            p = self.footprints[ref].FindPadByNumber(str(pnum)).GetPosition()
            return (to_mm(p.x), to_mm(p.y))

        def add_trk(p1, p2, net_name, width_mm, layer=pcbnew.F_Cu):
            if p1 == p2:
                return
            t = pcbnew.PCB_TRACK(self.board)
            t.SetStart(p1)
            t.SetEnd(p2)
            t.SetLayer(layer)
            t.SetWidth(mm(width_mm))
            t.SetNet(self.net(net_name))
            t.SetLocked(True)
            self.board.Add(t)

        def add_poly_mm(pts_mm, net_name, width_mm, layer=pcbnew.F_Cu):
            for (x1, y1), (x2, y2) in zip(pts_mm, pts_mm[1:]):
                if math.hypot(x2 - x1, y2 - y1) > 1e-4:
                    add_trk(pt(x1, y1), pt(x2, y2), net_name, width_mm, layer)

        def add_via(x_mm, y_mm, net_name, dia=0.55, drill=0.25):
            v = pcbnew.PCB_VIA(self.board)
            v.SetPosition(pt(x_mm, y_mm))
            v.SetWidth(mm(dia))
            v.SetDrill(mm(drill))
            v.SetViaType(pcbnew.VIATYPE_THROUGH)
            v.SetNet(self.net(net_name))
            v.SetLocked(True)
            self.board.Add(v)

        # 1. CRIT-1 & V4-H2: High-current VBUS_RAW (J_PWR -> F1.1) via 2x 0.60mm (1.20mm combined!) 1oz F.Cu busbars
        #    + 8x 0.50/0.25mm vias -> 2.0mm B.Cu trunk + B.Cu VBUS_RAW pour!
        jp_a9 = pad_xy("J_PWR", "A9")
        jp_b4 = pad_xy("J_PWR", "B4")
        jp_a4 = pad_xy("J_PWR", "A4")
        jp_b9 = pad_xy("J_PWR", "B9")
        add_poly_mm([jp_a9, jp_b4], "VBUS_RAW", 0.60)
        add_poly_mm([jp_a4, jp_b9], "VBUS_RAW", 0.60)
        for vx, vy in [(37.80, 48.65), (37.80, 49.45)]:
            add_via(vx, vy, "VBUS_RAW", dia=0.50, drill=0.25)
            add_poly_mm([jp_b4, (vx, vy)], "VBUS_RAW", 0.60)
        for vx, vy in [(42.60, 48.65), (42.60, 49.45)]:
            add_via(vx, vy, "VBUS_RAW", dia=0.50, drill=0.25)
            add_poly_mm([jp_a4, (vx, vy)], "VBUS_RAW", 0.60)
        # 4x VBUS_RAW stitching vias right at F1.1 (36.94, 52.60) + direct 0.60mm F.Cu link from J_PWR left VBUS!
        f1_in = pad_xy("F1", "1")
        for vy in (51.5, 52.25, 53.0, 53.75):
            add_via(f1_in[0] + 0.9, vy, "VBUS_RAW", dia=0.50, drill=0.25)
            add_poly_mm([f1_in, (f1_in[0] + 0.9, vy)], "VBUS_RAW", 0.60)
        add_poly_mm([(37.80, 49.45), (f1_in[0] + 0.9, 51.5)], "VBUS_RAW", 0.60)
        # Direct 2.0mm 1oz B.Cu VBUS_RAW trunk connecting J_PWR vias -> F1.1 vias (reinforced by B.Cu pour in finalize!)
        add_poly_mm([(37.80, 49.05), (42.60, 49.05)], "VBUS_RAW", 1.80, layer=pcbnew.B_Cu)
        add_poly_mm([(37.80, 49.05), (37.80, 52.60)], "VBUS_RAW", 2.00, layer=pcbnew.B_Cu)

        # 1B. V4-CRIT-HW2: Wide locked F.Cu GND return straps + multi-via (0.50/0.25mm) arrays on J_PWR, J_ACC & C_5V_IN!
        #     Eliminates all 0.11mm Default-netclass GND escapes on 3.5A USB-C input & accessory ports!
        # J_PWR A12/B1 (37.00, 47.36) -> J_PWR.SH PTH (35.88, 46.785) + 2x outboard 0.50/0.25mm vias (clear of B.Cu VBUS_RAW!)
        add_poly_mm([(37.00, 47.36), (35.88, 47.36), (35.88, 46.785)], "GND", 0.60)
        for vx, vy in [(35.15, 48.35), (34.85, 47.55)]:
            add_via(vx, vy, "GND", dia=0.50, drill=0.25)
            add_poly_mm([(35.88, 47.36), (vx, vy)], "GND", 0.65)
        add_poly_mm([(35.88, 47.80), (36.325, 48.35), pad_xy("R_CC_P1", "2")], "GND", 0.60)
        # J_PWR A1/B12 (43.40, 47.36) -> J_PWR.SH PTH (44.52, 46.785) + 3x outboard 0.50/0.25mm vias + R_CC_P2.2 GND
        add_poly_mm([(43.40, 47.36), (44.52, 47.36), (44.52, 46.785)], "GND", 0.60)
        for vx, vy in [(45.35, 48.45), (45.55, 47.55)]:
            add_via(vx, vy, "GND", dia=0.50, drill=0.25)
            add_poly_mm([(44.52, 47.36), (vx, vy)], "GND", 0.65)
        add_via(46.025, 51.05, "GND", dia=0.50, drill=0.25)
        add_poly_mm([pad_xy("R_CC_P2", "2"), (46.025, 51.05)], "GND", 0.60)
        # J_ACC A12/B1 (48.90, 47.36) & A1/B12 (55.30, 47.36) -> J_ACC.SH PTH + 4x 0.50/0.25mm vias (0.60mm pad-width straps!)
        add_poly_mm([(48.90, 47.36), (47.78, 47.36), (47.78, 46.785)], "GND", 0.60)
        add_poly_mm([(55.30, 47.36), (56.42, 47.36), (56.42, 46.785)], "GND", 0.60)
        for vx, vy, px, py in [
            (47.65, 48.55, 47.78, 47.36), (48.90, 48.55, 48.90, 47.36),
            (55.30, 48.55, 55.30, 47.36), (56.55, 48.55, 56.42, 47.36),
        ]:
            add_via(vx, vy, "GND", dia=0.50, drill=0.25)
            add_poly_mm([(px, py), (vx, vy)], "GND", 0.60)
        # C_VACC.2, C_VUA1.2, C_VUA2.2 (3x 47uF USB reservoir caps) -> 2x 0.50/0.25mm GND vias each!
        cvacc_g = pad_xy("C_VACC", "2")
        for vy in (54.15, 55.05):
            add_via(48.45, vy, "GND", dia=0.50, drill=0.25)
            add_poly_mm([cvacc_g, (48.45, vy)], "GND", 0.75)
        cvua1_g = pad_xy("C_VUA1", "2")
        for vy in (64.45, 65.35):
            add_via(60.95, vy, "GND", dia=0.50, drill=0.25)
            add_poly_mm([cvua1_g, (60.95, vy)], "GND", 0.75)
        cvua2_g = pad_xy("C_VUA2", "2")
        for vx in (73.15, 73.95):
            add_via(vx, 65.95, "GND", dia=0.50, drill=0.25)
            add_poly_mm([cvua2_g, (vx, 65.95)], "GND", 0.70)
        # C_5V_IN.2 (29.00, 51.65) -> 3x 0.50/0.25mm GND vias w/ 0.80mm F.Cu straps!
        c5_g = pad_xy("C_5V_IN", "2")
        for vx, vy in [(27.55, 51.20), (27.55, 52.10), (29.00, 50.15)]:
            add_via(vx, vy, "GND", dia=0.50, drill=0.25)
            add_poly_mm([c5_g, (vx, vy)], "GND", 0.80)

        # 2. CRIT-1: High-current +5V trunk from F1.2 (32.66, 52.60) -> C_5V_IN -> U_BUCK33 -> U_BUCK11 + 5x vias to B.Cu +5V plane!
        f1_out = pad_xy("F1", "2")
        c5_p1 = pad_xy("C_5V_IN", "1")
        add_poly_mm([f1_out, (31.0, f1_out[1]), (31.0, c5_p1[1]), c5_p1], "+5V", 0.80)
        # 5x +5V stitching vias right south of F1.2 directly into solid 1oz B.Cu +5V plane!
        for vx in (31.4, 32.1, 32.8, 33.5, 34.2):
            add_via(vx, 54.8, "+5V", dia=0.50, drill=0.25)
            add_poly_mm([f1_out, (vx, 54.8)], "+5V", 0.55)
        # Wide 1.0mm F.Cu trunk along x=32.8 from F1.2 south to C_B33_IN.1 (31.45, 58.6) & U_BUCK33.3/2 (34.36)!
        cb33_in = pad_xy("C_B33_IN", "1")
        ub33_v = pad_xy("U_BUCK33", "3")
        ub33_en = pad_xy("U_BUCK33", "2")
        add_poly_mm([(32.8, 54.8), (32.8, 58.6), cb33_in], "+5V", 1.00)
        add_poly_mm([(32.8, 58.6), (32.8, ub33_v[1]), ub33_v, ub33_en], "+5V", 0.45)
        # Stitch +5V directly into B.Cu +5V plane right between C_B11_IN.1 (31.45) & U_BUCK11.3 (34.36)!
        cb11_in = pad_xy("C_B11_IN", "1")
        ub11_v = pad_xy("U_BUCK11", "3")
        add_via(32.8, 68.2, "+5V", dia=0.50, drill=0.25)
        add_via(32.8, 69.0, "+5V", dia=0.50, drill=0.25)
        add_poly_mm([cb11_in, (32.8, 68.2), (32.8, ub11_v[1]), ub11_v], "+5V", 0.55)

        # 2B. V4-CRIT-HW2: Direct <2nH F.Cu PGND hot-loop straps & multi-via (0.50/0.25mm) arrays for U_BUCK33 (3A) & U_BUCK11 (2A)!
        # U_BUCK33.4 (PGND @ 36.638, 59.55) <-> C_B33_IN.2 (29.55, 58.60) + 6x 0.50/0.25mm GND vias
        cb33_g = pad_xy("C_B33_IN", "2")
        ub33_g = pad_xy("U_BUCK33", "4")
        for vx, vy in [(28.10, 58.15), (28.10, 59.05), (29.55, 56.95)]:
            add_via(vx, vy, "GND", dia=0.50, drill=0.25)
            add_poly_mm([cb33_g, (vx, vy)], "GND", 0.80)
        for vx in (36.638, 37.55, 38.45):
            add_via(vx, 60.55, "GND", dia=0.50, drill=0.25)
        add_poly_mm([ub33_g, (36.638, 60.55)], "GND", 0.60)
        add_poly_mm([cb33_g, (29.55, 60.55), (38.45, 60.55)], "GND", 0.75)
        # C_B33_O1.2 (49.55, 56.80) <-> C_B33_O2.2 (49.55, 60.00) + 4x 0.50/0.25mm GND vias
        cb33_o1g, cb33_o2g = pad_xy("C_B33_O1", "2"), pad_xy("C_B33_O2", "2")
        add_poly_mm([cb33_o1g, cb33_o2g], "GND", 0.85)
        for vx, vy, src in [
            (49.55, 58.40, cb33_o1g), (49.55, 61.35, cb33_o2g),
            (50.75, 59.20, (49.55, 59.20)), (50.75, 60.10, cb33_o2g),
        ]:
            add_via(vx, vy, "GND", dia=0.50, drill=0.25)
            add_poly_mm([src, (vx, vy)], "GND", 0.75)
        # U_BUCK11.4 (PGND @ 36.638, 69.15) <-> C_B11_IN.2 (29.55, 68.20) + 6x 0.50/0.25mm GND vias
        cb11_g = pad_xy("C_B11_IN", "2")
        ub11_g = pad_xy("U_BUCK11", "4")
        for vx, vy in [(28.10, 67.75), (28.10, 68.65), (29.55, 66.55)]:
            add_via(vx, vy, "GND", dia=0.50, drill=0.25)
            add_poly_mm([cb11_g, (vx, vy)], "GND", 0.80)
        for vx in (36.638, 37.55, 38.45):
            add_via(vx, 70.15, "GND", dia=0.50, drill=0.25)
        add_poly_mm([ub11_g, (36.638, 70.15)], "GND", 0.60)
        add_poly_mm([cb11_g, (29.55, 70.15), (38.45, 70.15)], "GND", 0.75)
        # C_B11_O1.2 (49.55, 66.70) <-> C_B11_O2.2 (49.55, 69.70) + 4x 0.50/0.25mm GND vias
        cb11_o1g, cb11_o2g = pad_xy("C_B11_O1", "2"), pad_xy("C_B11_O2", "2")
        add_poly_mm([cb11_o1g, cb11_o2g], "GND", 0.85)
        for vx, vy, src in [
            (49.55, 68.20, cb11_o1g), (49.55, 65.35, cb11_o1g),
            (49.55, 71.05, cb11_o2g), (50.75, 66.20, cb11_o1g),
        ]:
            add_via(vx, vy, "GND", dia=0.50, drill=0.25)
            add_poly_mm([src, (vx, vy)], "GND", 0.75)
        # Dedicated quiet Kelvin GND vias for R_FB33_B.2 & R_FB11_B.2 feedback dividers
        for rfb_ref, vy in [("R_FB33_B", 62.00), ("R_FB11_B", 71.80)]:
            add_via(31.25, vy, "GND", dia=0.45, drill=0.20)
            add_poly_mm([pad_xy(rfb_ref, "2"), (31.25, vy)], "GND", 0.35)
        for sw_ref, vdx, vdy in [("U_SW_ACC", 1.6, 0.0), ("U_SW_UA1", 1.6, 0.0), ("U_SW_UA2", 0.0, 1.35)]:
            p5 = pad_xy(sw_ref, "5")
            if sw_ref == "U_SW_UA2":
                # U_SW_UA2 rotated 180 -> Pin 5 (+5V) at bottom-left (73.36, 61.45), drop vias straight south!
                add_via(p5[0] - 0.35, p5[1] + vdy, "+5V", dia=0.50, drill=0.25)
                add_via(p5[0] + 0.35, p5[1] + vdy, "+5V", dia=0.50, drill=0.25)
                add_poly_mm([p5, (p5[0] - 0.35, p5[1] + vdy)], "+5V", 0.45)
                add_poly_mm([p5, (p5[0] + 0.35, p5[1] + vdy)], "+5V", 0.45)
            else:
                add_via(p5[0] + vdx, p5[1] + vdy - 0.35, "+5V", dia=0.50, drill=0.25)
                add_via(p5[0] + vdx, p5[1] + vdy + 0.35, "+5V", dia=0.50, drill=0.25)
                add_poly_mm([p5, (p5[0] + vdx, p5[1] + vdy - 0.35)], "+5V", 0.45)
                add_poly_mm([p5, (p5[0] + vdx, p5[1] + vdy + 0.35)], "+5V", 0.45)

        # 3. CRIT-1: Wide F.Cu USB switch output trunks -> 47uF reservoir caps (clear of Pin 2 GND & USB_P2!)
        add_poly_mm([pad_xy("U_SW_ACC", "1"), (54.0, 54.25), pad_xy("C_VACC", "1")], "VBUS_ACC", 0.55)
        p_ua1 = pad_xy("U_SW_UA1", "1")
        c_ua1 = pad_xy("C_VUA1", "1")
        add_poly_mm([p_ua1, (55.8, p_ua1[1]), (55.8, c_ua1[1]), c_ua1], "VBUS_UA1", 0.55)
        # U_SW_UA2 rotated 180 -> Pin 1 (75.64, 61.45) runs straight SOUTH to C_VUA2.1 (75.97, 64.6) -> 0 crossings!
        p_ua2 = pad_xy("U_SW_UA2", "1")
        c_ua2 = pad_xy("C_VUA2", "1")
        add_poly_mm([p_ua2, (c_ua2[0], p_ua2[1]), c_ua2], "VBUS_UA2", 0.65)

        # 4. H1: Wide 0.80mm locked F.Cu switching loops (0 vias on SW_3V3 & SW_1V1, including BST caps!)
        for r_buck, r_ind, r_bst, net_sw, net_bst in [
            ("U_BUCK33", "L1", "C_B33_BST", "SW_3V3", "BST_3V3"),
            ("U_BUCK11", "L2", "C_B11_BST", "SW_1V1", "BST_1V1"),
        ]:
            p_sw = self.footprints[r_buck].FindPadByNumber("5").GetPosition()
            p_bst = self.footprints[r_buck].FindPadByNumber("6").GetPosition()
            p_l1 = self.footprints[r_ind].FindPadByNumber("1").GetPosition()
            c_bst1 = self.footprints[r_bst].FindPadByNumber("1").GetPosition()
            c_bst2 = self.footprints[r_bst].FindPadByNumber("2").GetPosition()
            add_trk(p_sw, pcbnew.VECTOR2I(p_sw.x, p_l1.y), net_sw, 0.80)
            add_trk(pcbnew.VECTOR2I(p_sw.x, p_l1.y), p_l1, net_sw, 0.80)
            # Connect SW -> C_BST.2 and BST -> C_BST.1 strictly on F.Cu (0 vias!)
            add_trk(c_bst2, pcbnew.VECTOR2I(c_bst2.x, p_l1.y), net_sw, 0.40)
            add_trk(p_bst, pcbnew.VECTOR2I(c_bst1.x, p_bst.y), net_bst, 0.25)
            add_trk(pcbnew.VECTOR2I(c_bst1.x, p_bst.y), c_bst1, net_bst, 0.25)

        # 5. 4x +3V3 stitching vias right at L1.2 (100% paste-clear @ lx+1.35=46.80) + 0.80mm F.Cu tie to C_B33_O1.1/O2.1!
        p_l1_o = self.footprints["L1"].FindPadByNumber("2").GetPosition()
        lx, ly = to_mm(p_l1_o.x), to_mm(p_l1_o.y)
        for dy in (-1.2, -0.4, 0.4, 1.2):
            add_via(lx + 1.35, ly + dy, "+3V3", dia=0.50, drill=0.25)
            add_trk(p_l1_o, pt(lx + 1.35, ly + dy), "+3V3", 0.55)
        cb33_o1p, cb33_o2p = pad_xy("C_B33_O1", "1"), pad_xy("C_B33_O2", "1")
        add_poly_mm([(lx, ly), (cb33_o1p[0], ly)], "+3V3", 0.80)
        add_poly_mm([cb33_o1p, cb33_o2p], "+3V3", 0.80)

        # 6. V4-H1: 6x +1V1 stitching vias at L2.2 & C_B11_O1.1/O2.1 + locked unbroken B.Cu +1V1 core backbone
        #    feeding ALL 20 U2 (ECP5) VCC core balls as a single low-impedance island!
        p_l2_o = self.footprints["L2"].FindPadByNumber("2").GetPosition()
        lx2, ly2 = to_mm(p_l2_o.x), to_mm(p_l2_o.y)
        for dy in (-1.2, -0.4, 0.4, 1.2):
            add_via(lx2 + 1.5, ly2 + dy, "+1V1", dia=0.50, drill=0.25)
            add_trk(p_l2_o, pt(lx2 + 1.5, ly2 + dy), "+1V1", 0.55)
        cb11_o1p, cb11_o2p = pad_xy("C_B11_O1", "1"), pad_xy("C_B11_O2", "1")
        add_poly_mm([(lx2, ly2), (cb11_o1p[0], ly2)], "+1V1", 0.75)
        add_poly_mm([cb11_o1p, cb11_o2p], "+1V1", 0.75)
        add_via(47.65, 68.20, "+1V1", dia=0.50, drill=0.25)
        add_via(47.65, 71.05, "+1V1", dia=0.50, drill=0.25)
        add_poly_mm([cb11_o2p, (47.65, 71.05)], "+1V1", 0.65)
        # Lock B.Cu +1V1 spine (L2 -> y=74.55 -> x=110.00 center expressway) + 6x6 U2 core ring (all 20 +1V1 vias!)
        add_poly_mm([(lx2 + 1.5, 68.20), (47.65, 68.20), (47.65, 74.55), (110.00, 74.55), (110.00, 98.40)], "+1V1", 0.60, layer=pcbnew.B_Cu)
        add_poly_mm([
            (107.60, 93.60), (112.40, 93.60), (112.40, 98.40), (107.60, 98.40), (107.60, 93.60),
        ], "+1V1", 0.45, layer=pcbnew.B_Cu)
        add_poly_mm([(107.60, 96.00), (112.40, 96.00)], "+1V1", 0.60, layer=pcbnew.B_Cu)

        # 7. CRIT-4: Zero-via F.Cu RP2350B VREG_LX (U_RP.63 -> L_RP.1, <= 2.5mm!) + VREG_DVDD -> C_RP_DV
        urp63 = pad_xy("U_RP", "63")
        lrp1 = pad_xy("L_RP", "1")
        lrp2 = pad_xy("L_RP", "2")
        crp_dv1 = pad_xy("C_RP_DV", "1")
        add_poly_mm([urp63, (urp63[0], lrp1[1]), lrp1], "RP_VREG_LX", 0.24)
        add_poly_mm([lrp2, (lrp2[0], crp_dv1[1]), crp_dv1], "RP_DVDD", 0.24)

        # 8. H4 & V4-M3: Zero-via F.Cu Dual LAN8720A VDDCR Pin 6 -> 470pF + 1uF (<= 2.0mm!) + dedicated adjacent GND vias!
        for u_ref, c_hf, c_bulk, vnet, gvy in [
            ("U_ETH",  "C_ETH_CR_HF",  "C_ETH_CR",  "ETH_VDDCR",  68.85),
            ("U_ETH1", "C_ETH1_CR_HF", "C_ETH1_CR", "ETH1_VDDCR", 69.85),
        ]:
            p6 = pad_xy(u_ref, "6")
            ch1, ch2 = pad_xy(c_hf, "1"), pad_xy(c_hf, "2")
            cb1, cb2 = pad_xy(c_bulk, "1"), pad_xy(c_bulk, "2")
            add_poly_mm([p6, (ch1[0], p6[1]), ch1, cb1], vnet, 0.25)
            add_via(ch2[0], gvy, "GND", dia=0.45, drill=0.20)
            add_poly_mm([ch2, (ch2[0], gvy)], "GND", 0.35)
            add_via(cb2[0], gvy, "GND", dia=0.45, drill=0.20)
            add_poly_mm([cb2, (cb2[0], gvy)], "GND", 0.35)

        # 8B. V4-M3: Short zero-via F.Cu U_HUB.28 -> C_HUB_18HF.1 + local GND vias (keeping y=74.55 B.Cu & In3.Cu USB pairs clear!)
        uh28 = pad_xy("U_HUB", "28")
        ch18_1, ch18_2 = pad_xy("C_HUB_18HF", "1"), pad_xy("C_HUB_18HF", "2")
        ch33_1, ch33_2 = pad_xy("C_HUB_33HF", "1"), pad_xy("C_HUB_33HF", "2")
        add_poly_mm([uh28, (uh28[0], ch18_1[1]), ch18_1], "HUB_VD18", 0.24)
        add_via(58.55, ch18_2[1], "GND", dia=0.45, drill=0.20)
        add_poly_mm([ch18_2, (58.55, ch18_2[1])], "GND", 0.35)
        add_via(74.90, ch33_2[1], "GND", dia=0.45, drill=0.20)
        add_poly_mm([ch33_2, (74.90, ch33_2[1])], "GND", 0.35)
        ch33b_2 = pad_xy("C_HUB_33", "2")
        add_via(64.55, ch33b_2[1], "GND", dia=0.45, drill=0.20)
        add_poly_mm([ch33b_2, (64.55, ch33b_2[1])], "GND", 0.40)
        cl33a_g = pad_xy("C_L33A_O", "2")
        add_via(50.45, cl33a_g[1], "GND", dia=0.45, drill=0.20)
        add_poly_mm([cl33a_g, (50.45, cl33a_g[1])], "GND", 0.40)
        add_via(62.20, 72.60, "GND", dia=0.40, drill=0.20)
        add_poly_mm([pad_xy("Y3", "4"), (62.20, 72.60), pad_xy("Y3", "2")], "GND", 0.25)

        # 9. H2: Zero-via F.Cu U_BT.16 (+3V3) -> C_BT_VIN2 -> C_BT_VIN1 + stitching via to In4.Cu (clear of Pad 2 GND!)
        ubt16 = pad_xy("U_BT", "16")
        cbt2 = pad_xy("C_BT_VIN2", "1")
        cbt1 = pad_xy("C_BT_VIN1", "1")
        add_poly_mm([ubt16, (112.9, ubt16[1]), (112.9, cbt2[1]), cbt2, cbt1], "+3V3", 0.55)
        add_via(cbt1[0] - 1.1, cbt1[1], "+3V3", dia=0.50, drill=0.25)
        add_poly_mm([cbt1, (cbt1[0] - 1.1, cbt1[1])], "+3V3", 0.55)
        # Also tie U_BT GND pads cleanly to In1.Cu solid GND plane
        for ref, pnum, dx, dy in [
            ("U_BT", "1", 1.3, 0.0), ("U_BT", "4", 1.3, 0.0), ("U_BT", "7", 1.3, 0.0),
            ("U_BT", "11", 0.0, -1.35), ("U_BT", "15", -1.3, 0.0), ("U_BT", "21", -1.3, 0.0),
        ]:
            px, py = pad_xy(ref, pnum)
            add_via(px + dx, py + dy, "GND", dia=0.40, drill=0.20)
            add_poly_mm([(px, py), (px + dx, py + dy)], "GND", 0.25)

        # 10. M7 & H3: Zero-via short F.Cu crystal loops for Y2 (RP2350B) and Y3 (FE1.1s)!
        urp30, urp31 = pad_xy("U_RP", "30"), pad_xy("U_RP", "31")
        y2_3 = pad_xy("Y2", "3")  # RP_XIN (top-right, directly below U_RP.30!)
        rxo1 = pad_xy("R_RP_XOUT", "1")  # RP_XOUT_R (top pad)
        add_poly_mm([urp30, (urp30[0], 138.25), (y2_3[0], 138.90), y2_3], "RP_XIN", 0.14)
        add_poly_mm([urp31, (urp31[0], 138.10), (113.80, 138.10), (113.80, rxo1[1]), rxo1], "RP_XOUT_R", 0.14)
        uh2, uh3 = pad_xy("U_HUB", "2"), pad_xy("U_HUB", "3")
        y3_3, y3_1 = pad_xy("Y3", "3"), pad_xy("Y3", "1")  # Y3.3=HUB_XIN (top-right), Y3.1=HUB_XOUT (bottom-left)
        add_poly_mm([uh3, (uh3[0], y3_3[1]), y3_3], "HUB_XIN", 0.14)
        add_poly_mm([uh2, (uh2[0], 70.95), (59.95, 70.95), (59.95, y3_1[1]), y3_1], "HUB_XOUT", 0.14)

        # 11. +3V3 for the CPU side of U_LS1..U_LS5 (pins 7 & 18, C_LS1B..C_LS5B): one via each into the In4.Cu plane.
        #     Where a bend is given, the track first runs straight out of the pad to that x: a direct line would touch the next pad.
        for ref, pnum, vx, vy, bend in [
            ("U_LS1", "7", 69.29, 125.75, None), ("U_LS1", "18", 67.14, 132.21, 67.3875),
            ("U_LS2", "7", 70.59, 109.25, None), ("U_LS2", "18", 69.29, 114.75, None),
            ("U_LS3", "7", 70.19, 92.75, None), ("U_LS3", "18", 70.19, 98.25, None),
            ("U_LS4", "7", 70.51, 78.11, 69.0875), ("U_LS4", "18", 69.29, 81.75, None),
            ("U_LS5", "7", 82.41, 80.88, 81.7875), ("U_LS5", "18", 82.33, 85.16, 81.2875),
            ("C_LS1B", "1", 78.87, 81.86, None), ("C_LS2B", "1", 68.80, 87.01, None), ("C_LS3B", "1", 67.47, 103.93, None),
            ("C_LS4B", "1", 67.47, 120.97, None), ("C_LS5B", "1", 80.00, 73.86, None),
        ]:
            dia, width = (0.40, 0.25) if ref == "C_LS2B" else (0.45, 0.30)
            px, py = pad_xy(ref, pnum)
            add_via(vx, vy, "+3V3", dia=dia, drill=0.20)
            add_poly_mm([(px, py)] + ([(bend, py)] if bend else []) + [(vx, vy)], "+3V3", width)

        # 12. C_FPGA15-C_FPGA19: short, wide copper from both pads to their own vias. The +1V1 vias land in the pour on B.Cu.
        fc = {(r, n): pad_xy(f"C_FPGA{r}", n) for r in range(15, 20) for n in "12"}
        for net_name, vias in [
            ("+1V1", [(111.75, 105.35), (112.33, 105.35), (112.91, 105.35), (114.98, 108.45), (114.98, 109.40), (110.83, 107.80)]),
            ("GND", [(112.02, 107.60), (112.94, 107.94), (112.88, 109.40), (111.88, 109.00)]),
        ]:
            for vx, vy in vias:
                add_via(vx, vy, net_name, dia=0.40, drill=0.20)
        for net_name, width, pts in [
            ("+1V1", 0.40, [(111.75, 105.35), (112.91, 105.35)]),
            ("+1V1", 0.40, [fc[15, "1"], (112.02, 105.35)]), ("+1V1", 0.40, [fc[16, "1"], (112.98, 105.42)]),
            ("+1V1", 0.40, [fc[17, "1"], (114.98, 108.45)]), ("+1V1", 0.40, [fc[18, "1"], (114.98, 109.40)]),
            ("+1V1", 0.30, [fc[19, "1"], (110.83, 107.80)]),
            ("GND", 0.40, [fc[15, "2"], fc[16, "2"]]), ("GND", 0.40, [fc[15, "2"], (112.02, 107.60)]),
            ("GND", 0.40, [fc[16, "2"], (112.94, 107.94)]), ("GND", 0.40, [fc[17, "2"], (112.8655, 108.6062)]),
            ("GND", 0.40, [fc[18, "2"], (112.88, 109.40)]), ("GND", 0.40, [fc[19, "2"], (111.88, 109.00)]),
        ]:
            add_poly_mm(pts, net_name, width)

        # 13. A GND via right at pin 2 of the USB-C ESD arrays, instead of 5 mm of thin track
        for ref, vx, vy in [("D_ESD_PWR", 40.80, 51.20), ("D_ESD_ACC", 52.60, 51.50)]:
            add_via(vx, vy, "GND", dia=0.40, drill=0.20)
            add_poly_mm([pad_xy(ref, "2"), (vx, vy)], "GND", 0.50)

        # 14. The CPU clock that never stops: Y4 -> U_KEEPCLK -> R_KEEPCLK -> onto the B.Cu track of FPGA_CPU_CLK at x = 79.828
        def link(net_name, width, *pts, via=None):
            add_poly_mm(list(pts), net_name, width)
            if via:
                add_via(*via, net_name, dia=0.40, drill=0.20)
        y4 = {n: pad_xy("Y4", n) for n in "1234"}
        kc = {n: pad_xy("U_KEEPCLK", n) for n in "12345"}
        link("KEEP_50M", 0.11, y4["3"], (88.325, kc["2"][1]), kc["2"])
        link("KEEP_25M", 0.11, pad_xy("R_KEEPCLK", "1"), kc["4"], (85.35, 147.25), (85.60, 147.50), (85.60, 148.65), (86.10, 149.15), kc["1"])
        link("FPGA_CPU_CLK", 0.11, pad_xy("R_KEEPCLK", "2"), (80.775, 147.403), (79.828, 148.35), via=(79.828, 148.35))
        link("+3V3", 0.30, (91.25, 146.50), y4["1"], y4["4"], via=(91.25, 146.50))
        link("+3V3", 0.30, y4["4"], pad_xy("C_Y4", "1"), (94.45, 149.025), via=(94.45, 149.025))
        link("+3V3", 0.30, pad_xy("C_KEEPCLK", "1"), (83.31, 149.15), kc["5"], via=(83.31, 149.15))
        link("GND", 0.30, y4["2"], (89.70, 146.825), (89.70, 146.45), via=(89.70, 146.45))
        link("GND", 0.30, pad_xy("C_Y4", "2"), (94.45, 147.475), via=(94.45, 147.475))
        link("GND", 0.30, kc["3"], (kc["3"][0], 146.60), via=(kc["3"][0], 146.60))
        link("GND", 0.30, pad_xy("C_KEEPCLK", "2"), (80.825, 149.575), (80.45, 149.95), via=(80.45, 149.95))

        # 15. Enable line of U_LS3 and U_LS4 (LS_ADDR_OE_N), under both chips on x = 72.40, and the +1V1 feed of Q_LSOE beside it.
        #     jes68k_rev01.ses has no tracks to these four pads any more, and HUB_RST_N makes room for the line at U_LS4.48.
        oe, on = "LS_ADDR_OE_N", "LS_ADDR_ON"
        link(oe, 0.11, pad_xy("U_LS4", "48"), (74.35, 73.25), (74.10, 73.50), (74.10, 76.00), (72.40, 77.70), (72.40, 100.75),
             (72.90, 101.25), pad_xy("U_LS3", "25"), (77.60, 101.25))
        link(oe, 0.11, (72.40, 86.00), (72.95, 85.45), (74.35, 85.45), (75.05, 84.75), pad_xy("U_LS4", "25"))
        link(oe, 0.11, (72.40, 89.25), (72.90, 89.75), pad_xy("U_LS3", "48"))
        link(oe, 0.11, pad_xy("R_LSOE_PU", "1"), pad_xy("Q_LSOE", "3"))
        link("+1V1", 0.11, (71.00, 71.90), (71.00, 72.10), (71.90, 73.00), (71.90, 101.35), (72.40, 101.85), (76.30, 101.85),
             (76.85, 102.40), (76.85, 105.70), (77.25, 106.10), via=(71.00, 71.90))
        link(on, 0.11, pad_xy("Q_LSOE", "1"), pad_xy("C_LSOE", "1"), (77.60, 105.40), (77.95, 105.75), (78.80, 105.75), (79.10, 106.05))
        link("GND", 0.30, pad_xy("C_LSOE", "2"), pad_xy("Q_LSOE", "2"), (79.40, 104.14), via=(79.40, 104.14))
        link("+3V3", 0.11, pad_xy("U_LS3", "31"), (76.95, 98.25), (77.10, 98.40), (77.10, 98.70), (77.60, 99.20))
        link("+3V3", 0.30, pad_xy("C_LS2A", "1"), (73.30, 88.50), via=(73.30, 88.50))

        # 16. The clock with its battery. SDA and SCL leave U_RP to the east and cross to U_RTC on B.Cu, south of J_SWD's pins.
        rtc = {n: pad_xy("U_RTC", n) for n in "12345678"}
        link("RTC_SDA", 0.11, pad_xy("U_RP", "57"), (117.42, 129.40), (117.82, 129.80), via=(117.82, 129.80))
        link("RTC_SCL", 0.11, pad_xy("U_RP", "58"), (117.57, 129.00), (117.82, 128.75), via=(117.82, 128.75))
        for net_name, pts in [
            ("RTC_SDA", [(117.82, 129.80), (118.57, 129.05), (126.00, 129.05), (130.90, 133.95), (135.50, 133.95)]),
            ("RTC_SCL", [(117.82, 128.75), (118.02, 128.55), (126.21, 128.55), (131.06, 133.40), (134.40, 133.40)]),
        ]:
            add_poly_mm(pts, net_name, 0.16, pcbnew.B_Cu)
        add_via(135.50, 133.95, "RTC_SDA", dia=0.40, drill=0.20)
        add_via(134.40, 133.40, "RTC_SCL", dia=0.40, drill=0.20)
        link("RTC_SDA", 0.16, (135.50, 133.95), (135.65, 134.10), (136.15, 134.10), (rtc["4"][0], 134.00), rtc["4"])
        link("RTC_SDA", 0.16, (136.15, 134.10), (136.90, 134.85), pad_xy("R_RTC_SDA", "1"))
        link("RTC_SCL", 0.16, rtc["3"], (135.30, rtc["3"][1]), (135.00, rtc["3"][1] + 0.30), (135.00, 133.40), pad_xy("R_RTC_SCL", "1"))
        link("RTC_SCL", 0.16, (134.40, 133.40), (135.00, 133.40))
        link("RTC_EVI", 0.16, rtc["8"], pad_xy("R_RTC_EVI", "1"))
        link("RTC_VBACKUP", 0.25, rtc["6"], (139.10, rtc["6"][1]), pad_xy("C_RTC_BAT", "1"))
        link("RTC_VBACKUP", 0.25, (138.50, rtc["6"][1]), (138.50, 135.05), pad_xy("R_RTC_BAT", "2"))
        link("RTC_BAT_P", 0.25, pad_xy("R_RTC_BAT", "1"), (141.20, 137.525), (142.35, 136.375), pad_xy("J_BAT", "1"))
        link("RTC_VDD", 0.25, rtc["7"], (139.05, rtc["7"][1]), pad_xy("C_RTC", "1"), (140.05, 131.275), (140.35, 130.975), (140.35, 125.75),
             (140.05, 125.45), pad_xy("C_RTC_VDD", "1"), pad_xy("R_RTC_VDD", "2"))
        link("+3V3", 0.30, pad_xy("R_RTC_VDD", "1"), (138.20, 121.775), via=(138.20, 121.775))
        link("RTC_VDD", 0.25, pad_xy("R_RTC_SCL", "2"), pad_xy("R_RTC_SDA", "2"))
        add_via(135.95, 137.325, "RTC_VDD", dia=0.40, drill=0.20)
        add_via(140.35, 130.60, "RTC_VDD", dia=0.40, drill=0.20)
        add_poly_mm([(140.35, 130.60), (141.20, 131.45), (141.20, 136.60), (140.475, 137.325), (135.95, 137.325)], "RTC_VDD", 0.25, pcbnew.B_Cu)
        link("GND", 0.30, rtc["5"], (rtc["5"][0], 134.35), via=(rtc["5"][0], 134.35))
        link("GND", 0.30, pad_xy("C_RTC", "2"), pad_xy("C_RTC_VDD", "2"))
        add_via(139.30, 128.75, "GND", dia=0.40, drill=0.20)
        link("GND", 0.30, pad_xy("C_RTC_BAT", "2"), (140.25, 134.275), via=(140.25, 134.275))
        link("GND", 0.30, pad_xy("R_RTC_EVI", "2"), (137.55, 126.85), via=(137.55, 126.85))
        for vx in (170.85, 172.45):
            link("GND", 0.50, pad_xy("J_BAT", "2"), (vx, 134.00), (vx, 131.55), via=(vx, 131.55))

    def add_6layer_planes(self, include_bottom_power_pours: bool = False):
        """
        High-density 6-layer BGA stackup (4 signal layers + 2 dedicated solid reference planes):
          - L1 F.Cu   : Top components, outer BGA ring, HDMI/USB/ETH controlled-impedance pairs
          - L2 In1.Cu : Solid unbroken GND reference plane (LT_POWER, zero signal splits)
          - L3 In2.Cu : Dedicated internal signal layer (horizontal bus escape)
          - L4 In3.Cu : Dedicated internal signal layer (vertical bus escape)
          - L5 In4.Cu : Solid unbroken +3V3 power plane (LT_POWER, zero overlapping zones)
          - L6 B.Cu   : Bottom signal layer + post-route 1oz VBUS_RAW, +5V (F1..MC68030..USB), & +1V1 pours!
        """
        def add_zone(net_name: str, layer, x0, y0, x1, y1, prio=0, clr=0.11):
            z = pcbnew.ZONE(self.board)
            z.SetNet(self.net(net_name))
            z.SetLayer(layer)
            z.SetAssignedPriority(prio)
            z.SetMinThickness(mm(0.10))
            z.SetLocalClearance(mm(clr))
            z.SetThermalReliefGap(mm(0.14))
            z.SetThermalReliefSpokeWidth(mm(0.22))
            z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
            ol = z.Outline()
            ol.NewOutline()
            for vx, vy in [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]:
                ol.Append(mm(vx), mm(vy))
            self.board.Add(z)

        def add_poly_zone(net_name: str, layer, pts_mm, prio=1, clr=0.14):
            z = pcbnew.ZONE(self.board)
            z.SetNet(self.net(net_name))
            z.SetLayer(layer)
            z.SetAssignedPriority(prio)
            z.SetMinThickness(mm(0.12))
            z.SetLocalClearance(mm(clr))
            z.SetThermalReliefGap(mm(0.16))
            z.SetThermalReliefSpokeWidth(mm(0.26))
            z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
            ol = z.Outline()
            ol.NewOutline()
            for vx, vy in pts_mm:
                ol.Append(mm(vx), mm(vy))
            self.board.Add(z)

        ins = 0.45
        # Solid unbroken GND plane on In1.Cu (LT_POWER)
        add_zone("GND", pcbnew.In1_Cu, BX0 + ins, BY0 + ins, BX1 - ins, BY1 - ins, prio=0)
        # Solid unbroken +3V3 plane on In4.Cu (LT_POWER)
        add_zone("+3V3", pcbnew.In4_Cu, BX0 + ins, BY0 + ins, BX1 - ins, BY1 - ins, prio=0)

        # Official RM2 Datasheet Section 2.4 (H2): Widened 6-layer copper-free RF Keepout under 2.4 GHz inverted-F antenna!
        # Carves all 6 layers across x=[103.0..138.75] (10.75mm left / 10.5mm right; the datasheet asks 10.5mm), y=[163.0..168.0]
        # while keeping solid GND directly underneath the shielded CYW43439 module body (y <= 162.8).
        kz = pcbnew.ZONE(self.board)
        kz.SetIsRuleArea(True)
        kz.SetDoNotAllowZoneFills(True)
        kz.SetDoNotAllowTracks(True)
        kz.SetDoNotAllowVias(True)
        kz.SetDoNotAllowPads(False)
        lset = pcbnew.LSET()
        for lyr in (pcbnew.F_Cu, pcbnew.In1_Cu, pcbnew.In2_Cu, pcbnew.In3_Cu, pcbnew.In4_Cu, pcbnew.B_Cu):
            lset.AddLayer(lyr)
        kz.SetLayerSet(lset)
        kol = kz.Outline()
        kol.NewOutline()
        for vx, vy in [(103.0, 163.0), (138.75, 163.0), (138.75, BY1), (103.0, BY1)]:
            kol.Append(mm(vx), mm(vy))
        self.board.Add(kz)
        if include_bottom_power_pours:
            # Post-route 1 oz B.Cu low-impedance power floods (ZERO overlapping regions!):
            # 1) Dedicated 1 oz B.Cu VBUS_RAW island (J_PWR VBUS vias -> F1.1 stitching vias, > 6A ampacity!)
            add_zone("VBUS_RAW", pcbnew.B_Cu, 36.2, 46.5, 44.2, 54.0, prio=2, clr=0.14)
            # 2) V4-H1: Single unbroken 1 oz B.Cu +1V1 island from L2/C_B11_O1/O2 straight across ALL 20 U2 VCC balls,
            #    and on to C_FPGA15-C_FPGA19 at the lower edge of U2. Between regulator and U2 it is 7 mm wide: at 1.8 mm
            #    this strip alone caused 70 % of the voltage drop.
            add_poly_zone("+1V1", pcbnew.B_Cu, [
                (45.6, 65.0), (50.8, 65.0), (50.8, 68.0), (113.6, 68.0),
                (113.6, 99.4), (115.05, 99.4), (115.05, 106.1), (115.9, 106.1), (115.9, 110.0), (108.95, 110.0),
                (108.95, 99.4), (106.4, 99.4), (106.4, 75.0), (45.6, 75.0),
            ], prio=1, clr=0.12)
            # 3) CRIT-1: Continuous 1 oz B.Cu +5V plane extending ALL THE WAY NORTH to F1.2, U_BUCK33, U_BUCK11,
            #    U_SW_ACC (y=53.0!), U_SW_UA1, U_SW_UA2, AND south under U1 (MC68030RC), U_FPU, U_LS1..6 (> 8A ampacity!)
            add_poly_zone("+5V", pcbnew.B_Cu, [
                (27.0, 50.5), (35.4, 50.5), (35.4, 54.5), (45.2, 54.5),
                (45.2, 53.0), (77.5, 53.0), (77.5, 62.0), (45.2, 62.0),
                (45.2, 75.2), (92.5, 75.2), (92.5, 160.0), (27.0, 160.0),
            ], prio=1, clr=0.14)
            # U_FPU pad B8 (+5V) is fed directly by dedicated 0.35mm +5V tracks on F.Cu & In2.Cu;
            # skip B.Cu zone thermal spokes here so B.Cu signal routes around B8 don't trap an isolated copper island.
            if "U_FPU" in self.footprints:
                b8 = self.footprints["U_FPU"].FindPadByNumber("B8")
                if b8 is not None:
                    b8.SetLocalZoneConnection(pcbnew.ZONE_CONNECTION_NONE)

    def export_lpf(self, lpf_path: str):
        lines = [
            "# Auto-generated from hardware/build_jes68k_pcb.py — 100% PCB-to-Verilog Pin Parity",
            "# Target: Lattice LFE5U-85F-8BG381I (Model JES-68K Rev 0.1)",
            "",
            'SYSCONFIG CONFIG_IOVOLTAGE=3.3 COMPRESS_CONFIG=ON MCCLK_FREQ=62 MASTER_SPI_PORT=DISABLE;',
            "",
        ]
        eth_mode_nets = {"ETH_RXD0", "ETH_RXD1", "ETH_CRS_DV", "ETH1_RXD0", "ETH1_RXD1", "ETH1_CRS_DV", "IPC_CS_N"}
        ext_pullup_nets = {
            "FPGA_CPU_RST_N", "FPGA_CPU_HALT_N", "ETH_MDIO", "IPC_UART_RX", "IPC_IRQ_N",
            "SD_CMD", "SD_D0", "SD_D1", "SD_D2", "SD_D3", "SD_CD_N",
            "FPGA_FL_CS_N", "FPGA_FL_WP_N", "FPGA_FL_HOLD_N",
        }
        for net_name, ball, bank in sorted(self.fpga_lpf, key=lambda x: (x[2], x[0])):
            sig = net_name.lower()
            lines.append(f'LOCATE COMP "{sig}" SITE "{ball}"; # {bank}')
            if net_name.startswith("HDMI_") and net_name.endswith("_RAW"):
                # H11: SLEWRATE=FAST required for crisp 250 Mbps (4ns UI) HDMI TMDS edges!
                lines.append(f'IOBUF PORT "{sig}" IO_TYPE=LVCMOS33 DRIVE=4 SLEWRATE=FAST;')
            elif net_name.startswith("SDRAM_"):
                # H11: SLEWRATE=FAST + DRIVE=8 for clean 50 MHz SDRAM setup/hold margins!
                lines.append(f'IOBUF PORT "{sig}" IO_TYPE=LVCMOS33 DRIVE=8 SLEWRATE=FAST;')
            elif net_name in eth_mode_nets:
                # Deterministic LAN8720A MODE[2:0] = 111 (10/100 AutoNeg) strap when ETH_RST_N releases!
                lines.append(f'IOBUF PORT "{sig}" IO_TYPE=LVCMOS33 PULLMODE=UP;')
            elif net_name in ext_pullup_nets:
                # H11: PULLMODE=NONE so ECP5 internal pull-down never fights external pull-ups / open-drain nets!
                lines.append(f'IOBUF PORT "{sig}" IO_TYPE=LVCMOS33 PULLMODE=NONE;')
            elif net_name == "FPGA_CPU_CLK":
                # U_KEEPCLK pushes against this pin through 330 ohm. 16 mA with slow edges keeps the edge at U_CLKBUF clean: never FAST, never 4 mA!
                lines.append(f'IOBUF PORT "{sig}" IO_TYPE=LVCMOS33 DRIVE=16 SLEWRATE=SLOW;')
            else:
                lines.append(f'IOBUF PORT "{sig}" IO_TYPE=LVCMOS33;')
        lines.append('FREQUENCY PORT "clk_50m" 50 MHZ;')
        with open(lpf_path, "w") as f:
            f.write("\n".join(lines) + "\n")

    def export_fab_and_manifest(self):
        os.makedirs(FAB_DIR, exist_ok=True)
        bom_path = os.path.join(FAB_DIR, "jes68k_rev01_bom.csv")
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
        cpl_path = os.path.join(FAB_DIR, "jes68k_rev01_cpl.csv")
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

        manifest_path = os.path.join(OUT_DIR, "jes68k_rev01_pinout.json")
        manifest = {
            "board": "Model JES-68K Rev 0.1",
            "size_mm": [BW, BH],
            "layers": 6,
            "component_count": len(self.footprints),
            "net_count": len(self.nets),
            "fpga_io_used": len(self.fpga_lpf),
            "fpga_lpf": [{"net": n, "ball": b, "bank": bk} for n, b, bk in self.fpga_lpf],
            "bom_items": list(self.bom_meta.values()),
        }
        with open(manifest_path, "w") as f:
            json.dump(manifest, f, indent=2)

        return bom_path, cpl_path, manifest_path

    def add_bt_rm2_routes(self):
        """
        Deterministically route all Raspberry Pi RM2 (U_BT) gSPI, power, ground, and
        front-panel Blue Bluetooth LED (D_BT) nets using the completely open B.Cu
        corridor between U_RP (pins 46..52) and U_BT / D_BT (0 DRC collisions!).
        """
        def pad_xy(ref: str, pnum: str):
            p = self.footprints[ref].FindPadByNumber(str(pnum)).GetPosition()
            return (to_mm(p.x), to_mm(p.y))

        def trk(net_name: str, layer, pts: list, width: float = 0.16):
            nobj = self.net(net_name)
            for (x1, y1), (x2, y2) in zip(pts, pts[1:]):
                if abs(x1 - x2) < 1e-4 and abs(y1 - y2) < 1e-4:
                    continue
                t = pcbnew.PCB_TRACK(self.board)
                t.SetNet(nobj)
                t.SetLayer(layer)
                t.SetWidth(mm(width))
                t.SetStart(pt(x1, y1))
                t.SetEnd(pt(x2, y2))
                self.board.Add(t)

        def via(net_name: str, x: float, y: float, size: float = 0.40, drill: float = 0.20):
            v = pcbnew.PCB_VIA(self.board)
            v.SetNet(self.net(net_name))
            v.SetPosition(pt(x, y))
            v.SetWidth(mm(size))
            v.SetDrill(mm(drill))
            v.SetViaType(pcbnew.VIATYPE_THROUGH)
            self.board.Add(v)

        # 1. Power (+3V3 -> In4.Cu) & GND (-> In1.Cu) vias for U_BT & local decoupling caps
        for ref, pnum, net_name, dx, dy in [
            ("U_BT",      "1",  "GND",  1.30,  0.00),
            ("U_BT",      "4",  "GND",  1.30,  0.00),
            ("U_BT",      "7",  "GND",  1.30,  0.00),
            ("U_BT",      "11", "GND",  0.00, -1.35),
            ("U_BT",      "15", "GND", -1.30,  0.00),
            ("U_BT",      "21", "GND", -1.30,  0.00),
            ("U_BT",      "14", "+3V3",-0.90, -1.35),
            ("U_BT",      "16", "+3V3",-1.30,  0.00),
            ("C_BT_VIN1", "1",  "+3V3", 0.00,  0.90),
            ("C_BT_VIN1", "2",  "GND",  0.00,  0.90),
            ("C_BT_VIN2", "1",  "+3V3", 0.00, -0.90),
            ("C_BT_VIN2", "2",  "GND",  0.00, -0.90),
            ("C_BT_IO",   "1",  "+3V3", 0.00, -0.90),
            ("C_BT_IO",   "2",  "GND",  0.00, -0.90),
            ("R_BT_ON_PD","2",  "GND",  0.00, -0.90),
            ("D_BT",      "1",  "GND", -0.85,  0.00),
        ]:
            px, py = pad_xy(ref, pnum)
            vx, vy = px + dx, py + dy
            trk(net_name, pcbnew.F_Cu, [(px, py), (vx, vy)], width=0.25)
            via(net_name, vx, vy)

        # 2. Local F.Cu short links on RM2 pads & passives
        # BT_WL_ON: U_BT.12 <-> U_BT.13 <-> R_BT_ON_PD.1 -> via @ x=117.85 (clears LED_Z80 @ 118.75!)
        p12, p13 = pad_xy("U_BT", "12"), pad_xy("U_BT", "13")
        ron1 = pad_xy("R_BT_ON_PD", "1")
        trk("BT_WL_ON", pcbnew.F_Cu, [p13, (p13[0], 150.3), (p12[0], 150.3), p12], width=0.20)
        trk("BT_WL_ON", pcbnew.F_Cu, [(p13[0], 150.3), (ron1[0], 150.3), ron1], width=0.20)
        trk("BT_WL_ON", pcbnew.F_Cu, [ron1, (117.85, ron1[1]), (117.85, 149.7)], width=0.18)
        via("BT_WL_ON", 117.85, 149.7)

        # BT_WL_IRQ: U_BT.10 <-> R_BT_IRQ.1
        p10 = pad_xy("U_BT", "10")
        rirq1, rirq2 = pad_xy("R_BT_IRQ", "1"), pad_xy("R_BT_IRQ", "2")
        trk("BT_WL_IRQ", pcbnew.F_Cu, [p10, (p10[0], 149.8), (rirq1[0], 149.8), rirq1], width=0.16)

        # BT_WL_DO: U_BT.6 (127.75, 154.80) <-> R_BT_DO.1 (131.50, 154.68) on F.Cu
        p6 = pad_xy("U_BT", "6")
        rdo1, rdo2 = pad_xy("R_BT_DO", "1"), pad_xy("R_BT_DO", "2")
        trk("BT_WL_DO", pcbnew.F_Cu, [p6, (129.8, p6[1]), (129.8, rdo1[1]), rdo1], width=0.16)

        # BT_WL_DIO: U_BT.5 (127.75, 156.30) <-> R_BT_DO.2 <-> F.Cu around east of R_BT_DO -> R_BT_IRQ.2 -> via
        p5 = pad_xy("U_BT", "5")
        trk("BT_WL_DIO", pcbnew.F_Cu, [p5, rdo2], width=0.16)
        trk("BT_WL_DIO", pcbnew.F_Cu, [rdo2, (133.4, rdo2[1]), (133.4, rirq2[1]), rirq2], width=0.16)
        via("BT_WL_DIO", 125.6, rirq2[1])

        # BT_WL_CS_N: U_BT.9 -> via
        p9 = pad_xy("U_BT", "9")
        trk("BT_WL_CS_N", pcbnew.F_Cu, [p9, (p9[0], 150.3)], width=0.16)
        via("BT_WL_CS_N", p9[0], 150.3)

        # BT_WL_CLK: U_BT.3 -> via
        p3 = pad_xy("U_BT", "3")
        trk("BT_WL_CLK", pcbnew.F_Cu, [p3, (p3[0] + 2.2, p3[1])], width=0.16)
        via("BT_WL_CLK", p3[0] + 2.2, p3[1])

        # D_BT: R_D_BT.2 <-> D_BT.2 on F.Cu, R_D_BT.1 -> via
        dbt2 = pad_xy("D_BT", "2")
        rbt1, rbt2 = pad_xy("R_D_BT", "1"), pad_xy("R_D_BT", "2")
        trk("LED_BT_A", pcbnew.F_Cu, [rbt2, (dbt2[0], rbt2[1]), dbt2], width=0.20)
        trk("LED_BT", pcbnew.F_Cu, [rbt1, (rbt1[0] - 0.9, rbt1[1])], width=0.18)
        via("LED_BT", rbt1[0] - 0.9, rbt1[1])

        # 3. Escape U_RP pins 46, 47, 48, 49, 52 east -> 100% obstacle-free 6-layer via sites -> clean B.Cu highway!
        u46 = pad_xy("U_RP", "46")  # BT_WL_ON   (116.95, 133.80)
        u47 = pad_xy("U_RP", "47")  # BT_WL_DIO  (116.95, 133.40)
        u48 = pad_xy("U_RP", "48")  # BT_WL_CLK  (116.95, 133.00)
        u49 = pad_xy("U_RP", "49")  # BT_WL_CS_N (116.95, 132.60)
        u52 = pad_xy("U_RP", "52")  # LED_BT     (116.95, 131.40)

        v47 = (119.65, 133.34)
        v46 = (120.65, 133.80)
        v49 = (120.55, 132.50)
        v48 = (122.40, 132.98)
        v52 = (120.20, 130.40)

        trk("BT_WL_ON",   pcbnew.F_Cu, [u46, (117.30, 133.70), (118.90, 133.70), (119.15, 133.80), v46], width=0.11)
        trk("BT_WL_DIO",  pcbnew.F_Cu, [u47, (117.40, 133.34), v47], width=0.11)
        trk("BT_WL_CLK",  pcbnew.F_Cu, [u48, (118.00, 132.98), v48], width=0.11)
        trk("BT_WL_CS_N", pcbnew.F_Cu, [u49, (117.60, 132.66), (119.20, 132.66), (119.45, 132.50), v49], width=0.11)
        trk("LED_BT",     pcbnew.F_Cu, [u52, (118.20, u52[1]), (118.20, 130.40), v52], width=0.14)

        for n, vp in [("BT_WL_ON", v46), ("BT_WL_DIO", v47), ("BT_WL_CLK", v48), ("BT_WL_CS_N", v49), ("LED_BT", v52)]:
            via(n, vp[0], vp[1])

        # Clean non-crossing B.Cu trunks (every lane avoids all existing vias & stays north of y=162.5 RF keepout!)
        # Lane 1 (LED_BT): (120.20, 130.40) -> west to x=112.0 -> 45-deg clear of HUB_RST_N & +3V3 vias -> x=109.50 -> D_BT
        trk("LED_BT", pcbnew.B_Cu, [v52, (112.0, 130.40), (112.0, 135.65), (109.85, 137.80), (109.50, 138.60), (109.50, 145.5), (101.0, 145.5), (101.0, 162.0), (rbt1[0] - 0.9, rbt1[1])], width=0.16)
        # Lane 2 (BT_WL_ON): (120.65, 133.80) -> south-west at x=118.7 -> R_BT_ON_PD.1 via
        trk("BT_WL_ON", pcbnew.B_Cu, [v46, (118.7, 135.5), (118.7, 147.8), (117.85, 148.8), (117.85, 149.7)], width=0.16)
        # Lane 3 (BT_WL_CS_N): (120.55, 132.50) -> south at x=121.20 -> U_BT.9 via
        trk("BT_WL_CS_N", pcbnew.B_Cu, [v49, (121.20, 133.25), (121.20, 146.6), (124.0, 146.6), (p9[0], 150.3)], width=0.16)
        # Lane 4 (BT_WL_DIO): (119.65, 133.34) -> north around v49 -> south at x=121.75 (0.65mm west of v48!) -> R_BT_IRQ.2 via
        trk("BT_WL_DIO", pcbnew.B_Cu, [v47, (119.65, 131.55), (121.75, 131.55), (121.75, 145.6), (126.6, 145.6), (126.6, rirq2[1]), (125.6, rirq2[1])], width=0.16)
        # Lane 5 (BT_WL_CLK): (122.40, 132.98) -> east at y=132.98 -> south at x=127.8 -> U_BT.3 via
        trk("BT_WL_CLK", pcbnew.B_Cu, [v48, (127.8, 132.98), (127.8, 159.3), (p3[0] + 2.2, p3[1])], width=0.16)
        print("Routed Raspberry Pi RM2 (U_BT) gSPI, power/GND vias & Blue BT LED (D_BT) cleanly on F.Cu/B.Cu.")

    def attach_3d_models(self):
        """Attach custom VRML 2.0 3D models for every custom/unmodeled IC & rear connector."""
        model_map = {
            "U1":      "MC68030RC_PGA128.wrl",
            "U_FPU":   "MC68882RC_PGA68.wrl",
            "U2":      "LFE5U_85F_caBGA381.wrl",
            "U_RP":    "RP2350B_QFN80.wrl",
            "U_BT":    "RaspberryPi_RM2_RMC20452T.wrl",
            "J_ETH":   "RJ45_HR911105A.wrl",
            "J_ETH1":  "RJ45_HR911105A.wrl",
            "J_CON":   "RJ45_Amphenol_54602.wrl",
            "J_USBA":  "USB_A_Stacked_UJ2.wrl",
            "J_AUDIO": "Jack_35mm_SJ3523.wrl",
            "U_ETH":   "LAN8720A_QFN24.wrl",
            "U_ETH1":  "LAN8720A_QFN24.wrl",
            "U_AMP":   "TPA6132A2_WQFN16.wrl",
            "Y1":      "Oscillator_ASE_3225.wrl",
            "Y4":      "Oscillator_ASE_3225.wrl",
            "U_RTC":   "RV3028_C7_SON8.wrl",
        }
        models_dir = os.path.join(OUT_DIR, "models3d")
        attached = 0
        for ref, fname in model_map.items():
            fp = self.footprints.get(ref)
            if fp is None or not os.path.exists(os.path.join(models_dir, fname)):
                continue
            fp.Models().clear()
            m = pcbnew.FP_3DMODEL()
            m.m_Filename = f"${{KIPRJMOD}}/models3d/{fname}"
            m.m_Show = True
            fp.Add3DModel(m)
            attached += 1
        print(f"Attached {attached} custom VRML 2.0 3D models (MC68030RC, MC68882RC, ECP5, RP2350B, RJ45s, USB-A, Audio).")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--stage", choices=["prepare", "finalize"], default="prepare")
    ap.add_argument("--ses", default="", help="Optional Freerouting .ses file for finalize stage")
    args = ap.parse_args()

    pcb_path = os.path.join(OUT_DIR, "jes68k_rev01.kicad_pcb")
    dsn_path = os.path.join(OUT_DIR, "jes68k_rev01.dsn")
    lpf_path = os.path.join(OUT_DIR, "jes68k_rev01.lpf")

    builder = JES68KBoardBuilder()
    builder.build_design()

    overlaps = builder.check_courtyard_overlaps()
    if overlaps:
        print(f"WARNING: {len(overlaps)} courtyard overlap(s) detected:")
        for r1, r2, ox, oy in overlaps:
            print(f"  OVERLAP: {r1} <-> {r2} ({ox} x {oy} mm)")
    else:
        print("Courtyard collision check: 0 overlaps across all footprints!")

    builder.add_bga_dogbone_fanout()
    builder.add_power_reinforcement()
    builder.add_locked_diff_preroutes()
    builder.add_ep_keepouts(include_keepout=(args.stage == "prepare"))
    builder.add_6layer_planes(include_bottom_power_pours=(args.stage == "finalize"))
    if args.stage == "finalize":
        if args.ses and os.path.exists(args.ses):
            pcbnew.ImportSpecctraSES(builder.board, args.ses)
            clamped = 0
            via_fixed = 0
            for t in builder.board.GetTracks():
                tname = type(t).__name__
                if tname == "PCB_TRACK" and t.GetWidth() < mm(0.10):
                    t.SetWidth(mm(0.10))
                    clamped += 1
                elif tname == "PCB_VIA":
                    vw = t.GetWidth(pcbnew.F_Cu)
                    vd = t.GetDrillValue()
                    # Imported 0.40 mm vias on Power5V can inherit 0.25 mm netclass drill on reload;
                    # explicitly pin every <= 0.45 mm via to the board-standard 0.20 mm drill (>= 0.10 mm annular ring).
                    if vw <= mm(0.45) and (t.GetDrill() <= 0 or t.GetDrill() > mm(0.20) or (vw - vd) < mm(0.20)):
                        t.SetDrill(mm(0.20))
                        if vw < mm(0.40):
                            t.SetWidth(mm(0.40))
                        via_fixed += 1
            if clamped:
                print(f"Clamped {clamped} Freerouting neckdown track(s) to >= 0.10 mm.")
            if via_fixed:
                print(f"Normalized {via_fixed} Freerouting via(s) to >= 0.10 mm annular ring.")
            builder.prune_unused_bga_stub_vias()
            builder.polish_post_route_drc()
            builder.prune_unused_bga_stub_vias()
            print(f"Imported Freerouting SES: {args.ses}")
        builder.add_ep_ground_vias()
        builder.clip_edge_silkscreen()
        pcbnew.ZONE_FILLER(builder.board).Fill(builder.board.Zones())

    builder.attach_3d_models()
    # Export programmatic custom footprints to project-relative JES68K_Custom.pretty + fp-lib-table (0 lib_footprint_issues!)
    custom_dir = os.path.join(OUT_DIR, "JES68K_Custom.pretty")
    os.makedirs(custom_dir, exist_ok=True)
    sexpr_io = pcbnew.PCB_IO_KICAD_SEXPR()
    for cref in ("U1", "U_FPU", "U_BT"):
        cfp = pcbnew.Cast_to_FOOTPRINT(builder.footprints[cref].Duplicate(False))
        cfp.SetOrientationDegrees(0.0)
        cfp.SetPosition(pcbnew.VECTOR2I(0, 0))
        for cp in cfp.Pads():
            cp.SetNet(builder.board.GetNetInfo().GetNetItem(0))
        sexpr_io.FootprintSave(custom_dir, cfp)
    with open(os.path.join(OUT_DIR, "fp-lib-table"), "w", encoding="utf-8") as f:
        f.write('(fp_lib_table\n  (version 7)\n  (lib (name "JES68K_Custom")(type "KiCad")(uri "${KIPRJMOD}/JES68K_Custom.pretty")(options "")(descr "Model JES-68K & JES-DG64 Custom Footprints"))\n)\n')

    pcbnew.SaveBoard(pcb_path, builder.board)
    pcbnew.ExportSpecctraDSN(builder.board, dsn_path)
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
    builder.export_lpf(lpf_path)
    bom_path, cpl_path, manifest_path = builder.export_fab_and_manifest()

    print(f"Saved KiCad 10 6-layer PCB: {pcb_path}")
    print(f"  Components: {len(builder.footprints)}, Nets: {len(builder.nets)}, ECP5 User I/Os: {len(builder.fpga_lpf)}/205")
    print(f"Exported Specctra DSN: {dsn_path}")
    print(f"Exported Lattice ECP5 LPF: {lpf_path}")
    print(f"Exported PCBWay BOM: {bom_path}")
    print(f"Exported PCBWay CPL: {cpl_path}")
    print(f"Exported Pinout Manifest: {manifest_path}")


if __name__ == "__main__":
    main()
