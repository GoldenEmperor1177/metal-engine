#!/usr/bin/env python3
"""Compile MiniEngine's shaders to the headers its Visual Studio projects would generate.

Usage: compile-shaders.py <dxc> <MiniEngine folder> <output folder>
Writes <output folder>/CompiledShaders/<name>.h, and shaders.txt naming each shader's stage. DXC has no macOS build, so this runs on a
Linux machine and the headers are copied to the Mac.
"""
import os
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ElementTree

PROJECTS = ["Core/Core.vcxproj", "Model/Model.vcxproj"]
PROFILES = {"Compute": "cs_6_2", "Vertex": "vs_6_2", "Pixel": "ps_6_2"}
NS = "{http://schemas.microsoft.com/developer/msbuild/2003}"


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    dxc, engine, output = sys.argv[1:]
    env = dict(os.environ)
    lib = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(dxc))), "lib")
    env["LD_LIBRARY_PATH"] = lib + ":" + env.get("LD_LIBRARY_PATH", "")
    folder = os.path.join(output, "CompiledShaders")
    os.makedirs(folder, exist_ok=True)

    compiled = {}
    kinds = []
    failed = []
    for project in PROJECTS:
        root = ElementTree.parse(os.path.join(engine, project)).getroot()
        for item in root.iter(NS + "FxCompile"):
            include = item.get("Include")
            if include is None:
                continue
            source = os.path.join(engine, os.path.dirname(project), include.replace("\\", "/"))
            name = os.path.splitext(os.path.basename(source))[0]
            if name in compiled:
                sys.exit(f"two shaders are called {name}: {compiled[name]} and {source}")
            compiled[name] = source
            kind = item.findtext(NS + "ShaderType", default="Compute")
            kinds.append(f"{name} {kind}\n")
            with tempfile.TemporaryDirectory() as tmp:
                dxil = os.path.join(tmp, "out.dxil")
                result = subprocess.run(
                    [dxc, "-T", PROFILES[kind], "-E", "main", "-HV", "2021",
                     "-D", "_GAMING_DESKTOP=1", "-Fo", dxil, source],
                    env=env, capture_output=True, text=True)
                if result.returncode != 0:
                    failed.append((source, result.stderr))
                    continue
                with open(dxil, "rb") as file:
                    data = file.read()
            with open(os.path.join(folder, name + ".h"), "w") as header:
                header.write("#pragma once\n\n")
                header.write(f"static const unsigned char g_p{name}[] = {{\n")
                for i in range(0, len(data), 16):
                    header.write("    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",\n")
                header.write("};\n")

    with open(os.path.join(output, "shaders.txt"), "w") as file:
        file.writelines(kinds)
    for source, message in failed:
        print(f"{source}:\n{message}", file=sys.stderr)
    print(f"{len(compiled) - len(failed)} of {len(compiled)} shaders compiled")
    sys.exit(1 if failed else 0)


main()
