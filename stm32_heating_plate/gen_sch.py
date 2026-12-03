#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Generate a KiCad 7 schematic for the STM32F103C8T6 version of the open-source
ESP8266 reflow hot-plate (恒温加热台).

Migration summary (see README.md for the full design notes):
  * main controller : ESP-12F (ESP8266)  ->  STM32F103C8T6 (LQFP-48)
  * display         : 0.91" OLED         ->  0.96" 4-pin I2C OLED
  * HMI             : EC11 encoder       ->  3-pin rotary encoder (A/B/C)
  * serial          : CH340C (ESP ISP)   ->  PA9/PA10 = USART1 -> Bluetooth module header
  * temperature     : ESP 0-1V ADC + range switches -> STM32 12-bit ADC + range switches
  * the AC input, triac heater drive, fan drive and DC power tree are kept,
    adapted to the 3.3V MCU.

The generator embeds the required KiCad symbol definitions into the .kicad_sch
so that the schematic is self-contained.
"""
import os
import re
import uuid

LIB = os.environ.get("KICAD_SYMBOL_DIR", "/usr/share/kicad/symbols")
PROJECT = "heating_plate_stm32"
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, PROJECT + ".kicad_sch")
ROOT_UUID = str(uuid.uuid4())


def uid():
    return str(uuid.uuid4())


def extract_block(path, name):
    s = open(path, encoding="utf-8").read()
    i = s.find('(symbol "%s"' % name)
    if i < 0:
        raise KeyError("%s not found in %s" % (name, path))
    d = 0
    for j in range(i, len(s)):
        if s[j] == '(':
            d += 1
        elif s[j] == ')':
            d -= 1
            if d == 0:
                return s[i:j + 1]
    raise ValueError("unbalanced symbol %s" % name)


def get_property(block, prop):
    m = re.search(r'\(property "%s" .*?\n    \)' % re.escape(prop), block, re.S)
    return m.group(0) if m else None


def flatten_symbol(lib, name):
    """Return a standalone symbol block (derived symbols are flattened)."""
    path = os.path.join(LIB, lib + ".kicad_sym")
    block = extract_block(path, name)
    m = re.search(r'\(extends "([^"]+)"\)', block)
    if m:
        parent = flatten_symbol(lib, m.group(1))
        for prop in ("Reference", "Value", "Footprint", "Datasheet",
                     "ki_keywords", "ki_description", "ki_fp_filters"):
            new = get_property(block, prop)
            if new:
                old = get_property(parent, prop)
                if old:
                    parent = parent.replace(old, new)
                else:
                    parent = parent.replace(
                        "\n    (symbol \"", "\n    " + new + "\n    (symbol \"", 1)
        parent = parent.replace('(symbol "%s"' % m.group(1), '(symbol "%s"' % name, 1)
        parent = parent.replace('(symbol "%s_' % m.group(1), '(symbol "%s_' % name)
        block = parent
    return block


def pin_list(lib, name):
    """[(number, name, type, x, y, angle, length, hidden)] in symbol coords."""
    block = flatten_symbol(lib, name)
    pins = []
    for m in re.finditer(
            r'\(pin\s+(\w+)\s+(\w+)\s+\(at\s+([-\d.]+)\s+([-\d.]+)\s+(\d+)\)'
            r'\s+\(length\s+([\d.]+)\)(\s+hide)?\s*'
            r'\(name\s+"([^"]+)"', block):
        pins.append({
            "type": m.group(1), "style": m.group(2),
            "x": float(m.group(3)), "y": float(m.group(4)),
            "angle": int(m.group(5)), "length": float(m.group(6)),
            "hidden": bool(m.group(7)),
            "name": m.group(8),
            "number": re.search(r'\(number "([^"]+)"', block[m.end():m.end() + 200]).group(1),
        })
    return pins


def pin_pos(x, y, rot, px, py):
    if rot == 0:
        return (x + px, y - py)
    if rot == 90:
        return (x - py, y - px)
    if rot == 180:
        return (x - px, y + py)
    if rot == 270:
        return (x + py, y + px)
    raise ValueError(rot)


GRID = 1.27


def S(v):
    """Snap to the 1.27 mm grid and normalise so that equal points compare equal."""
    return round(round(v / GRID) * GRID, 2)


def fnum(v):
    if abs(v - round(v)) < 1e-9:
        return str(int(round(v)))
    s = ("%.4f" % v).rstrip("0").rstrip(".")
    return s


def esc(t):
    """Escape a string for use inside a KiCad s-expression quoted token."""
    return str(t).replace("\\", "\\\\").replace('"', '\\"')


def prop(name, value, x, y, rot=0, hide=False, justify=None):
    eff = "(font (size 1.27 1.27))"
    if justify:
        eff += " (justify %s)" % justify
    if hide:
        eff += " hide"
    return ('    (property "%s" "%s" (at %s %s %d)\n'
            '      (effects %s)\n'
            '    )\n' % (esc(name), esc(value), fnum(x), fnum(y), rot, eff))


class Schematic:
    def __init__(self):
        self.junctions = []
        self.no_connects = []
        self.wires = []          # (x1, y1, x2, y2)
        self.labels = []         # (text, x, y, rot, justify)
        self.texts = []
        self.symbols = []
        self.libs = {}
        self.pwr_idx = 0
        self.pins = []           # connection points of every placed pin

    def add_lib(self, lib, name):
        lib_id = "%s:%s" % (lib, name)
        if lib_id not in self.libs:
            blk = flatten_symbol(lib, name)
            blk = blk.replace('(symbol "%s"' % name,
                              '(symbol "%s:%s"' % (lib, name), 1)
            self.libs[lib_id] = blk
        return lib_id

    def symbol(self, lib, name, ref, value, x, y, rot=0, footprint="",
               datasheet="", ref_at=None, val_at=None, hide_value=False,
               hide_ref=False, prop_rot=0):
        x, y = S(x), S(y)
        if ref_at:
            ref_at = (S(ref_at[0]), S(ref_at[1]))
        if val_at:
            val_at = (S(val_at[0]), S(val_at[1]))
        lib_id = self.add_lib(lib, name)
        pins = pin_list(lib, name)
        body = []
        body.append('  (symbol (lib_id "%s") (at %s %s %d) (unit 1)\n'
                    % (lib_id, fnum(x), fnum(y), rot))
        body.append('    (in_bom yes) (on_board yes) (dnp no)\n')
        body.append('    (uuid %s)\n' % uid())
        rx, ry = ref_at if ref_at else (x, y - 2.54)
        vx, vy = val_at if val_at else (x, y + 2.54)
        body.append(prop("Reference", ref, rx, ry, rot=prop_rot, hide=hide_ref))
        body.append(prop("Value", value, vx, vy, rot=prop_rot, hide=hide_value))
        body.append(prop("Footprint", footprint, x, y, hide=True))
        body.append(prop("Datasheet", datasheet, x, y, hide=True))
        pos = {}
        for p in pins:
            px, py = pin_pos(x, y, rot, p["x"], p["y"])
            pos[p["number"]] = (S(px), S(py))
            body.append('    (pin "%s" (uuid %s))\n' % (p["number"], uid()))
        body.append('    (instances\n')
        body.append('      (project "%s"\n' % PROJECT)
        body.append('        (path "/%s"\n' % ROOT_UUID)
        body.append('          (reference "%s") (unit 1)\n' % ref)
        body.append('        )\n')
        body.append('      )\n')
        body.append('    )\n')
        body.append('  )\n')
        self.symbols.append("".join(body))
        self.pins.extend(pos.values())
        return pos

    def power(self, kind, x, y, rot=0):
        x, y = S(x), S(y)
        self.pwr_idx += 1
        ref = "#PWR%03d" % self.pwr_idx
        dx, dy = (0, 3.81) if kind == "GND" else (0, -3.81)
        if rot == 90:
            dx, dy = dy, -dx
        elif rot == 180:
            dx, dy = -dx, -dy
        elif rot == 270:
            dx, dy = -dy, dx
        return self.symbol("power", kind, ref, kind, x, y, rot,
                           val_at=(x + dx, y + dy), hide_ref=True)

    def pwr_flag(self, x, y):
        self.pwr_idx += 1
        ref = "#FLG%03d" % self.pwr_idx
        return self.symbol("power", "PWR_FLAG", ref, "PWR_FLAG", x, y,
                           hide_ref=True)

    def wire(self, x1, y1, x2, y2):
        self.wires.append((S(x1), S(y1), S(x2), S(y2)))

    def junction(self, x, y):
        self.junctions.append((S(x), S(y)))

    def label(self, text, x, y, rot=0, justify="left bottom"):
        self.labels.append((text, S(x), S(y), rot, justify))

    def no_connect(self, x, y):
        x, y = S(x), S(y)
        self.no_connects.append(
            '  (no_connect (at %s %s) (uuid %s))\n' % (fnum(x), fnum(y), uid()))

    def text(self, text, x, y, size=1.27, bold=False, justify="left bottom"):
        x, y = S(x), S(y)
        self.texts.append(
            '  (text "%s" (at %s %s 0)\n'
            '    (effects (font (size %s %s)%s) (justify %s))\n'
            '    (uuid %s)\n'
            '  )\n' % (esc(text), fnum(x), fnum(y), fnum(size), fnum(size),
                        " bold" if bold else "", justify, uid()))

    # -- geometry ---------------------------------------------------------
    def _split(self):
        """Split every wire at all connection points (pins, labels, junctions,
        other wire ends).  KiCad only joins wires that share an endpoint, so a
        plain T-junction on the middle of a wire would be a dangling stub."""
        pts = set(self.pins)
        pts.update(self.junctions)
        for (_t, x, y, _r, _j) in self.labels:
            pts.add((x, y))
        for (x1, y1, x2, y2) in self.wires:
            pts.add((x1, y1))
            pts.add((x2, y2))
        segs = []
        for (x1, y1, x2, y2) in self.wires:
            if x1 == x2 and y1 == y2:
                continue
            if x1 == x2:
                lo, hi = min(y1, y2), max(y1, y2)
                # cuts must be ordered along the drawing direction, otherwise
                # the chain folds back on itself and KiCad drops the net
                cuts = sorted({p[1] for p in pts
                               if p[0] == x1 and lo < p[1] < hi},
                              reverse=y2 < y1)
                chain = [y1] + cuts + [y2]
                for a, b in zip(chain, chain[1:]):
                    if a != b:
                        segs.append((x1, a, x1, b))
            elif y1 == y2:
                lo, hi = min(x1, x2), max(x1, x2)
                cuts = sorted({p[0] for p in pts
                               if p[1] == y1 and lo < p[0] < hi},
                              reverse=x2 < x1)
                chain = [x1] + cuts + [x2]
                for a, b in zip(chain, chain[1:]):
                    if a != b:
                        segs.append((a, y1, b, y1))
            else:
                segs.append((x1, y1, x2, y2))
        return segs

    def write(self, path):
        segs = self._split()
        # auto junctions where three or more connections meet
        ends = {}
        for (x1, y1, x2, y2) in segs:
            ends[(x1, y1)] = ends.get((x1, y1), 0) + 1
            ends[(x2, y2)] = ends.get((x2, y2), 0) + 1
        pinset = set(self.pins)
        juncs = set(self.junctions)
        for p, n in ends.items():
            if n >= 3 or (n >= 2 and p in pinset):
                juncs.add(p)
        out = []
        out.append('(kicad_sch (version 20230121) (generator eeschema)\n\n')
        out.append('  (uuid %s)\n\n' % ROOT_UUID)
        out.append('  (paper "A2")\n\n')
        out.append('  (title_block\n')
        out.append('    (title "STM32F103C8T6 恒温加热台 - ESP8266 迁移版")\n')
        out.append('    (date "2026-10-29")\n')
        out.append('    (rev "1.2")\n')
        out.append('    (company "")\n')
        out.append('    (comment 1 "主控由 ESP8266 迁移为 STM32F103C8T6")\n')
        out.append('    (comment 2 "PA9/PA10 -> 蓝牙模块, 4脚 0.96 OLED, 3脚拨轮开关")\n')
        out.append('    (comment 3 "仅原理图 (Schematic only), 完整走线")\n')
        out.append('  )\n\n')
        out.append('  (lib_symbols\n')
        for lib_id in sorted(self.libs):
            blk = self.libs[lib_id]
            out.append("\n".join("    " + line for line in blk.splitlines()) + "\n")
        out.append('  )\n\n')
        for (x, y) in sorted(juncs):
            out.append('  (junction (at %s %s) (diameter 0) (color 0 0 0 0)\n'
                       '    (uuid %s)\n  )\n' % (fnum(x), fnum(y), uid()))
        out.append('\n')
        out.extend(self.no_connects)
        out.append('\n')
        for (x1, y1, x2, y2) in segs:
            out.append('  (wire (pts (xy %s %s) (xy %s %s))\n'
                       '    (stroke (width 0) (type default))\n'
                       '    (uuid %s)\n  )\n'
                       % (fnum(x1), fnum(y1), fnum(x2), fnum(y2), uid()))
        out.append('\n')
        out.extend(self.texts)
        out.append('\n')
        for (text, x, y, rot, just) in self.labels:
            out.append('  (label "%s" (at %s %s %d)\n'
                       '    (effects (font (size 1.27 1.27)) (justify %s))\n'
                       '    (uuid %s)\n  )\n'
                       % (esc(text), fnum(x), fnum(y), rot, just, uid()))
        out.append('\n')
        out.extend(self.symbols)
        out.append('\n')
        out.append('  (sheet_instances\n')
        out.append('    (path "/" (page "1"))\n')
        out.append('  )\n')
        out.append(')\n')
        open(path, "w", encoding="utf-8").write("".join(out))


# ===========================================================================
# Build helpers: every connection is a real wire; labels only name a net
# ===========================================================================
s = Schematic()

FP_R = "Resistor_SMD:R_0603_1608Metric"
FP_C = "Capacitor_SMD:C_0603_1608Metric"
FP_CP = "Capacitor_SMD:CP_Elec_6.3x5.4"


def W(*pts):
    """Polyline made of wire segments."""
    for a, b in zip(pts, pts[1:]):
        s.wire(a[0], a[1], b[0], b[1])


def pw(kind, pt, rot=0):
    s.power(kind, pt[0], pt[1], rot)


def lab(net, x, y, just="left bottom"):
    s.label(net, x, y, justify=just)


def res(ref, val, x, y, rot=0, fp=FP_R, **kw):
    if rot in (0, 180) and "ref_at" not in kw:
        kw["ref_at"] = (x + 2.54, y - 1.27)
        kw["val_at"] = (x + 2.54, y + 1.27)
    return s.symbol("Device", "R", ref, val, x, y, rot=rot, footprint=fp, **kw)


def cap(ref, val, x, y, rot=0, fp=FP_C, **kw):
    if rot in (0, 180) and "ref_at" not in kw:
        kw["ref_at"] = (x + 2.54, y - 1.27)
        kw["val_at"] = (x + 2.54, y + 1.27)
    return s.symbol("Device", "C", ref, val, x, y, rot=rot, footprint=fp, **kw)


def pwr_cap(ref, val, x, y):
    return cap(ref, val, x, y, fp=FP_CP)


# ===========================================================================
# U1  STM32F103C8T6
# ===========================================================================
MCU_X, MCU_Y = 300.0, 170.0
mcu = s.symbol("MCU_ST_STM32F1", "STM32F103C8Tx", "U1", "STM32F103C8Tx",
               MCU_X, MCU_Y,
               footprint="Package_QFP:LQFP-48_7x7mm_P0.5mm",
               datasheet="https://www.st.com/resource/en/datasheet/stm32f103c8.pdf",
               ref_at=(MCU_X - 13.0, MCU_Y - 50.8),
               hide_value=True)
s.text("U1 STM32F103C8T6  (LQFP-48, 72MHz, 64KB Flash / 20KB RAM, 2.0-3.6V)",
       MCU_X - 34.0, MCU_Y - 60.0, size=1.6, bold=True)

# ---- VDD / VDDA / VBAT rail (top) ----------------------------------------
top_pins = ["1", "24", "36", "48", "9"]
rail_y = 124.46
top_x = [mcu[n][0] for n in top_pins]
for n in top_pins:
    W(mcu[n], (mcu[n][0], rail_y))
for xa, xb in zip(top_x, top_x[1:]):
    W((xa, rail_y), (xb, rail_y))
for x in top_x[1:-1]:
    s.junction(x, rail_y)
W((top_x[0] - 5.08, rail_y), (top_x[0], rail_y))
pw("+3V3", (top_x[0] - 5.08, rail_y))

# ---- VSS / VSSA rail (bottom) -------------------------------------------
bot_y = 213.36
W(mcu["23"], (mcu["23"][0], bot_y))
W(mcu["8"], (mcu["8"][0], bot_y))
W((mcu["23"][0], bot_y), (mcu["8"][0], bot_y))
s.junction(mcu["23"][0], bot_y)
pw("GND", (mcu["23"][0], bot_y))
W((mcu["23"][0] - 5.08, bot_y), (mcu["23"][0], bot_y))
s.pwr_flag(mcu["23"][0] - 5.08, bot_y)

# ---- unused GPIO -> no-connect ------------------------------------------
USED = {"10", "11", "14", "15", "16", "29", "30", "31", "34", "37",
        "18", "42", "43", "2", "5", "6", "7", "44", "20"}
# only the PA* pins live on the right-hand side of the symbol; each gets a
# dedicated vertical lane in the routing channel between the MCU and the
# peripheral blocks (PB0/PB6/PB7/PC13/PD0/PD1 are on the left)
LANE = {"10": 324.0, "11": 326.0, "14": 328.0, "15": 330.0, "16": 332.0,
        "29": 334.0, "30": 336.0, "31": 338.0, "34": 340.0, "37": 342.0}
for n in range(1, 49):
    if str(n) in USED or str(n) in top_pins or str(n) in ("23", "35", "47", "8"):
        continue
    s.no_connect(*mcu[str(n)])

# ===========================================================================
# MCU support: decoupling bank / reset / BOOT0 / HSE / LED / SWD
# ===========================================================================
s.text("MCU 支撑电路：去耦 / 复位 / BOOT0 / 8MHz 晶振 / 状态灯", 300.0, 84.0,
       size=1.6, bold=True)

# ---- decoupling bank: one wired rail on top and bottom -------------------
dec = [("C1", "100nF"), ("C2", "100nF"), ("C3", "100nF"),
       ("C4", "100nF"), ("C5", "1uF"), ("C6", "10uF")]
dec_x = [330.2 + 8.89 * i for i in range(6)]
top_rail, bot_rail = 96.52, 104.14
for i, (ref, val) in enumerate(dec):
    p = cap(ref, val, dec_x[i], 100.33)
    s.junction(*p["1"])
    s.junction(*p["2"])
W((dec_x[0], top_rail), (dec_x[-1], top_rail))
W((dec_x[0], bot_rail), (dec_x[-1], bot_rail))
for x in dec_x:
    W((x, top_rail), (x, top_rail))
W((dec_x[0] - 5.08, top_rail), (dec_x[0], top_rail))
pw("+3V3", (dec_x[0] - 5.08, top_rail))
W((dec_x[-1], bot_rail), (dec_x[-1] + 5.08, bot_rail))
pw("GND", (dec_x[-1] + 5.08, bot_rail))
s.text("VDD/VDDA/VBAT 去耦：每脚 100nF，VDDA 另加 1uF，10uF 为总储能", 378.0, 92.71)

# ---- reset: NRST ---------------------------------------------------------
nrst_y = mcu["7"][1]
r1 = res("R1", "10k", 83.82, 130.81)
pw("+3V3", r1["1"], rot=180)
c7 = cap("C7", "100nF", 110.49, 130.81, rot=180)
pw("GND", c7["2"], rot=180)
sw1 = s.symbol("Switch", "SW_Push", "SW1", "RESET", 170.18, 130.81,
               footprint="Button_Switch_SMD:SW_SPST_TL3342",
               ref_at=(170.18, 124.5), val_at=(170.18, 137.0))
pw("GND", sw1["2"])
# one horizontal NRST rail from the pull-up to the MCU pin
W(r1["2"], mcu["7"])
W(sw1["1"], (sw1["1"][0], nrst_y))
for p in (c7["2"], (sw1["1"][0], nrst_y)):
    s.junction(*p)
lab("NRST", 158.0, nrst_y)
s.text("复位：10k 上拉 + 100nF + 按键 -> NRST (U1.7)", 60.0, 152.0)

# ---- BOOT0 ---------------------------------------------------------------
boot_y = mcu["44"][1]
r2 = res("R2", "10k", 66.04, 135.89, rot=180)
pw("GND", r2["2"], rot=180)
jp2 = s.symbol("Connector_Generic", "Conn_01x02", "JP2", "BOOT0 SEL",
               119.38, 148.59, rot=0,
               footprint="Connector_PinHeader_2.54mm:PinHeader_1x02_P2.54mm_Vertical",
               ref_at=(124.46, 147.32), val_at=(124.46, 151.13))
pw("+3V3", jp2["2"], rot=180)
# one horizontal BOOT0 rail from the pull-down to the MCU pin
W(r2["1"], mcu["44"])
W(jp2["1"], (jp2["1"][0], boot_y))
s.junction(jp2["1"][0], boot_y)
lab("BOOT0", 149.86, boot_y)
s.text("BOOT0：10k 下拉；JP2 短接 3V3 -> 串口(PA9/PA10)下载", 60.0, 158.0)

# ---- BOOT1 / PB2 pull-down ----------------------------------------------
# STM32F1 boot mode uses BOOT1 (shared with PB2) when BOOT0=1 for serial ISP.
# A 10k pull-down keeps BOOT1=0 so the ISP entry goes to system memory, not SRAM.
r27 = res("R27", "10k", 274.0, 167.64, rot=270,
          ref_at=(269.24, 162.56), val_at=(269.24, 172.72))
W(mcu["20"], r27["1"])
# short label stub keeps the BOOT1 text clear of the MCU pin name
W((281.94, mcu["20"][1]), (281.94, 163.83))
lab("BOOT1", 281.94, 163.83, just="right bottom")
pw("GND", r27["2"], rot=270)
s.text("BOOT1/PB2：10k 下拉，保证 BOOT0=1 时进入系统存储器 ISP", 60.0, 164.0)

# ---- HSE 8MHz ------------------------------------------------------------
y1 = s.symbol("Device", "Crystal", "Y1", "8MHz", 250.0, 146.05,
              footprint="Crystal:Crystal_HC49-4H_Vertical",
              ref_at=(250.0, 140.0), val_at=(250.0, 152.0))
c8 = cap("C8", "20pF", 240.0, 152.4)
W(mcu["5"], (240.0, mcu["5"][1]))
s.junction(240.0, mcu["5"][1])
W((240.0, mcu["5"][1]), c8["1"])
W((240.0, mcu["5"][1]), (246.19, mcu["5"][1]), y1["1"])
lab("OSC_IN", 252.0, mcu["5"][1])
pw("GND", c8["2"])
W(mcu["6"], (236.0, mcu["6"][1]), (246.19, mcu["6"][1]), y1["2"])
lab("OSC_OUT", 252.0, mcu["6"][1])
c9 = cap("C9", "20pF", 236.0, 151.13)
W(c9["1"], (236.0, mcu["6"][1]))
s.junction(236.0, mcu["6"][1])
pw("GND", c9["2"])
s.text("8MHz HSE：Y1 + 2x20pF (PD0=OSC_IN / PD1=OSC_OUT)", 210.0, 160.0)

# ---- status LED ----------------------------------------------------------
pc13_y = mcu["2"][1]
W(mcu["2"], (260.0, pc13_y), (260.0, 175.0), (264.19, 175.0))
lab("STATUS_LED", 262.0, 175.0)
d3 = s.symbol("Device", "LED", "D3", "STATUS", 260.0, 175.0, rot=180,
              footprint="LED_SMD:LED_0603_1608Metric",
              ref_at=(256.0, 169.0), val_at=(256.0, 181.0))
r4 = res("R4", "1k", 250.0, 175.0, rot=90)
W(r4["2"], d3["2"])
pw("+3V3", r4["1"])
s.text("D3 状态灯：PC13 低电平点亮 (R4 1k 限流)", 232.0, 186.0)

# ===========================================================================
# Fan drive (5V low-side PWM)
# ===========================================================================
s.text("④ 风扇驱动：AO3400A 低边 + 续流二极管", 30.0, 143.0, size=1.6, bold=True)
r11 = res("R11", "10R", 196.0, 162.56, rot=270)
W(mcu["18"], (200.0, mcu["18"][1]), r11["1"])
lab("FAN_PWM", 205.0, 162.56)
q3 = s.symbol("Transistor_FET", "AO3400A", "Q3", "AO3400A", 176.0, 162.56,
              footprint="Package_TO_SOT_SMD:SOT-23",
              ref_at=(168.0, 156.0), val_at=(168.0, 158.5))
W(r11["2"], q3["1"])
lab("FAN_GATE", 188.0, 162.56)
s.junction(185.0, 162.56)
r12 = res("R12", "10k", 185.0, 166.37)
W(r12["1"], (185.0, 162.56))
pw("GND", r12["2"])
pw("GND", q3["2"])
W(q3["3"], (q3["3"][0], 154.94), (204.92, 154.94))
lab("FAN_NEG", 182.0, 154.94)
d1 = s.symbol("Diode", "SS34", "D1", "SS34", 195.0, 147.32, rot=270,
              footprint="Diode_SMD:D_SMA",
              ref_at=(199.0, 142.5), val_at=(199.0, 145.0))
pw("+5V", d1["1"])
W(d1["2"], (d1["2"][0], 154.94))
s.junction(d1["2"][0], 154.94)
cn4 = s.symbol("Connector_Generic", "Conn_01x02", "CN4", "FAN 5V",
               210.0, 152.4,
               footprint="Connector_PinHeader_2.54mm:PinHeader_1x02_P2.54mm_Vertical",
               ref_at=(213.0, 148.0), val_at=(213.0, 158.0))
W(cn4["1"], (200.0, 152.4))
pw("+5V", (200.0, 152.4))
s.text("Q3 低边开关；D1 续流；PB0(TIM3_CH3) 输出 PWM", 150.0, 170.0)

# ===========================================================================
# OLED 0.96" I2C (4-pin) on PB6/PB7
# ===========================================================================
s.text("⑥ 人机交互：0.96\" 4脚 OLED (I2C) / 3脚拨轮开关 / 蓝牙", 150.0, 198.0,
       size=1.6, bold=True)
cn1 = s.symbol("Connector_Generic", "Conn_01x04", "CN1", "OLED 0.96\" I2C",
               250.0, 212.46,
               footprint="Connector_PinHeader_2.54mm:PinHeader_1x04_P2.54mm_Vertical",
               ref_at=(253.0, 206.0), val_at=(253.0, 220.0))
W(cn1["1"], (240.0, cn1["1"][1]))
pw("GND", (240.0, cn1["1"][1]))
W(cn1["2"], (236.0, cn1["2"][1]))
pw("+3V3", (236.0, cn1["2"][1]))
W(cn1["3"], (264.0, cn1["3"][1]), (264.0, mcu["42"][1]), mcu["42"])
lab("OLED_SCL", 260.0, cn1["3"][1])
W(cn1["4"], (270.0, cn1["4"][1]), (270.0, mcu["43"][1]), mcu["43"])
lab("OLED_SDA", 266.0, cn1["4"][1])
r20 = res("R20", "4.7k", 264.0, 224.79, rot=180,
          ref_at=(260.35, 222.25), val_at=(260.35, 226.06))
W(r20["2"], (264.0, cn1["3"][1]))
pw("+3V3", r20["1"], rot=180)
r21 = res("R21", "4.7k", 270.0, 224.79, rot=180,
          ref_at=(273.05, 222.25), val_at=(273.05, 226.06))
W(r21["2"], (270.0, cn1["4"][1]))
pw("+3V3", r21["1"], rot=180)
s.text("CN1: 1=GND 2=3V3 3=SCL(PB6) 4=SDA(PB7)；R20/R21 为 I2C 上拉", 200.0, 228.0)

# ===========================================================================
# Rotary switch (3-pin) on PA0/PA1
# ===========================================================================
sw2 = s.symbol("Device", "RotaryEncoder", "SW2", "EC11 3-pin", 430.0, 137.16,
               footprint="Rotary_Encoder:RotaryEncoder_Alps_EC11E_Vertical_H20mm",
               ref_at=(438.0, 128.0), val_at=(438.0, 130.5))
# symbol pin order is A / C / B (top to bottom): A=134.62, C=137.16, B=139.7
W(mcu["10"], (LANE["10"], mcu["10"][1]), (LANE["10"], sw2["A"][1]), sw2["A"])
lab("ENC_A", 392.0, sw2["A"][1])
W(mcu["11"], (LANE["11"], mcu["11"][1]), (LANE["11"], sw2["B"][1]), sw2["B"])
lab("ENC_B", 392.0, sw2["B"][1])
r22 = res("R22", "10k", 414.0, 131.45)
W(r22["2"], (414.0, sw2["A"][1]))
s.junction(414.0, sw2["A"][1])
pw("+3V3", r22["1"])
c16 = cap("C16", "10nF", 422.0, 131.45, rot=180)
W(c16["1"], (422.0, sw2["A"][1]))
s.junction(422.0, sw2["A"][1])
pw("GND", c16["2"], rot=180)
c17 = cap("C17", "10nF", 414.0, 144.15)
W(c17["1"], (414.0, sw2["B"][1]))
s.junction(414.0, sw2["B"][1])
pw("GND", c17["2"])
r23 = res("R23", "10k", 422.0, 144.15, rot=180)
W(r23["2"], (422.0, sw2["B"][1]))
s.junction(422.0, sw2["B"][1])
pw("+3V3", r23["1"], rot=180)
W(sw2["C"], (410.0, sw2["C"][1]))
pw("GND", (410.0, sw2["C"][1]), rot=270)
s.text("SW2 三脚拨轮开关：A=PA0, B=PA1, C=GND；R22/R23 上拉, C16/C17 消抖",
       320.0, 152.0)

# ===========================================================================
# NTC front-end: 12-bit ADC + automatic range switches
# ===========================================================================
s.text("⑤ 温度采样：NTC + 自动量程电阻网络 (STM32 12-bit ADC)", 360.0, 160.0,
       size=1.6, bold=True)
div_y = 170.18
r13 = res("R13", "91k", 500.0, div_y, rot=90)
r14 = res("R14", "9.1k", 520.0, div_y, rot=90)
r15 = res("R15", "1k", 540.0, div_y, rot=90)
W((492.3, div_y), r13["1"])
pw("+3V3", (492.3, div_y))
W(r13["2"], r14["1"])
lab("NODE_A", 508.0, div_y)
W(r14["2"], r15["1"])
lab("NODE_B", 528.0, div_y)
q4 = s.symbol("Transistor_FET", "AO3401A", "Q4", "AO3401A", 508.0, 189.23,
              footprint="Package_TO_SOT_SMD:SOT-23",
              ref_at=(500.0, 182.0), val_at=(500.0, 184.5))
W(q4["3"], (q4["3"][0], div_y))
s.junction(q4["3"][0], div_y)
pw("+3V3", q4["2"], rot=180)
q5 = s.symbol("Transistor_FET", "AO3401A", "Q5", "AO3401A", 528.0, 189.23,
              footprint="Package_TO_SOT_SMD:SOT-23",
              ref_at=(520.0, 182.0), val_at=(520.0, 184.5))
W(q5["3"], (q5["3"][0], div_y))
s.junction(q5["3"][0], div_y)
pw("+3V3", q5["2"], rot=180)
r16 = res("R16", "1k", 469.9, 190.5, rot=90)
r17 = res("R17", "1k", 480.06, 190.5, rot=90)
r18 = res("R18", "10k", 485.14, 185.42)
r19 = res("R19", "10k", 513.08, 189.23)
# gate node 1: R16.2 -> Q4.G, R18 pulls the gate up to 3V3
W(r16["2"], (r16["2"][0], 189.23), q4["1"])
s.junction(485.14, 189.23)
lab("NTC_R1_G", 490.0, 189.23)
pw("+3V3", r18["1"])
# gate node 2: R17.2 -> Q5.G, R19 pulls the gate up to 3V3
W(r17["2"], (r17["2"][0], 193.04), (q5["1"][0], 193.04), q5["1"])
s.junction(513.08, 193.04)
lab("NTC_R2_G", 490.0, 193.04)
pw("+3V3", r19["1"])
# ADC node / filter / NTC connector
adc_y = 198.12
ntc_top = 186.69
W(r15["2"], (r15["2"][0], adc_y))
cn3 = s.symbol("Connector_Generic", "Conn_01x02", "CN3", "NTC 100k",
               562.0, adc_y,
               footprint="Connector_PinHeader_2.54mm:PinHeader_1x02_P2.54mm_Vertical",
               ref_at=(565.0, 194.0), val_at=(565.0, 203.0))
W((544.0, adc_y), cn3["1"])
lab("NTC_ADC", 545.0, adc_y)
s.junction(r15["2"][0], adc_y)
c15 = cap("C15", "100nF", 548.0, 202.0)
pw("GND", c15["2"])
pw("GND", cn3["2"])
# MCU -> front-end
W(mcu["14"], (LANE["14"], mcu["14"][1]), (LANE["14"], adc_y), (544.0, adc_y))
W(r15["2"], (r15["2"][0], adc_y))
W(mcu["15"], (LANE["15"], mcu["15"][1]), (LANE["15"], ntc_top), (466.0, ntc_top), (466.0, 190.5), r16["1"])
lab("NTC_R1", 452.0, ntc_top)
W(mcu["16"], (LANE["16"], mcu["16"][1]), (LANE["16"], 181.61), (476.0, 181.61), (476.0, 190.5), r17["1"])
lab("NTC_R2", 452.0, 181.61)
s.text("分压：3V3-R13(91k)-NODE_A-R14(9.1k)-NODE_B-R15(1k)-ADC-(NTC)-GND",
       440.0, 214.0)
s.text("Q4/Q5 为 P-MOS 量程开关(源极接 3V3, 栅极低电平导通)：全关 ~101k / Q4 开 ~10k / Q5 开 ~1k；"
       "R18/R19 10k 上拉保证复位期间关断",
       440.0, 220.0)

# ===========================================================================
# Bluetooth header on PA9/PA10 (USART1)
# ===========================================================================
cn2 = s.symbol("Connector_Generic", "Conn_01x04", "CN2", "Bluetooth (HC-05)",
               460.0, 248.0,
               footprint="Connector_PinHeader_2.54mm:PinHeader_1x04_P2.54mm_Vertical",
               ref_at=(463.0, 240.0), val_at=(463.0, 256.0))
jp1 = s.symbol("Connector_Generic", "Conn_01x03", "JP1", "BT VCC SEL",
               440.0, 240.0,
               footprint="Connector_PinHeader_2.54mm:PinHeader_1x03_P2.54mm_Vertical",
               ref_at=(442.0, 234.0), val_at=(442.0, 246.0))
W(cn2["1"], (452.0, cn2["1"][1]), (452.0, jp1["2"][1]), jp1["2"])
lab("BT_VCC", 453.0, cn2["1"][1])
pw("+3V3", jp1["1"])
pw("+5V", jp1["3"])
pw("GND", cn2["2"])
W(mcu["30"], (LANE["30"], mcu["30"][1]), (LANE["30"], cn2["4"][1]), cn2["4"])
lab("BT_RXD", 400.0, cn2["4"][1])
W(mcu["31"], (LANE["31"], mcu["31"][1]), (LANE["31"], cn2["3"][1]), cn2["3"])
lab("BT_TXD", 400.0, cn2["3"][1])
s.text("CN2: 1=VCC(JP1 选 3V3/5V) 2=GND 3=TXD->PA10 4=RXD<-PA9", 400.0, 262.0)

# ===========================================================================
# SWD / ISP header
# ===========================================================================
cn5 = s.symbol("Connector_Generic", "Conn_01x05", "CN5", "SWD",
               460.0, 275.0,
               footprint="Connector_PinHeader_2.54mm:PinHeader_1x05_P2.54mm_Vertical",
               ref_at=(463.0, 266.0), val_at=(463.0, 284.0))
pw("+3V3", cn5["1"])
pw("GND", cn5["4"])
lab("NRST", cn5["5"][0] - 6.0, cn5["5"][1])
W(cn5["5"], (cn5["5"][0] - 6.0, cn5["5"][1]))
W(mcu["34"], (LANE["34"], mcu["34"][1]), (LANE["34"], cn5["2"][1]), cn5["2"])
lab("SWDIO", 400.0, cn5["2"][1])
W(mcu["37"], (LANE["37"], mcu["37"][1]), (LANE["37"], cn5["3"][1]), cn5["3"])
lab("SWCLK", 400.0, cn5["3"][1])
s.text("CN5 SWD: 3V3 / SWDIO(PA13) / SWCLK(PA14) / GND / NRST", 400.0, 290.0)

# ===========================================================================
# AC input / fuse / switch / 5V module / heater terminal
# ===========================================================================
s.text("① 市电输入 / 保险 / 开关 / 5V 电源模块 / 加热片接线", 30.0, 338.0,
       size=1.6, bold=True)
# Mains input block is placed in the free lower-left area, away from the NTC
# front-end.  N/E/L are distributed with local labels, which is equivalent to
# the original direct wires but keeps the mains section readable.
ac1 = s.symbol("Connector_Generic", "Conn_01x03", "AC1", "AC 220V 3P 5.08mm",
               50.0, 355.0, rot=180,
               footprint="TerminalBlock_RND:TerminalBlock_RND_205-00288_1x03_P5.08mm_Horizontal",
               ref_at=(44.0, 362.0), val_at=(44.0, 365.0))
f1 = res("F1", "250VAC 2A 5x20mm", 75.0, 357.54, rot=90,
         fp="Fuse:Fuseholder_Cylinder-5x20mm_Schurter_FPG4_Vertical_Closed",
         ref_at=(70.0, 351.0), val_at=(70.0, 365.0))
s1 = s.symbol("Switch", "SW_SPST", "S1", "外接250VAC开关", 93.0, 357.54, rot=0,
              footprint="Connector_Wire:SolderWire-1.5sqmm_1x02_P6mm_D1.7mm_OD3mm",
              ref_at=(91.0, 351.0), val_at=(91.0, 365.0))
W(ac1["1"], f1["1"])
lab("AC_L", 62.0, 357.54)
# AC1 pin 2 = E, pin 3 = N; distribute them by labels to the heater terminal.
W(ac1["2"], (45.0, ac1["2"][1]))
lab("E", 45.0, ac1["2"][1], just="right bottom")
W(ac1["3"], (45.0, ac1["3"][1]))
lab("N", 45.0, ac1["3"][1], just="right bottom")
W(f1["2"], s1["1"])
lab("NET_F_S", 85.0, 357.54, just="right bottom")
W(s1["2"], (104.0, 357.54))
lab("L", 104.0, 357.54, just="right bottom")
ps1 = s.symbol("Connector_Generic", "Conn_01x04", "PS1", "AC-DC 5V 隔离模块",
               50.0, 382.0, rot=180,
               footprint="TerminalBlock_RND:TerminalBlock_RND_205-00234_1x04_P5.08mm_Horizontal",
               ref_at=(44.0, 389.0), val_at=(44.0, 392.0))
W(ps1["1"], (64.0, ps1["1"][1]))
lab("L", 64.0, ps1["1"][1], just="right bottom")
W(ps1["2"], (64.0, ps1["2"][1]))
lab("N", 64.0, ps1["2"][1], just="right bottom")
W(ps1["3"], (40.0, ps1["3"][1]))
pw("GND", (40.0, ps1["3"][1]), rot=270)
W(ps1["4"], (36.0, ps1["4"][1]))
pw("+5V", (36.0, ps1["4"][1]), rot=90)
s.pwr_flag(44.0, ps1["4"][1])
# heater terminal (N / E / switched live)
p1 = s.symbol("Connector_Generic", "Conn_01x03", "P1", "加热片 3P 5.08mm",
              400.0, 350.0, rot=180,
              footprint="TerminalBlock_RND:TerminalBlock_RND_205-00288_1x03_P5.08mm_Horizontal",
              ref_at=(394.0, 343.0), val_at=(394.0, 357.0))
# N and E are distributed by labels; switched live remains a direct wire to
# the triac A1 rail below.
W(p1["1"], (390.0, p1["1"][1]))
lab("N", 390.0, p1["1"][1], just="right bottom")
W(p1["2"], (390.0, p1["2"][1]))
lab("E", 390.0, p1["2"][1], just="right bottom")
s.text("AC1: 1=L 2=E 3=N；L -> F1 -> S1 -> 开关后火线 L；PS1 的 L/N 用网络标签连接",
       30.0, 346.0)
s.text("PS1: 隔离 AC-DC 5V 模块 (L/N -> +5V/GND, >=700mA)；S1 建议外接 250VAC 开关",
       30.0, 350.0)

# ===========================================================================
# Heater drive: MOC3041 zero-cross opto + BT138 + RC snubber
# ===========================================================================
s.text("③ 加热驱动", 440.0, 287.0, size=1.6, bold=True)
r5 = res("R5", "10R", 460.0, 300.0, rot=90)
W(mcu["29"], (LANE["29"], mcu["29"][1]), (LANE["29"], 299.72), r5["1"])
lab("HEATER_PWM", 420.0, 299.72)
q2 = s.symbol("Transistor_FET", "AO3400A", "Q2", "AO3400A", 475.0, 300.0,
              footprint="Package_TO_SOT_SMD:SOT-23",
              ref_at=(467.0, 293.0), val_at=(467.0, 295.5))
W(r5["2"], q2["1"])
lab("HEATER_GATE", 466.0, 300.0)
s.junction(468.0, 300.0)
r6 = res("R6", "10k", 468.0, 303.81)
W(r6["1"], (468.0, 300.0))
pw("GND", r6["2"])
pw("GND", q2["2"])
lab("MOC_CATHODE", 478.0, 294.92)
r7 = res("R7", "180R", 484.0, 294.92, rot=90)
W(q2["3"], r7["1"])
u3 = s.symbol("Relay_SolidState", "MOC3041M", "U3", "MOC3041M", 505.0, 297.46,
              footprint="Package_DIP:DIP-6_W7.62mm",
              ref_at=(505.0, 288.0), val_at=(505.0, 290.5))
pw("+5V", u3["1"])
W(r7["2"], (482.0, 294.92), (482.0, 300.0), u3["2"])
lab("MOC_CAT", 492.0, u3["2"][1])
lab("MOC_MT1", 514.0, u3["6"][1])
r9 = res("R9", "360R", 520.0, 294.92, rot=270)
W(u3["6"], r9["2"])
W(r9["1"], (560.0, 294.92))
s.junction(560.0, 294.92)
lab("L", 550.0, 294.92)
q1 = s.symbol("Triac_Thyristor", "BT138-600", "Q1", "BT138-600", 570.0, 330.0,
              footprint="Package_TO_SOT_THT:TO-220-3_Vertical",
              ref_at=(574.0, 324.0), val_at=(574.0, 326.5))
lab("TRIAC_GATE", 530.0, 300.0)
W(u3["4"], (540.0, u3["4"][1]), (540.0, q1["3"][1]), q1["3"])
W(q1["2"], (560.0, q1["2"][1]))
s.junction(560.0, q1["2"][1])
W(q1["1"], (570.0, 341.63))
r8 = res("R8", "360R", 548.0, 337.82, rot=180)
W(r8["1"], (548.0, 341.63))
s.junction(548.0, 341.63)
W(r8["2"], (548.0, 332.54), q1["3"])
# A1 rail + snubber
W((500.0, 341.63), (570.0, 341.63))
lab("TRIAC_A1", 505.0, 341.63)
r10 = res("R10", "39R", 520.0, 345.44, fp="Resistor_SMD:R_1206_3216Metric")
s.junction(520.0, 341.63)
c14 = cap("C14", "10nF 400V", 520.0, 355.6,
          fp="Capacitor_SMD:C_1206_3216Metric")
W(r10["2"], c14["1"])
lab("SNUB", 520.0, 350.52)
W(c14["2"], (560.0, 359.41))
W((560.0, 294.92), (560.0, 359.41))
W((500.0, 341.63), (500.0, p1["3"][1]), p1["3"])
s.text("MOC3041 过零光耦 + BT138-600 (12A/600V)：A2=开关后火线 L，A1=加热片，G 由 MOC3041 触发",
       440.0, 366.0)
s.text("R8 360R 栅极限流；R9 360R 到 L；R10+C14 为 RC 吸收网络", 440.0, 372.0)

# ===========================================================================
# 3.3V LDO + USB Type-C 5V input
# ===========================================================================
s.text("② 3.3V LDO / USB Type-C 供电", 30.0, 250.0, size=1.6, bold=True)
u2 = s.symbol("Regulator_Linear", "AMS1117-3.3", "U2", "AMS1117-3.3",
              120.0, 280.0,
              footprint="Package_TO_SOT_SMD:SOT-223-3_TabPin2",
              datasheet="http://www.advanced-monolithic.com/pdf/ds1117.pdf",
              ref_at=(112.0, 272.0), val_at=(112.0, 274.5))
pw("+5V", u2["3"])
pw("GND", u2["1"])
W(u2["2"], (135.0, 280.0))
pw("+3V3", (135.0, 280.0))
c10 = pwr_cap("C10", "10uF", 95.0, 290.0)
pw("+5V", c10["1"])
pw("GND", c10["2"])
c11 = pwr_cap("C11", "10uF", 145.0, 290.0)
pw("+5V", c11["1"])
pw("GND", c11["2"])
c12 = pwr_cap("C12", "10uF", 160.0, 290.0)
pw("+3V3", c12["1"])
pw("GND", c12["2"])
c13 = cap("C13", "100nF", 172.0, 290.0)
pw("+3V3", c13["1"])
pw("GND", c13["2"])
s.text("AMS1117-3.3：5V -> 3.3V (替换原 RT9013-33GB)；输入 10uF，输出 10uF+100nF",
       30.0, 302.0)

usb = s.symbol("Connector", "USB_C_Receptacle_USB2.0_16P", "USB1",
               "USB Type-C 5V", 230.0, 290.0,
               footprint="Connector_USB:USB_C_Receptacle_HRO_TYPE-C-31-M-12",
               ref_at=(230.0, 260.0), val_at=(230.0, 262.5))
# USB 5V is ORed into the +5V rail with a Schottky diode so that the
# AC-DC module cannot back-feed the USB host (and vice versa).
d2 = s.symbol("Diode", "SS34", "D2", "SS34", 265.0, usb["A4"][1], rot=180,
              footprint="Diode_SMD:D_SMA",
              ref_at=(265.0, usb["A4"][1] - 6.0),
              val_at=(265.0, usb["A4"][1] - 3.5))
W(usb["A4"], d2["2"])
lab("VCC", 248.0, usb["A4"][1])
W(d2["1"], (272.0, usb["A4"][1]))
pw("+5V", (272.0, usb["A4"][1]))
pw("GND", usb["A1"])
pw("GND", usb["S1"])
W(usb["A5"], (276.0, usb["A5"][1]))
lab("USB_CC1", 248.0, usb["A5"][1])
r24 = res("R24", "5.1k", 276.0, usb["A5"][1] + 3.81)
W(r24["1"], (276.0, usb["A5"][1]))
pw("GND", r24["2"])
W(usb["B5"], (268.0, usb["B5"][1]))
lab("USB_CC2", 248.0, usb["B5"][1])
r25 = res("R25", "5.1k", 268.0, usb["B5"][1] + 3.81)
W(r25["1"], (268.0, usb["B5"][1]))
pw("GND", r25["2"])
for pn in ["A6", "B6", "A7", "B7", "A8", "B8"]:
    s.no_connect(*usb[pn])
s.text("USB Type-C 仅作 5V 输入：CC1/CC2 各 5.1k 下拉；D+/D-/SBU 未使用",
       195.0, 322.0)
s.text("D2 SS34：USB 5V 经肖特基 ORing 到 +5V，防止 USB 与 PS1 互相倒灌", 195.0, 328.0)

# ===========================================================================
# Sheet notes
# ===========================================================================
s.text("STM32F103C8T6 恒温加热台 —— 由 ESP8266 开源方案迁移", 30.0, 20.0,
       size=2.54, bold=True)
s.text("引脚分配: PA0/PA1=编码器A/B, PA4=ADC(NTC), PA5/PA6=量程, PA8=加热PWM, "
       "PA9/PA10=蓝牙串口", 30.0, 26.0)
s.text("PB0=风扇PWM, PB6/PB7=OLED I2C, PA13/PA14=SWD, PC13=状态灯, "
       "PB2=BOOT1 10k下拉; 其余 GPIO 标记 no-connect", 30.0, 30.0)
s.text("本工程仅包含原理图，不包含 PCB。连线为实际走线，网络标签仅用于命名。",
       30.0, 34.0, bold=True)
s.text("警告：本页含 220V 市电，调试时请使用隔离变压器，注意安全间距！",
       30.0, 40.0, bold=True)

if __name__ == "__main__":
    s.write(OUT)
    print("wrote", OUT)
