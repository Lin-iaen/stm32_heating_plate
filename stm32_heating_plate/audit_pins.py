#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Audit: report every pin that lies strictly inside a wire segment.

KiCad splits a wire at a pin that sits on it and joins them, so an
unintended "pin on wire" is a silent short.  Intentional taps are listed in
TAPS; everything else is a layout bug.
"""
import re
import sys

sys.path.insert(0, '/home/lin/加热台复刻/stm32_heating_plate')
import gen_sch as g  # noqa: E402

TAPS = set()   # fill in if a genuine tap must be allowed


def main():
    s = g.s
    pinmap = {}
    for sym in s.symbols:
        m = re.search(r'\(lib_id "([^"]+)"\) \(at ([\d.]+) ([\d.]+) (\d+)\)', sym)
        ref = re.search(r'\(property "Reference" "([^"]+)"', sym).group(1)
        lib, x, y, rot = m.group(1), float(m.group(2)), float(m.group(3)), int(m.group(4))
        ln, sn = lib.split(':')
        for p in g.pin_list(ln, sn):
            px, py = g.pin_pos(x, y, rot, p['x'], p['y'])
            pinmap.setdefault((g.S(px), g.S(py)), []).append(ref + '.' + p['number'])

    bad = 0
    for (x1, y1, x2, y2) in s.wires:
        if x1 == x2 and y1 == y2:
            continue
        if x1 == x2:
            lo, hi = min(y1, y2), max(y1, y2)
            for (px, py), names in pinmap.items():
                if px == x1 and lo < py < hi:
                    print("PIN-ON-WIRE %-22s %s inside (%s %s)-(%s %s)"
                          % (",".join(names), (px, py), x1, y1, x2, y2))
                    bad += 1
        elif y1 == y2:
            lo, hi = min(x1, x2), max(x1, x2)
            for (px, py), names in pinmap.items():
                if py == y1 and lo < px < hi:
                    print("PIN-ON-WIRE %-22s %s inside (%s %s)-(%s %s)"
                          % (",".join(names), (px, py), x1, y1, x2, y2))
                    bad += 1
    print("total:", bad)


main()
