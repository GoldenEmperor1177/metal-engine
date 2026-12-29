# Deviations from Windows D3D12

Differences in behavior from the Windows runtime. Each entry is removed when it no longer applies.

## D3D12CreateDevice
- A non-null adapter must be one created by this library's DXGI factory; anything else returns `E_INVALIDARG`. A null adapter selects the default Metal device.
- Feature levels up to 12_0 are accepted and 12_1 and above return `DXGI_ERROR_UNSUPPORTED`. The check is permissive: `CheckFeatureSupport` does not answer the feature level query yet.
- `CheckFeatureSupport` answers `D3D12_OPTIONS`, `FORMAT_SUPPORT` and `MULTISAMPLE_QUALITY_LEVELS`; every other query returns `E_NOTIMPL`. The options report resource binding tier 1, resource heap tier 1 and no optional feature except typed UAV loads of the additional formats, which follows the GPU's Metal read-write tier (tier 2 on Apple silicon). Format support describes what this layer accepts, which is less than Windows offers (no multisampled 3D textures, for example). Metal has no read-write access for `R11G11B10_FLOAT`, so loads of it are built: when such a view is bound where a compute shader loads, the shader is converted a second time to unpack and pack the texels itself and the view is bound as `R32_UINT`. That second pipeline is compiled at the first such dispatch, which can be felt as a pause once. Packing gives the same bits as the GPU's own writes. Typed UAV loads of the other optional formats are not reported yet.
- Only `IUnknown`, `ID3D12Object` and `ID3D12Device` are returned by `QueryInterface`.

## ID3D12Device
- Methods that are not implemented return `E_NOTIMPL` when they return an `HRESULT`, and otherwise do nothing. [`coverage-methods.md`](coverage-methods.md) lists the state of every method.
- `SetName`, and `SetPrivateData` with the debug object name GUID, label the Metal buffer, texture or queue behind the object, so Xcode's Metal tools show the name. Names of other objects (pipelines, heaps, command lists) are kept but not passed on. `SetPrivateData`, `SetPrivateDataInterface` and `GetPrivateData` store what a program gives them, on every object and on the device.

## DXGI
- Headers are our own, written from Microsoft's public documentation. They are source compatible with the Windows headers; the binary layout of structures that contain `WCHAR` differs because `WCHAR` follows the platform `wchar_t`.
- `CreateDXGIFactory`, `CreateDXGIFactory1` and `CreateDXGIFactory2` all return the newest factory interface (`IDXGIFactory4`).
- Adapters: one per Metal GPU, the system default first. `VendorId` is Apple's PCI vendor id (0x106B); `DeviceId`, `SubSysId` and `Revision` are zero. The adapter LUID is the Metal registry id.
- Memory: Apple GPUs share system memory. `DedicatedVideoMemory` reports Metal's recommended working set size so engines that size budgets from it get a sensible number; `DedicatedSystemMemory` and `SharedSystemMemory` are zero. `QueryVideoMemoryInfo` reports the same budget and Metal's current allocated size for the local segment, and zero for the non-local segment.
- `EnumOutputs` returns `DXGI_ERROR_NOT_FOUND`: there are no outputs yet.
- `EnumWarpAdapter` and `CreateSoftwareAdapter` report no software adapter.
- DXGI private data and the stereo and occlusion registration calls are not implemented yet.

## Residency and barriers
- `MakeResident` and `Evict` keep a count per object, objects start resident, and an eviction of an object that is not resident changes nothing. Nothing is paged out: Apple GPUs share memory with the CPU and an evicted object keeps its data and stays usable, where D3D12 would make that undefined. A list with an object that is not one of this library's pageable objects, or a null entry, changes nothing and returns `E_INVALIDARG`.
- `SetVideoMemoryReservation` accepts up to half of the working set in the local segment group and refuses more, and the reservation belongs to the GPU, not to the adapter object. Budget change events are remembered and never signaled, since the budget does not change while the program runs.
- `ResourceBarrier` changes nothing on the GPU for any barrier type. Metal tracks hazards for the buffers and textures created here, and dispatches in one list run in order, so transitions and UAV barriers need no work. With the debug layer on, the barriers are checked and mistakes go to the info queue (see Validation and the info queue).

## Copies and unordered access clears

- `CopyDescriptors` and `CopyDescriptorsSimple` copy the descriptor slots. Like every descriptor call
  they trust the handles, as D3D12 does; ranges must not overlap and must stay inside their heaps.
- `CopyResource` needs two resources of the same description (size, format, mips, layers, samples)
  and is ignored otherwise. A texture copy is one copy per subresource. `CopyTextureRegion` between
  textures needs equal formats and sample counts, whole blocks for compressed formats, and a
  multisampled texture can only be copied whole. A copy within one subresource is ignored.
- `ClearUnorderedAccessViewUint` and `Float` run a small compute kernel. A buffer view is cleared
  whole (rectangles are refused) when it is raw or structured, where every dword gets the first
  value, or typed with 32-bit components (R32, R32G32, R32G32B32, R32G32B32A32), where the value
  kind must suit the format. A texture view is cleared over its mip level and layers, or over the
  rectangles. A float clear needs a float or normalized format and an integer clear an integer
  format: D3D12 converts a mismatched value, this layer ignores the call. Buffers of 8 and 16 bit
  components are not cleared yet.

## Swap chains, resizing

- `ResizeBuffers` and `ResizeBuffers1` replace the buffers. They fail with `DXGI_ERROR_INVALID_CALL`
  while the application still holds a buffer from `GetBuffer`, as DXGI does. A size of 0 takes the
  window's size, a count of 0 keeps the count and an unknown format keeps the format.
  `ResizeBuffers1` accepts only the queue the chain was made with. For a macOS view the window's
  size is the view's in pixels, which AppKit expects to be asked for on the main thread.

## Queries and predication

- Only timestamp query heaps are made. Timestamps are measured in nanoseconds, so
  `GetTimestampFrequency` is 1,000,000,000. A timestamp is the later of when the work before it
  ended and when its submission began, so idle time before a submission is not counted. Apple GPUs
  can read their clock only where a batch of work (a render pass, a compute pass or a copy) starts
  or ends, so the work before a timestamp is the batches before it, not each draw or dispatch, and
  a timestamp in the middle of a render pass ends that pass (the pass continues in a new one that
  loads what the first stored; `samples/timedpass` checks the picture and the times). Batches that
  do not depend on each other can overlap, so a timestamp reports the latest end of all the batches
  before it, and never an earlier time than one already reported on the queue. The stretch between
  two timestamps can therefore hold the tail of work recorded before the first. From the first
  timestamp on a queue, every submission on it is timed, which costs nothing measurable in the
  MiniEngine benchmark.
- The readings are written by the CPU as soon as the GPU has finished the submission, and
  `ResolveQueryData` copies them then. A program that waits on a fence signaled after the
  submission, or on the queue being idle, sees the results, as on Windows. GPU work in the same or a
  later submission does not: a shader that reads the resolved buffer sees what was there before.
  A fence signaled on a queue that has timestamps outstanding is signaled by the CPU at that moment.
- `GetClockCalibration` returns the GPU clock and the CPU clock read together, both in nanoseconds.
  The CPU clock is `std::chrono::steady_clock`, which is what `QueryPerformanceCounter` reads in
  the Windows compatibility header of the MiniEngine port, at its frequency of 1,000,000,000.
  On a GPU that cannot read its clock it fails with `E_FAIL` and `ResolveQueryData` gives zeros.
- Occlusion query heaps count with Metal's visibility results: `BeginQuery` and `EndQuery` of
  `OCCLUSION` give the number of samples that passed, and of `BINARY_OCCLUSION` 0 or 1. A render
  pass has one result buffer, so queries from two heaps cannot be open in one pass, and a query
  whose draws span two Metal passes (the layer ends a pass when it has to run compute work or a
  copy) keeps only the count of the last one.
- Pipeline statistics query heaps (`D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS` and `PIPELINE_STATISTICS1`) count, between `BeginQuery` and `EndQuery`, what the arguments of the draws and dispatches say: `IAVertices`, `IAPrimitives` (from the topology), `VSInvocations` (as many as vertices, which is what a GPU without a vertex cache does) and `CSInvocations` (thread groups times the group size). Draws and dispatches whose arguments the GPU writes (`ExecuteIndirect` that does not wait) are not counted. Every other field is zero: Metal has no counters for pixel, hull, domain or geometry invocations or for clipping. Other query heap types (video decode) are refused with `E_NOTIMPL`.
- `SetPredication` skips draws and dispatches: Metal has no predication, so a small compute kernel
  reads the 64-bit value and writes zero arguments for the command, which is then issued as an
  indirect one. That costs a pass break for every predicated draw. Copies, clears, resolves and
  `ExecuteIndirect` are not covered: they run whatever the predicate says.

## Unordered access counters

- Structured buffer views may have a counter, in compute shaders. The counter offset must be a
  multiple of 4096 inside the counter buffer.
- Metal's buffer slots are all taken, so the counter of register uN borrows slot 15-N for the
  dispatch. A shader that also has a buffer view at register u(15-N) is refused.
- A dispatch whose shader uses a counter that is not bound is skipped, with a message. D3D12 leaves
  that undefined.

## Typeless formats and depth views

- Typeless textures are supported for the depth families (`R32`, `R16`, `R24G8`, `R32G8X24`, as
  depth targets) and for `R8G8B8A8`, `B8G8R8A8`, `R32` and `R16` color. Each is stored in one
  concrete format (`R32` color as `R32_FLOAT`, `R16` color as `R16_UNORM`) and every view has to name
  a format. Reading `R32` or `R16` color as integers, or `R16` color as floats, is not supported.
  Other typeless texture formats are refused.
- `D32_FLOAT` depth reads as `R32_FLOAT` and `D16_UNORM` as `R16_UNORM`. The depth and stencil of a
  depth-stencil texture cannot be read by shaders yet.
- A typeless color texture can be read as sRGB. A typeless color texture can also be drawn into through an sRGB render target view (R8G8B8A8 and B8G8R8A8): the pass attaches a Metal texture view in the sRGB format. Clearing through such a view still writes the color unconverted. Unordered access views use the
  concrete format only.
- Read-only depth views bind as depth targets. Clears of a read-only plane through them are ignored;
  whether drawing writes depth follows the pipeline state.

## Indirect execution

- A command signature holds root constants and constant buffer views, then one draw, indexed draw
  or dispatch. Vertex and index buffer views, and root views of shader resources and unordered
  access, are refused with `E_NOTIMPL`. Root arguments need the root signature they are for.
- Root constants a signature sets are bound with the other values of their block as the list had
  them when `ExecuteIndirect` was recorded. A constant buffer view is copied: a compute pass reads
  each command's address, finds the buffer it points into, and copies as many bytes as the bound
  shaders declare for that register into a staging buffer that the draw reads. So a shader that
  reads a constant buffer sees it as it was when that pass ran, and writes to it by the GPU in
  the same frame are seen only if they are ordered before the call.
- Root arguments a signature changes are not restored afterwards. Direct3D 12 leaves them undefined
  after the call too.
- `ExecuteIndirect` issues one Metal indirect call per command up to `MaxCommandCount`. With a count
  buffer a small compute pass first zeroes the arguments past the count, so those calls do nothing.
  A call whose arguments would not fit in the buffer is ignored.

## Heaps and placed resources

- `CreateHeap` makes default, upload and readback heaps; custom heaps are refused. A heap is backed
  by up to two Metal heaps, one for buffers and one for textures, so buffers that overlap share their
  bytes as in D3D12, but a buffer and a texture at the same offset do not share memory (D3D12 leaves
  their contents undefined after an aliasing barrier). A heap that holds both kinds can use up to
  twice its size.
- `GetResourceAllocationInfo` reports whole 64 KiB slots, 4 MiB ones for multisampled textures. The
  4 KiB small-texture alignment is not offered.
- Upload and readback heaps hold buffers only. Aliasing barriers need no work: Metal tracks hazards
  for these heaps. Reserved (tiled) resources are not supported.

## Command recording and execution
- A command list records into a neutral command stream, which is translated to Metal when `ExecuteCommandLists` runs. Lists that are not closed are skipped silently; Windows D3D12 treats this as an error.
- `ResourceBarrier` needs no GPU work, since Metal tracks hazards itself. [`coverage-methods.md`](coverage-methods.md) lists which methods do nothing.
- A new or reset list here draws to the whole target until a viewport and scissor rectangle are set. On Direct3D 12 nothing is drawn until both are.
- Queues of every type run on one Metal queue. `CommandQueue::Wait` and `Signal` map to Metal shared events.

## Windows, events and capture
- The Windows window and event calls do not exist on macOS. `include/metal_engine.h` provides `ME_CreateEvent`, `ME_SetEvent`, `ME_ResetEvent`, `ME_WaitForSingleObject` and `ME_CloseHandle` for `ID3D12Fence::SetEventOnCompletion`, and `ME_CreateOffscreenWindow` and `ME_RegisterNativeView` to produce an `HWND` that `CreateSwapChainForHwnd` accepts. The handle is an integer that the library maps to a `CAMetalLayer`, because the non-Windows `HWND` type is an `int`.
- `ME_SaveBackBufferPNG` writes the most recently presented frame to a PNG file so output can be checked on a machine without a display.

## Swap chains
- Flip swap effects only, 2 to 16 buffers, one sample, no stereo. Formats: R8G8B8A8, B8G8R8A8 (both with sRGB variants), R10G10B10A2 and R16G16B16A16_FLOAT.
- `Present` copies the back buffer into the layer's drawable, then presents it. A sync interval of 0 presents without waiting for the display, and 1 to 4 wait for one refresh, not that many. With an offscreen window nothing is copied or shown; `Present` only waits once three frames are queued.
- Fullscreen, frame statistics and the waitable latency object are not implemented.

## Headers
- `__uuidof` and `IID_PPV_ARGS` do not work with the DirectX-Headers D3D12 headers on non-Windows because they carry the IIDs only in annotations the stubs discard. `include/d3d12.h` adds the declarations from `include/d3d12_uuids.h`, generated by `tools/gen-d3d12-uuids.py`.

## Resource binding
- Buffers: Metal has 31 buffer slots per stage, so they are shared out, in every stage. Vertex buffers use slots 0 to 15 and a constant buffer register `bN` (N below 9) uses slot 16 + N. A shader may read six structured or raw buffers through `tN` (see below). In compute shaders a buffer view of register `uN` (N below 16) uses slot N. An array of buffers or a higher register fails to convert.
- Descriptor tables are read when `ExecuteCommandLists` runs, as D3D12 does. A table set between two draws is read once for the draws that follow it, so changing one of its descriptors between those draws without setting the table again changes what both see.
- A GPU descriptor handle must point into a shader-visible heap that was set on the same list, on a descriptor boundary; any other handle is ignored. A table that runs past the end of its heap stops at the end.
- Root constants, root constant buffer views and root shader resource and unordered access views (buffers only; unordered access views in compute and pixel shaders only) work. Root constants are bound as a constant buffer of the parameter's register, padded to 16 bytes, so the shader's constant buffer must not be larger than the root constants it stands for. Root views are checked by type and register: a call that does not match its parameter is ignored.
- A root signature is limited to 64 DWORDs (a table costs 1, a root descriptor 2, constants their count), as in D3D12; a blob that is damaged, has a value outside an enumeration, or is larger is refused with `E_INVALIDARG`.
- Setting a root signature or descriptor heaps on a list lasts until the list is reset.
- Bundles are replayed, not compiled: `ExecuteBundle` copies the bundle's recorded commands onto the calling list. A bundle's descriptor tables are read when the list that runs it executes. A bundle must set its own root signature, and its own descriptor heaps before it sets tables, as HelloBundles does. Tables the calling list set before `ExecuteBundle` stay bound for the bundle's draws. Only a closed bundle runs, only on a direct list, and a call that breaks this is ignored. The rule that bundles may not clear, copy or set render targets is not checked.

## Pipelines, shaders and buffers
- A damaged or unrepresentable DXIL shader is normally rejected with an error, but some malformations stop the process (the converter treats a type mismatch inside the program as fatal). Memory errors on damaged shaders are tested for and fixed (nine seeds of 3000 damaged shaders, no unsafe outcome under the sanitizers); between 0.2 and 0.7 percent still stop the process on purpose. Shaders should come from DXC.
- Shaders are DXIL or DXBC; see the section on shader model 5.
- Shaders are converted from DXIL to Metal Shading Language when a pipeline is created, with dxil-spirv and SPIRV-Cross, and Metal compiles the result. Conversion failures are reported through `ME_SetLogCallback` and the call returns `E_INVALIDARG`.
- Graphics pipelines need a vertex shader; without a pixel shader they write only depth and stencil. A forced sample count returns `DXGI_ERROR_UNSUPPORTED`: with no target to draw into Metal runs the pixel shader once for each sample, where Direct3D 12 runs it once for each pixel, so the counts a shader makes would be wrong. Matrix vertex inputs are not supported. Multisampling works with 2, 4 and 8 samples where the GPU supports them (`CheckFeatureSupport` reports one quality level); multisampled textures are render or depth targets with one mip level, `ResolveSubresource` resolves them, and shaders read single samples with `Texture2DMS`; copies into them are not supported yet. A shader resource view keeps the texture's format, except that depth textures are read as numbers (see typeless formats below). Comparison sampling of depth textures is untested. The pipeline's sample mask is applied by the pixel shader; a partial mask on a pipeline without one is applied by a generated pixel shader that writes only the coverage (`samples/samplemask`). Dual-source blending works for pixel shaders that write SV_Target0 and SV_Target1 (the second is Metal color 0, index 1) with the Source1 blend factors; a pixel shader whose target 1 is the second source is not also usable as a second render target in the same pipeline, as in D3D12 (`samples/dualsource`). Different stencil read and write masks per face are supported (Metal sets them per face); they come through the pipeline state stream, whose depth stencil description 2 carries them (`samples/stencilfaces`). Alpha to coverage maps to Metal's. Blending, independent blend per target, color write masks and the blend factor (`OMSetBlendFactor`, white until set) are supported; the alpha channel treats color blend factors as their alpha counterparts, as D3D12 does.
- One- and three-dimensional textures are not supported: a shader that uses them fails pipeline creation. A sampler that no static sampler describes is read from a sampler heap at run time. A static sampler that a constant in the shader cannot express (`MirrorOnce` addressing or a `MipLODBias`) is a sampler object bound with the pipeline. `MipLODBias` takes macOS 26; older systems apply none and say so. Minimum and maximum filtering are not supported (no tiled resources tier is reported): `CreateSampler` gives a null descriptor and a pipeline with such a static sampler is refused, both with a message. `CreateSampler` maps an arbitrary border color to the nearest of transparent black, opaque black and opaque white. A sampler table that does not fit the sixteen sampler slots stops at the last one.
- `D3D12SerializeRootSignature` and `D3D12SerializeVersionedRootSignature` write Microsoft's serialized form (version 1.0 or 1.1), so tools read the blobs; `CreateRootSignature` also still accepts this library's older private form. `D3D12CreateRootSignatureDeserializer` and `D3D12CreateVersionedRootSignatureDeserializer` read either form (a 1.0 blob converts to 1.1 with volatile flags). Version 1.2 and `D3D12CreateVersionedRootSignatureDeserializerFromSubobjectInLibrary` are not implemented.
- Vertex strides come from the vertex buffer view at draw time, as in D3D12, using Metal's dynamic attribute strides (macOS 14 or later). Up to sixteen viewports and scissor rectangles are used, chosen by `SV_ViewportArrayIndex`.
- Geometry shaders are emulated, because Metal has no such stage. A predicated draw runs the same steps and draws what the shader emitted with arguments that are zero when the predicate skips it (with stream output the CPU reads the predicate and skips or runs the draw whole). A draw with one runs as three steps that share one scratch buffer (`src/shader/geometry.h`): the vertex shader runs with rasterization off and writes its outputs for every vertex of the draw; the geometry shader runs as a compute kernel, one thread for each input primitive, and writes the vertices and indices of what it emits (a triangle strip becomes triangles, a restart starts a new strip); and a passthrough vertex shader draws those indices with the pipeline's pixel shader. The geometry shader is rewritten at the SPIR-V level, so it reads the vertex shader's outputs from the buffer and `EmitVertex` and `EndPrimitive` become stores. Supported: point, line and triangle input, from point, line and triangle lists and strips; point, line strip and triangle strip output; `SV_PrimitiveID`; constant buffers, root constants and buffer views (root parameters visible to the geometry stage, or to all). Also supported: lines with adjacency (as a list and a strip, `samples/gsextras`), triangles with adjacency as a list, geometry shader instancing (`[instance(n)]`, up to 32, `SV_GSInstanceID`: n threads for every input primitive, so the kernel's output regions are n times as big), and textures and samplers inside the geometry shader (bound to the kernel like the hull and domain stages'). Descriptor heap indexing (shader model 6.6) inside the geometry shader is bound like a compute kernel's (not run on a Mac yet). A triangle strip with adjacency takes its six vertices as the OpenGL 3.2 specification's Table 2.4 gives them, except that an odd triangle starts at its lowest corner, which is what Direct3D 12 does on an Intel GPU (`samples/gsextras` checks one and four triangles, and passes on Direct3D 12 as well). An indexed draw (`DrawIndexedInstanced`) captures one record for each index value, so 16-bit indices always capture 65536 records and 32-bit indices are scanned on the CPU for the largest one when the draw is encoded (the index data must be written by then). Every draw allocates its scratch buffer (4 bytes for each word; up to a gigabyte), and ends the render pass for the kernel, so a frame with many such draws is slow. A pipeline that names a depth format and runs in a pass with no depth target, which D3D12 allows when depth is off, gets a second Metal pipeline without the depth formats.
- Buffers and two-dimensional textures and texture arrays (default heap, optional mip chain, render target flag; up to 2048 layers) can be created through `CreateCommittedResource`; other resources return `E_NOTIMPL`. Shader resource views of arrays, cube maps and cube arrays work, with a layer and mip range; a cube view needs square layers in a multiple of six, and a cube array view starts on a cube boundary. Render target and depth views select one mip level and a range of layers. A view of several layers is a layered render target: the vertex shader picks the layer with `SV_RenderTargetArrayIndex` (counted from the view's first layer), a clear covers every layer of the view, and the pipeline's topology type tells Metal what it draws. A geometry shader choosing the layer is not supported. A range outside the array, or an empty one, becomes a null descriptor. Texture UAVs of arrays work in compute shaders (`RWTexture2DArray`), and `ResourceMinLODClamp` is ignored. Textures live in GPU-private memory and are filled with `CopyTextureRegion`; a copy that breaks the D3D12 alignment or range rules is ignored. Every heap type gives buffers CPU-visible shared memory. GPU virtual addresses are issued by the device and resolved back to buffers when a command list is recorded.
- Draw commands implemented: `DrawInstanced` and `DrawIndexedInstanced` (16 and 32 bit indices). `Dispatch` runs compute pipelines whose shaders use a constant buffer table, structured or raw UAV buffers (register uN is Metal buffer slot N in compute shaders), textures and static samplers; unordered access in graphics shaders is not supported. Typed buffers (`Buffer<T>`, `RWBuffer<T>`) are Metal texture buffers: a typed SRV of register tN is texture slot N and a typed UAV of register uN is texture slot 64 + N. Metal requires the view's byte offset to be a multiple of its texel alignment (16 bytes for 4-byte texels, up to 256 on some GPUs); a view that is not is logged and left unbound. Only formats with a Metal texel format work, which excludes the 3-component 32-bit formats. Two-dimensional texture UAVs work in compute shaders: the texture needs `ALLOW_UNORDERED_ACCESS` and a format Metal can write (an sRGB or block-compressed format makes `CreateCommittedResource` fail), the view is one mip level in the texture's own format, and register uN is Metal texture slot 64 + N (N below 8). Dispatches in one command list run in order and see each other's writes. Depth targets are D32_FLOAT, D16_UNORM, D32_FLOAT_S8X24_UINT and D24_UNORM_S8_UINT textures with a depth view of mip 0. Apple GPUs have no 24-bit depth, so D24 with stencil is stored as D32 with stencil: more precision, but the texture takes more memory and its bit patterns differ from D3D12 if a program reads it back as raw bits. Depth testing, the write mask, the comparison function, the stencil test with both faces, read and write masks, `OMSetStencilRef` and stencil clears work. Instancing step rates beyond the input layout are not implemented.

## Shader model 5 (DXBC)

- A shader from the older FXC compiler (shader model 5.0 and 5.1) is recognised by its container, which holds a `SHDR` or `SHEX` part and no DXIL, and converted by dxbc-spirv to SPIR-V; the rest of the path is the one DXIL shaders take. The same limits on binding slots apply. Vertex, pixel, compute, geometry, hull and domain shaders work; mesh and amplification shaders exist only in shader model 6.
- Each shader is converted on its own, without the stage before it. An input therefore keeps every component of its signature entry, used or not, so that its type is the one the previous stage declares. A stage that writes fewer components than the next one reads (legal in Direct3D, the rest being undefined) fails when Metal builds the pipeline.
- The tessellation stages pass values through buffers, so each input and output is given a location of its own, four to a register, instead of sharing one location in different components.
- The input layout names a vertex attribute by semantic; a shader register the layout has no attribute for reads zero.
- Not supported: interfaces and class linkage, and double precision (as for DXIL). A pixel shader that writes unordered access views cannot be written in shader model 5 at slot 0, because that model puts the views after the render targets; the same shader in shader model 6 works.
- Shaders compiled by Microsoft's compiler are what the tests use. Shaders from other compilers, or that FXC optimised differently, may use instructions the samples do not; report such a shader.
- Damaged DXBC shaders are fuzzed the same way DXIL ones are (`tests/unit/corrupt_shader_test.cpp`).

## View instancing, shading rate and reduction filters

- View instancing is reported as tier 1: a pipeline whose description has view instances is drawn
  once for each, and `SV_ViewID` and the render target array index of the view come from four bytes
  the draw sets at buffer slot 30 of the vertex and pixel stages (so a shader that also reads six
  buffer views cannot have it). The viewport array index of a view is ignored. `SetViewInstanceMask`
  works when the pipeline asked for masking. A vertex, a geometry and a pixel shader can be drawn so
  (the whole geometry draw is made once for each view, and the vertex shader that captures and the
  geometry shader read the four bytes at slot 29, which leaves them four buffer views;
  `samples/viewgeometry`): tessellation, a mesh shader or stream output with view instancing is
  refused, and so is an indirect draw. A pipeline without view instancing reads `SV_ViewID` as 0.
- Variable rate shading is reported as tier 1 and does nothing: a draw's rate, a shader's
  `SV_ShadingRate` and the combiners are accepted, and everything is shaded at the full rate, as
  Direct3D 12 lets a driver do. There is no shading rate image.
- A sampler that takes the least or the greatest of the texels (`D3D12_FILTER_MINIMUM_*` and
  `MAXIMUM_*`) is made with Metal's reduction mode, which exists on macOS 26 for the GPUs of the
  Apple 10 family (M5, A19) and later. On any other it is refused when it is made, and a pipeline
  whose static sampler is one fails. This was written without such a GPU to run it on.
- Conservative rasterization (tier 1) works for triangles drawn by a vertex shader and a pixel shader (`samples/conservative` compares the pixels with an exact test of which pixel squares a triangle touches). The vertex shader's outputs are captured, a kernel makes each triangle larger by half a pixel's diagonal on every edge, cut to the triangle's box widened by half a pixel (so sharp corners do not reach out), and the result is drawn through a passthrough vertex shader. Every value of a new corner is the same combination of the old ones in clip space, so interpolation stays perspective correct; integer values and flat-shaded values come from the first vertex. Lines and points, and pipelines with a geometry, hull, domain or mesh shader, stream output or view instancing, are refused. `SV_InnerCoverage` and the coverage a shader reads are those of the larger triangle.
- The depth bounds test, double precision and sampler feedback are refused: Metal has no read of
  the depth buffer by a pixel shader, no 64-bit floating point and no feedback maps.
- Logic operations work on normalized, unsigned and signed integer render targets (`samples/logicops`
  runs all 16 on an 8-bit target). Metal has none in its blend state, so the pixel shader reads the
  target back with framebuffer fetch, applies the operation to the bits of the two values (a
  normalized value is first turned into an integer of the channel's size, as the hardware stores
  it) and writes the result. That needs a GPU with framebuffer fetch, which every Apple silicon Mac
  has; on another GPU the pipeline fails to build with the compiler's message. sRGB and
  floating-point targets have no logic operation in Direct3D 12 either and are refused.

## Stream output

- A pipeline with stream output declarations runs its vertex shader (or the geometry shader, with the vertex shader's outputs captured for it) with rasterization off, and compute kernels write the entries each declaration asks for to the buffers, one primitive at a time and in the order a draw makes them. Lists of points, lines and triangles and strips of lines and triangles work, indexed or not, with instances. A triangle strip's odd triangles are written with their last two vertices swapped, as Direct3D 12 does, and a geometry shader's output is written in the order it emitted it. For a geometry shader a single kernel thread writes the primitives in order, which is slow for very large outputs.
- `SOSetTargets` takes up to four buffers. Each draw reads the byte count at `BufferFilledSizeLocation` to see where to start, writes only the primitives that fit in every buffer, and adds the bytes it wrote. A primitive that does not fit in all of them is written to none, and nothing after it is. A buffer with no filled size location starts at 0 every draw.
- `RasterizedStream` may be `D3D12_SO_NO_RASTERIZED_STREAM`, 0, or 1 to 3 with a geometry shader. With stream 0 the primitives are also drawn, by a second conversion of the vertex shader when there is no geometry shader.
- The stream output statistics query (`D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0`, in a `D3D12_QUERY_HEAP_TYPE_SO_STATISTICS` heap) counts the primitives written and the primitives that were needed, over the draws between `BeginQuery` and `EndQuery`.
- Streams 1 to 3 of a geometry shader work (`samples/streams`), as D3D12 allows them: every stream is a list of points. Each stream's vertices go to a region of the draw's scratch buffer with a count for every input primitive, and a kernel writes them to the buffers of its entries in the order they were emitted, stopping at the first that does not fit. A buffer takes the output of one stream. Stream 0 is drawn by default, and a stream 1 to 3 can be the rasterized one when the geometry shader writes a position to it (`samples/streamraster`): its points are drawn from its region of the scratch buffer, one slot for every vertex the shader could have emitted, with the unwritten ones put outside the clip volume. The statistics queries (`D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0` to `STREAM3`) count the primitives written and needed of the stream they name. A mesh shader with stream output does not exist in Direct3D 12 and is refused.
- Stream output from a domain shader (`samples/tessstream`, triangle, quad and isoline domains) cannot use Metal's tessellator, which does not hand out the points and triangles it makes. The draw runs the vertex and hull kernels as for a drawn patch, waits for the GPU, reads the tessellation factors, tessellates every patch on the CPU (`src/shader/tessellator.cpp`: outer rings from the edge factors, rings or a grid inside from the inside factors, the bands between stitched; fractional factors add points at the middle of an edge and move them out; isolines are lines at v = k / density, cut into the detail's segments along u), and runs the domain shader as a compute kernel over the points (the shader is rewritten at the SPIR-V level, as a geometry shader is). The kernels that write the buffers then take the primitives as the indices of an indexed draw: triangles, lines for isolines, points for a domain shader that makes points. The order of the points and the exact positions of fractional ones are not specified by Direct3D 12 beyond the pattern, so a program that compares the vertices with another implementation's will see differences; the triangles cover the patch exactly once and turn one way. A predicated draw that streams out is skipped or run whole by the CPU, which reads the predicate once the earlier work has run. Like a draw with indirect arguments, a draw like this waits for the GPU, which costs a stall for every one.
- Isolines, and a domain shader that reads the tessellation factors (`SV_TessFactor` in its code), are drawn as well by this path, with or without stream output: Metal has no isolines, and a post-tessellation vertex function cannot read the factors. Their lines or triangles are drawn from the captured vertices by a passthrough vertex shader with the pipeline's pixel shader, so they cost the same stall. A domain shader that makes points can be streamed out but not drawn. A domain shader may read `SV_Position` of its control points (checked in `samples/tessstream`; the converter makes it an ordinary value of the record). Still refused, with a log line: a domain shader that indexes the descriptor heaps, and a draw with a domain shader that makes points and rasterizes. (Locations above 31 cannot occur: a signature has 32 registers.)
- The outputs are found by semantic name in the output signature of the shader that makes them, so a shader with no signature part (rare for compiled shaders) is refused.

## Ray tracing

- Acceleration structures are Metal's, made when a program builds one into a buffer range. The
  buffer is not written: the program names a structure by the range's address, and an instance finds
  its bottom level structure by the address it gives. Writing into or copying the bytes of a
  structure's buffer does nothing to the structure.
- A top level structure is built over every bottom level one that exists when it is built, so a
  bottom level structure has to be built before a top level one that uses it, in the queue's order.
  An instance whose structure was never built is never hit.
- Sizes come from Metal, rounded up to 256 bytes. A compaction copy is a clone, and the compacted
  size is the size the structure was built at.
- Metal cannot give a structure up as bytes. A serialized structure is a header, with the
  identifier `CheckDriverMatchingIdentifier` recognises, and the buffer range stands for the
  structure; a deserialize of that range in the same run gives the structure back. The bytes mean
  nothing in another run, and a serialized top level structure keeps the bottom level structures it
  was built over, whatever pointers a program writes after its header.
- Instances given as an array of pointers are read by a kernel from the buffers the addresses name,
  which have to be buffers this library made. A triangle geometry's own transform needs macOS 15.
  Vertex formats are 32-bit and 16-bit floats and 16-bit signed normalized values.
- The tools' visualization format and the other post-build information are not supported.
- Inline ray queries (`RayQuery`) read a structure bound as a shader resource view of the root
  signature or of a descriptor table, in compute and pixel shaders, and use one of the six buffer
  view slots. A vertex shader that traces is written the same way but not tested.
  `RaytracingTier` is reported as 1.1 on a GPU that has ray tracing, with what tier 1.1 adds that
  is missing named below.

### Ray tracing pipelines (`DispatchRays`)

- Metal has no ray tracing pipeline, so the shaders of a state object are joined into one compute
  kernel (`src/shader/raytracing.cpp`). Each is converted to SPIR-V alone; they become functions;
  `TraceRay` becomes a function that walks the structure with a ray query and calls the shaders the
  shader tables name; the kernel starts the ray generation shader of each thread. Metal compiles
  it as it would any large kernel, so a pipeline with many shaders takes long to create.
- Metal has no recursion, so a shader that calls `TraceRay` or `CallShader` is copied once for each
  level of `MaxTraceRecursionDepth`. A call from the last level does nothing. Callable shaders get
  two levels more than the recursion depth.
- What a shader table holds is Direct3D 12's: a record is a 32-byte identifier and the arguments of
  the shader's local root signature. The identifier is made here (`GetShaderIdentifier`), and the
  kernel decodes it; one made by another driver is not understood. A program has to keep the tables
  in buffers this library made, and the tables are read when the launch runs.
- Local root signatures: constants and root descriptors (a buffer's address, which the kernel
  turns into the GPU's through a table of every buffer of the program, made for each launch whose
  pipeline needs it, and which makes every buffer resident for the launch). A descriptor table in
  a local root signature works too (`samples/raytracing`): the record holds its GPU handle, and the
  kernel turns it into an index in the heap set on the list when the launch runs (the heaps have to
  be set before `DispatchRays`), then reads the descriptors through the heap arrays that Shader
  Model 6.6 indexing uses, so a table is subject to those limits (see the heap notes). Root signatures a library carries itself (`GlobalRootSignature`, `LocalRootSignature` and `SubobjectToExportsAssociation` in HLSL) are read from Microsoft's serialized form and work like the program's own; a local one with no association applies to every export that has none. A shader that runs in two hit
  groups with different local root signatures is two shaders in the kernel.
- `InstanceContributionToHitGroupIndex` is read from a table the build of the top level structure
  writes; a launch uses the table of the top level structure last bound to a compute shader, so one
  launch that traces into two different top level structures reads hit group offsets of one.
- An intersection shader's `ReportHit` is kept, and when the shader returns, the hit group's
  any-hit shader runs once on the closest hit it reported: a shader that reports several hits does
  not run any-hit shaders on the farther ones, and the hit the any-hit shader ignores does not
  fall back to a farther one.
- Collections, `EXISTING_COLLECTION` (with renames of exports) and `AddToStateObject` work by
  keeping what an object is made of: the library bytes (copied), the exports, the hit groups, the
  local root signatures and who they are for. A pipeline joins them all into one kernel when it is
  made, so importing costs what making the kernel costs. A collection cannot be set to run.
- Root signatures declared inside a shader library (HLSL `GlobalRootSignature`,
  `LocalRootSignature` and `SubobjectToExportsAssociation`) are read from Microsoft's serialized
  form (versions 1.0 and 1.1) and used as the program's own are; `samples/raytracing` carries both
  of its root signatures this way. `DispatchRays` inside
  `ExecuteIndirect` with `D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS` works (one description per command, root constants and constant buffer views before it), by waiting for the GPU: see the note on indirect draws below. The stack sizes are made up
  (1024 bytes for each shader) and `SetPipelineStackSize` is kept and ignored.
- `samples/raytracing` runs triangles, an any-hit shader, a sphere from an intersection shader,
  a callable shader, a second ray from a hit shader, two miss shaders, two hit groups chosen by
  instance, ray flags, instance masks and local root arguments (constants, a buffer and a counter),
  and checks all of it. Direct3D 12 on the Windows reference machine could not check it, as its GPU
  has no ray tracing.

## Buffer view registers

- A shader may read at most six structured or raw buffers through `tN`, at any registers below
  `t64`. They share six Metal buffer slots, assigned in register order.

## Pixel shader outputs and debug entry points

- Metal wants as many pixel shader output components as the render target has, so every color
  output is widened to four. D3D12 leaves the channels a shader does not write undefined; here they
  hold whatever the widening put there.
- `D3D12GetDebugInterface` hands out `ID3D12Debug` only, and its `EnableDebugLayer` turns on Metal's
  API validation, the same as starting the program with `MTL_DEBUG_LAYER=1`, and the layer's own
  checks (next section). Metal reads that setting when it is first used, and making a window or a
  device uses it, so the call has to come before both; a late call is logged and changes nothing.
  The other debug interfaces return `E_NOINTERFACE`.
  `D3D12EnableExperimentalFeatures` succeeds only when asked to enable nothing.

## Validation and the info queue
- `EnableDebugLayer`, or starting the program with `ME_DEBUG_LAYER=1`, turns on the layer's own
  checks for devices made afterwards. A device made before has none, as on Windows. Such a device
  answers `QueryInterface` for `ID3D12InfoQueue`; without the layer it returns `E_NOINTERFACE`.
- The queue stores messages up to its limit (1024 by default; messages over the limit are dropped
  and counted), applies storage and retrieval filter stacks (24 deep), and keeps the break
  settings. Nothing breaks into a debugger: the settings are only kept and read back.
  Unless muted, each stored message is also written to the log as `D3D12 <severity>: <text>`.
  `GetMessage` with a buffer that is too small, or none, writes the size needed and returns
  `S_FALSE`. `ID3D12InfoQueue1` is not implemented.
- What is checked, in the order a program meets it:
  - Creation: resource descriptions (dimensions, format, mip count, sample count, flags, layout, and
    the initial state an upload or readback heap needs), heaps, descriptor heaps, graphics and
    compute pipeline descriptions, and the resource a view is made of (it has to allow that kind of
    view). A view this library cannot make, which would otherwise become an empty descriptor
    silently, is reported with the format and dimension that were asked for. Any other refused
    creation call leaves a message with its result code; `E_NOTIMPL` results are warnings that say
    Metal Engine does not support the thing yet.
  - Command lists: a call on a closed list, `Close` on a closed list and `Reset` on an open one
    (the calls still return what they always did); `SetDescriptorHeaps` with a null, foreign,
    hidden or repeated heap; descriptor tables, root constants and root views that name a missing
    root signature or parameter, the wrong kind of parameter, a table handle outside the heaps set,
    or constants that do not fit; vertex and index buffers that do not point into a buffer;
    `OMSetRenderTargets` with a bad count or a descriptor that is not a render target view; clears
    through the wrong kind of descriptor; copies with null resources or ranges past the end.
  - At each draw and dispatch: that a pipeline of the right kind is set, the root signature is the
    one it was made with, a topology is set and fits the pipeline, every vertex buffer slot the
    input layout reads has a buffer, an indexed draw has an index buffer that holds the indices,
    the formats of the bound targets match the pipeline, and a scissor with no area (a warning).
  - Resource states: every transition barrier (a null or foreign resource, a subresource that does
    not exist, an unknown type or flags, equal before and after states, a write state mixed with
    others, a before state that is not where this list last moved the subresource), and the use
    of a resource in a state that does not allow it: copies, resolves, clears and the render
    targets and depth stencil at a draw. Each such mistake is reported once per list.
- What the state checks know: a list knows nothing about a resource at its start, so a first
  barrier is not checked against anything and a use of a resource the list has not moved is not
  checked. A resource last moved to COMMON accepts any use (a use may have promoted it), and a
  split barrier moves the state at its end. Mistakes that depend on what other lists did are not
  seen, because lists can be recorded in any order. The number of subresources of a depth-stencil
  texture is allowed to be twice the mip count times the array size, so a bad index just past the
  real planes is not caught. Bundles carry their pipeline, topology and buffers over to the list
  that runs them; once a bundle has set a root signature the list stops checking root signatures.
- Not checked: whether a table's descriptors are valid for the shader that reads them, the use of
  resources in shader-read states through descriptor tables, vertex buffer sizes and strides
  against the input layout, constant buffer view sizes, and the contents of resources (no
  GPU-based validation).

## Markers and GPU capture
- `BeginEvent`, `EndEvent` and `SetMarker` on a command list become debug groups on the Metal
  command buffer. A group is opened and closed between encoders, when the next one begins, so a
  marker never splits a render pass and a group's edges fall on pass boundaries, not between draws.
  Wide and narrow text (metadata 0 and 1) are used; the encoded events newer PIX libraries make
  (metadata 2) get the name `event`. Non-ASCII characters in a name show as `?`. Markers on a
  command queue are ignored. A group left open when a submission ends is closed there, and a pop
  with nothing open is ignored.
- `ME_BeginGpuCapture(path)` and `ME_EndGpuCapture()` record a GPU trace for Xcode. The program must
  be started with `MTL_CAPTURE_ENABLED=1`; otherwise Metal refuses and the call fails with a log
  message. The path must end in `.gputrace` and must not exist.


- Atomic adds that feed each other: on the Apple GPU tested (M4), `InterlockedAdd(a, 1, original)`
  followed by `InterlockedAdd(b, original)` in the same wave adds the same value for every thread of
  the wave (the wave's first handed-out number), not each thread's own. The numbers handed out by the
  first add are right, and so are the counter and every other interlocked operation checked (add,
  min, max, and, or, xor, exchange, compare and exchange, on buffers and on group shared memory). The
  generated Metal code is correct and the result does not change with the optimization level or the
  Metal language version, so this is the GPU compiler's. The `atomics` sample reports it.

- Descriptor heap indexing (shader model 6.6, `ResourceDescriptorHeap[i]`, `SamplerDescriptorHeap[i]`):
  works for two-dimensional textures (arrays, cube maps and multisampled ones too), structured, raw
  and typed buffers read or written, two-dimensional textures and texture arrays written (UAV textures), constant buffers and samplers.
  Each class of descriptor is read from an array of 8-byte entries that is made from the heap when a
  list is submitted, so descriptors written between recording and submission are seen, as on Direct3D
  12. Not supported yet: the
  R11G11B10 typed loads that are emulated for root tables, and bounds checks (an index past the heap reads unspecified memory; Direct3D 12 says the
  same). Heaps and the arrays built from them are copied again whenever any slot was written, so a
  program that writes descriptors every frame pays for the whole heap.
- Shader model 6.6 is reported, for descriptor heap indexing. Not every feature that 6.2 to 6.6 add
  has been tried: a shader that uses one the converter or Metal cannot express fails when its
  pipeline is made.
- Depth bias is passed to Metal as given. A 24-bit depth format is stored as 32-bit float here, so a
  constant bias moves depths near 1 about as far as on Direct3D 12 and depths near 0 less.
- On the GPU a macOS virtual machine is given (GitHub's Mac runners), `DepthClipEnable` off has no
  effect: depths outside the range are still clipped.

## Arrays of textures

- A shader may index an array of textures, bounded or not (`Texture2D materials[] : register(t1)`),
  in any register space. One array with no upper bound can be outside space 0; it goes after every
  texture register the root signature uses, and takes all the slots from there on. A second one, or one
  next to an unbounded array in space 0, is refused. The array takes consecutive Metal texture slots from its first register, so
  the textures of a descriptor table are bound in order. A range with no upper bound takes every
  slot that is left: up to 128 in a vertex or pixel shader, 88 in a compute shader, whose eight
  slots from 88 are for its unordered access textures (some GPUs have only 96 texture slots).
- An index past the textures a table holds reads nothing the program bound; Direct3D 12 leaves it
  undefined too.
- Arrays of constant buffers (`ConstantBuffer<T> cbs[3]`), samplers and structured or raw buffers
  (`StructuredBuffer<T> list[4]`, `RWStructuredBuffer<T> out[2]` without counters) work the same way (`samples/resourcearrays`): they take consecutive
  slots from their first register, so the arrays share the limits above: nine constant buffers, sixteen
  samplers, six buffers a shader reads. A range with no upper bound takes every slot that is left (all
  six buffer slots). An array of samplers cannot contain a static sampler. An array in a space other
  than 0 must have an upper bound; an unbounded array of anything but textures outside space 0 is
  refused, as are arrays of unordered access textures. An array of more descriptors than
  the slots left (that is, a bindless renderer's thousands of buffers) is refused: use the Shader Model
  6.6 heap (`ResourceDescriptorHeap`) for those.
- `D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE` is accepted and changes nothing.

## Newer interfaces

- The device answers for `ID3D12Device` to `ID3D12Device10` and command lists for
  `ID3D12GraphicsCommandList` to `ID3D12GraphicsCommandList8`, so programs that ask for them to use
  one older call can run. Enhanced barriers work in the sense that matters: `Barrier` is accepted
  and `CreateCommittedResource3`, `CreatePlacedResource2` and `CreateReservedResource2` take a
  layout, which is noted and not used because Metal tracks hazards itself; `CreateCommittedResource2`,
  `CreatePlacedResource1`, `GetResourceAllocationInfo2` and `GetCopyableFootprints1` take
  `D3D12_RESOURCE_DESC1`. Sampler feedback and protected sessions refuse. What else the newer
  versions add (ray tracing, work graphs, variable rate shading and the like) is refused with
  `E_NOTIMPL` or does nothing. `CheckFeatureSupport` reports what is not there off, so a program
  that asks first (the usual way) takes its older path.
- `OMSetFrontAndBackStencilRef` sets a reference for each face, and the masks of the two faces can differ in a `D3D12_DEPTH_STENCIL_DESC2` (`samples/stencilfaces`); `IndependentFrontAndBackStencilRefMaskSupported` is reported. A sample mask on a pipeline with no pixel shader works (`samples/samplemask`).
- A constant buffer that a shader indexes with a value the converter cannot know is declared 64 KiB
  in the converted shader, and Metal refuses to draw with a smaller buffer bound to a reference of
  that size. Such buffers are read through a pointer instead, so the application's own size is
  enough, as in Direct3D 12.

- Reserved (tiled) textures are Metal sparse textures with 64 KiB pages, so a tile is the same size as in Direct3D 12. `UpdateTileMappings` maps and unmaps tiles in queue order; the heap and the offsets in it are ignored, because Metal picks the memory for a sparse texture's tiles. Two tiles cannot share one heap tile, and a reserved texture cannot overlap a placed resource. Only 2D textures with one array slice are supported; the device reports `TiledResourcesTier` 1. `CopyTileMappings` copies which tiles are mapped, not which heap memory they share. A reserved buffer is backed in full and its mappings do nothing. Reading an unmapped tile gives zeros.

- `GetCachedBlob` and `ID3D12PipelineLibrary` hold no compiled code: a blob is a mark and a key made from the shaders, target formats, topology, sample count and input layout, and a library is a list of names and keys. Loading or creating a pipeline compiles it again, which Metal's own shader cache makes quick. A description that differs from the stored one only in blend, rasterizer or depth state loads anyway, where Direct3D 12 refuses it; the pipeline is made from the description given.

- Mesh shaders are Metal mesh functions (`MeshShaderTier` 1 is reported on GPUs with Metal 3). The pipeline comes from a pipeline state stream and is drawn with `DispatchMesh`. An amplification shader is a Metal object function. Indirect mesh dispatch (`ExecuteIndirect` with `D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH`) works. Both shaders can write unordered access views, as root views or from a descriptor table (`samples/meshuav`): register uN is buffer slot N of the stage, so a mesh pipeline, which has no vertex buffers, has them free. Counters on those views are not supported outside compute shaders. A vertex draw with a mesh pipeline is skipped with a log line.

- Register spaces: Metal's binding slots have none, so a root signature gives each bounded binding outside space 0 a register of space 0 that nothing else in the signature uses, and the shader converter renames the shader's bindings the same way (`samples/spaces`). The limits on register numbers apply to the total across all spaces: nine constant buffers, 64 shader resource registers, 16 unordered access registers and 16 samplers. A range with no upper bound outside space 0 is not renamed and is refused.

## One-dimensional and three-dimensional textures

- A 1D texture (and an array of them) and a 3D texture can be made, viewed for shaders, filled and read back by copies, and written through an unordered access view. A 1D texture cannot be a render target and neither a 1D nor a 3D texture can be a depth target or be multisampled; a 3D texture can be a render target, but a draw goes into the first depth slice of the view only (a clear covers all of them), and a 1D, 1D array or 3D view can be read through the descriptor heap (`Texture1D`, `Texture1DArray`, `Texture3D`; `samples/bindless`), though not written through it, and a shader may read at most six kinds of texture through the heap; a root descriptor table works.
- An unordered access view of a volume has to cover all of its depth slices (`FirstWSlice` 0 and `WSize` the depth, or -1): Metal has no view of some slices of a volume. A view that asks for fewer becomes a null descriptor.
- `ClearUnorderedAccessView*` clears every depth slice of a volume level, inside the given rectangles.

## Tessellation

- A pipeline with a hull and a domain shader draws as three steps in one command buffer. The vertex shader runs as a compute kernel that writes a record for every vertex of the draw. The hull shader runs as a kernel with a thread for every control point it makes, and writes control points, the values of the patch and the tessellation factors into a scratch buffer made for the draw. Metal's tessellator and the domain shader, as its post-tessellation vertex function, then draw the patches. The scratch buffer lives for the one draw, and a draw that needs more than a gigabyte is skipped with a message.
- Metal's tessellator is not Direct3D 12's. The two agree on the number of segments for integer spacing and make the same triangles, but the order of the points and the way fractional spacing divides an edge may differ in the last digits, so a picture can differ by a pixel at the edges of tessellated triangles. The domains are triangles and quads, which Metal tessellates, and isolines, which the CPU tessellates (see Stream output). Spacing `pow2` is cut as `integer`.
- This is permanent, not unfinished: Metal gives a stage 31 buffer slots, and a tessellated draw's vertex, hull and domain stages already use slots 25 to 30 for what they hand on, vertex buffers use 0 to 15 and constant buffers 16 to 24.
- Because the stages hand data on in buffer slots 25 to 30, the vertex, hull and domain shaders of a tessellated draw cannot read structured or raw buffers through `tN` (the pipeline is refused), and the vertex and hull shaders cannot index the descriptor heaps. Constant buffers, textures and samplers work in all three stages. Their root signature visibility is `D3D12_SHADER_VISIBILITY_VERTEX`, `HULL` and `DOMAIN`; `ALL` reaches every stage.
- Draws with arguments on the GPU (`ExecuteIndirect`) with a geometry shader or tessellation, and `DispatchRays` through `ExecuteIndirect`, wait for the GPU: the scratch memory is sized from the counts when the draw is encoded, so everything recorded before the command runs to its end, the CPU reads the arguments (and the count buffer), and each command is encoded as a direct draw. Each such command costs a stall of the frame, which Direct3D 12 does not have. The arguments have to be in memory the CPU can read, which every buffer here is. Root constants and constant buffer views a command sets first work (`samples/geometry` does it; `samples/tessellation` and `samples/raytracing` use the waiting without them).

## Unordered access views in pixel shaders

- A pixel shader may read and write unordered access views (structured, raw and typed buffers, and textures) through a root descriptor table or a root view with `PIXEL` or `ALL` visibility, as a compute shader does: register uN is Metal buffer slot N, and a texture view is texture slot 120 + N. Vertex shaders and the other stages cannot. A counter on a view is refused in a pixel shader. A rasterizer ordered view (`RasterizerOrderedTexture2D` and the like) becomes a texture in a Metal raster order group, so the fragments that cover one pixel reach it in primitive order, as `samples/rov` checks; `ROVsSupported` is reported on GPUs that have raster order groups.


## Device5 to Device9 and resources

- `CreateCommandQueue1` is `CreateCommandQueue`; the creator id is ignored, as is the priority. `SetBackgroundProcessingMode` and `ShaderCacheControl` are accepted and do nothing. `CreateLifetimeTracker` returns a tracker whose `DestroyOwnedObject` frees nothing early. `CreateShaderCacheSession` returns an in-memory cache (find, store; disk and file modes are in memory too, and nothing persists).
- `Resource::WriteToSubresource` and `ReadFromSubresource` work on buffers only (subresource 0; the box gives a byte range with top 0, bottom 1, front 0, back 1) and return `E_NOTIMPL` for textures, which have no CPU view. `GetHeapProperties` answers for committed and placed resources and returns `E_INVALIDARG` for reserved ones, as D3D12 does.
- Multisampled texture arrays work (Metal's `2DMultisampleArray`), and `SampleDesc.Quality` other than 0 and the standard pattern is refused.
- `CreateSharedHandle`, `OpenSharedHandle` and `OpenSharedHandleByName` work inside one process: the handle is an object that holds a reference to the device child it was made for (a fence, say) and `OpenSharedHandle` gives it back, from the same device. A name lives while a handle that has it is open. Cross-process and cross-adapter sharing do not exist on Metal here. Close a handle with `ME_CloseHandle`.
- `ExecuteIndirect` accepts `D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW` and `INDEX_BUFFER_VIEW` in a command (`samples/indirect`): such a draw waits for the GPU, reads each command, finds the buffer by address and sets the view before the draw. Root shader resource and unordered access views in a command (`samples/indirect`: a root UAV and a dispatch) work the same way, for draws and for dispatches: such a call waits for the GPU and applies the commands one by one.
- A geometry shader may write `SV_RenderTargetArrayIndex` and `SV_ViewportArrayIndex`: they are kept in the vertex record after the varyings, and the passthrough vertex shader outputs them (`samples/gslayer` draws into slice 1 of an array). The draw's primitive class follows what the shader emits, not what it takes in. A triangle strip with adjacency works too, with the vertex order of the OpenGL 3.2 specification's Table 2.4.
- View instancing with a geometry shader, tessellation or stream output is refused for good: the view number reaches the shaders in Metal buffer slot 30, which those paths already use for their scratch memory, and a Metal stage has no slot to spare.
- Textures in upload, readback and custom heaps, and `WriteToSubresource` and `ReadFromSubresource` on textures, are refused: Direct3D 12 allows them only for row-major textures in custom heaps of the legacy L0/L1 model, which nothing here makes.
