#!/usr/bin/env python3
"""Compare the output of iotest with Apple's ImageIO (first) and with ours (second).

A picture is one "== name" block.  Property and image lines must be equal; pixel rows are counted
separately, with the largest channel difference.   usage: compare.py APPLE OURS [-v]"""
import collections
import difflib
import re
import sys


def blocks(path):
    result, name = collections.OrderedDict(), "(head)"
    for line in open(path, encoding="utf-8", errors="replace"):
        line = line.rstrip("\n")
        if line.startswith("== "):
            name = line[3:]
        result.setdefault(name, []).append(line)
    return result


def split(lines):
    text, pixels, image, images = [], {}, "", 0
    for line in lines:
        match = re.match(r"px (\d+) ([0-9a-f]+)$", line)
        if match:
            pixels[(image, int(match.group(1)))] = bytes.fromhex(match.group(2))
            continue
        if re.match(r"(image|thumbnail|beyond|incremental-image)\b", line):
            images += 1
            image = "%d %s" % (images, line.split()[0])
        # FileSize differs between two encoders of the same picture
        text.append(re.sub(r"FileSize = int \d+", "FileSize = int N", line)
                    if "--sizes" not in sys.argv else line)
    return text, pixels


apple, ours = blocks(sys.argv[1]), blocks(sys.argv[2])
total = same = rows = rows_equal = rows_close = thumbs = thumbs_equal = 0
worst = []
for name, lines in apple.items():
    a_text, a_px = split(lines)
    b_text, b_px = split(ours.get(name, []))
    matcher = difflib.SequenceMatcher(None, a_text, b_text, autojunk=False)
    equal = sum(m.size for m in matcher.get_matching_blocks())
    total += max(len(a_text), len(b_text))
    same += equal
    largest = 0
    for key, row in a_px.items():
        other = b_px.get(key)
        if key[0].endswith("thumbnail"):
            # Apple's scaler is not CoreGraphics': thumbnail pixels are counted apart
            thumbs += 1
            thumbs_equal += row == other
            continue
        rows += 1
        if other is None or len(other) != len(row):
            largest = 256
            continue
        delta = max((abs(x - y) for x, y in zip(row, other)), default=0)
        rows_equal += delta == 0
        rows_close += delta <= 3
        largest = max(largest, delta)
    if a_text != b_text or largest > 3:
        worst.append((name, max(len(a_text), len(b_text)) - equal, largest))
        if "-v" in sys.argv and a_text != b_text:
            print("--- " + name)
            for line in list(difflib.unified_diff(a_text, b_text, n=0, lineterm=""))[2:]:
                print(line)
print("lines %d/%d equal; pixel rows %d/%d equal, %d within 3 of 255; thumbnail rows %d/%d equal; blocks %d"
      % (same, total, rows_equal, rows, rows_close, thumbs_equal, thumbs, len(apple)))
for name, different, largest in worst:
    print("  differs: %s (%d lines, pixel delta %s)" % (name, different, "missing" if largest == 256 else largest))
