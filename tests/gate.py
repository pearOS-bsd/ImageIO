#!/usr/bin/env python3
"""Fail when fewer property and image lines equal Apple's than on macOS 26.7.2 when this was recorded,
or when a lossless picture no longer decodes to Apple's pixels.   usage: gate.py OUT"""
import os
import re
import subprocess
import sys

# the known differences are in README.md
FLOOR = {"read": 1569, "meta": 97, "write": 81, "written": 2075, "copy": 47, "private": 56}
LOSSY = re.compile(r"\.jpg|garbage")

here = os.path.dirname(os.path.abspath(__file__))
out = sys.argv[1]
failed = False
for name, floor in FLOOR.items():
    text = subprocess.run([sys.executable, here + "/compare.py", "%s/apple/%s.txt" % (out, name),
                           "%s/ours/%s.txt" % (out, name)], capture_output=True, text=True).stdout
    equal = int(re.match(r"lines (\d+)/", text).group(1))
    if equal < floor:
        print("GATE %s: %d equal lines, expected at least %d" % (name, equal, floor))
        failed = True
    if name != "read":
        continue
    for line in text.splitlines()[1:]:
        match = re.match(r"  differs: (\S+) \(\d+ lines, pixel delta (\w+)\)", line)
        if not match:
            continue
        # HEIC: two decoders and two conversions, a level or two apart
        allowed = 3 if match.group(1).endswith(".heic") else 0
        if not LOSSY.search(match.group(1)) and (match.group(2) == "missing" or int(match.group(2)) > allowed):
            print("GATE pixels: " + line.strip())
            failed = True
print("gate " + ("FAILED" if failed else "passed"))
sys.exit(failed)
