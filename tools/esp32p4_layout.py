#!/usr/bin/env python3
#
# Tiku Operating System v0.07
# Simple. Persistent. Intelligent.
# http://tiku-os.org
#
# Authors: Ambuj Varshney <ambuj@tiku-os.org>
#
# esp32p4_layout.py - Read the P4's shared physical flash range definitions.
#
# Parses flash_layout.def into LAYOUT and the P4X desktop image's
# flash_layout_p4x.def into P4X_LAYOUT, name -> (start, end), end exclusive;
# import fails unless each tiles 16 MiB in order and both agree on SHARED.
# Run as a program, it prints the size of one P4X range for the linker.
#
# SPDX-License-Identifier: Apache-2.0
from pathlib import Path
import re
import sys

NAMES = ("RESERVED", "BOOT", "XIP", "REGION", "MIRROR_A", "MIRROR_B", "SCRATCH", "TAIL")
P4X_NAMES = ("RESERVED", "BOOT", "FREE_LOW", "PACKAGES", "DOCUMENTS", "DESKTOP", "FREE_HIGH",
             "MIRROR_A", "MIRROR_B", "SCRATCH", "TAIL")
SHARED = ("RESERVED", "MIRROR_A", "MIRROR_B", "SCRATCH", "TAIL")


def parse(text, names=NAMES):
    """Require the complete ordered, contiguous, sector-aligned 16 MiB layout of ``names``."""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    ranges = {}
    end = 0
    for line in text.splitlines():
        if not line.strip():
            continue
        match = re.fullmatch(r"TIKU_P4_FLASH_RANGE\(([A-Z_]+), (0x[0-9a-f]+), (0x[0-9a-f]+)\)", line)
        if not match or match[1] in ranges:
            raise ValueError("invalid or duplicate P4 flash range")
        start, stop = int(match[2], 16), int(match[3], 16)
        if start != end or stop <= start or stop % 4096:
            raise ValueError("P4 flash ranges must be contiguous and sector aligned")
        ranges[match[1]] = (start, stop)
        end = stop
    if tuple(ranges) != tuple(names) or end != 0x1000000:
        raise ValueError("incomplete P4 flash layout")
    if ranges["BOOT"][0] != 0x2000 or ranges["SCRATCH"][1] - ranges["SCRATCH"][0] != 4096:
        raise ValueError("invalid ROM boot or scratch extent")
    if any(ranges[key][1] - ranges[key][0] != 16384 for key in ("MIRROR_A", "MIRROR_B")):
        raise ValueError("mirror slots must each be 16 KiB")
    return ranges


def parse_p4x(text, plain):
    """The desktop image's layout; its SHARED ranges must be those of ``plain``."""
    ranges = parse(text, P4X_NAMES)
    if any(ranges[name] != plain[name] for name in SHARED):
        raise ValueError("the P4X desktop layout moves a range plain TikuOS shares")
    return ranges


P4X_LAYOUT_FILE = Path(__file__).resolve().parents[1] / "arch/esp32p4/flash_layout_p4x.def"
LAYOUT = parse(P4X_LAYOUT_FILE.with_name("flash_layout.def").read_text())
P4X_LAYOUT = parse_p4x(P4X_LAYOUT_FILE.read_text(), LAYOUT)

if __name__ == "__main__":
    if len(sys.argv) != 2 or sys.argv[1] not in P4X_LAYOUT:
        raise SystemExit("usage: esp32p4_layout.py " + "|".join(P4X_NAMES))
    first, last = P4X_LAYOUT[sys.argv[1]]
    print(f"{last - first:#x}")
