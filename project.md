# Project: Metal Engine

## Goal

A native Direct3D 12 implementation for macOS that translates D3D12 calls directly to Metal. A program compiles its existing D3D12 renderer against it for a Mac target. There is no Wine, no Windows runtime and no Vulkan layer in between.

Out of scope: D3D11 and older, Windows-binary compatibility (running unmodified .exe files), non-Apple platforms.

Anti-cheat: ported programs are native macOS apps, so Windows kernel anti-cheat does not apply. The engine never hides from, spoofs or interferes with anti-cheat.

The plan is in `docs/roadmap.md`, what is supported in `docs/coverage.md`.

## Architecture

| Layer | Role |
|-------|------|
| API | The D3D12 COM interfaces (`ID3D12Device`, queues, command lists, fences, heaps, resources, PSOs) with the real D3D12 headers, so existing code compiles unchanged. |
| Binding | Root signatures and descriptor heaps translated into Metal argument buffers. The hardest layer. |
| Shaders | DXIL to SPIR-V with dxil-spirv, then SPIR-V to Metal Shading Language with SPIRV-Cross, both transplanted into `third_party/`. Apple's Metal Shader Converter is not used. |
| Sync and memory | Resource barriers, fences, committed and placed resources mapped onto Metal heaps, events and hazard tracking. |
| Presentation | DXGI swapchain on `CAMetalLayer`. |
| Later | `ExecuteIndirect`, mesh shaders, ray tracing, work graphs. |

Stack: C++20 for the portable code and the COM surface, Objective-C++ for every file that calls Metal, CMake with Ninja. The D3D12 headers come from Microsoft's open `DirectX-Headers` (MIT), transplanted into `third_party/` at a pinned tag. The shader compiler for tests is DXC.

## Layout

```
metal-engine/
  project.md
  README.md
  CMakeLists.txt
  include/            public headers
  src/
    core/             portable code: handles, tables, translation logic with no Metal calls
    metal/            Objective-C++ backend, the only place that calls Metal
    d3d12/            COM objects and the API surface
    dxgi/             factory, adapter, swapchain
    shader/           DXIL handling and converter integration
  tests/
    unit/             portable tests, run on any machine
    gpu/              tests that need a Metal device, run on the Mac
  samples/            small D3D12 programs used as conformance and demo targets
  tools/              sync and build scripts
  docs/
```

Anything that does not need Metal lives in `core/` and is testable on Linux.

### Writing and code style (hard rule)
Clean and minimal.
- Match the surrounding file: naming, ordering, error handling. A `.clang-format` and a `.clang-tidy` are added with the scaffold and kept clean.
- Comments only where the code cannot say it: a non-obvious reason, an invariant, a D3D12 or Metal behavior the code depends on. No comments that restate the code, label sections, narrate, or describe the change. No TODOs without an issue.
- Doc comments on public items only, one or two plain sentences.
- No speculative abstractions, unused options, defensive checks for impossible cases, or single-use helpers.
- No emoji, decorative Unicode or ASCII banners.
- Smallest diff that does the job. No drive-by reformatting or renames.
- Commit messages: short Conventional Commits headline, optional one-paragraph body on why (wrapped at 72), optional last line `Tests: ...`.
- PR descriptions: one or two plain opening sentences on what was missing and what the change does, then short bullets. Add `Not changed:` for scope limits and `Tests:` with results stated plainly, failures included. No "Summary", "Overview" or "Motivation" headings, no bold for emphasis, no closing pleasantries.

### C++ and Objective-C++ rules
- C++20. Warnings are errors in CI and on the Mac build. Fix warnings, do not silence them.
- No Metal or Cocoa types outside `src/metal/`. Everything above it talks to the backend through plain interfaces, so the portable code stays testable on Linux.
- COM objects follow the D3D12 contract exactly: reference counting, `QueryInterface`, `HRESULT` returns, the documented error codes. Behavior that differs from Windows D3D12 is listed in `docs/deviations.md`.
- No exceptions across the API boundary. No `new` or `delete` outside the allocation helpers. RAII for every Metal object.
- Every public API entry point validates its arguments the way D3D12 does and returns the matching `HRESULT`.
- Each module ships with its tests. A feature is not done until its tests pass.
- Dependencies are kept minimal. Each new one is justified in the commit that adds it and its licence is recorded in `docs/third-party.md`.

### Legal and provenance rules (hard rule)
The project must stay safe to publish and to ship.
- Never copy code from leaked or proprietary sources, from decompiled binaries, or from closed-source translation layers. Never use Microsoft or Apple code that is not published under a licence that allows it.
- Do not copy code from GPL or LGPL projects (for example vkd3d). Reading public documentation and open implementations to understand behavior is fine; the code we write is our own. Permissively licensed code (MIT, Apache-2.0, BSD) may be reused only with its notice kept and an entry in `docs/third-party.md`.
- Behavior is derived from Microsoft's public D3D12 documentation and specifications, Apple's public Metal documentation, and our own tests.
- Everything in `third_party/` is upstream code plus the patches in `third_party/patches`; nothing else is changed by hand. `tools/verify-vendor.sh` enforces it, and `THIRD_PARTY_NOTICES.md` carries the licence texts a shipped build needs.
- The repo is open source, so every dependency must be redistributable under a licence compatible with the project licence. A closed or restricted binary must not be committed; it is fetched or supplied by the user at build time, and the build says so clearly.
- Do not use trademarks or names of Microsoft, Apple or anyone else in a way that implies endorsement.

### Security rules
- Shaders and assets are untrusted input. Validate sizes, offsets and indices at the API boundary. A malformed call returns an error and never crashes or corrupts memory.
- Fuzz the shader and command parsing paths.

## Decisions

- Native D3D12 to Metal layer, not a Wine-based or Windows-binary layer.
- C++20 with Objective-C++ for Metal, CMake and Ninja.
- Shader path: dxil-spirv (MIT) converts DXIL to SPIR-V and SPIRV-Cross (Apache-2.0) converts that to Metal Shading Language, which Metal compiles at runtime. It was chosen over Apple's Metal Shader Converter, which needs an Apple Developer sign-in and Xcode and has unclear redistribution terms.
- The modules the build needs are kept in the repository at pinned commits, not fetched by CMake. See `docs/transplant-plan.md`.
- Programs build against these headers, so binary compatibility with Windows DXGI is not a goal.
- MIT licence, with the copyright line "Metal Engine contributors".
- D3D12 only.
