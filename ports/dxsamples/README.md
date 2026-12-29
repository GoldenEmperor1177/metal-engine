# DirectX-Graphics-Samples port

Builds Microsoft's stand-alone D3D12 samples from
[DirectX-Graphics-Samples](https://github.com/microsoft/DirectX-Graphics-Samples) (MIT licence),
`Samples/Desktop/D3D12*`, on macOS against Metal Engine, and on Windows against Direct3D 12, so
the two pictures can be compared. They are a second real renderer next to MiniEngine. Their source
is not in this repository: `prepare.sh` makes a patched copy.

What changes, and nothing else:

- Shaders. The samples compile with FXC to DXBC at build time; `compile-shaders.py` makes DXIL
  (shader model 6.0) with DXC and writes the `.cso` files the samples already load.
- The window and message loop (`src/harness.cpp`): a hidden window, a fixed number of frames, then
  the last frame is saved as a PNG. Command line: `<sample> -frames N -capture file.png`.
- The one Windows file API the samples use to read their shaders, replaced by a plain read.

Usage: see the header of `prepare.sh`.

## State

| Sample | State |
|--------|-------|
| `D3D12ExecuteIndirect` | Renders on the Mac with Metal validation on. Its picture after 20, 40 and 60 frames is identical to the one the same program draws on real Direct3D 12 (an Intel GPU through WARP, 18 December 2026). |
| `D3D12DynamicIndexing` | Renders on the Mac with Metal validation on, 121 textures through an unbounded array. Its picture after 30 frames is identical to the one real Direct3D 12 draws (WARP, 18 December 2026). |
| `D3D12Multithreading` | Renders the Squid Room on the Mac with Metal validation on: eight worker threads record the shadow and scene passes. No picture from Windows yet: llvm-mingw's headers are too old for it, and with newer ones the Intel GPU and WARP both removed the device on the ThinkPad before the first frame. |
| `D3D12PredicationQueries` | Renders on the Mac with Metal validation on, with its occlusion query and predicated draw. Its picture is identical to the one real Direct3D 12 draws after 1, 2, 3, 10 and 30 frames (WARP, 18 December 2026). |
| `D3D12nBodyGravity` | Renders on the Mac with Metal validation on: 10,000 particles drawn as sprites by a geometry shader, with the simulation on a second (compute) queue that the render queue waits for through fences. No pixel comparison with Windows: the picture depends on timing, since the sample steps its simulation by the clock. |
| `D3D12Bundles` | Renders the occlusion city on the Mac with Metal validation on, drawing each frame from a bundle. Its picture after 1 and 30 frames is identical to the one real Direct3D 12 draws (WARP, 18 December 2026). It needed nothing new from the engine. |
| `D3D12SmallResources` | Renders a grid of placed textures on the Mac with Metal validation on, using `CreatePlacedResource2`, small-resource alignment and the adapter's memory query. It needed nothing new from the engine. No picture from Windows: llvm-mingw's headers lack `ID3D12GraphicsCommandList8`, as for Multithreading. |
| `D3D12ReservedResources` | Renders on the Mac with Metal validation on: a reserved texture whose tiles are mapped and unmapped mip by mip, with the packed mips in one tail tile. Its pictures for mips 0, 1, 3, 5 and 8 (`ME_MIP=n`) are identical to the ones real Direct3D 12 draws (WARP, 18 December 2026). |
| `HelloWindow`, `HelloTriangle`, `HelloTexture`, `HelloConstBuffers`, `HelloFrameBuffering`, `HelloBundles`, `D3D12Fullscreen` | Render on the Mac with Metal validation on. Their pictures after 10 frames are identical to the ones real Direct3D 12 draws (WARP, 21 December 2026). |
| `D3D12DepthBoundsTest` | Runs on the Mac, taking its path for a GPU without the depth bounds test, which the engine does not have. Its picture is identical to the one real Direct3D 12 draws (WARP, 21 December 2026). |

Not building yet: `HelloGenericPrograms` (needs `dxcapi.h`), `D3D12Residency` (its library needs Win32 locks and lists), `D3D12SM6WaveIntrinsics` and `D3D12HDR` (draw their text with Direct2D).

Found by them, and fixed: `DXGIDeclareAdapterRemovalSupport` was missing, and a command signature could
not set root constants or a constant buffer view before each draw. Dynamic indexing found that a shader could not index an array of textures, that the texture slots ended at 64 (the sample needs 121) and that `DENY_SHADER_RESOURCE` was refused; a command buffer that fails now says why in the log. PredicationQueries found that occlusion queries and predication were missing (`samples/occlusion` checks them, with the same results on Direct3D 12), and that the Mac's PNG writer divided colours by alpha. ReservedResources found that tiled resources did not exist (now reserved 2D textures on Metal's sparse textures). nBodyGravity found that geometry shaders did not exist (now emulated; `samples/geometry` checks them), and that a pipeline may name a depth format and then run in a pass with no depth target. Multithreading found that the device and command lists stopped at `ID3D12Device4` and `ID3D12GraphicsCommandList4`, that `CheckFeatureSupport` knew only the first four option sets, and that Metal refused to draw with a constant buffer smaller than the 64 KiB the converter declares for one a shader indexes dynamically.

## Build and run

On Linux, make the shaders (`compile-shaders.py <dxc> <Samples/Desktop> <folder>`), then copy the
checkout of the sample and the shader folder to the Mac:

```sh
cmake -S . -B build -G Ninja \
    -DME_DXSAMPLES_DIR=<Samples/Desktop> -DME_DXSAMPLES_SHADERS=<shader folder> \
    -DME_DIRECTXMATH_DIR=<DirectXMath>/Inc
cmake --build build --target dx_D3D12ExecuteIndirect
build/ports/dxsamples/D3D12ExecuteIndirect/D3D12ExecuteIndirect -frames 60 -capture frame.png
```
