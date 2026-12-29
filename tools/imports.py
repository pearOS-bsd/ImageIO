#!/usr/bin/env python3
"""macOS: every symbol ImageIO exports, and how many programs and frameworks of this Mac import each.

usage: imports.py EXPORTS > imports.tsv      (EXPORTS: one symbol per line, from dyld_info -exports)
columns: symbol, apps and daemons that import it, frameworks that import it."""
import collections
import concurrent.futures
import glob
import os
import subprocess
import sys

names = [line.strip() for line in open(sys.argv[1]) if line.strip()]
known = set(names)


def imports(path):
    result = subprocess.run(["dyld_info", "-imports", path], capture_output=True, text=True, errors="replace")
    found = set()
    for line in result.stdout.splitlines():
        if "(from ImageIO)" in line:
            found.update(word for word in line.split() if word in known)
    return found


programs = []
for pattern in ("/System/Applications/*.app", "/System/Applications/Utilities/*.app", "/Applications/*.app",
                "/System/Library/CoreServices/*.app"):
    for app in glob.glob(pattern):
        programs.append(app + "/Contents/MacOS/" + os.path.basename(app)[:-4])
frameworks = []
for directory in ("/System/Library/Frameworks", "/System/Library/PrivateFrameworks"):
    for bundle in glob.glob(directory + "/*.framework"):
        name = os.path.basename(bundle)[:-10]
        if name != "ImageIO":
            frameworks.append(bundle + "/" + name)

for kind, paths in (("programs", programs), ("frameworks", frameworks)):
    counter = collections.Counter()
    users = 0
    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        for found in pool.map(imports, paths):
            users += bool(found)
            counter.update(found)
    print("# %s scanned %d, importing ImageIO %d" % (kind, len(paths), users), file=sys.stderr)
    if kind == "programs":
        by_program = counter
    else:
        by_framework = counter

for name in sorted(names, key=lambda n: (-by_program[n], -by_framework[n], n)):
    print("%s\t%d\t%d" % (name, by_program[name], by_framework[name]))
