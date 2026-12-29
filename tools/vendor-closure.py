#!/usr/bin/env python3
"""List the files each third-party module contributes to a build.

Usage: vendor-closure.py <build dir> [--module-root NAME=PATH ...]
Reads compile_commands.json and `ninja -t deps` from a configured and built tree and prints, per
module, the source and header files that were compiled or included. Used to decide what to
transplant; run it again after trimming to confirm nothing unneeded remains.
"""
import json
import os
import subprocess
import sys
from collections import defaultdict


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    build = os.path.abspath(sys.argv[1])
    roots = {}
    for a in [x for x in sys.argv[2:] if x != "--module-root"]:
        name, path = a.split("=", 1)
        roots[name] = os.path.abspath(path)
    commands = json.load(open(os.path.join(build, "compile_commands.json")))
    objects = {}
    for c in commands:
        src = os.path.normpath(os.path.join(c["directory"], c["file"]))
        out = None
        parts = c["command"].split()
        if "-o" in parts:
            out = parts[parts.index("-o") + 1]
        objects[out] = src
    deps = subprocess.run(["ninja", "-C", build, "-t", "deps"], capture_output=True, text=True).stdout
    current, found = None, defaultdict(set)
    for line in deps.splitlines():
        if not line.startswith(" "):
            current = line.split(":")[0]
        elif current in objects:
            found[current].add(os.path.normpath(os.path.join(build, line.strip())))
    files = set()
    for obj, src in objects.items():
        files.add(src)
        files |= found.get(obj, set())
    per = defaultdict(set)
    for f in files:
        for name, root in roots.items():
            if f.startswith(root + os.sep):
                per[name].add(os.path.relpath(f, root))
                break
    for name in sorted(per):
        print(f"[{name}] {len(per[name])} files")
        for rel in sorted(per[name]):
            print(rel)


main()
