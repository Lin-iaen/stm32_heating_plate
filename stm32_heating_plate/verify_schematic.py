#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Netlist verification for the STM32F103C8T6 reflow hot-plate schematic.

Checks the migration requirements and the electrical connectivity of every
functional block by parsing the KiCad netlist (heating_plate_stm32.net):

  * all 48 STM32F103C8T6 pins are accounted for (connected or explicitly NC);
  * PA9 / PA10 go to the Bluetooth module header (USART1);
  * the 0.96" OLED is a 4-pin I2C part on PB6/PB7;
  * the rotary switch is a 3-pin part (A/B/C) on PA0/PA1/GND;
  * the AC input / triac heater / fan / NTC / power trees match the design.
"""
import re
import sys

NET = "heating_plate_stm32.net"

text = open(NET, encoding="utf-8").read()
start = text.find("  (nets")
if start < 0:
    sys.exit("no nets section in netlist")

nets = {}
for chunk in text[start:].split("    (net (code ")[1:]:
    name = re.search(r'\(name "([^"]*)"', chunk).group(1)
    nodes = set(re.findall(r'\(node \(ref "([^"]+)"\) \(pin "([^"]+)"\)', chunk))
    nets[name] = nodes

failures = []


def expect(net, members):
    got = nets.get(net, set())
    missing = set(members) - got
    if missing:
        failures.append("net %s missing %s (got %s)"
                        % (net, sorted(missing), sorted(got)))


def expect_not(net, members):
    got = nets.get(net, set())
    extra = set(members) & got
    if extra:
        failures.append("net %s unexpectedly contains %s" % (net, sorted(extra)))


def pins_of(ref):
    return {p for _n, nodes in nets.items() for (r, p) in nodes if r == ref}


# ---------------------------------------------------------------------------
# 1. MCU: every one of the 48 pins must be present
# ---------------------------------------------------------------------------
mcu_pins = pins_of("U1")
if len(mcu_pins) != 48:
    failures.append("U1 has %d pins in netlist, expected 48" % len(mcu_pins))
for n in range(1, 49):
    if str(n) not in mcu_pins:
        failures.append("U1 pin %d is missing from the netlist" % n)

# The exact pin -> net allocation of the migration
MCU_MAP = {
    "10": "/ENC_A", "11": "/ENC_B",
    "14": "/NTC_ADC", "15": "/NTC_R1", "16": "/NTC_R2",
    "29": "/HEATER_PWM", "30": "/BT_RXD", "31": "/BT_TXD",
    "34": "/SWDIO", "37": "/SWCLK",
    "18": "/FAN_PWM", "42": "/OLED_SCL", "43": "/OLED_SDA",
    "2": "/STATUS_LED", "5": "/OSC_IN", "6": "/OSC_OUT",
    "7": "/NRST", "44": "/BOOT0", "20": "/BOOT1",
}
for pin, net in MCU_MAP.items():
    if ("U1", pin) not in nets.get(net, set()):
        failures.append("U1 pin %s is not on %s" % (pin, net))

# ---------------------------------------------------------------------------
# 2. Migration requirements
# ---------------------------------------------------------------------------
# PA9/PA10 -> Bluetooth module connector (USART1)
expect("/BT_TXD", [("CN2", "3"), ("U1", "31")])   # PA9 TX  -> module RXD
expect("/BT_RXD", [("CN2", "4"), ("U1", "30")])   # PA10 RX <- module TXD
expect("/BT_VCC", [("CN2", "1"), ("JP1", "2")])
expect_not("/BT_TXD", [("U1", "30")])
expect_not("/BT_RXD", [("U1", "31")])

# 4-pin 0.96" OLED, I2C on PB6/PB7
expect("+3V3", [("CN1", "2")])
expect("GND", [("CN1", "1")])
expect("/OLED_SCL", [("CN1", "3"), ("U1", "42"), ("R20", "2")])
expect("/OLED_SDA", [("CN1", "4"), ("U1", "43"), ("R21", "2")])
cn1 = pins_of("CN1")
if cn1 != {"1", "2", "3", "4"}:
    failures.append("CN1 (OLED) should be a 4-pin connector, got %s" % sorted(cn1))

# 3-pin rotary switch on PA0/PA1 with common to GND
expect("/ENC_A", [("SW2", "A"), ("U1", "10"), ("R22", "2"), ("C16", "1")])
expect("/ENC_B", [("SW2", "B"), ("U1", "11"), ("R23", "2"), ("C17", "1")])
expect("GND", [("SW2", "C")])
sw2 = pins_of("SW2")
if sw2 != {"A", "B", "C"}:
    failures.append("SW2 (rotary switch) should have exactly 3 pins A/B/C, got %s"
                    % sorted(sw2))

# ---------------------------------------------------------------------------
# 3. Power tree
# ---------------------------------------------------------------------------
expect("/AC_L", [("AC1", "1"), ("F1", "1")])
expect("/NET_F_S", [("F1", "2"), ("S1", "1")])
expect("/L", [("S1", "2"), ("PS1", "1"), ("Q1", "2"), ("R9", "1"), ("C14", "2")])
expect("/N", [("AC1", "3"), ("PS1", "2"), ("P1", "1")])
expect("/E", [("AC1", "2"), ("P1", "2")])
expect("+5V", [("PS1", "4"), ("U2", "3"), ("U3", "1"), ("CN4", "1"),
               ("D1", "1"), ("D2", "1"), ("JP1", "3"), ("C10", "1"), ("C11", "1")])
expect("+3V3", [("U2", "2"), ("U1", "1"), ("U1", "9"), ("U1", "24"),
                ("U1", "36"), ("U1", "48"), ("CN1", "2"), ("CN5", "1"),
                ("JP1", "1"), ("JP2", "2"), ("C1", "1"), ("C2", "1"),
                ("C3", "1"), ("C4", "1"), ("C5", "1"), ("C6", "1"),
                ("C12", "1"), ("C13", "1")])
expect("GND", [("U1", "8"), ("U1", "23"), ("U1", "35"), ("U1", "47"),
               ("U2", "1"), ("PS1", "3"), ("SW2", "C"), ("CN1", "1"),
               ("CN2", "2"), ("CN3", "2"), ("CN5", "4"), ("C1", "2"),
               ("C2", "2"), ("C3", "2"), ("C4", "2"), ("C5", "2"),
               ("C6", "2")])
expect("/VCC", [("USB1", "A4"), ("USB1", "B4"), ("USB1", "A9"),
                ("USB1", "B9"), ("D2", "2")])
expect("/USB_CC1", [("USB1", "A5"), ("R24", "1")])
expect("/USB_CC2", [("USB1", "B5"), ("R25", "1")])

# ---------------------------------------------------------------------------
# 4. Triac heater drive
# ---------------------------------------------------------------------------
expect("/HEATER_PWM", [("U1", "29"), ("R5", "1")])
expect("/HEATER_GATE", [("R5", "2"), ("Q2", "1"), ("R6", "1")])
expect("/MOC_CATHODE", [("Q2", "3"), ("R7", "1")])
expect("/MOC_CAT", [("R7", "2"), ("U3", "2")])
expect("/MOC_MT1", [("R9", "2"), ("U3", "6")])
expect("/TRIAC_GATE", [("U3", "4"), ("R8", "2"), ("Q1", "3")])
expect("/TRIAC_A1", [("Q1", "1"), ("R8", "1"), ("R10", "1"), ("P1", "3")])
expect("/SNUB", [("R10", "2"), ("C14", "1")])

# ---------------------------------------------------------------------------
# 5. Fan drive
# ---------------------------------------------------------------------------
expect("/FAN_PWM", [("U1", "18"), ("R11", "1")])
expect("/FAN_GATE", [("R11", "2"), ("Q3", "1"), ("R12", "1")])
expect("/FAN_NEG", [("Q3", "3"), ("D1", "2"), ("CN4", "2")])

# ---------------------------------------------------------------------------
# 6. NTC temperature front-end
# ---------------------------------------------------------------------------
expect("/NODE_A", [("R13", "2"), ("R14", "1"), ("Q4", "3")])
expect("/NODE_B", [("R14", "2"), ("R15", "1"), ("Q5", "3")])
expect("/NTC_ADC", [("R15", "2"), ("C15", "1"), ("CN3", "1"), ("U1", "14")])
expect("/NTC_R1", [("U1", "15"), ("R16", "1")])
expect("/NTC_R1_G", [("R16", "2"), ("R18", "2"), ("Q4", "1")])
expect("/NTC_R2", [("U1", "16"), ("R17", "1")])
expect("/NTC_R2_G", [("R17", "2"), ("R19", "2"), ("Q5", "1")])
expect("+3V3", [("R13", "1"), ("Q4", "2"), ("Q5", "2"), ("R18", "1"), ("R19", "1")])

# ---------------------------------------------------------------------------
# 7. Reset / boot / clock / SWD / LED
# ---------------------------------------------------------------------------
expect("/NRST", [("U1", "7"), ("R1", "2"), ("C7", "1"), ("SW1", "1"),
                 ("CN5", "5")])
expect("/BOOT0", [("U1", "44"), ("R2", "1"), ("JP2", "1")])
expect("/BOOT1", [("U1", "20"), ("R27", "1")])
expect("GND", [("R27", "2")])   # BOOT1 pull-down
expect("+3V3", [("R1", "1")])  # NRST pull-up exists
expect("/OSC_IN", [("U1", "5"), ("Y1", "1"), ("C8", "1")])
expect("/OSC_OUT", [("U1", "6"), ("Y1", "2"), ("C9", "1")])
expect("/SWDIO", [("U1", "34"), ("CN5", "2")])
expect("/SWCLK", [("U1", "37"), ("CN5", "3")])
expect("/STATUS_LED", [("U1", "2"), ("D3", "1")])

# ---------------------------------------------------------------------------
# 8. Unconnected pins must be exactly the intended spare GPIOs
# ---------------------------------------------------------------------------
ALLOWED_NC = {
    "unconnected-(U1-PA2-Pad12)", "unconnected-(U1-PA3-Pad13)",
    "unconnected-(U1-PA7-Pad17)", "unconnected-(U1-PA11-Pad32)",
    "unconnected-(U1-PA12-Pad33)", "unconnected-(U1-PA15-Pad38)",
    "unconnected-(U1-PB1-Pad19)",
    "unconnected-(U1-PB3-Pad39)", "unconnected-(U1-PB4-Pad40)",
    "unconnected-(U1-PB5-Pad41)", "unconnected-(U1-PB8-Pad45)",
    "unconnected-(U1-PB9-Pad46)", "unconnected-(U1-PB10-Pad21)",
    "unconnected-(U1-PB11-Pad22)", "unconnected-(U1-PB12-Pad25)",
    "unconnected-(U1-PB13-Pad26)", "unconnected-(U1-PB14-Pad27)",
    "unconnected-(U1-PB15-Pad28)", "unconnected-(U1-PC14-Pad3)",
    "unconnected-(U1-PC15-Pad4)",
}
ALLOWED_OTHER_NC = {
    "unconnected-(U3-NC-Pad3)", "unconnected-(U3-NC-Pad5)",
    "unconnected-(USB1-D+-PadA6)", "unconnected-(USB1-D+-PadB6)",
    "unconnected-(USB1-D--PadA7)", "unconnected-(USB1-D--PadB7)",
    "unconnected-(USB1-SBU1-PadA8)", "unconnected-(USB1-SBU2-PadB8)",
}
got_nc = {n for n in nets if n.startswith("unconnected-")}
unexpected = got_nc - ALLOWED_NC - ALLOWED_OTHER_NC
if unexpected:
    failures.append("unexpected unconnected nets: %s" % sorted(unexpected))
missing_nc = ALLOWED_NC - got_nc
if missing_nc:
    failures.append("expected NC pins not marked: %s" % sorted(missing_nc))

# every non-NC, non-power net that is not referenced above should still have
# at least two members (no accidental one-pin nets)
IGNORE_SINGLE = set(got_nc)
for name, nodes in nets.items():
    if name in IGNORE_SINGLE:
        continue
    if len(nodes) < 2:
        failures.append("net %s has only %d node(s): %s"
                        % (name, len(nodes), sorted(nodes)))

if failures:
    print("FAIL")
    for f in failures:
        print(" -", f)
    sys.exit(1)

print("PASS: %d nets, 48/48 MCU pins accounted for, all functional blocks verified"
      % len(nets))
print("      PA9/PA10 -> Bluetooth(CN2); 4-pin OLED(CN1) on PB6/PB7; "
      "3-pin rotary(SW2) on PA0/PA1/GND")
