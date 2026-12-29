# Roadmap

Plan for taking Metal Engine from a device handle to something a program can ship on. Phases run in order. Each phase has an exit test, so "done" is never a feeling.

## Phase 0: Foundations (done)

Rules, MIT licence, CMake scaffold, Mac build and sync script, `D3D12CreateDevice` returning a COM device on the Metal GPU, DirectX-Headers fetched at a pinned tag.

Exit test: unit tests pass on Linux and on the Mac, and the GPU test prints the Metal device. Met.

## Phase 1: DXGI and presentation (done, apart from ResizeBuffers and outputs)

Goal: a program can enumerate adapters and get a swapchain on a Mac window.

- Our own DXGI interface declarations, written from Microsoft's public documentation. Method order is part of the ABI, so a layout test checks it against an independent reference that never enters the repo. Result recorded in `docs/third-party.md`.
- `CreateDXGIFactory1` and `CreateDXGIFactory2`; `IDXGIFactory` through the 4/6 generation, `IDXGIAdapter1` over every Metal device, minimal `IDXGIOutput`.
- `D3D12CreateDevice` accepts an adapter we created.
- Swapchain (`IDXGISwapChain1` and `IDXGISwapChain3`) over `CAMetalLayer`, with back buffers as D3D12 resources, `Present`, `GetCurrentBackBufferIndex`, resize.
- Window handle decision (open): there is no `HWND` on macOS. Either the port hands us an `NSView` through the same parameter, or the engine ships a tiny window helper.

Exit test: a program lists adapters, creates a swapchain and presents cleared frames. The Mac is headless, so the test renders offscreen, writes a PNG, and the image is copied back for inspection.

## Phase 2: Commands and synchronization (done for clears; resource barriers and bundles come with later phases)

Goal: record work, submit it, and know when the GPU finished.

- Command queue (direct, compute, copy), command allocator, graphics command list with `Close` and `Reset`, `ExecuteCommandLists`.
- Fences on `MTLSharedEvent`, `Signal`, `Wait`, `SetEventOnCompletion`, with the Windows event handle replaced by a portable event object that programs can wait on.
- Present synchronized to the queue.
- Debug validation basics: wrong state, closed list reuse, invalid arguments return the D3D12 error codes and are covered by tests.

Exit test: clear a render target and present it every frame with proper frame pacing, no leaks, no hangs on exit.

## Phase 3: Pipeline and shaders (the triangle itself is done)

Goal: draw a triangle with unchanged D3D12 code.

- Root signature: done (Microsoft's serialized form is written and read, with both deserializers); 1.2 and the from-library deserializer remain.
- Shader path: DXC compiles HLSL to DXIL at development time; at runtime dxil-spirv converts DXIL to SPIR-V and SPIRV-Cross converts that to Metal Shading Language, which Metal compiles. Both are permissively licensed and transplanted into the repository (`transplant-plan.md`).
- Graphics pipeline state: input layout to vertex descriptor, blend, rasterizer, depth, render target formats, DXGI format to Metal pixel format table.
- Render target and depth views, viewport and scissor, `DrawInstanced`, `DrawIndexedInstanced`, vertex and index buffers.
- Resource barriers recorded and validated, mostly translated to hazard tracking.

Exit test: the HelloTriangle sample from Microsoft's open DirectX-Graphics-Samples (licence verified before use) runs on the Mac. Only the platform glue changes (window creation, file paths); the D3D12 calls are untouched. Output matches the Windows reference image.

## Phase 4: Resources and binding

The full feature list, with Metal mappings and priorities, is in `coverage.md`.

Goal: real scenes: textures, constant data, many descriptors.

- Committed, placed and reserved resources; upload, default and readback heaps mapped to Metal storage modes (unified memory on Apple silicon simplifies this).
- Descriptor heaps and tables translated to argument buffers: CBV, SRV, UAV, samplers, root descriptors and root constants, static samplers.
- Textures: all common formats, mip chains, arrays, cube maps, `CopyTextureRegion`, `GetCopyableFootprints`, upload of subresources.
- Depth and stencil, multisampling, render target clears and copies.
- Residency and memory budget calls behave sanely (`MakeResident`, `Evict`, query of budget).
- Compute pipelines and dispatch, UAV barriers.
- Bundles (secondary command lists).

Exit tests: Microsoft's HelloConstBuffers (done, `samples/constbuffer`), HelloTexture (done, `samples/texture`), depth and indexed draws (done, `samples/depth`), a compute sample (done, `samples/compute`), blending (done, `samples/blend`), stencil (done, `samples/stencil`), multisampling (done, `samples/msaa`) and HelloBundles (done, `samples/bundles`, byte-identical to the triangle on the Mac) produce correct output. A coverage table lists every device method as supported, partial or missing.

## Phase 5: Real renderer and public release

Goal: a real renderer running correctly.

- One well-known open D3D12 renderer (candidate: MiniEngine from DirectX-Graphics-Samples, licence verified) runs correctly: no corruption, stable frame times, clean shutdown.
- `ExecuteIndirect` and the other features that renderer needs.
- Benchmark against the same scene where a comparison is possible, with method published.
- Clean documentation: build guide, integration guide for another build system, coverage table, known deviations, security notes.
- CI on the public repo including a macOS runner, packaged release (headers, library, CMake package).
- Repository published.

Exit test: a stranger can clone, build and run the renderer on a Mac from the documentation alone.

## Phase 6: Hardening and performance

- Fuzzing of the DXIL and root signature parsers; sanitizer runs of the whole suite.
- Debug-layer-style validation switchable at runtime; GPU capture hooks so developers can use Xcode's Metal tools. Done: `EnableDebugLayer` turns on Metal's validation, `SetName` and PIX markers reach Xcode's tools, `ME_BeginGpuCapture` records a trace. Done: the layer's own checks report to `ID3D12InfoQueue` (creation arguments, command list use, draw-time state, descriptors and resource states, listed in docs/deviations.md); not done: GPU-based validation and checks of what a descriptor table holds.
- Profiling pass on the translation overhead: command encoding, argument buffer updates, shader pipeline cache, async pipeline compilation.
- Golden-image regression tests for all samples. Done for the 12 samples that draw a picture (`tests/golden`, `tools/compare-images.py`); the MiniEngine viewer is not covered because its source stays outside the repository.

## Phase 7: Later features

Built as programs need them.

- Mesh and amplification shaders, ray tracing (DXR onto Metal ray tracing, the hardest item), tiled and sparse resources, enhanced barriers, work graphs, shader model 6.6 dynamic resources, video and other rarely used interfaces.
- Anti-cheat and platform services stay a matter between the developer and the vendor; the engine never interferes with them.

## Quality track (every phase)

- Portable code lives in `src/core/` and is tested on Linux; Metal code is tested on the Mac.
- Each feature ships with unit tests, a GPU test where it touches Metal, and a deviation entry when behavior differs from Windows.
- Mutation check after each test round (a deliberate change to the code must make a test fail).
- One gate script before every commit.
- Conformance samples run unchanged on every release.

## Risks

| Risk | Effect | Response |
|------|--------|----------|
| The DXIL conversion falls short on real shaders | Shader path blocked or must be extended by hand | Test against many shaders early; the translator sits behind one interface, so Apple's converter or our own can replace it |
| Resource binding does not map cleanly | Phase 4 slips by months | Prototype descriptor heap to argument buffer in phase 2 alongside fences |
| Behavior differences from Windows cause subtle bugs | Ported programs render wrongly | Deviation list, strict validation, golden-image tests |
