#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Generate a KiCad 7 schematic for an STM32F103C8T6 minimum system board.

The generator embeds the required symbol definitions from the official KiCad
symbol libraries into the .kicad_sch file, so the schematic is self-contained.
"""
import os
import re
import uuid

LIB = os.environ.get("KICAD_SYMBOL_DIR", "/usr/share/kicad/symbols")
PROJECT = "stm32f103c8t6_min"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), PROJECT + ".kicad_sch")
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
        # Copy the derived properties over the parent's ones.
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
        # Rename parent symbol and its sub-units.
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
    """Snap a coordinate to the 1.27 mm schematic grid."""
    return round(v / GRID) * GRID


def fnum(v):
    if abs(v - round(v)) < 1e-9:
        return str(int(round(v)))
    s = ("%.4f" % v).rstrip("0").rstrip(".")
    return s


def prop(name, value, x, y, rot=0, hide=False, justify=None):
    eff = "(font (size 1.27 1.27))"
    if justify:
        eff += " (justify %s)" % justify
    if hide:
        eff += " hide"
    return ('    (property "%s" "%s" (at %s %s %d)\n'
            '      (effects %s)\n'
            '    )\n' % (name, value, fnum(x), fnum(y), rot, eff))


class Schematic:
    def __init__(self):
        self.junctions = []
        self.no_connects = []
        self.wires = []
        self.labels = []
        self.texts = []
        self.symbols = []
        self.libs = {}          # lib_id -> definition block (without lib prefix)
        self.pwr_idx = 0

    def add_lib(self, lib, name):
        lib_id = "%s:%s" % (lib, name)
        if lib_id not in self.libs:
            blk = flatten_symbol(lib, name)
            # Prefix the top-level symbol name with the library nickname.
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
        for p in pins:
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
        return {(p["number"]): pin_pos(x, y, rot, p["x"], p["y"]) for p in pins}

    def power(self, kind, x, y, rot=0):
        x, y = S(x), S(y)
        self.pwr_idx += 1
        ref = "#PWR%02d" % self.pwr_idx
        # Power symbol net name comes from its Value field.
        dx, dy = (0, 3.81) if kind == "GND" else (0, -3.81)
        if rot == 90:
            dx, dy = dy, -dx
        elif rot == 180:
            dx, dy = -dx, -dy
        elif rot == 270:
            dx, dy = -dy, dx
        return self.symbol("power", kind, ref, kind, x, y, rot,
                           val_at=(x + dx, y + dy), hide_ref=True)

    def wire(self, x1, y1, x2, y2):
        x1, y1, x2, y2 = S(x1), S(y1), S(x2), S(y2)
        self.wires.append(
            '  (wire (pts (xy %s %s) (xy %s %s))\n'
            '    (stroke (width 0) (type default))\n'
            '    (uuid %s)\n'
            '  )\n' % (fnum(x1), fnum(y1), fnum(x2), fnum(y2), uid()))

    def junction(self, x, y):
        x, y = S(x), S(y)
        self.junctions.append(
            '  (junction (at %s %s) (diameter 0) (color 0 0 0 0)\n'
            '    (uuid %s)\n'
            '  )\n' % (fnum(x), fnum(y), uid()))

    def label(self, text, x, y, rot=0, justify="left bottom"):
        x, y = S(x), S(y)
        self.labels.append(
            '  (label "%s" (at %s %s %d)\n'
            '    (effects (font (size 1.27 1.27)) (justify %s))\n'
            '    (uuid %s)\n'
            '  )\n' % (text, fnum(x), fnum(y), rot, justify, uid()))

    def no_connect(self, x, y):
        x, y = S(x), S(y)
        self.no_connects.append(
            '  (no_connect (at %s %s) (uuid %s))\n' % (fnum(x), fnum(y), uid()))

    def text(self, text, x, y, size=1.27, bold=False):
        x, y = S(x), S(y)
        self.texts.append(
            '  (text "%s" (at %s %s 0)\n'
            '    (effects (font (size %s %s)%s) (justify left bottom))\n'
            '    (uuid %s)\n'
            '  )\n' % (text, fnum(x), fnum(y), fnum(size), fnum(size),
                        " bold" if bold else "", uid()))

    def write(self, path):
        out = []
        out.append('(kicad_sch (version 20230121) (generator eeschema)\n\n')
        out.append('  (uuid %s)\n\n' % ROOT_UUID)
        out.append('  (paper "A3")\n\n')
        out.append('  (title_block\n')
        out.append('    (title "STM32F103C8T6 最小系统板")\n')
        out.append('    (date "2024-01-01")\n')
        out.append('    (rev "1.0")\n')
        out.append('    (company "")\n')
        out.append('    (comment 1 "仅原理图 (Schematic only), KiCad 7")\n')
        out.append('  )\n\n')
        out.append('  (lib_symbols\n')
        for lib_id in sorted(self.libs):
            blk = self.libs[lib_id]
            out.append("\n".join("    " + line for line in blk.splitlines()) + "\n")
        out.append('  )\n\n')
        out.extend(self.junctions)
        out.append('\n')
        out.extend(self.no_connects)
        out.append('\n')
        out.extend(self.wires)
        out.append('\n')
        out.extend(self.texts)
        out.append('\n')
        out.extend(self.labels)
        out.append('\n')
        out.extend(self.symbols)
        out.append('\n')
        out.append('  (sheet_instances\n')
        out.append('    (path "/" (page "1"))\n')
        out.append('  )\n')
        out.append(')\n')
        open(path, "w", encoding="utf-8").write("".join(out))


# ----------------------------------------------------------------------------
# Build the schematic
# ----------------------------------------------------------------------------
s = Schematic()

# ============================ MCU ===========================================
MCU_X, MCU_Y = 200.0, 140.0
mcu = s.symbol("MCU_ST_STM32F1", "STM32F103C8Tx", "U1", "STM32F103C8Tx",
               MCU_X, MCU_Y,
               footprint="Package_QFP:LQFP-48_7x7mm_P0.5mm",
               datasheet="https://www.st.com/resource/en/datasheet/stm32f103c8.pdf",
               ref_at=(180.0, 183.5),
               val_at=(180.0, 186.0))

# MCU top power pins -> local +3V3 rail
top_pins = ["1", "24", "36", "48", "9"]  # VBAT, VDD x3, VDDA
rail_y = 94.0
rail_xs = [mcu[n][0] for n in top_pins]
for n in top_pins:
    x, y = mcu[n]
    s.wire(x, y, x, rail_y)
xs = sorted(set(rail_xs))
for xa, xb in zip(xs, xs[1:]):
    s.wire(xa, rail_y, xb, rail_y)
for x in xs[1:-1]:
    s.junction(x, rail_y)
s.wire(190.0, rail_y, min(rail_xs), rail_y)
s.power("+3V3", 190.0, rail_y)

# MCU ground pins
for n in ["23", "8"]:  # VSS (35/47 are stacked on 23), VSSA
    x, y = mcu[n]
    s.wire(x, y, x, 181.0)
s.wire(mcu["8"][0], 181.0, mcu["23"][0], 181.0)
s.junction(mcu["23"][0], 181.0)
s.power("GND", mcu["23"][0], 181.0)

# MCU signal pins -> short stub + label (net name = pin name)
mcu_pin_defs = pin_list("MCU_ST_STM32F1", "STM32F103C8Tx")
signal_pins = {}
for p in mcu_pin_defs:
    nm = p["name"]
    if nm.startswith(("PA", "PB", "PC", "PD")) or nm in ("NRST", "BOOT0"):
        signal_pins[p["number"]] = nm

for n, net in sorted(signal_pins.items(), key=lambda kv: float(kv[0])):
    x, y = mcu[n]
    if x < MCU_X:  # left side
        s.wire(x, y, x - 2.54, y)
        s.label(net, x - 2.54, y, justify="right bottom")
    else:          # right side
        s.wire(x, y, x + 2.54, y)
        s.label(net, x + 2.54, y, justify="left bottom")

# ============================ Decoupling ====================================
decoupling = [
    ("C4", "100nF", 178.0), ("C5", "100nF", 186.0),
    ("C6", "100nF", 194.0), ("C7", "100nF", 202.0),
    ("C8", "1uF", 210.0), ("C9", "100nF", 218.0),
]
for ref, val, x in decoupling:
    p = s.symbol("Device", "C", ref, val, x, 75.0,
                 footprint="Capacitor_SMD:C_0603_1608Metric",
                 ref_at=(x + 2.54, 72.5), val_at=(x + 2.54, 77.5))
    s.power("+3V3", p["1"][0], p["1"][1])
    s.power("GND", p["2"][0], p["2"][1])
s.text("VDD/VDDA/VBAT 去耦电容 (每个电源脚 100nF，VDDA 另加 1uF)", 176.0, 64.0)

# ============================ USB input =====================================
usb = s.symbol("Connector", "USB_B_Micro", "J1", "USB_B_Micro", 40.0, 50.0,
               footprint="Connector_USB:USB_Micro-B_Molex-105017-0001",
               ref_at=(25.0, 45.0), val_at=(25.0, 47.5))
# VBUS -> +5V with PWR_FLAG
s.wire(usb["1"][0], usb["1"][1], 55.0, usb["1"][1])
s.power("+5V", 55.0, usb["1"][1])
# USB data lines with 22R series resistors
for pin, ref, net, ry, vy in (
        ("2", "R6", "PA11", 55.0, 57.0),
        ("3", "R7", "PA12", 46.0, 48.0)):
    yy = usb[pin][1]
    r = s.symbol("Device", "R", ref, "22R", 60.0, yy, rot=90,
                 footprint="Resistor_SMD:R_0603_1608Metric",
                 ref_at=(65.0, ry), val_at=(65.0, vy), prop_rot=270)
    s.wire(usb[pin][0], usb[pin][1], r["1"][0], r["1"][1])
    s.wire(r["2"][0], r["2"][1], 70.0, r["2"][1])
    s.label(net, 70.0, r["2"][1], justify="left bottom")

# USB D+ 1.5k pull-up to 3.3V (required by STM32F103 for USB enumeration)
pa12_y = r["2"][1]  # r is R7 (PA12) after the loop
s.wire(70.0, pa12_y, 78.0, pa12_y)
r8 = s.symbol("Device", "R", "R8", "1.5k", 78.0, 45.0,
              footprint="Resistor_SMD:R_0603_1608Metric",
              ref_at=(80.5, 42.5), val_at=(80.5, 47.5))
s.wire(r8["2"][0], r8["2"][1], r8["2"][0], pa12_y)
s.power("+3V3", r8["1"][0], r8["1"][1])
# USB GND + shield
s.wire(usb["5"][0], usb["5"][1], usb["5"][0], 62.0)
s.wire(usb["6"][0], usb["6"][1], usb["6"][0], 62.0)
s.wire(usb["6"][0], 62.0, usb["5"][0], 62.0)
s.junction(usb["5"][0], 62.0)
s.power("GND", usb["5"][0], 62.0)
# USB ID unused
s.no_connect(usb["4"][0], usb["4"][1])
s.text("USB Micro-B：5V 供电 + USB 数据 (PA11=D-, PA12=D+)", 20.0, 72.0)

# ============================ 5V input header ===============================
j7 = s.symbol("Connector_Generic", "Conn_01x02", "J7", "5V IN", 40.0, 80.0,
              footprint="Connector_PinHeader_2.54mm:PinHeader_1x02_P2.54mm_Vertical",
              ref_at=(47.0, 76.0), val_at=(47.0, 78.5))
for pin, net in (("1", "+5V"), ("2", "GND")):
    px, py = j7[pin]
    s.wire(px, py, px - 2.54, py)
    s.label(net, px - 2.54, py, justify="right bottom")
s.text("外部 5V 电源输入 (可选)", 20.0, 90.0)

# ============================ 3.3V LDO ======================================
ldo = s.symbol("Regulator_Linear", "AMS1117-3.3", "U2", "AMS1117-3.3",
               100.0, 60.0,
               footprint="Package_TO_SOT_SMD:SOT-223-3_TabPin2",
               datasheet="http://www.advanced-monolithic.com/pdf/ds1117.pdf",
               ref_at=(100.0, 51.0), val_at=(100.0, 53.0))
# Input side
s.wire(85.0, 60.0, 88.0, 60.0)
s.wire(88.0, 60.0, ldo["3"][0], ldo["3"][1])
s.power("+5V", 85.0, 60.0)
c1 = s.symbol("Device", "C", "C1", "10uF", 88.0, 65.0,
              footprint="Capacitor_SMD:C_0805_2012Metric",
              ref_at=(90.5, 62.5), val_at=(90.5, 67.5))
s.wire(c1["1"][0], c1["1"][1], c1["1"][0], 60.0)
s.junction(c1["1"][0], 60.0)
s.power("GND", c1["2"][0], c1["2"][1])
# Output side
s.wire(ldo["2"][0], ldo["2"][1], 112.0, 60.0)
s.wire(112.0, 60.0, 117.0, 60.0)
s.wire(117.0, 60.0, 122.0, 60.0)
s.power("+3V3", 122.0, 60.0)
for ref, val, x, lx in (("C2", "10uF", 112.0, 109.0), ("C3", "100nF", 117.0, 120.0)):
    c = s.symbol("Device", "C", ref, val, x, 65.0,
                 footprint="Capacitor_SMD:C_0805_2012Metric",
                 ref_at=(lx, 62.5), val_at=(lx, 67.5))
    s.wire(c["1"][0], c["1"][1], c["1"][0], 60.0)
    s.junction(c["1"][0], 60.0)
    s.power("GND", c["2"][0], c["2"][1])
s.power("GND", ldo["1"][0], ldo["1"][1])
s.text("5V -> 3.3V LDO (AMS1117-3.3, 800mA)", 90.0, 42.0)

# ============================ Reset circuit =================================
nr_y = 133.81
r1 = s.symbol("Device", "R", "R1", "10k", 40.0, 130.0,
              footprint="Resistor_SMD:R_0603_1608Metric",
              ref_at=(44.0, 126.5), val_at=(44.0, 129.0))
s.power("+3V3", r1["1"][0], r1["1"][1])
c10 = s.symbol("Device", "C", "C10", "100nF", 50.0, 137.62,
               footprint="Capacitor_SMD:C_0603_1608Metric",
               ref_at=(52.5, 135.0), val_at=(52.5, 140.0))
sw1 = s.symbol("Switch", "SW_Push", "SW1", "RESET", 65.0, nr_y,
               footprint="Button_Switch_SMD:SW_SPST_TL3342",
               ref_at=(65.0, 125.5), val_at=(65.0, 128.5))
s.wire(40.0, nr_y, 50.0, nr_y)
s.wire(50.0, nr_y, sw1["1"][0], nr_y)
s.junction(50.0, nr_y)
s.junction(40.0, nr_y)
s.wire(40.0, nr_y, 35.0, nr_y)
s.label("NRST", 35.0, nr_y, justify="right bottom")
s.power("GND", c10["2"][0], c10["2"][1])
s.power("GND", sw1["2"][0], sw1["2"][1])
s.text("复位电路：10k 上拉 + 100nF + 按键", 30.0, 150.0)

# ============================ BOOT0 / BOOT1 ================================
r2 = s.symbol("Device", "R", "R2", "10k", 80.0, 140.0,
              footprint="Resistor_SMD:R_0603_1608Metric",
              ref_at=(82.5, 137.5), val_at=(82.5, 142.5))
s.wire(r2["1"][0], r2["1"][1], r2["1"][0], 133.81)
s.label("BOOT0", r2["1"][0], 133.81, justify="left bottom")
s.power("GND", r2["2"][0], r2["2"][1])
j6 = s.symbol("Connector_Generic", "Conn_01x02", "J6", "BOOT0 SEL", 110.0, 150.0,
              footprint="Connector_PinHeader_2.54mm:PinHeader_1x02_P2.54mm_Vertical",
              ref_at=(114.0, 145.5), val_at=(114.0, 148.0))
s.wire(j6["1"][0], j6["1"][1], 100.0, 150.0)
s.label("BOOT0", 100.0, 150.0, justify="right bottom")
s.wire(j6["2"][0], j6["2"][1], 100.0, j6["2"][1])
s.label("+3V3", 100.0, j6["2"][1], justify="right bottom")
r3 = s.symbol("Device", "R", "R3", "10k", 80.0, 165.0,
              footprint="Resistor_SMD:R_0603_1608Metric",
              ref_at=(82.5, 162.5), val_at=(82.5, 167.5))
s.wire(r3["1"][0], r3["1"][1], r3["1"][0], 158.81)
s.label("PB2", r3["1"][0], 158.81, justify="left bottom")
s.power("GND", r3["2"][0], r3["2"][1])
s.text("BOOT0: 10k 下拉，短接 J6 进入串口下载", 88.0, 178.0)
s.text("BOOT1 = PB2: 10k 下拉", 88.0, 181.0)

# ============================ LEDs ==========================================
# Power LED
r4 = s.symbol("Device", "R", "R4", "1k", 40.0, 180.0,
              footprint="Resistor_SMD:R_0603_1608Metric",
              ref_at=(42.5, 177.5), val_at=(42.5, 182.5))
s.power("+3V3", r4["1"][0], r4["1"][1])
d1 = s.symbol("Device", "LED", "D1", "PWR", 40.0, 190.0, rot=90,
              footprint="LED_SMD:LED_0603_1608Metric",
              ref_at=(44.5, 188.0), val_at=(44.5, 190.5), prop_rot=270)
s.wire(r4["2"][0], r4["2"][1], d1["2"][0], d1["2"][1])
s.power("GND", d1["1"][0], d1["1"][1])
# User LED on PC13 (active low)
r5 = s.symbol("Device", "R", "R5", "1k", 70.0, 180.0,
              footprint="Resistor_SMD:R_0603_1608Metric",
              ref_at=(72.5, 177.5), val_at=(72.5, 182.5))
s.power("+3V3", r5["1"][0], r5["1"][1])
d2 = s.symbol("Device", "LED", "D2", "USER", 70.0, 190.0, rot=90,
              footprint="LED_SMD:LED_0603_1608Metric",
              ref_at=(74.5, 188.0), val_at=(74.5, 190.5), prop_rot=270)
s.wire(r5["2"][0], r5["2"][1], d2["2"][0], d2["2"][1])
s.wire(d2["1"][0], d2["1"][1], d2["1"][0], 198.0)
s.label("PC13", d2["1"][0], 198.0, justify="left bottom")
s.text("电源指示 LED / PC13 用户 LED (低电平点亮)", 28.0, 205.0)

# ============================ HSE crystal ==================================
y1 = s.symbol("Device", "Crystal", "Y1", "8MHz", 140.0, 205.0,
              footprint="Crystal:Crystal_HC49-4H_Vertical",
              ref_at=(140.0, 199.0), val_at=(140.0, 201.0))
c11 = s.symbol("Device", "C", "C11", "20pF", 132.0, 208.81,
               footprint="Capacitor_SMD:C_0603_1608Metric",
               ref_at=(129.0, 206.0), val_at=(129.0, 211.0))
c12 = s.symbol("Device", "C", "C12", "20pF", 148.0, 208.81,
               footprint="Capacitor_SMD:C_0603_1608Metric",
               ref_at=(151.0, 206.0), val_at=(151.0, 211.0))
s.wire(y1["1"][0], y1["1"][1], 132.0, 205.0)
s.wire(132.0, 205.0, 126.0, 205.0)
s.junction(132.0, 205.0)
s.label("PD0", 126.0, 205.0, justify="right bottom")
s.wire(y1["2"][0], y1["2"][1], 148.0, 205.0)
s.wire(148.0, 205.0, 154.0, 205.0)
s.junction(148.0, 205.0)
s.label("PD1", 154.0, 205.0, justify="left bottom")
s.power("GND", c11["2"][0], c11["2"][1])
s.power("GND", c12["2"][0], c12["2"][1])
s.text("8MHz HSE 晶振 + 2x20pF (PD0=OSC_IN, PD1=OSC_OUT)", 110.0, 225.0)

# ============================ Pin headers ==================================
def header(ref, value, x, y, count, nets):
    j = s.symbol("Connector_Generic", "Conn_01x%02d" % count, ref, value, x, y,
                 footprint="Connector_PinHeader_2.54mm:PinHeader_1x%02d_P2.54mm_Vertical" % count,
                 ref_at=(x + 2.54, y - 32.0), val_at=(x + 2.54, y - 29.5))
    for i, net in enumerate(nets, start=1):
        px, py = j[str(i)]
        s.wire(px, py, px - 2.54, py)
        s.label(net, px - 2.54, py, justify="right bottom")
    return j

# J3: PA0..PA15, PB0..PB3
j3_nets = ["PA%d" % i for i in range(16)] + ["PB0", "PB1", "PB2", "PB3"]
header("J3", "GPIO-A", 300.0, 90.0, 20, j3_nets)

# J4: +3V3, +5V, GND, PB4..PB15, PC13..PC15, PD0, PD1
j4_nets = ["+3V3", "+5V", "GND"] + \
          ["PB%d" % i for i in range(4, 16)] + ["PC13", "PC14", "PC15", "PD0", "PD1"]
header("J4", "GPIO-B", 340.0, 90.0, 20, j4_nets)

# J5: SWD
j5 = s.symbol("Connector_Generic", "Conn_01x05", "J5", "SWD", 300.0, 170.0,
              footprint="Connector_PinHeader_2.54mm:PinHeader_1x05_P2.54mm_Vertical",
              ref_at=(302.54, 157.5), val_at=(302.54, 160.0))
j5_nets = ["+3V3", "PA13", "PA14", "GND", "NRST"]
for i, net in enumerate(j5_nets, start=1):
    px, py = j5[str(i)]
    s.wire(px, py, px - 2.54, py)
    s.label(net, px - 2.54, py, justify="right bottom")
s.text("SWD 调试口 J5: 3V3 / SWDIO(PA13) / SWCLK(PA14) / GND / NRST", 240.0, 185.0)

# ============================ Notes ========================================
s.text("STM32F103C8T6 最小系统板 —— 原理图", 20.0, 20.0, size=2.54, bold=True)
s.text("MCU: LQFP-48, 64KB Flash, 20KB RAM, 72MHz, 2.0-3.6V", 20.0, 24.0)
s.text("电源: USB 5V 或 J7 外部 5V -> AMS1117-3.3 -> 3.3V", 20.0, 27.0)
s.text("时钟: 8MHz HSE (PD0/PD1)；复位: NRST 低有效", 20.0, 30.0)
s.text("启动: BOOT0=0 从 Flash 启动, BOOT0=1 从系统存储器启动", 20.0, 33.0)
s.text("本工程仅包含原理图，不包含 PCB。", 20.0, 36.0, bold=True)

if __name__ == "__main__":
    s.write(OUT)
    print("wrote", OUT)
