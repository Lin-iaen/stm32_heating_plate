#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Verify the generated STM32F103C8T6 schematic netlist.

Checks:
  * all 48 MCU pins are present and connected;
  * power, reset, boot, clock, USB, LED and SWD nets have the expected members;
  * header pins map to the expected nets;
  * no unexpected unconnected pins exist.
"""
import re
import sys

NET = "stm32f103c8t6_min.net"

text = open(NET, encoding="utf-8").read()
start = text.find("  (nets")
if start < 0:
    sys.exit("no nets section in netlist")

nets = {}
for chunk in text[start:].split("    (net (code ")[1:]:
    name = re.search(r'\(name "([^"]*)"', chunk).group(1)
    nodes = re.findall(r'\(node \(ref "([^"]+)"\) \(pin "([^"]+)"\)', chunk)
    nets[name] = set(nodes)

failures = []


def expect(net, members):
    got = nets.get(net, set())
    missing = set(members) - got
    if missing:
        failures.append("net %s missing %s (got %s)" % (net, sorted(missing), sorted(got)))


def expect_not(net, members):
    got = nets.get(net, set())
    extra = set(members) & got
    if extra:
        failures.append("net %s unexpectedly contains %s" % (net, sorted(extra)))


# --- MCU ---------------------------------------------------------------
mcu_pins = {p for net, nodes in nets.items() for (r, p) in nodes if r == "U1"}
if len(mcu_pins) != 48:
    failures.append("U1 has %d connected pins, expected 48" % len(mcu_pins))
for n in range(1, 49):
    if str(n) not in mcu_pins:
        failures.append("U1 pin %d is not connected" % n)

# --- power -------------------------------------------------------------
expect("+5V", [("J1", "1"), ("J7", "1"), ("U2", "3"), ("C1", "1"), ("J4", "2")])
expect("+3V3", [("U2", "2"), ("U1", "1"), ("U1", "9"), ("U1", "24"),
                ("U1", "36"), ("U1", "48"), ("C2", "1"), ("C3", "1"),
                ("C4", "1"), ("C5", "1"), ("C6", "1"), ("C7", "1"),
                ("C8", "1"), ("C9", "1"), ("R1", "1"), ("R4", "1"),
                ("R5", "1"), ("R8", "1"), ("J4", "1"), ("J5", "1"), ("J6", "2")])
expect("GND", [("J1", "5"), ("J1", "6"), ("J7", "2"), ("U2", "1"),
               ("U1", "8"), ("U1", "23"), ("U1", "35"), ("U1", "47"),
               ("C1", "2"), ("C2", "2"), ("C3", "2"), ("C4", "2"),
               ("C5", "2"), ("C6", "2"), ("C7", "2"), ("C8", "2"),
               ("C9", "2"), ("C10", "2"), ("C11", "2"), ("C12", "2"),
               ("R2", "2"), ("R3", "2"), ("SW1", "2"), ("D1", "1"),
               ("J4", "3"), ("J5", "4")])

# --- reset / boot ------------------------------------------------------
expect("/NRST", [("U1", "7"), ("R1", "2"), ("C10", "1"), ("SW1", "1"), ("J5", "5")])
expect("/BOOT0", [("U1", "44"), ("R2", "1"), ("J6", "1")])
expect("/PB2", [("U1", "20"), ("R3", "1"), ("J3", "19")])

# --- clock -------------------------------------------------------------
expect("/PD0", [("U1", "5"), ("Y1", "1"), ("C11", "1"), ("J4", "19")])
expect("/PD1", [("U1", "6"), ("Y1", "2"), ("C12", "1"), ("J4", "20")])

# --- USB ---------------------------------------------------------------
expect("Net-(J1-D-)", [("J1", "2"), ("R6", "1")])
expect("Net-(J1-D+)", [("J1", "3"), ("R7", "1")])
expect("/PA11", [("U1", "32"), ("R6", "2"), ("J3", "12")])
expect("/PA12", [("U1", "33"), ("R7", "2"), ("R8", "2"), ("J3", "13")])

# --- LED ---------------------------------------------------------------
expect("/PC13", [("U1", "2"), ("D2", "1"), ("J4", "16")])
expect("Net-(D1-A)", [("D1", "2"), ("R4", "2")])
expect("Net-(D2-A)", [("D2", "2"), ("R5", "2")])

# --- headers -----------------------------------------------------------
j3 = ["PA%d" % i for i in range(16)] + ["PB0", "PB1", "PB2", "PB3"]
for pin, net in enumerate(j3, 1):
    expect("/" + net, [("J3", str(pin))])

j4 = ["+3V3", "+5V", "GND"] + ["PB%d" % i for i in range(4, 16)] + \
     ["PC13", "PC14", "PC15", "PD0", "PD1"]
for pin, net in enumerate(j4, 1):
    if net in ("+3V3", "+5V", "GND"):
        expect(net, [("J4", str(pin))])
    else:
        expect("/" + net, [("J4", str(pin))])

for pin, net in enumerate(["+3V3", "PA13", "PA14", "GND", "NRST"], 1):
    if net in ("+3V3", "GND"):
        expect(net, [("J5", str(pin))])
    else:
        expect("/" + net, [("J5", str(pin))])

# --- unconnected -------------------------------------------------------
allowed = {"unconnected-(J1-ID-Pad4)"}
for name, nodes in nets.items():
    if name.startswith("unconnected-") and name not in allowed:
        failures.append("unexpected unconnected net %s: %s" % (name, sorted(nodes)))
if "unconnected-(J1-ID-Pad4)" not in nets:
    failures.append("USB ID pin should be marked no-connect")

if failures:
    print("FAIL")
    for f in failures:
        print(" -", f)
    sys.exit(1)

print("PASS: %d nets, 48/48 MCU pins connected, all expected nets verified" % len(nets))
