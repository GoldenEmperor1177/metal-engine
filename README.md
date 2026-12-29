# Metal Engine

A native Direct3D 12 implementation for macOS. A program that renders with D3D12 is compiled for
the Mac against this library, and its calls are translated directly to Metal. No Wine, no Windows
runtime, no Vulkan layer.

It is for porting a program whose source you have. It does not run Windows executables.

## Status

Early, and not ready to ship a game with.

- Microsoft's [MiniEngine](ports/miniengine/README.md) model viewer builds against it and renders
  the Sponza scene on an Apple M4. Its picture has been compared with the one the same program
  draws on real Direct3D 12: the channels differ by 0.53 of 255 on average
  ([details](ports/miniengine/README.md)). Frame times are in
  [`docs/benchmark.md`](docs/benchmark.md).
- Working: graphics and compute pipelines from DXIL shaders, textures (1D, 2D, 3D, cube and arrays)
  and buffers, descriptor heaps and root signatures with register spaces, Shader Model 6.6 heap
  indexing (bindless), depth and stencil, multisampling, bundles, indirect execution, placed and
  tiled resources, timestamp and occlusion queries with predication, geometry shaders (emulated),
  tessellation (hull and domain shaders), mesh and amplification shaders, unordered access views
  and rasterizer ordered views in pixel shaders, 16-bit shader arithmetic, enhanced barriers, shader
  model 5 (DXBC) shaders as well as DXIL, and swap chains on a macOS view or offscreen. Sixteen of Microsoft's own samples run, with their
  shaders rebuilt as DXIL ([`ports/dxsamples`](ports/dxsamples/README.md)).
- Ray tracing: acceleration structures can be built, updated, copied and serialized, and read by inline ray queries (`RayQuery`) in compute and pixel shaders. Ray tracing pipelines (`CreateStateObject`, shader tables, `DispatchRays`) run as one compute kernel, with ray generation, miss, closest-hit, any-hit, intersection and callable shaders, recursion and local root arguments. Collections and `AddToStateObject` work. `DispatchRays` also works through `ExecuteIndirect`, by waiting for the GPU. Root signatures a library carries work too.
- Stream output works from a vertex, geometry or domain shader (stream 0). Isoline tessellation works too (on the CPU). Missing: variable rate shading, and some smaller things listed in [`docs/coverage.md`](docs/coverage.md).
  Of the 521 methods in the D3D12 and DXGI headers, 177 do real work so far.

[`docs/coverage.md`](docs/coverage.md) lists features,
[`docs/coverage-methods.md`](docs/coverage-methods.md) every method, and
[`docs/deviations.md`](docs/deviations.md) where behaviour differs from Windows.

## Using it

[`docs/getting-started.md`](docs/getting-started.md) shows how to add it to a project and what a
Windows program has to change. In short:

```cmake
add_subdirectory(metal-engine)
target_link_libraries(your_program PRIVATE MetalEngine::MetalEngine)
```

## Building this repository

Requirements: macOS 14 or newer with Xcode's command line tools, CMake 3.25 or newer and Ninja.
It is tested on Apple silicon only. All third-party code is in `third_party/`, so the build needs
no network access.

```
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
```

The programs in `build/samples/` each exercise one feature. Those that draw a picture save it as a
PNG; the others check their own results and say whether they passed.

On Linux the same commands build and test the portable parts, without Metal. `tools/check.sh` is
the gate used before every commit, and
`tools/run-samples.sh` runs every sample on a Mac, then compares the pictures they draw with the saved ones in `tests/golden` (`--update-golden` saves new ones after you have looked at them). `.github/workflows/ci.yml` does the Linux build
under the sanitizers and the Mac build, tests and samples on GitHub.

## Layout

| Path | Contents |
|------|----------|
| `include/` | Public headers: D3D12, DXGI and the helper functions in `metal_engine.h` |
| `src/` | The layer: `d3d12/`, `dxgi/`, `shader/`, `metal/` (the only code that calls Metal) and portable `core/` |
| `third_party/` | Transplanted code, with its patches and licences; see its README |
| `tests/`, `samples/` | Unit and GPU tests; small D3D12 programs |
| `ports/` | What is needed to build other projects' programs against the library |
| `docs/` | Guides, coverage, deviations, benchmark and roadmap |

## Licence

MIT. Third-party licences are in `THIRD_PARTY_NOTICES.md`.
