# Third-party components

All code below is copied into `third_party/` at pinned commits. See `third_party/README.md` for the commits, the patches and how to update, and `THIRD_PARTY_NOTICES.md` for the licence texts.

| Component | Licence | Use |
|-----------|---------|-----|
| [DirectX-Headers](https://github.com/microsoft/DirectX-Headers) v1.620.2 | MIT | D3D12 headers, GUID definitions and the non-Windows base types. Two generated files derive from it: `include/d3d12_uuids.h` (interface IDs) and `src/d3d12/generated/*.inc` (default method bodies for interfaces we implement). Their generators are in `tools/`. |
| [dxil-spirv](https://github.com/HansKristian-Work/dxil-spirv) | MIT | Converts DXIL shaders to SPIR-V. Forks carry other licences; only the upstream repository is used. |
| dxil-spirv bundled code: bit-code decoder (Baldur Karlsson, MIT) and a SPIR-V builder derived from glslang (BSD 3-clause) | MIT, BSD-3-Clause | Parts of the DXIL reader and SPIR-V writer |
| [dxbc-spirv](https://github.com/doitsujin/dxbc-spirv) | MIT | Converts DXBC (shader models 5.0 and 5.1) to SPIR-V. Its Direct3D 9 part is left out. |
| [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) | Apache-2.0 OR MIT | Converts SPIR-V to Metal Shading Language. |
| [SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers) | MIT | SPIR-V definitions, headers only. |

## Development tools, never shipped

| Component | Licence | Use |
|-----------|---------|-----|
| [DirectX Shader Compiler](https://github.com/microsoft/DirectXShaderCompiler) | LLVM (Apache-2.0 with exceptions) | Compiles HLSL to DXIL for samples and tests, through `tools/compile-hlsl.py`. |

| Microsoft's `d3dcompiler` (part of Windows) | Windows system component, not copied | Compiles HLSL to DXBC for the samples' DXBC versions, through `windows/compile-dxbc.c` and `tools/gen-dxbc-twins.sh`, run on a Windows machine or under Wine. |

## Reference only

The MinGW-w64 headers are installed on the development machine to check our DXGI interface IDs and method order with `tools/verify-dxgi-layout.py`. Nothing from them is copied into the repository or shipped.
