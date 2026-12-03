#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Generate bom.csv from the KiCad netlist (heating_plate_stm32.net)."""
import csv
import re

NET = "heating_plate_stm32.net"

text = open(NET, encoding="utf-8").read()
# Values may contain escaped quotes (e.g. OLED 0.96\" I2C), so match them properly.
VAL = r'"((?:[^"\\]|\\.)*)"'
comps = re.findall(
    r'\(comp \(ref "([^"]+)"\)\s*\(value %s\)(.*?)\(tstamps' % VAL,
    text, re.S)

rows = []
for ref, val, body in comps:
    val = val.replace('\\"', '"').replace('\\\\', '\\')
    fp = re.search(r'\(footprint "([^"]*)"\)', body)
    rows.append((ref, val, fp.group(1) if fp else ""))


def sort_key(r):
    m = re.match(r'([A-Za-z#]+)(\d*)', r[0])
    return (m.group(1), int(m.group(2)) if m.group(2) else 0)


rows.sort(key=sort_key)
with open("bom.csv", "w", encoding="utf-8", newline="") as f:
    w = csv.writer(f)
    w.writerow(["Reference", "Value", "Footprint"])
    w.writerows(rows)
print("wrote bom.csv: %d components" % len(rows))
