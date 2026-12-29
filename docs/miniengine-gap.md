# MiniEngine gap list

Phase 5 target: MiniEngine from Microsoft's DirectX-Graphics-Samples (MIT licence, commit f07dd94
of 1 December 2026), the `MiniEngine/Core` library and the `ModelViewer` sample. The source is kept
outside this repository and is not copied into it. This list comes from reading it: the D3D12
calls it makes, the HLSL features its shaders use, and the Windows-only code around them.
Counts are files that use a feature, not call sites.

## Shaders

MiniEngine compiles with shader model 6.0 to 6.2, so the shaders are DXIL and the existing path
applies. About 150 shader files.

| Feature in the shaders | Files | State here |
|------------------------|-------|------------|
| `RWTexture2D` | 49 | done (compute); typed UAV formats need checking per shader |
| `Buffer<T>` | 33 | done |
| `groupshared` | 32 | untested here; SPIRV-Cross should handle it |
| `SampleLevel`, `SampleGrad`, `SampleBias` | 26 | untested here |
| `ByteAddressBuffer` | 19 | done |
| `f16tof32`, `f32tof16` | 13 | untested here |
| `Gather` | 12 | untested here |
| `RWStructuredBuffer` | 11 | done |
| `InterlockedAdd`, `Max`, `Or` | 7 | untested here |
| `IncrementCounter`, `DecrementCounter` (UAV counters) | 5 | done (compute) |
| `Texture2DArray`, `RWTexture2DArray` | 5 | done |
| `countbits`, `firstbithigh`, `firstbitlow` | 4 | untested here |
| `discard` | 4 | untested here |
| `Texture2DMS` | 1 | done; that shader reads a depth buffer, see the note below |
| `SV_InstanceID` | 2 | untested here |

No 3D textures, 1D textures, cube maps, wave operations, comparison sampling or append buffers.

Depth buffers: a `D32_FLOAT` texture can be read through an `R32_FLOAT` view. MiniEngine creates
its depth buffers and 8-bit color buffers with typeless formats, which work for `R32`, `R16`,
`R8G8B8A8` and `B8G8R8A8`. Its main depth buffer is 32-bit without stencil. Still missing: reading
the depth or stencil of a depth-stencil texture, and sRGB render target views.

## Device and command list calls

62 of the 81 distinct calls it makes are implemented (57 when this list was written, then the five below were done). The rest:

Accepted but doing nothing, which is the dangerous kind because nothing reports it:
- `CopyDescriptors`, `CopyDescriptorsSimple`: done in 7105115. Was **blocking.** The dynamic descriptor heap copies
  every descriptor into a shader-visible heap before drawing. As a no-op, every table is empty.
- `CopyResource` and `ClearUnorderedAccessViewUint` and `Float`: done in 7105115 and the commit after it.
- `ResolveQueryData`, `BeginQuery`, `EndQuery`, `SetPredication`: done in 2f26b80 (predication only
  warns); timestamps were measured later, with `GetClockCalibration`.
- `ExecuteIndirect` with `CreateCommandSignature`: done for one draw or dispatch argument, which is
  what MiniEngine uses.

Refused:
- `CreateQueryHeap` for anything but timestamps
- (`CreateHeap` and `CreatePlacedResource` are done)
- `SetStablePowerState` (`ResizeBuffers` is done)

## Windows-only code

MiniEngine is a Win32 application: `WinMain`, `HWND`, WRL `ComPtr`, `d3dx12.h`, DirectXMath,
a DDS loader that uses Windows file APIs, and `ID3D12InfoQueue` / DXGI debug interfaces in the
debug path. A Mac build needs a small platform layer (window and input through the existing
window helper, `ComPtr` from a header, `InfoQueue` calls compiled out). That is host code, not
engine code, and lives with the port.

## Order of work

1. `CopyDescriptors` and `CopyDescriptorsSimple`, then `CopyResource`: without them nothing draws.
2. `ClearUnorderedAccessView*`.
3. Query heaps (timestamps measured since), `SetPredication` accepted, `ResizeBuffers`.
4. UAV counters, `Texture2DMS` reads and typeless formats (done).
5. `CreateCommandSignature` and `ExecuteIndirect` (done).
6. Placed resources and heaps (done).
7. The platform layer (done: `ports/miniengine` builds and starts), then the renderer itself.
   `shadercheck` reports all 177 shaders converting and compiling. The viewer renders
   the Sponza scene. Still open: comparing the image with Windows and the glTF model
   path.
