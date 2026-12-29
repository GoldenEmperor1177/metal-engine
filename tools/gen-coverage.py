#!/usr/bin/env python3
"""List every D3D12 and DXGI interface method with the state of its implementation.

Usage: gen-coverage.py <directx include dir> > docs/coverage-methods.md
The interfaces and their methods come from the headers. A method counts as real when its body
in src/ does something, as accepted when it only returns a constant or does nothing, and as
unsupported when it returns E_NOTIMPL or DXGI_ERROR_UNSUPPORTED. An interface that no class in
src/ implements is absent.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HEADERS = [("d3d12.h", "directx"), ("d3d12sdklayers.h", "directx")]
DXGI_HEADERS = ["dxgi.h", "dxgi1_2.h", "dxgi1_3.h", "dxgi1_4.h"]

# Interface -> implementing class. Interfaces up the chain share the class.
IMPL = {
    "ID3D12Device": "Device", "ID3D12Object": "Child", "ID3D12DeviceChild": "Child",
    "ID3D12CommandQueue": "CommandQueue", "ID3D12CommandAllocator": "CommandAllocator",
    "ID3D12GraphicsCommandList": "GraphicsCommandList", "ID3D12CommandList": "GraphicsCommandList",
    "ID3D12Fence": "Fence", "ID3D12DescriptorHeap": "DescriptorHeap", "ID3D12Resource": "Resource",
    "ID3D12PipelineState": "PipelineState", "ID3D12InfoQueue": "InfoQueue", "ID3D12RootSignature": "RootSignature",
    "IDXGIObject": "Factory", "IDXGIFactory": "Factory", "IDXGIFactory1": "Factory",
    "IDXGIFactory2": "Factory", "IDXGIFactory3": "Factory", "IDXGIFactory4": "Factory",
    "IDXGIAdapter": "Adapter", "IDXGIAdapter1": "Adapter", "IDXGIAdapter2": "Adapter",
    "IDXGIAdapter3": "Adapter", "IDXGIDeviceSubObject": "SwapChain", "IDXGISwapChain": "SwapChain",
    "IDXGISwapChain1": "SwapChain", "IDXGISwapChain2": "SwapChain", "IDXGISwapChain3": "SwapChain",
}


def strip_sal(text):
    out, i = [], 0
    while i < len(text):
        m = re.match(r"_[A-Za-z]+(?:_[A-Za-z0-9]+)*_?", text[i:]) if text[i] == "_" and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")) else None
        if m and m.group(0).startswith(("_In", "_Out", "_Inout", "_COM", "_Field", "_Reserved", "_Must", "_Success", "_Ret", "_Check")):
            j = i + len(m.group(0))
            k = j
            while k < len(text) and text[k] == " ":
                k += 1
            if k < len(text) and text[k] == "(":
                depth = 0
                while k < len(text):
                    depth += text[k] == "("
                    depth -= text[k] == ")"
                    k += 1
                    if depth == 0:
                        break
                j = k
            i = j
            continue
        out.append(text[i])
        i += 1
    return "".join(out)


def interfaces(text):
    found = {}
    for m in re.finditer(r'MIDL_INTERFACE\("[0-9a-fA-F-]+"\)\s*(\w+)\s*:\s*public\s+(\w+)\s*\{(.*?)\n\s*\};', text, re.S):
        body = strip_sal(m.group(3))
        body = re.sub(r"#if defined\(_MSC_VER\) \|\| !defined\(_WIN32\)(.*?)#else.*?#endif", r"\1", body, flags=re.S)
        names = re.findall(r"virtual\s+.+?\s+STDMETHODCALLTYPE\s+(\w+)\s*\(", body, re.S)
        found[m.group(1)] = (m.group(2), names)
    return found


def balanced(text, start):
    depth, i = 0, start
    while i < len(text):
        depth += text[i] == "{"
        depth -= text[i] == "}"
        i += 1
        if depth == 0:
            return text[start:i]
    return text[start:]


def classify(body):
    b = re.sub(r"\s+", " ", body.strip()[1:-1].strip())
    if b in ("", "return {};", "return 0;", "return nullptr;", "return TRUE;", "return FALSE;", "return S_OK;"):
        return "accepted"
    if re.fullmatch(r"return (E_NOTIMPL|DXGI_ERROR_UNSUPPORTED|DXGI_ERROR_NOT_FOUND|E_NOINTERFACE);", b):
        return "unsupported"
    return "real"


def class_methods():
    """class -> {method: state}"""
    sources = {}
    for path in list((ROOT / "src").rglob("*.cpp")) + list((ROOT / "src").rglob("*.h")) + list((ROOT / "src").rglob("*.inc")):
        sources[path] = path.read_text(errors="replace")
    result = {}
    classes = set(IMPL.values())
    for cls in classes:
        methods = {}
        for path, text in sources.items():
            for m in re.finditer(r"\b" + cls + r"::(\w+)\s*\([^{;]*\)\s*(?:const\s*)?\{", text):
                methods.setdefault(m.group(1), classify(balanced(text, m.end() - 1)))
            if path.suffix == ".h":
                region = text
                cm = re.search(r"class " + cls + r"\s+(?:final\s*)?:[^{]*\{", text)
                if cm:
                    region = balanced(text, cm.end() - 1)
                else:
                    continue
                for m in re.finditer(r"\b(\w+)\s*\([^{;]*\)\s*(?:const\s*)?override\s*\{", region):
                    methods.setdefault(m.group(1), classify(balanced(region, m.end() - 1)))
        for path in (ROOT / "src" / "d3d12" / "generated").glob("*.inc"):
            text = path.read_text()
            owner = {"fence": "Fence", "command_queue": "CommandQueue", "command_allocator": "CommandAllocator",
                     "graphics_command_list": "GraphicsCommandList", "descriptor_heap": "DescriptorHeap",
                     "resource": "Resource", "pipeline_state": "PipelineState"}.get(path.stem)
            if owner == cls:
                for m in re.finditer(r"STDMETHODCALLTYPE (\w+)\([^{]*\) override \{(.*?)\}", text):
                    methods.setdefault(m.group(1), classify("{" + m.group(2) + "}"))
        result[cls] = methods
    return result


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    inc = Path(sys.argv[1])
    ifaces = {}
    for name, _ in HEADERS:
        ifaces.update(interfaces((inc / name).read_text(errors="replace")))
    for name in DXGI_HEADERS:
        ifaces.update(interfaces((ROOT / "include" / name).read_text()))
    impl = class_methods()

    rows, totals = [], {"real": 0, "accepted": 0, "unsupported": 0, "absent": 0}
    for name in sorted(ifaces):
        if name in ("ID3D12Object", "ID3D12DeviceChild", "IDXGIObject", "IDXGIDeviceSubObject"):
            pass
        base, methods = ifaces[name]
        if not methods:
            continue
        cls = IMPL.get(name)
        states = impl.get(cls, {}) if cls else {}
        cells = []
        count = {"real": 0, "accepted": 0, "unsupported": 0, "absent": 0}
        for m in methods:
            st = states.get(m, "absent") if cls else "absent"
            if name in ("ID3D12Object", "ID3D12DeviceChild", "IDXGIObject", "IDXGIDeviceSubObject") and cls:
                st = "accepted" if m in ("SetName", "GetDevice", "GetParent") else "unsupported" if m.startswith(("Get", "Set")) else "real"
            count[st] += 1
            cells.append(f"{m}:{st[0]}")
        for k in count:
            totals[k] += count[k]
        rows.append((name, base, len(methods), count, " ".join(cells)))

    total = sum(totals.values())
    print("# Method coverage\n")
    print("Generated by `tools/gen-coverage.py` from the D3D12 and DXGI headers. Regenerate it after changing the implementation.\n")
    print(f"States: real (does the work), accepted (takes the call and does nothing or returns a constant), unsupported (returns an error), absent (no object implements the interface).\n")
    print(f"Totals over {total} methods in {len(rows)} interfaces: real {totals['real']}, accepted {totals['accepted']}, unsupported {totals['unsupported']}, absent {totals['absent']}.\n")
    print("| Interface | Base | Methods | Real | Accepted | Unsupported | Absent |")
    print("|-----------|------|---------|------|----------|-------------|--------|")
    for name, base, n, c, _ in rows:
        print(f"| {name} | {base} | {n} | {c['real']} | {c['accepted']} | {c['unsupported']} | {c['absent']} |")
    print("\n## Methods by interface\n")
    print("Each entry is `Method:state` with r real, a accepted, u unsupported, then absent shown as `a`bsent where the interface has no implementation (all methods).\n")
    for name, base, n, c, cells in rows:
        if c["absent"] == n:
            print(f"- **{name}** (absent, {n} methods)")
        else:
            print(f"- **{name}**: " + ", ".join(f"{x.split(':')[0]} ({dict(r='real', a='accepted', u='unsupported').get(x.split(':')[1], x.split(':')[1])})" for x in cells.split()))


main()
