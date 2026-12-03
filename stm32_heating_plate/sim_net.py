#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Local connectivity simulator (fast, no kicad-cli).

KiCad rules modelled here:
  * a pin / label / junction lying anywhere on a wire belongs to that wire;
  * a wire end lying on another wire connects them (T-junction);
  * two wires crossing (no shared end) do NOT connect;
  * every label / power symbol with the same name is one global net.
"""
import re
import sys

sys.path.insert(0, '/home/lin/加热台复刻/stm32_heating_plate')
import gen_sch as g  # noqa: E402

s = g.s

parent = {}


def find(a):
    parent.setdefault(a, a)
    while parent[a] != a:
        parent[a] = parent[parent[a]]
        a = parent[a]
    return a


def union(a, b):
    ra, rb = find(a), find(b)
    if ra != rb:
        parent[ra] = rb


def on_seg(p, w):
    x, y = p
    x1, y1, x2, y2 = w
    if x1 == x2 and x == x1 and min(y1, y2) <= y <= max(y1, y2):
        return True
    if y1 == y2 and y == y1 and min(x1, x2) <= x <= max(x1, x2):
        return True
    return False


# --- collect pins / labels / power points ----------------------------------
pins = []      # (point, "REF.PIN")
names = {}     # net name -> list of points
for sym in s.symbols:
    m = re.search(r'\(lib_id "([^"]+)"\) \(at ([\d.]+) ([\d.]+) (\d+)\)', sym)
    ref = re.search(r'\(property "Reference" "([^"]+)"', sym).group(1)
    lib, x, y, rot = m.group(1), float(m.group(2)), float(m.group(3)), int(m.group(4))
    ln, sn = lib.split(':')
    if ln == 'power':
        if sn != 'PWR_FLAG':
            names.setdefault(sn, []).append((g.S(x), g.S(y)))
        continue
    for p in g.pin_list(ln, sn):
        px, py = g.pin_pos(x, y, rot, p['x'], p['y'])
        pins.append(((g.S(px), g.S(py)), "%s.%s" % (ref, p['number'])))
for (t, x, y, _r, _j) in s.labels:
    names.setdefault('/' + t, []).append((x, y))

# --- wires: e1 ~ e2, plus every connection point lying on the wire ---------
for w in s.wires:
    union((w[0], w[1]), (w[2], w[3]))
for w in s.wires:
    for pt, _ in pins:
        if on_seg(pt, w):
            union(pt, (w[0], w[1]))
    for pts in names.values():
        for pt in pts:
            if on_seg(pt, w):
                union(pt, (w[0], w[1]))
    for w2 in s.wires:          # T-join: end of w2 lying on w
        for pt in ((w2[0], w2[1]), (w2[2], w2[3])):
            if on_seg(pt, w):
                union(pt, (w[0], w[1]))
for nn, pts in names.items():   # global nets by name
    for pt in pts[1:]:
        union(pts[0], pt)

# --- group ----------------------------------------------------------------
groups = {}
for pt, tag in pins:
    groups.setdefault(find(pt), {'pins': [], 'names': set()})['pins'].append(tag)
for nn, pts in names.items():
    for pt in pts:
        groups.setdefault(find(pt), {'pins': [], 'names': set()})['names'].add(nn)

bad = 0
for key, data in sorted(groups.items(), key=lambda kv: sorted(kv[1]['names'])):
    if len(data['names']) > 1:
        print("SHORT  %s  ->  %s" % (sorted(data['names']), sorted(data['pins'])))
        bad += 1
    elif len(data['pins']) > 1 and not data['names']:
        print("UNNAMED %s" % sorted(data['pins']))
print("shorts:", bad)
print()
for key, data in sorted(groups.items(), key=lambda kv: sorted(kv[1]['names'])):
    if not data['pins']:
        continue
    nm = ",".join(sorted(data['names'])) or "(unnamed)"
    print("%-20s %s" % (nm, " ".join(sorted(data['pins']))))
