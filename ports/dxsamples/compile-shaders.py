#!/usr/bin/env python3
"""Compiles the shaders of the DirectX-Graphics-Samples D3D12 samples to DXIL with DXC.

Usage: compile-shaders.py <dxc> <Samples/Desktop folder> <output folder> [sample ...]
Writes <output folder>/<sample>/<name>.cso, the file names the samples load. DXC has no macOS
build, so this runs on Linux and the folder is copied to the Mac and to Windows.
"""
import os
import subprocess
import sys

# sample -> (hlsl file, entry point, profile, output name)
SHADERS = {
    "D3D12ExecuteIndirect": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
        ("compute.hlsl", "CSMain", "cs_6_0", "compute.cso"),
    ],
    "D3D12Multithreading": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "D3D12PredicationQueries": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "D3D12nBodyGravity": [
        ("ParticleDraw.hlsl", "VSParticleDraw", "vs_5_0", "ParticleDraw_VS.cso"),
        ("ParticleDraw.hlsl", "GSParticleDraw", "gs_5_0", "ParticleDraw_GS.cso"),
        ("ParticleDraw.hlsl", "PSParticleDraw", "ps_5_0", "ParticleDraw_PS.cso"),
        ("nBodyGravityCS.hlsl", "CSMain", "cs_5_0", "nBodyGravityCS.cso"),
    ],
    "D3D12Bundles": [
        ("shader_mesh_simple_vert.hlsl", "VSMain", "vs_6_0", "shader_mesh_simple_vert.cso"),
        ("shader_mesh_simple_pixel.hlsl", "PSMain", "ps_6_0", "shader_mesh_simple_pixel.cso"),
        ("shader_mesh_alt_pixel.hlsl", "PSMain", "ps_6_0", "shader_mesh_alt_pixel.cso"),
    ],
    "D3D12SmallResources": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "D3D12ReservedResources": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "HelloTriangle": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "HelloTexture": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "HelloConstBuffers": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "HelloFrameBuffering": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "HelloBundles": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "HelloGenericPrograms": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "HelloWindow": [
    ],
    "D3D12Residency": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "D3D12DepthBoundsTest": [
        ("shaders.hlsl", "VSMain", "vs_6_0", "shaders_VSMain.cso"),
        ("shaders.hlsl", "PSMain", "ps_6_0", "shaders_PSMain.cso"),
    ],
    "D3D12SM6WaveIntrinsics": [
        ("wave.hlsl", "VSMain", "vs_6_0", "wave_VSMain.cso"),
        ("wave.hlsl", "PSMain", "ps_6_0", "wave_PSMain.cso"),
        ("magnify.hlsl", "VSMain", "vs_6_0", "magnify_VSMain.cso"),
        ("magnify.hlsl", "PSMain", "ps_6_0", "magnify_PSMain.cso"),
    ],
    "D3D12Fullscreen": [
        ("sceneShaders.hlsl", "VSMain", "vs_6_0", "sceneShaders_VSMain.cso"),
        ("sceneShaders.hlsl", "PSMain", "ps_6_0", "sceneShaders_PSMain.cso"),
        ("postShaders.hlsl", "VSMain", "vs_6_0", "postShaders_VSMain.cso"),
        ("postShaders.hlsl", "PSMain", "ps_6_0", "postShaders_PSMain.cso"),
    ],
    "D3D12HDR": [
        ("gradientVS.hlsl", "VSMain", "vs_6_0", "gradientVS.cso"),
        ("gradientPS.hlsl", "PSMain", "ps_6_0", "gradientPS.cso"),
        ("paletteVS.hlsl", "VSMain", "vs_6_0", "paletteVS.cso"),
        ("palettePS.hlsl", "PSMain", "ps_6_0", "palettePS.cso"),
        ("presentVS.hlsl", "VSMain", "vs_6_0", "presentVS.cso"),
        ("presentPS.hlsl", "PSMain", "ps_6_0", "presentPS.cso"),
    ],
    "D3D12DynamicIndexing": [
        ("shader_mesh_simple_vert.hlsl", "VSMain", "vs_6_0", "shader_mesh_simple_vert.cso"),
        ("shader_mesh_dynamic_indexing_pixel.hlsl", "PSMain", "ps_6_0",
         "shader_mesh_dynamic_indexing_pixel.cso"),
    ],
}


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    dxc, root, out = sys.argv[1:4]
    names = sys.argv[4:] or list(SHADERS)
    env = dict(os.environ)
    lib = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(dxc))), "lib")
    env["LD_LIBRARY_PATH"] = lib + ":" + env.get("LD_LIBRARY_PATH", "")
    for name in names:
        os.makedirs(os.path.join(out, name), exist_ok=True)
        for hlsl, entry, profile, cso in SHADERS[name]:
            folder = os.path.join(root, name, "src")
            if not os.path.isdir(folder):  # the HelloWorld programs share one sample folder
                folder = os.path.join(root, "D3D12HelloWorld", "src", name)
            source = os.path.join(folder, hlsl)
            target = os.path.join(out, name, cso)
            subprocess.run([dxc, "-T", profile, "-E", entry, source, "-Fo", target],
                           check=True, env=env)
            print(f"{name}/{cso}")


if __name__ == "__main__":
    main()
