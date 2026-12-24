#!/usr/bin/env python3
"""
Does check_pins.py notice a mistake? Break copies of the boards in memory and count.
Nothing on disk is changed. The tests run side by side, four at a time.

Usage:  python3 hardware/pin_audit/selftest.py [--board MB|DG] [--swaps 500]
"""
import argparse
import copy
import math
import random
import sys
from concurrent.futures import ProcessPoolExecutor

import check_pins as c


class Bench:
    """One audited board that can be broken again and again."""

    def __init__(self, tag, use_review=True):
        self.audit = c.Audit(tag, c.load_parts(), use_review)
        self.audit.run()
        self.known = set(self.audit.fail)                  # faults the real board has anyway
        self.good, self.passives = self.audit.board, list(self.audit.passives)
        self.testable = [ref for ref, *_ in self.audit.mirror_ok]

    def new_faults(self, board=None, mpn=None, cpl=None, bom=None):
        a = self.audit
        before = a.board, a.mpn, a.cpl, a.bom
        a.board, a.mpn, a.cpl, a.bom = board or a.board, mpn or a.mpn, cpl or a.cpl, bom or a.bom
        a.run()
        a.board, a.mpn, a.cpl, a.bom = before
        return set(a.fail) - self.known

    def with_part(self, ref, change):
        """The board with a changed copy of one part."""
        part = copy.deepcopy(self.good[ref])
        change(part)
        return {**self.good, ref: part}


def pick_different(rng, table):
    a, b = rng.sample(sorted(table), 2)
    while table[a] == table[b]:
        a, b = rng.sample(sorted(table), 2)
    return a, b


def nets_exchanged(tag, rng, swaps):
    """Exchange the nets of two pins of one part. Turning a resistor round is no mistake, so those are never picked."""
    full, rules = Bench(tag), Bench(tag, use_review=False)
    where = [r for r in full.good if r not in full.passives and len({p["net"] for p in full.good[r]["pads"] if p["num"]}) > 1]
    weight = [len(full.good[r]["pads"]) for r in where]
    by_rules, missed = 0, []
    for _ in range(swaps):
        ref = rng.choices(where, weight)[0]
        nets = {p["num"]: p["net"] for p in full.good[ref]["pads"] if p["num"]}
        a, b = pick_different(rng, nets)

        def swap(part):
            for p in part["pads"]:
                p["net"] = nets[{a: b, b: a}.get(p["num"], p["num"])] if p["num"] else p["net"]
        broken = full.with_part(ref, swap)
        if not full.new_faults(broken):
            missed.append(f"{ref}.{a}/{b}")
        by_rules += bool(rules.new_faults(broken))
    return swaps, missed, f"; {by_rules} of them by the rules alone, without the reviewed net list"


def passive_moved(tag, rng, _):
    """Move one end of a resistor or capacitor to another net."""
    t, missed = Bench(tag), []
    all_nets = sorted({p["net"] for f in t.good.values() for p in f["pads"] if p["net"]})
    for _ in range(200):
        ref = rng.choice(t.passives)
        own = {p["net"] for p in t.good[ref]["pads"]}
        end = rng.choice([p["num"] for p in t.good[ref]["pads"] if p["num"]])
        other = rng.choice([n for n in all_nets if n not in own])
        if not t.new_faults(t.with_part(ref, lambda part: [p.update(net=other) for p in part["pads"] if p["num"] == end])):
            missed.append(f"{ref}.{end}")
    return 200, missed, ""


def footprint_mirrored(tag, rng, _):
    t, missed = Bench(tag), []
    for ref in t.testable:
        broken = t.with_part(ref, lambda part: [p.update(x=2 * part["x"] - p["x"]) for p in part["pads"]])
        if not any(f[0] == ref and "MIRROR" in f[2] for f in t.new_faults(broken)):
            missed.append(ref)
    return len(t.testable), missed, ""


def pads_misplaced(tag, rng, _):
    """Two neighbouring pads drawn at each other's place, or all pads closer together, as on a package with a finer pitch."""
    t, missed, tried = Bench(tag), [], 0
    for ref in t.testable:
        numbers, drawn = [p["num"] for p in t.good[ref]["pads"]], t.audit.views[f"{tag}:{ref}"]["pads"]
        at = {p["num"]: (p["x"], p["y"]) for p in t.good[ref]["pads"] if p["num"] in drawn and numbers.count(p["num"]) == 1}
        for a in rng.sample(sorted(at), min(3, len(at))):
            b = min((n for n in at if math.dist(at[n], at[a]) > 0.2), key=lambda n: math.dist(at[n], at[a]))
            place = {a: at[b], b: at[a]}
            tried += 1
            if not t.new_faults(t.with_part(ref, lambda part: [p.update(zip("xy", place[p["num"]])) for p in part["pads"] if p["num"] in place])):
                missed.append(f"{ref}.{a}/{b}")
        if len(at) >= 8:
            tried += 1
            if not t.new_faults(t.with_part(ref, lambda part: [p.update({k: part[k] + 0.77 * (p[k] - part[k]) for k in "xy"}) for p in part["pads"]])):
                missed.append(f"{ref} pitch")
    return tried, missed, ""


def half_a_rework(tag, rng, _):
    """A change by hand that was reviewed in advance. All of it must pass; without one of its pads or extra parts it must not."""
    t, missed, tried = Bench(tag), [], 0

    def board_with(pads):
        parts = {ref: copy.deepcopy(t.good[ref]) for ref, _ in pads}
        for (ref, num), net in pads.items():
            for p in parts[ref]["pads"]:
                p["net"] = net if p["num"] == num else p["net"]
        return {**t.good, **parts}
    now = {(ref, p["num"]): p["net"] for ref, fp in t.good.items() for p in fp["pads"]}
    for plan in t.audit.plans:
        pads = {tuple(pad.split(".")): net for pad, net in plan["pads"].items()}
        new = {pad: net for pad, net in pads.items() if now[pad] != net}
        for left_out in [None] + sorted(new):
            if new:
                tried += 1
                if bool(t.new_faults(board_with({k: v for k, v in new.items() if k != left_out}))) != (left_out is not None):
                    missed.append(f"without {'.'.join(left_out)}" if left_out else "the complete change is not accepted")
        for left_out in plan["extra_parts"] if set(plan["extra_parts"]) <= set(t.good) else []:
            tried += 1
            if not t.new_faults({ref: part for ref, part in t.good.items() if ref != left_out}):
                missed.append(f"without {left_out}")
    return tried, missed, ""


def pad_not_solderable(tag, rng, _):
    """One pad far too narrow, without an opening in the solder mask, or without solder paste."""
    t, missed, tried = Bench(tag), [], 0
    for ref in t.testable + rng.sample(t.passives, 40):
        pads = t.good[ref]["pads"]
        for what in ("size", "Mask", "Paste"):
            spots = [i for i, p in enumerate(pads) if p["num"] and (what == "size" or any(what in layer for layer in p["layers"]))
                     and (what != "Paste" or p["kind"] == "smd")]      # through-hole pads need no paste
            if not spots:
                continue
            spot = rng.choice(spots)

            def spoil(part):
                pad = part["pads"][spot]
                pad.update(size=[0.07, max(pad["size"])] if what == "size" else pad["size"],
                           layers=[layer for layer in pad["layers"] if what not in layer])
            tried += 1
            if not t.new_faults(t.with_part(ref, spoil)):
                missed.append(f"{ref}.{pads[spot]['num']} {what}")
    return tried, missed, ""


def pin_or_hole_missing(tag, rng, _):
    """A pin of a plain header or a whole mounting hole left out."""
    t, missed, tried = Bench(tag), [], 0
    for ref in sorted(t.good):
        for num in sorted({p["num"] for p in t.good[ref]["pads"] if p["num"]}) if c.HEADERS.match(ref) else []:
            tried += 1
            if not t.new_faults(t.with_part(ref, lambda part: part.update(pads=[p for p in part["pads"] if p["num"] != num]))):
                missed.append(f"{ref}.{num}")
        if ref in c.HOLES:
            tried += 1
            if not t.new_faults({r: part for r, part in t.good.items() if r != ref}):
                missed.append(ref)
    return tried, missed, ""


def dot_misplaced(tag, rng, _):
    """The round pin 1 mark on the silkscreen put next to another pin."""
    t, missed = Bench(tag), []
    for ref in t.testable:
        pad = rng.choice([p for p in t.good[ref]["pads"] if p["num"] and p["num"] not in ("1", "A1")])
        if not t.new_faults(t.with_part(ref, lambda part: part.update(dots=[(pad["x"], pad["y"])]))):
            missed.append(f"{ref}.{pad['num']}")
    return len(t.testable), missed, ""


def rating_missing(tag, rng, _):
    """A new chip was added, but nobody entered the rated voltage of its supply pins."""
    t, missed = Bench(tag), []
    ranges = t.audit.ranges
    names = sorted({t.audit.part_for(ref)[0] for ref in t.good if ref not in t.passives} & set(ranges))
    for name in names:
        t.audit.ranges = {k: v for k, v in ranges.items() if k != name}
        if not t.new_faults():
            missed.append(name)
    t.audit.ranges = ranges
    return len(names), missed, ""


def values_exchanged(tag, rng, _):
    t, missed = Bench(tag), []
    for _ in range(200):
        a, b = pick_different(rng, {r: t.good[r]["value"] for r in t.passives})
        broken = {**t.good, a: {**t.good[a], "value": t.good[b]["value"]}, b: {**t.good[b], "value": t.good[a]["value"]}}
        if not t.new_faults(broken):
            missed.append(f"{a}/{b}")
    return 200, missed, ""


def order_codes_exchanged(tag, rng, _):
    t, missed = Bench(tag), []
    codes = t.audit.mpn
    for _ in range(200):
        a, b = pick_different(rng, codes)
        if not t.new_faults(mpn={**codes, a: codes[b], b: codes[a]}):
            missed.append(f"{a}/{b}")
    return 200, missed, ""


def placement_wrong(tag, rng, _):
    """Turn, move or flip one part in the placement file."""
    t, missed = Bench(tag), []
    rows = t.audit.cpl
    for _ in range(200):
        ref = rng.choice(sorted(rows))
        wrong = rng.choice([{"Rotation": str(float(rows[ref]["Rotation"]) + rng.choice([90, 180, 270]))},
                            {"Mid X(mm)": str(float(rows[ref]["Mid X(mm)"]) + 1)}, {"Mid Y(mm)": "nan"}, {"Layer": "Bottom"}])
        if not t.new_faults(cpl={**rows, ref: {**rows[ref], **wrong}}):
            missed.append(f"{ref} {wrong}")
    by_hand = [r for r, row in t.audit.bom.items() if row["Mount"] == "THT" and row["Populate"] == "POP"]
    for ref in by_hand:                                    # a through-hole part listed for the machine, at the right place
        fp, (ox, oy) = t.good[ref], c.ORIGIN[tag]
        row = {"Mid X(mm)": str(fp["x"] - ox), "Mid Y(mm)": str(oy - fp["y"]), "Rotation": str(fp["rot"]), "Layer": "Top", "Populate": "POP"}
        if not t.new_faults(cpl={**rows, ref: row}):
            missed.append(ref)
    return 200 + len(by_hand), missed, ""


def order_file_wrong(tag, rng, _):
    """One wrong column: quantity, footprint, mount or do-not-fit in the BOM, do-not-fit in the placement file. Half of the
    do-not-fit cases also lack the placement row, which is what the generator writes for dnp=True."""
    t, missed = Bench(tag), []
    bom, cpl = t.audit.bom, t.audit.cpl
    for _ in range(200):
        ref = rng.choice(sorted(bom))
        row = bom[ref]
        column = rng.choice(["Qty", "Footprint", "Mount", "Populate", "placement"])
        wrong = {"Qty": str(int(row["Qty"]) + 1), "Footprint": "R_1210_3225Metric", "Mount": "THT" if row["Mount"] == "SMT" else "SMT",
                 "Populate": "DNP" if row["Populate"] == "POP" else "POP"}
        if column == "placement" and ref in cpl:
            found = t.new_faults(cpl={**cpl, ref: {**cpl[ref], "Populate": "DNP"}})
        else:
            column = "Populate" if column == "placement" else column
            gone = column == "Populate" and rng.random() < 0.5
            found = t.new_faults(bom={**bom, ref: {**row, column: wrong[column]}}, cpl={r: v for r, v in cpl.items() if not (gone and r == ref)})
        if not found:
            missed.append(f"{ref} {column}")
    return 200, missed, ""


def excused_pin_moved(tag, rng, _):
    """A pin that was accepted with a reason, or a mounting hole, put on another net. The old reason must not cover the new net."""
    t, missed = Bench(tag), []
    spots = sorted({(r, n) for r, n, _ in t.audit.accepted}) + [(r, "1") for r in sorted(t.good) if r.startswith("H")]
    cases = [(r, n, net) for r, n in spots for net in sorted(c.RAILS[tag])]
    tried = 0
    for ref, num, net in cases:
        if any(p["net"] == net for p in t.good[ref]["pads"]):
            continue
        tried += 1
        if not t.new_faults(t.with_part(ref, lambda part: [p.update(net=net) for p in part["pads"] if num in (p["num"], "1")])):
            missed.append(f"{ref}.{num} on {net}")
    return tried, missed, ""


def two_pads_wrong(tag, rng, _):
    """Pads of an LED, diode or coil exchanged in the footprint, or a resistor or capacitor on the next larger size."""
    t, missed = Bench(tag), []
    for ref in t.audit.two_pads_ok[:]:
        other = {"1": "2", "2": "1"}
        if not t.new_faults(t.with_part(ref, lambda part: [p.update(num=other[p["num"]], net=q) for p, q in
                                                           zip(part["pads"], [x["net"] for x in reversed(part["pads"])])])):
            missed.append(ref)
    sized = [r for r in t.passives if c.size_from_mpn(t.audit.mpn.get(r, ""))]
    bigger = {"0402": "R_0603_1608Metric", "0603": "R_0805_2012Metric", "0805": "R_1206_3216Metric", "1206": "R_1210_3225Metric", "1812": "R_1210_3225Metric"}
    count = len(t.audit.two_pads_ok)
    for ref in rng.sample(sized, min(40, len(sized))):
        count += 1
        name = bigger[c.size_from_mpn(t.audit.mpn[ref])]
        found = t.new_faults(t.with_part(ref, lambda part: part.update(footprint=name)), bom={**t.audit.bom, ref: {**t.audit.bom[ref], "Footprint": name}})
        if not found:
            missed.append(ref)
    return count, missed, ""


def part_removed(tag, rng, _):
    t = Bench(tag)
    refs = sorted(rng.sample([r for r in t.good if not r.startswith("H")], 20))
    return 20, [r for r in refs if not t.new_faults({k: v for k, v in t.good.items() if k != r})], ""


TESTS = {
    "two nets exchanged on one part": nets_exchanged,
    "resistor or capacitor moved": passive_moved,
    "footprint mirrored": footprint_mirrored,
    "pads exchanged, wrong pitch": pads_misplaced,
    "pad narrow, no mask or paste": pad_not_solderable,
    "header pin or hole missing": pin_or_hole_missing,
    "pin 1 dot at another pin": dot_misplaced,
    "supply pin without a rating": rating_missing,
    "two values exchanged": values_exchanged,
    "two order codes exchanged": order_codes_exchanged,
    "turned, moved or flipped (CPL)": placement_wrong,
    "wrong column in BOM or CPL": order_file_wrong,
    "excused pin or hole moved": excused_pin_moved,
    "two-pad part reversed, resized": two_pads_wrong,
    "planned rework, whole or partial": half_a_rework,
    "part removed from the board": part_removed,
}


def run_one(job):
    tag, name, swaps = job
    return TESTS[name](tag, random.Random(1), swaps)      # a fixed seed: the same mistakes on every run


def main():
    ap = argparse.ArgumentParser(description="Break copies of the boards in memory and count what check_pins.py notices.")
    ap.add_argument("--board", choices=sorted(c.BOARDS))
    ap.add_argument("--swaps", type=int, default=500, help="random pin swaps per board")
    args = ap.parse_args()
    jobs = [(tag, name, args.swaps) for tag in ([args.board] if args.board else c.BOARDS) for name in TESTS]
    missed_total, last = 0, None
    with ProcessPoolExecutor(max_workers=4) as pool:
        for (tag, name, _), (tried, missed, remark) in zip(jobs, pool.map(run_one, jobs)):
            if tag != last:
                print(f"\n=== {tag} ===")
                last = tag
            print(f"  {name:<32}: {tried - len(missed)} of {tried} caught{remark}", flush=True)
            if missed:
                print("    missed:", ", ".join(missed[:20]))
            missed_total += len(missed)
    print(f"\n{'FAIL' if missed_total else 'PASS'}: {missed_total} planted mistakes went unnoticed")
    return 1 if missed_total else 0


if __name__ == "__main__":
    sys.exit(main())
