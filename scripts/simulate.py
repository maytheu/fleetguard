#!/usr/bin/env python3
"""Replay data/drive.csv through the safety rules and check the fault timeline.

This is a host-side model of the checks in safetyd/safetyd.c so the replay data
can be validated without a QNX target. Thresholds mirror common/fleet.h; keep
them in sync if you change either side.

Run from the repo root:  python3 scripts/simulate.py
Exit code 0 = every alarm fires inside its documented window.
"""
import csv
import os
import sys

HZ = 10

# --- mirror of common/fleet.h ---
LIMIT_LOAD_KG = 18000.0
LIMIT_OVER_SAMPLES = 3
LIMIT_TIRE_MIN_BAR = 5.0
LIMIT_TIRE_DROP = 1.0          # bar within 2 s
LIMIT_FUEL_DROP = 5.0          # percent within 30 s
LIMIT_FUEL_SPEED = 5.0         # km/h
LIMIT_GPS_LOST_S = 30

# (name, earliest, latest) first-fire window documented in README
EXPECT = [
    ("OVERLOAD", 10.0, 11.0),
    ("BLOWOUT", 25.0, 26.5),
    ("FUEL_THEFT", 55.0, 58.5),
    ("LOST_VEHICLE", 104.8, 105.5),
]

HERE = os.path.dirname(os.path.abspath(__file__))
CSV = os.path.join(HERE, "..", "data", "drive.csv")


def load(path):
    with open(path, newline="") as f:
        return [{k: float(v) for k, v in row.items()} for row in csv.DictReader(f)]


def first_fire(rows):
    """Return {alarm: first time it becomes true} using the safetyd rules."""
    fired = {}
    over = 0
    last_fix = None
    for i, r in enumerate(rows):
        t = r["t"]

        # overload: N consecutive samples over the limit
        if r["load"] > LIMIT_LOAD_KG:
            over += 1
            if over >= LIMIT_OVER_SAMPLES:
                fired.setdefault("OVERLOAD", t)
        else:
            over = 0

        # blowout: low pressure, or a fast drop over 2 s
        for c in ("t0", "t1", "t2", "t3"):
            low = r[c] < LIMIT_TIRE_MIN_BAR
            drop = i >= 2 * HZ and rows[i - 2 * HZ][c] - r[c] > LIMIT_TIRE_DROP
            if low or drop:
                fired.setdefault("BLOWOUT", t)
                break

        # fuel theft: big drop over 30 s while (nearly) stopped
        if (i >= 30 * HZ
                and rows[i - 30 * HZ]["fuel"] - r["fuel"] > LIMIT_FUEL_DROP
                and r["speed"] < LIMIT_FUEL_SPEED):
            fired.setdefault("FUEL_THEFT", t)

        # lost vehicle: no GPS fix for longer than the limit
        if r["fix"]:
            last_fix = t
        elif last_fix is not None and t - last_fix > LIMIT_GPS_LOST_S:
            fired.setdefault("LOST_VEHICLE", t)
    return fired


def main():
    rows = load(CSV)
    print(f"drive.csv: {len(rows)} samples, {rows[-1]['t']:.1f} s\n")
    fired = first_fire(rows)

    ok = True
    print(f"{'alarm':<14}{'first fire':>11}   window            result")
    for name, lo, hi in EXPECT:
        t = fired.get(name)
        good = t is not None and lo <= t <= hi
        ok &= good
        stamp = f"{t:.1f}s" if t is not None else "never"
        print(f"{name:<14}{stamp:>11}   {lo:.1f}-{hi:.1f}s".ljust(46)
              + ("PASS" if good else "FAIL"))
    print()
    print("RESULT:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
