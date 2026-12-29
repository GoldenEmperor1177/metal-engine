#!/usr/bin/env python3
"""Compare the DXGI interfaces declared in include/ with a reference header directory.

Checks, per interface present in both: the IID, the inheritance chain and the
flattened method names in order. The reference is only read, never copied.
Usage: verify-dxgi-layout.py <reference include dir>
"""
import re
import sys
from pathlib import Path

HEADERS = ["dxgi.h", "dxgi1_2.h", "dxgi1_3.h", "dxgi1_4.h", "dxgi1_5.h", "dxgi1_6.h", "dxgidebug.h"]


def guid(parts):
    nums = [int(p, 16) for p in parts]
    return "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x" % tuple(nums)


def read_all(directory):
    return {h: (Path(directory) / h).read_text(errors="replace") for h in HEADERS if (Path(directory) / h).exists()}


def parse_reference(texts):
    ifaces = {}
    for text in texts.values():
        for m in re.finditer(r"__CRT_UUID_DECL\((\w+),\s*([^)]*)\)", text):
            ifaces.setdefault(m.group(1), {})["iid"] = guid(re.findall(r"0x([0-9a-fA-F]+)", m.group(2)))
        for m in re.finditer(r"typedef struct (\w+)Vtbl \{(.*?)\n\} \1Vtbl;", text, re.S):
            names = re.findall(r"\(\s*(?:STDMETHODCALLTYPE|WINAPI)\s*\*\s*(\w+)\s*\)", m.group(2))
            ifaces.setdefault(m.group(1), {})["methods"] = names
    return ifaces


def parse_ours(texts):
    ifaces = {}
    for text in texts.values():
        for m in re.finditer(r'MIDL_INTERFACE\("([0-9a-fA-F-]+)"\)\s*(\w+)\s*:\s*public\s+(\w+)\s*\{(.*?)\n\};', text, re.S):
            body = m.group(4)
            names = re.findall(r"virtual\s+[\w\s\*]+?\s+STDMETHODCALLTYPE\s+(\w+)\s*\(", body)
            ifaces[m.group(2)] = {"iid": m.group(1).lower(), "base": m.group(3), "own": names}
    return ifaces


def flatten(name, ours, cache):
    if name == "IUnknown":
        return ["QueryInterface", "AddRef", "Release"]
    if name not in cache:
        cache[name] = flatten(ours[name]["base"], ours, cache) + ours[name]["own"]
    return cache[name]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    root = Path(__file__).resolve().parent.parent / "include"
    ours = parse_ours(read_all(root))
    ref = parse_reference(read_all(sys.argv[1]))
    cache, bad = {}, 0
    for name in sorted(ours):
        if name not in ref:
            print(f"? {name}: not in reference")
            bad += 1
            continue
        r = ref[name]
        if r.get("iid") != ours[name]["iid"]:
            print(f"X {name}: IID {ours[name]['iid']} != reference {r.get('iid')}")
            bad += 1
        mine = flatten(name, ours, cache)
        if r.get("methods") != mine:
            print(f"X {name}: methods differ\n   ours: {mine}\n   ref:  {r.get('methods')}")
            bad += 1
    print(f"checked {len(ours)} interfaces, {bad} problems")
    sys.exit(1 if bad else 0)


main()
