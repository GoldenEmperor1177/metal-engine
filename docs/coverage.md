# Coverage checklist

Everything a D3D12 title can ask of the layer, so that nothing is discovered late. Method-level counts are in `coverage-methods.md`, generated from the headers. This file covers features: what each one needs, how it is expected to map onto Metal, and when it is wanted.

Priority:
- P0: needed for a real open-source renderer running correctly.
- P1: needed by most shipping titles.
- P2: used by many large titles, specialised, or hard.
- P3: stretch, or an explicit decision to leave out.

Status: done, partial, todo, not planned. Anything marked "on feat/triangle" is built but waits for the shader transplant described in `transplant-plan.md` before it reaches `main`.

Mapping notes are design intentions. Where a Metal capability is not certain, the note says "check", and the first task for that row is to confirm it on the Mac.

## 1. Device, adapter and feature queries

| Item | Metal mapping and notes | Priority | Status |
|------|-------------------------|----------|--------|
| `D3D12CreateDevice` with adapter, minimum feature level | Metal device from the adapter | P0 | done |
| `ID3D12Device1` to `ID3D12Device16` interfaces | One object answers all versions that are implemented | P1 | partial: 1 to 4 done; 5 to 10 answer, and the resource calls of 8 and 10 work (sampler feedback, ray tracing, meta commands and protected sessions refuse) |
| `CheckFeatureSupport`: `D3D12_OPTIONS` through `OPTIONS21`, `FEATURE_LEVELS`, `SHADER_MODEL`, `ROOT_SIGNATURE`, `ARCHITECTURE`/`ARCHITECTURE1` (UMA, cache coherent UMA true), `FORMAT_SUPPORT`, `FORMAT_INFO`, `MULTISAMPLE_QUALITY_LEVELS`, `GPU_VIRTUAL_ADDRESS_SUPPORT`, `EXISTING_HEAPS`, `COMMAND_QUEUE_PRIORITY`, `SERIALIZATION`, `CROSS_NODE`, `D3D12_OPTIONS_x` tiers | Fill from Metal device and GPU family queries; honest tiers, never optimistic. This decides which paths a title takes. | P0 | partial |
| Reported feature level and shader model | 12_0 with SM 6.x as far as the translators support; raise only when tests back it | P0 | partial |
| Node count and multi-adapter | Single node. Linked adapters not planned. | P3 | done |
| `GetDeviceRemovedReason`, removal detection | Metal command buffer errors map to device removed or hung codes | P1 | done |
| Adapter LUID, `EnumAdapterByLuid` | Metal registry ID | P0 | done |
| Debug layer: `D3D12GetDebugInterface`, `ID3D12Debug` 1 to 7, `ID3D12InfoQueue`, `ID3D12DebugDevice`, GPU-based validation | `ID3D12Debug::EnableDebugLayer` turns on Metal's API validation; the layer's own checks report to `ID3D12InfoQueue` (creation arguments, list use, draw state, descriptors, resource states); GPU-based validation is not done | P1 | partial |
| DRED and breadcrumbs (`ID3D12DeviceRemovedExtendedData*`) | Record last markers per queue; report on removal | P2 | partial: the settings, the data interfaces and the device state (hung once the device was removed) work; there are no breadcrumb or page fault records, so the lists are empty |
| `D3D12GetInterface`, `ID3D12SDKConfiguration`, `ID3D12DeviceFactory`, Agility SDK version exports | Accept and report a version | P2 | partial: `D3D12GetInterface` offers the debug interface, the SDK configuration (`1` too) and a device factory, which take the version and flags and make devices as `D3D12CreateDevice` does; the tools and removed-device data interfaces are not offered, and the `D3D12SDKVersion` exports are the program's own |
| `D3D12EnableExperimentalFeatures`, `D3D12_FEATURE_*` experimental | Reject unknown | P3 | done: enabling none succeeds, any feature is refused with `E_NOINTERFACE` |
| Device lifetime: `SetStablePowerState`, `Evict`, `MakeResident`, `SetBackgroundProcessingMode`, `ShaderCacheControl`, `CreateCommandQueue1`, `CreateLifetimeTracker`, `CreateShaderCacheSession`, `ID3D12Device::SetName` | Accepted or mapped to residency sets; the shader cache session is in memory | P1 | partial |
| Pipeline libraries: `ID3D12PipelineLibrary` 1, 2, `CreatePipelineLibrary` | `MTLBinaryArchive` for compiled pipelines to avoid hitches | P1 | partial: `ID3D12PipelineLibrary` and `1` keep names and check descriptions; a load compiles again (Metal's shader cache helps). Open: binary archives |
| `D3D12SerializeRootSignature`, `D3D12SerializeVersionedRootSignature`, `D3D12CreateRootSignatureDeserializer`, `D3D12CreateVersionedRootSignatureDeserializer` | Microsoft's serialized form written and read; deserializers (1.0 and 1.1) | P1 | done |

## 2. DXGI and presentation

| Item | Metal mapping and notes | Priority | Status |
|------|-------------------------|----------|--------|
| `CreateDXGIFactory`, `1`, `2`; factory interfaces 1 to 7 | One factory object | P0 | partial |
| `IDXGIFactory6::EnumAdapterByGpuPreference`, `IDXGIFactory5::CheckFeatureSupport` (tearing) | Preference by Metal low-power flag | P1 | done |
| Adapter 1 to 4 descriptions, `QueryVideoMemoryInfo`, `SetVideoMemoryReservation`, budget change events | `recommendedMaxWorkingSetSize` and current allocated size. Done: `QueryVideoMemoryInfo` (budget, usage, half of the budget available for reservation), `SetVideoMemoryReservation` per GPU, budget notification registration (never signaled: the budget does not change) | P1 | partial |
| Outputs: `EnumOutputs`, `IDXGIOutput` 1 to 6, `GetDesc`, `GetDisplayModeList`, `FindClosestMatchingMode`, `WaitForVBlank`, HDR descriptor | `NSScreen` and display mode queries. The Mac must be headless-safe: report one virtual output when no display exists. | P1 | partial: one output per display with its description and mode list, `FindClosestMatchingMode`; gamma, vertical blank waits and duplication are refused |
| Swap chain creation: `CreateSwapChain`, `ForHwnd`, flip effects, 2 to 16 buffers | `CAMetalLayer` plus copy into the drawable | P0 | done |
| `Present`, `Present1`, sync interval, `DXGI_PRESENT_*` flags, `ALLOW_TEARING` | Layer `displaySyncEnabled`, drawable presentation timing | P0 | partial |
| `ResizeBuffers`, `ResizeBuffers1`, `ResizeTarget`, window resize events | Recreate buffers and layer size; handle Retina scale | P0 | partial |
| Frame latency: `SetMaximumFrameLatency`, `GetFrameLatencyWaitableObject` | `CAMetalLayer.maximumDrawableCount` and an event | P1 | done |
| Fullscreen: `SetFullscreenState`, `GetFullscreenState`, borderless | `NSWindow` toggle through the window helper | P2 | todo |
| HDR and color space: `SetColorSpace1`, `CheckColorSpaceSupport`, `SetHDRMetaData`, scRGB and HDR10 formats | EDR through `CAMetalLayer` extended range | P2 | partial |
| Frame statistics, `GetLastPresentCount`, `GetFrameStatistics` | Present handlers with timestamps | P2 | partial |
| `MakeWindowAssociation` (Alt-Enter) | Accept and store | P1 | done |
| Window helper: offscreen window, wrap `NSView`, resizing, DPI | `ME_CreateOffscreenWindow`, `ME_RegisterNativeView`; add resize and display change callbacks | P0 | partial |
| DXGI format table: every `DXGI_FORMAT` mapped to a Metal pixel and vertex format, with support flags | One table used by resources, views, swap chains and `CheckFeatureSupport` | P0 | partial |
| Stereo, overlays, composition, rotation, matrix transforms, `CoreWindow` swap chains | Not meaningful on macOS | P3 | not planned |
| `IDXGIDebug`, `IDXGIInfoQueue`, `DXGIGetDebugInterface1` | Share the validation message queue | P2 | done: the live object report is empty and the queue keeps the messages a program adds; filters are accepted and do nothing |
| Desktop duplication, `IDXGIOutputDuplication` | Not planned | P3 | not planned |

## 3. Queues and synchronization

| Item | Metal mapping and notes | Priority | Status |
|------|-------------------------|----------|--------|
| Direct, compute and copy queues | `MTLCommandQueue` per D3D12 queue; copy and compute on separate queues for overlap | P0 | partial |
| `ExecuteCommandLists`, ordering, closed-list validation | One command buffer per call | P0 | partial |
| Fences: create, `Signal`, `Wait`, `SetEventOnCompletion`, `GetCompletedValue`, multiple waiters | `MTLSharedEvent`, listeners | P0 | done |
| Queue `Signal` and `Wait` across queues | Shared events between command buffers | P0 | done |
| Shared fences, `ID3D12Fence1`, fence flags (shared, cross adapter) | In-process only | P2 | done: `ID3D12Fence1` and its flags answer; `CreateSharedHandle` and `OpenSharedHandle` are refused |
| Event objects for the CPU side (`CreateEvent`, `WaitForSingleObject`, `WaitForMultipleObjects`) | `ME_` helper functions; add multi-wait | P0 | partial |
| Queue priorities and global realtime | Accept | P2 | done: any priority is accepted and changes nothing |
| `GetTimestampFrequency`, `GetClockCalibration` | Fixed 1 GHz timestamps through counter sample buffers; calibrate CPU against GPU. Done: both, measured in nanoseconds on the steady clock; see `deviations.md` for what a timestamp means | P1 | done |
| PIX markers: `BeginEvent`, `EndEvent`, `SetMarker`, `ID3D12DebugCommandQueue` | Metal debug groups on the command buffer, between encoders; queue markers are not passed on | P1 | partial |
| Allocator and list lifetime tracking | Keep resources alive until the GPU finishes with the command buffer | P0 | partial |
| Multi-threaded recording and free-threaded device | Per-list state; locks only on shared tables | P1 | done (thread sanitizer test) |
| Tile mappings: `UpdateTileMappings`, `CopyTileMappings` | Sparse heaps and `MTLHeap` mapping. Done: `UpdateTileMappings` on reserved 2D textures (map, unmap, skip, boxes, the packed mips). `CopyTileMappings` copies which tiles are mapped. Open: the heap and offsets are ignored, so tiles cannot share memory | P2 | partial |
| Video queues | Not planned | P3 | not planned |

## 4. Command lists

Every method of `ID3D12GraphicsCommandList` through version 10, plus bundles. Method states are in `coverage-methods.md`.

| Group | Methods and notes | Priority | Status |
|-------|-------------------|----------|--------|
| Lifetime | `Close`, `Reset`, `ClearState`; list types direct, compute, copy, bundle | P0 | partial |
| Pipeline state | `SetPipelineState`, `SetPipelineState1` (state objects), `SetGraphicsRootSignature`, `SetComputeRootSignature` | P0 | partial |
| Descriptors | `SetDescriptorHeaps`, `SetGraphicsRootDescriptorTable`, root CBV for graphics are done; `SetComputeRootSignature`, `SetComputeRootDescriptorTable` and the compute root CBV are done; root `32BitConstant(s)` and root SRV and UAV views are done (SRV and UAV are buffers only, UAV for compute) | P0 | partial |
| Input assembler | `IASetPrimitiveTopology` (all list, strip, adjacency, patch topologies), `IASetVertexBuffers`, `IASetIndexBuffer` (16 and 32 bit, strip cut) | P0 | partial |
| Output merger | `OMSetRenderTargets` with DSV, `OMSetBlendFactor`, `OMSetStencilRef`, `OMSetDepthBounds`, `OMSetFrontAndBackStencilRef` | P0 | partial |
| Rasterizer | `RSSetViewports` (multiple), `RSSetScissorRects` (multiple), `RSSetShadingRate`, `RSSetShadingRateImage`, `SetSamplePositions`, `SetViewInstanceMask` | P0 | partial |
| Draw | `DrawInstanced`, `DrawIndexedInstanced`, `Dispatch`, `ExecuteIndirect`, `DispatchMesh`, `DispatchRays`, `DispatchGraph` | P0 | partial |
| Clears | `ClearRenderTargetView` (with rectangles), `ClearDepthStencilView`, `ClearUnorderedAccessViewUint`, `ClearUnorderedAccessViewFloat`, `DiscardResource`. Done: both unordered access clears, on raw, structured and 32-bit-component typed buffers and on 2D and array textures, with rectangles on textures; render target and depth stencil clears, whole or by rectangle; open: the rest | P0 | partial |
| Copies | `CopyBufferRegion`, `CopyTextureRegion` (buffer to texture, texture to buffer, texture to texture, with footprints), `CopyResource`, `CopyTiles`, `AtomicCopyBufferUINT`, `AtomicCopyBufferUINT64`. Done: buffer to texture and texture to buffer (whole subresource or a box, 2D, single sample, same format, the D3D12 pitch and offset rules); `CopyResource` and texture to texture copies (whole resource or a box, same format and sample count) are done; open: the others | P0 | partial |
| Resolves | `ResolveSubresource`, `ResolveSubresourceRegion` (with modes) Done: `ResolveSubresource` for single-subresource color textures. Open: regions and modes. | P1 | partial |
| Barriers | `ResourceBarrier` (transition, UAV, aliasing, split), enhanced `Barrier`. `ResourceBarrier` of every kind is accepted and needs no work: Metal tracks hazards for the resources made here and orders dispatches in one list. Open: state validation for a debug layer, aliasing barriers with placed resources, enhanced `Barrier` | P0 | partial |
| Queries | `BeginQuery`, `EndQuery`, `ResolveQueryData`, `SetPredication` | P1 | partial: timestamps, occlusion and predication of draws and dispatches |
| Render passes | `BeginRenderPass`, `EndRenderPass` with load, store, resolve ops | P1 | done (no depth resolve) |
| Bundles | `ExecuteBundle`. Done: a closed bundle runs on a direct list by replaying its recorded commands, with `samples/bundles` on the Mac. Open: bundle rules (a bundle may not clear, copy or set targets) are not enforced, and state a bundle inherits comes from the bundle's own recording. | P1 | partial |
| Stream output | `SOSetTargets` | P3 | done: from a vertex, geometry or domain shader, streams 0 to 3 (1 to 3 as point lists, any of them rasterized), to up to four buffers, with the filled sizes read and updated, and the primitives drawn as well when stream 0 is rasterized; vertex and geometry shaders checked against real Direct3D 12 in `samples/streamout`, the domain shader, in the triangle, quad and isoline domains and as points (`samples/tessstream`), on Metal only; predicated draws that stream out are skipped or run whole by the CPU. A mesh pipeline has no stream output in Direct3D 12 |
| Markers | `SetMarker`, `BeginEvent`, `EndEvent` | P1 | done |
| Immediate writes | `WriteBufferImmediate` | P2 | done |
| Ray tracing | `BuildRaytracingAccelerationStructure`, `CopyRaytracingAccelerationStructure`, `EmitRaytracingAccelerationStructurePostbuildInfo`, `SetPipelineState1`, `DispatchRays` | P2 | done: bottom level (triangles or boxes, with the geometry's own transform) and top level builds, instances as an array or as pointers, update in place, clone, compact and serialize and deserialize copies, current, compacted and serialization sizes; `samples/inlineray` and `samples/rayextras`. Open: the tools' visualization format |
| Work graphs and meta commands | `SetProgram`, `InitializeMetaCommand`, `ExecuteMetaCommand` | P3 | not planned |

## 5. Resources, heaps and memory

| Item | Metal mapping and notes | Priority | Status |
|------|-------------------------|----------|--------|
| `CreateCommittedResource` 1 to 3 | Buffers done; 2D textures in default heaps with a mip chain done (arrays and cube faces done, up to 2048 layers; a multisampled array is made, and its SRV, RTV and DSV views work; unchecked on real hardware); the unordered access flag works on single-sample color textures | P0 | partial |
| `CreatePlacedResource` 1 and 2, `CreateHeap`, `OpenExistingHeapFromAddress` | `MTLHeap` with placement and aliasing. Done: `CreateHeap` and `CreatePlacedResource` for default, upload and readback heaps; open: version 2 and `OpenExistingHeapFromAddress` | P0 | partial |
| `CreateReservedResource` 1 and 2 (tiled) | Sparse textures and buffers. Done: 2D textures with one array slice, on a 64 KiB page (`TiledResourcesTier` 1); `GetResourceTiling`. A reserved buffer is backed in full. Open: 3D textures and arrays | P2 | partial |
| Heap types: default, upload, readback, custom (page property, pool L0 and L1) | All shared storage on Apple silicon; honor write-combine intent where useful | P0 | partial |
| Heap flags: shared, deny classes, allow all, create not resident, CPU visible | Accept; classes affect placement only | P1 | done (shared and protected report unsupported) |
| Resource flags: render target, depth stencil, UAV, deny shader resource, cross adapter, simultaneous access | Metal texture usage flags | P0 | partial |
| Dimensions and layouts: buffer, texture 1D, 2D, 3D, arrays, mips, row-major, 64 KB swizzle, standard swizzle | Metal textures are opaque, so layout questions are answered by `GetCopyableFootprints`. Done: 1D (and arrays of them), 2D, 3D (mips halve the depth), 3D render targets; open: 1D render targets, depth or multisampled 1D and 3D | P0 | partial |
| Texture formats: typeless and reinterpretation, sRGB, depth and stencil (D24S8 has no Metal equivalent on Apple GPUs, use D32S8), packed formats, BC1 to BC7, planar | Format table in section 2; castable formats through texture views | P0 | partial |
| Multisampling: 2, 4, 8 samples, quality levels, resolve | Metal sample counts 1, 2, 4, 8 Done: creation, pipelines, resolve, alpha to coverage and the quality-level query. Reading single samples in shaders done. Open: copying into them from buffers. | P1 | partial |
| Resource states and the barrier model | Metal hazard tracking for tracked heaps; explicit fences and barriers for untracked; state validation in the debug layer | P0 | partial |
| Mapping: `Map`, `Unmap`, ranges, persistent maps, `WriteToSubresource`, `ReadFromSubresource`, `GetHeapProperties` | Buffers done (`WriteToSubresource` and `ReadFromSubresource` on buffers, `GetHeapProperties` on committed and placed resources); textures through custom heaps and managed copies open | P0 | partial |
| `GetCopyableFootprints`, `GetResourceAllocationInfo` 1 and 2, `GetResourceTiling`, `GetCustomHeapProperties` | Compute D3D12 row pitches and alignments (256 byte row pitch, 512 byte placement); done for buffers and 1D, 2D and 3D textures; `GetResourceAllocationInfo` done | P0 | partial |
| GPU virtual addresses: `GetGPUVirtualAddress`, address use in root descriptors and in shaders | `MTLBuffer.gpuAddress` with residency declared per pass | P0 | partial |
| Residency: `MakeResident`, `Evict`, `EnqueueMakeResident`, budget | Counted residency per object, as in D3D12 (done: `MakeResident`, `Evict`); unified memory pages nothing out. `EnqueueMakeResident` and residency priorities come with the newer device interfaces | P1 | partial |
| Buffer uses: constant buffers (256 byte alignment), structured, raw (byte address), typed, UAV counters, append and consume | Constant buffers done; structured, raw and typed UAV and SRV buffers done; counters done for structured UAVs in compute (append and consume use them, untested) | P0 | partial |
| Aliasing barriers and `D3D12_RESOURCE_BARRIER_TYPE_ALIASING` | `makeAliasable` on heap resources | P1 | partial |
| Shared handles, cross-adapter and cross-process sharing | Not planned | P3 | not planned |
| Protected resource sessions | Not planned | P3 | not planned |
| Query heaps: occlusion, binary occlusion, timestamp, pipeline statistics, stream output statistics (all four streams work) | Visibility result buffers, counter sample buffers (check support per GPU). Timestamp and occlusion heaps work; pipeline statistics heaps are made and resolve as zeros; video decode is refused | P1 | partial |
| Command signatures and indirect argument buffers | Indirect command buffers | P1 | partial |

## 6. Descriptors and binding

| Item | Metal mapping and notes | Priority | Status |
|------|-------------------------|----------|--------|
| Descriptor heaps: CBV/SRV/UAV, sampler, RTV, DSV; shader-visible or not | Slots are kept CPU-side; GPU handles point into shader-visible heaps and are checked against the heaps set on the list. Argument buffers come with bindless. | P0 | partial |
| Descriptor creation: CBV, SRV, UAV, RTV, DSV, sampler, with null descriptors | CBV, SRV (2D textures, 2D arrays, cube maps and cube arrays), UAV (buffers and 2D textures), sampler and RTV done; a view that does not describe a live buffer range becomes a null descriptor | P0 | partial |
| View descriptions: buffer SRV and UAV (structured, raw, typed), texture 1D, 1D array, 2D, 2D array, 2DMS, 2DMS array, 3D, cube, cube array, mip and slice ranges, plane slice, resource min LOD clamp | Texture views with matching type and ranges. Done: SRVs for 2D, 2D array, cube and cube array; RTVs, DSVs and UAVs of one mip level and one layer (UAVs of a layer range); multisampled shader views done; 1D, 1D array and 3D shader views are done too (an unordered access view of a volume has to cover every depth slice); open: layered rendering into several layers, and 1D or 3D views read through the descriptor heap | P0 | partial |
| Component mapping (swizzle) | `MTLTextureSwizzleChannels` | P1 | done |
| `CopyDescriptors`, `CopyDescriptorsSimple`, increment sizes | Memcpy of argument buffer entries | P0 | done |
| Root signatures 1.0, 1.1, 1.2: tables, root descriptors, root constants, static samplers, flags (deny stages, local root signatures) | Constant buffer tables and root constant buffer views done: register bN is Metal buffer slot 16 + N, and SRV ranges cover textures and structured or raw buffers. SRV ranges and static samplers done (tN is Metal texture slot N; static samplers become constant samplers, or sampler objects bound with the pipeline for MirrorOnce and a LOD bias). Root constants are bound as bytes at the slot of their constant buffer register, with `samples/rootconstants` on the Mac; root SRV and UAV views bind buffers by GPU address. Sampler heaps are done: a sampler table binds Metal sampler states by register, with `samples/samplerheap` on the Mac. | P0 | partial |
| Descriptor and data volatility flags | Used for validation only | P2 | done: accepted, with no effect |
| Bindless: SM 6.6 `ResourceDescriptorHeap[]` and `SamplerDescriptorHeap[]`, unbounded arrays, non-uniform indexing | Argument buffers tier 2 | P1 | partial: textures (2D, arrays, cubes, multisampled, 1D, 1D arrays, 3D), buffers, typed buffers, UAV textures and buffers, CBVs, samplers, bundles, written texture arrays |
| Static samplers and sampler heaps: filters, anisotropy, comparison, address modes, LOD bias and clamp, border colors | Static samplers and sampler heaps (`CreateSampler`) done; heap samplers support every address mode including MirrorOnce, and a border color becomes the nearest of the three Metal has. `MipLODBias` is applied on macOS 26 (`samples/samplerstate`); minimum and maximum filtering are refused. Metal border colors are limited to transparent black, opaque black and opaque white; arbitrary border colors need a documented limit or shader emulation | P0 | partial |
| Min and max reduction filters | Check Metal support; emulate or reject | P2 | partial: a sampler (static or in a heap) that takes the least or greatest texel is made with Metal's reduction mode, which needs macOS 26 and a GPU of the Apple 10 family (M5, A19); anywhere else it is refused. Not run: no such GPU was at hand; `samples/reduction` checks it where it exists |
| Sampler feedback | Not planned | P3 | not planned |

## 7. Pipeline state

| Item | Metal mapping and notes | Priority | Status |
|------|-------------------------|----------|--------|
| Graphics pipeline from `D3D12_GRAPHICS_PIPELINE_STATE_DESC` and from a subobject stream (`CreatePipelineState`) | Both routes fill one internal description | P0 | partial |
| Compute pipelines | `MTLComputePipelineState`. Done for shaders that use constant buffers, textures, static samplers and structured or raw UAV buffers; the thread group size is read from the shader. | P0 | partial |
| Shader stages: VS, PS, CS | See `transplant-plan.md` | P0 | partial |
| Blend: alpha to coverage, independent blend, per-target enable, source and destination factors and ops (color and alpha), color write mask, dual-source blending | Metal color attachment blend state. Done except logic ops; dual-source blending maps to color 0 index 1 and the Source1 factors (unverified on a Mac). | P0 | partial |
| Logic ops | No Metal framebuffer logic op: emulated in the pixel shader | P3 | done: all 16 operations on normalized and integer targets, by framebuffer fetch (`samples/logicops`) |
| Depth: enable, write mask, comparison; stencil: enable, masks, front and back ops, reference | `MTLDepthStencilState`, `setStencilReferenceValue`. Done, including both stencil faces and the stencil reference. | P0 | done |
| Depth bounds test | No Metal equivalent: emulate or reject | P3 | refused: `DepthBoundsTestSupported` is false and a pipeline that enables it fails to build |
| Depth formats: D16, D32, D24S8 (mapped to D32S8), D32S8 | Pixel format table. All four done. | P0 | done |
| Rasterizer: fill (solid, wireframe), cull, winding, depth bias (constant, slope, clamp), depth clip, multisample enable, antialiased lines, forced sample count | `setDepthBias`, `setDepthClipMode`, `setCullMode`, `setFrontFacingWinding`, `setTriangleFillMode` | P0 | partial: all but multisample enable, antialiased lines and forced sample count |
| Conservative rasterization | Apple GPUs have none: widen the triangles in a kernel | P3 | done for triangles with a vertex and a pixel shader (tier 1, `samples/conservative`) |
| Sample mask, sample positions | The mask is applied by the pixel shader (a generated one when the pipeline has none); sample positions are open | P2 | partial |
| Primitive topology types and strip cut value | Restart index fixed at the maximum value in Metal | P0 | partial |
| Input layout: all vertex formats (packed 10:10:10:2, normalized 8 and 16 bit, half, integer), per-instance data with step rate, slots 0 to 15, matrix inputs | Vertex descriptor with dynamic strides; matrices expand to consecutive attributes | P0 | partial |
| System values: vertex id, instance id, base vertex and instance, primitive id, front face, viewport and render target array index, depth and conservative depth outputs, coverage, sample index, barycentrics | Translator work; each one is a checklist item in the shader section | P0 | partial: vertex id, instance id (without the start values), primitive id, front face and position are checked against Direct3D 12 by `samples/sysvalues`; the rest are not checked one by one |
| Render target and depth formats, sample descriptions, node mask | | P0 | partial |
| Stream output | No Metal equivalent: the vertex shader captures its outputs and a compute kernel writes them to the buffers | P3 | done for stream 0: see the commands above |
| Geometry shaders | No Metal stage: the vertex shader captures its output, the geometry shader runs as a compute kernel with a thread per input primitive, and a passthrough vertex shader draws what it emitted. Points, lines and triangles in; points, line strips and triangle strips out. See deviations | P3 | partial |
| Tessellation: hull and domain shaders | The vertex and hull shaders run as compute kernels, Metal's tessellator and the domain shader as a post-tessellation vertex function | P2 | partial: triangle, quad and (on the CPU) isoline domains, integer and fractional spacing, patch values, indexed draws, root signature visibility for both stages; `samples/tessellation` draws instanced patches with per-instance data and a start instance, and its picture matches real Direct3D 12 (compared on the ThinkPad within the usual tolerance). Predicated draws work. Indirect draws wait for the GPU and work. Open: `pow2` spacing, a domain shader that reads `SV_Position` of its control points, buffer views and heap indexing in the vertex and hull shaders |
| Mesh and amplification shaders | Metal object and mesh functions on supported GPUs | P2 | partial: mesh shaders, and amplification shaders, checked against Direct3D 12 by `samples/mesh` |
| Variable rate shading, shading rate images | Rasterization rate maps where they fit | P3 | partial: tier 1 is reported, a draw's rate and a shader's rate are accepted and everything is shaded at the full rate (Direct3D 12 lets a driver shade finer than asked); no tier 2: no shading rate image, no additional rates |
| Rasterizer ordered views | Raster order groups | P2 | done for textures and buffers a pixel shader writes: `samples/rov` folds three overlapping triangles in order; `ROVsSupported` follows the GPU |
| View instancing | Amplification on supported GPUs | P3 | done as tier 1: a draw is made once for each view, with `SV_ViewID` and the view's render target array index read from a buffer; `SetViewInstanceMask` with masking; vertex, geometry and pixel shaders (no tessellation, mesh shader or stream output), no viewport array offsets; `samples/viewinstancing`, checked on Direct3D 12 as well, and `samples/viewgeometry` |
| Cached pipelines, `GetCachedBlob`, pipeline libraries | Binary archives | P1 | partial: the blob and the library hold a key, not compiled code |
| State objects: ray tracing pipelines, collections, work graphs | See section 9 | P2 | partial: ray tracing pipelines, collections and `AddToStateObject` done (see section 9); work graphs not started |

## 8. Shaders

| Item | Notes | Priority | Status |
|------|-------|----------|--------|
| DXIL, shader models 6.0 to 6.8 | Translator coverage grows with test shaders | P0 | partial |
| DXBC, shader models 5.0 and 5.1 | Many shipping D3D12 titles still ship DXBC; converted by dxbc-spirv, then SPIRV-Cross | P1 | partial: vertex, pixel, compute, geometry, hull and domain shaders; 33 samples have a DXBC twin (`tools/gen-dxbc-twins.sh`) that passes on Metal with validation and on real Direct3D 12, and the six that draw a picture match the references. Open: a pixel shader's UAVs (shader model 5 puts them after the render targets), interfaces and class linkage, doubles |
| Resource types in shaders: constant buffers, structured, byte address, typed buffers, textures of all dimensions, samplers, UAVs, groupshared memory | Argument buffer layouts per root signature | P0 | partial |
| Texture operations: sample, sample level, bias, gradient, compare, gather, load, store, query, derivatives | MSL equivalents; gather and compare variants need tests | P0 | partial |
| Atomics: integer, 64-bit, float | Metal support depends on GPU family: query and report | P1 | partial: 32-bit integer done and checked, 64-bit and float not yet |
| Wave and quad operations | SIMD-group functions | P1 | done (checked on the GPU) |
| Precision: 16-bit types, min precision, 64-bit floats (no Metal doubles) | Half floats and 16-bit integers are native in Metal; minimum precision types are taken as 32-bit; doubles are rejected (Metal has none) | P1 | partial: 16-bit arithmetic and the minimum precision types are checked on the GPU by `samples/precision` (`Native16BitShaderOpsSupported` is reported); doubles open |
| Compute: thread groups, barriers, groupshared, derivatives in compute | `threadgroup` memory. Thread groups and dispatch are done; groupshared memory and barriers are untested. | P0 | partial |
| Dynamic resources and descriptor heap indexing (SM 6.6) | Argument buffers. See the bindless row in section 6 | P1 | partial |
| Mesh, amplification, ray tracing shaders, work graphs | See sections 7 and 9 | P2 | partial: mesh and amplification shaders only |
| Shader reflection (`ID3D12ShaderReflection`, RDAT) | Programs mostly reflect offline | P3 | todo |
| Validation of shader input: reject malformed containers cleanly | Done for the first path | P0 | done |
| Pipeline compile cost: asynchronous compile and caching | Metal compile on a worker, binary archives | P1 | done: shader translations and Metal libraries are cached, vertex and pixel shaders build side by side; binary archives not yet |
| Shader compiler (`D3DCompile`, DXC at runtime) | Programs mostly compile offline; not planned | P3 | not planned |

## 9. Ray tracing, indirect and advanced

| Item | Metal mapping and notes | Priority | Status |
|------|-------------------------|----------|--------|
| `ExecuteIndirect`: draw, indexed draw, dispatch, dispatch mesh, constants, vertex and index buffer views, root arguments, count buffer | Indirect command buffers, written by compute when the arguments change. Done: draw, indexed draw, dispatch and mesh dispatch with a count buffer, through Metal indirect calls, and signatures that set root constants and constant buffer views; open: vertex and index buffer views, and root views of shader resources and unordered access | P1 | partial |
| Ray tracing acceleration structures (bottom and top level), build, update, compaction, post-build info | Metal acceleration structures | P2 | done: see the commands above; `GetRaytracingAccelerationStructurePrebuildInfo` returns Metal's sizes rounded to 256 |
| DXR pipelines: shader tables, hit groups, intersection shaders, inline ray queries | Intersection and visible function tables, intersection queries | P2 | done, with `ExecuteIndirect` by waiting for the GPU: inline ray queries in compute and pixel shaders, and `CreateStateObject`, `SetPipelineState1` and `DispatchRays` for pipelines of ray generation, miss, closest-hit, any-hit, intersection and callable shaders, with shader tables, local root constants, root descriptors and descriptor tables, recursion and ray flags, as one compute kernel; `samples/raytracing` checks it. Collections, `EXISTING_COLLECTION` and `AddToStateObject` work. Root signatures inside a library work. |
| Mesh shaders pipelines and `DispatchMesh` | See section 7 | P2 | partial: from a pipeline state stream, direct and by `ExecuteIndirect` (`DISPATCH_MESH`), checked against Direct3D 12 by `samples/mesh` |
| Work graphs | No Metal equivalent | P3 | not planned |
| Enhanced barriers (`Barrier`, layouts, sync and access flags) | Metal tracks hazards itself, so the groups are accepted and nothing is recorded | P2 | done: `EnhancedBarriersSupported` is reported, `Barrier` is accepted, and `CreateCommittedResource3`, `CreatePlacedResource2` and `CreateReservedResource2` take a layout (noted, not used); the validation layer does not follow layouts |
| Opacity micromaps, shader execution reordering, cooperative vectors | Not planned | P3 | not planned |
| DirectML, DirectStorage, video decode and encode | Outside this project | P3 | not planned |

## 10. Platform

| Item | Notes | Priority | Status |
|------|-------|----------|--------|
| Minimum macOS version | Dynamic vertex strides need macOS 14. Decide the floor and record it. | P0 | done: macOS 14; newer interfaces are used behind availability checks (a triangle geometry's transform needs 15) and the library says so once at start if the system is older |
| Apple silicon only, or Intel Macs too | Unified memory assumptions are simpler with Apple silicon only | P0 | done: Apple silicon (GPU family Apple 7, the M1 family, and later). Other GPUs are listed and the library says once that it is not made for them; nothing is tested on them |
| GPU families and capability queries | Feature tiers differ by family; query at device creation | P0 | partial: what a program can ask (raster order, mesh shaders, sparse textures, ray tracing, sample counts, read-write tier) is asked of the GPU at the time; nothing is assumed from the family name |
| Metal limits: argument buffer tiers, texture and sampler counts, buffer sizes, in-flight command buffers, tile memory | Surface in `CheckFeatureSupport` | P1 | todo |
| Unified memory behavior: write-combined upload, cache coherency, large allocations | Documented per heap type | P1 | partial |
| Threading: Metal objects across threads, completion handlers, listener queues | Review once resources exist | P1 | todo |
| Distribution: dylib names and install names for games that load by name, a CMake package, headers, Xcode integration, codesigning, notarization, hardened runtime | Needed before any program can ship with it | P1 | partial: `cmake --install` and `find_package(MetalEngine)`, checked by `tools/package-test.sh`. Open: dylibs, Xcode, signing and notarization |
| Windowing and input glue for ports: window creation, events, file paths, timing | Helper library, not part of the layer | P1 | partial |

## 11. Quality, tools and project

| Item | Notes | Priority | Status |
|------|-------|----------|--------|
| Conformance samples from Microsoft's open sample set: HelloTriangle, HelloConstBuffers, HelloTexture, HelloBundles, HelloWorkGraphs excluded, DynamicIndexing, Multithreading, ExecuteIndirect, MeshShaders, PredicationQueries, nBodyGravity, and MiniEngine | Licence checked before use. MiniEngine, ExecuteIndirect, DynamicIndexing, Multithreading, PredicationQueries, nBodyGravity (geometry shaders and async compute) and Bundles and SmallResources are done (`ports/`), and the others are next | P0 | partial |
| Golden-image tests: render, read back, compare per sample | Image comparison tolerance per sample | P0 | partial |
| Unit tests for portable code on Linux; GPU tests on the Mac | Existing | P0 | done |
| Mutation checks after each test round | Project rule | P0 | todo |
| Fuzzing of container, root signature and command parsing | Once the shader path is vendored | P1 | todo |
| Sanitizer runs (address, undefined, thread) for the whole suite | Mac and Linux | P1 | partial |
| Performance benchmarks with published method | Translation overhead and draw-call throughput | P1 | partial |
| Validation layer tests | Each rule tested both ways | P1 | todo |
| Continuous integration on a Mac runner | Free for a public repository; cost decision while private | P1 | partial |
| Documentation: porting guide, integration guide, deviations, coverage table, security policy | Per section above | P0 | partial |
| Release packaging and versioning | After the first release | P1 | todo |
| Contribution guide, code of conduct, issue templates | Before publication | P1 | todo |
