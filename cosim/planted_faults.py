#!/usr/bin/env python3
"""Does the simulated board notice a fault in the FPGA's design?

Puts one fault at a time into a copy of rtl/, builds the board with it and runs the short test in the three timing corners
(what `make test-cosim` runs). Every fault has to make it fail in at least one, and the design as it is has to pass in all.
The 68030's clock comes from the FPGA, so a cycle always meets the FPGA's clocks at the same moment, and it depends on the
corner which one that is.

  planted_faults.py                    all of them
  planted_faults.py NAME...            only these
  planted_faults.py --tree FOLDER      with the test bench of another copy of the project (to compare with an older one)
"""
import argparse
import concurrent.futures
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BRIDGE = "rtl/jes68k_m68030_virt68k_bridge.v"

# name: (what is wrong, file, text in it, text instead)
FAULTS = {
    "none": ("nothing", BRIDGE, "", ""),
    "dsack-late": ("/DSACK stays low for another 100 ns after /AS has gone high", BRIDGE,
                   "    assign    fpga_dsack0_n  = strobe_off ? 1'b1 : fpga_dsack0_n_r;\n"
                   "    assign    fpga_dsack1_n  = strobe_off ? 1'b1 : fpga_dsack1_n_r;\n",
                   "    reg [9:0] late; always @(posedge clk_50m) late <= {late[8:0], fpga_dsack0_n_r};\n"
                   "    assign    fpga_dsack0_n  = &{late, fpga_dsack0_n_r};\n"
                   "    assign    fpga_dsack1_n  = &{late, fpga_dsack0_n_r};\n"),
    "data-late": ("the data arrive 60 ns after /DSACK", BRIDGE,
                  "    assign    fpga_d_oe      = strobe_off ? 1'b0 : fpga_d_oe_r;\n",
                  "    reg [5:0] slow; always @(posedge clk_50m) slow <= {slow[4:0], fpga_d_oe_r};\n"
                  "    assign    fpga_d_oe      = strobe_off ? 1'b0 : (fpga_d_oe_r && slow[5]);\n"),
    "no-ciin": ("/CIIN missing at the devices", BRIDGE,
                "!is_cpu_space && !is_sdram && !is_bootrom) ? 1'b0 : 1'b1;", "!is_cpu_space && !is_sdram && !is_bootrom) ? 1'b1 : 1'b1;"),
    "read-masked": ("a read answers only the bytes that were asked for, although the 68030 caches all four", BRIDGE,
                    "                                    fpga_d_out       <= mem_rdata;\n",
                    "                                    fpga_d_out       <= mem_rdata & {{8{bus_be[3]}}, {8{bus_be[2]}}, {8{bus_be[1]}}, {8{bus_be[0]}}};\n"),
    "three-bytes": ("a write of three bytes puts down four", BRIDGE,
                    "            4'b11_00: byte_lanes = 4'b1110;\n", "            4'b11_00: byte_lanes = 4'b1111;\n"),
    "no-avec": ("no /AVEC, so nobody ends an interrupt acknowledge", BRIDGE,
                "assign fpga_avec_n     = (!cpu_isolate && !fpga_as_n && is_iack) ? 1'b0 : 1'b1;", "assign fpga_avec_n     = 1'b1;"),
    "fpu-too": ("the FPGA answers the coprocessor's cycles as well", BRIDGE,
                "if (!as_n_s && !ds_n_s && !is_iack && !is_fpu_cycle) begin", "if (!as_n_s && !ds_n_s && !is_iack) begin"),
    "one-clock": ("the 100 MHz part takes every one of its clocks for one of the 50 MHz part", "rtl/jes68k_ecp5_top.v",
                  "    wire clk_50m_tick_100m = (half_tog_50m == half_tog_100m);\n", "    wire clk_50m_tick_100m = 1'b1;\n"),
}


def plant(name, tree, folder):
    """A copy of the project whose rtl/ has the fault; everything else are links."""
    what, path, old, new = FAULTS[name]
    for entry in os.listdir(tree):
        if entry not in ("rtl", ".git"):
            os.symlink(os.path.join(tree, entry), os.path.join(folder, entry))
    shutil.copytree(os.path.join(tree, "rtl"), os.path.join(folder, "rtl"))
    if old:
        with open(os.path.join(folder, path), encoding="utf-8") as f:
            text = f.read()
        if text.count(old) != 1:
            sys.exit(f"{name}: the line for this fault is {text.count(old)} times in {path}")
        with open(os.path.join(folder, path), "w", encoding="utf-8") as f:
            f.write(text.replace(old, new))


def notices(name, tree, limit):
    """What the short test says about the design with this fault: (it failed, its last words)."""
    with tempfile.TemporaryDirectory(prefix="jes68k_fault_") as folder:
        plant(name, tree, folder)
        with open(os.path.join(folder, "one.mk"), "w", encoding="utf-8") as f:
            f.write("include Makefile\nonly-the-board:\n\t$(call build_cosim,$(CURDIR)/board)\n")
        build = subprocess.run(["make", "-f", "one.mk", "only-the-board"], cwd=folder, capture_output=True, text=True, check=False)
        if build.returncode:
            sys.exit(f"{name}: does not build\n{build.stderr[-2000:]}")
        for corner in ("slow", "skewed", "fast") if os.path.isdir(os.path.join(tree, "cosim", "chips")) else ("",):
            try:
                run = subprocess.run([os.path.join(folder, "board_vdir", "Vjes68k_board_tb")], cwd=folder, capture_output=True, text=True,
                                     errors="replace", timeout=limit, check=False, env={**os.environ, "COSIM_CORNER": corner})
            except subprocess.TimeoutExpired:
                return True, f"{corner} corner, no end after {limit} s"
            if run.returncode:
                words = [w for w in (run.stderr + run.stdout).splitlines() if "ssertion failed" in w or "FATAL" in w or "[68" in w or "FAIL" in w]
                return True, f"{corner} corner, " + (words or [""])[0].split(", function")[0][:170]
        return False, ""


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("names", nargs="*", choices=[[], *FAULTS])
    ap.add_argument("--tree", default=HERE)
    ap.add_argument("--limit", type=int, default=90)
    args = ap.parse_args()
    names = args.names or list(FAULTS)
    wrong = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(2, (os.cpu_count() or 4) // 2)) as pool:
        for name, (failed, words) in zip(names, pool.map(lambda n: notices(n, os.path.abspath(args.tree), args.limit), names)):
            ok = failed == (name != "none")
            wrong += not ok
            print(f"  [{'PASS' if ok else 'FAIL'}] {name:12} {FAULTS[name][0]}: {'noticed: ' + words if failed else 'not noticed' if name != 'none' else 'passes'}", flush=True)
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
