# Transplant plan: shader modules and headers

Status: done on `feat/transplant`, except the optional DXBC module. The results are in the last section.

## What and why

The shader path needs code from dxil-spirv and SPIRV-Cross, and the D3D12 headers come from DirectX-Headers. The working triangle on `feat/triangle` gets all of them by letting CMake clone the upstream repositories at configure time. That works, but for the Mac build it has costs:

- The Mac needs network access to GitHub on every fresh build directory, and the build breaks if an upstream moves or disappears.
- Cloning dxil-spirv with its submodules pulls in SPIRV-Tools, which the engine does not use, and the whole upstream repository, tests and reference shaders included.
- The code that ships cannot be read in this repository. A reviewer, a legal team, or Apple would have to trust a commit hash.
- The Mac compiler produces many warnings in code we do not own, which hides warnings in code we do.

A transplant copies only the files the build needs into the repository, verbatim, at pinned upstream commits, with their licences. They are built as our own static libraries, with no network access and no source changes. This is vendoring of a closed file list, not a rewrite of the translators.

## What the build compiles today

Measured from the Linux build tree of `feat/triangle` (compiler commands and file sizes):

| Group | Compiled files | Lines | Needed |
|-------|---------------:|------:|--------|
| dxil-spirv core (`dxil_converter`, parser, structurizer, SPIR-V module, C API) | 15 | 24,290 | yes |
| dxil-spirv `opcodes/` (DXIL instruction lowering) | 17 | 27,122 | yes |
| dxil-spirv `bc/` (bit-code reader) | 9 | 9,379 | yes |
| dxil-spirv `third_party/bc-decoder`, `glslang-spirv`, `util`, `debug` | 4 | 3,977 | yes |
| SPIRV-Cross (core, parser, GLSL, MSL, C API) | 7 | 54,547 | yes |
| dxbc-spirv (shader model 5.x, DXBC) | 61 | 44,750 | optional, see below |
| SPIRV-Headers | headers only | | yes |
| DirectX-Headers (headers, `dxguids.cpp`, property table) | 2 | 2,602 | yes |
| SPIRV-Tools, upstream tests, CLI, reference shaders | 0 | 0 | no, not compiled |

The DXIL path is 45 files and about 65,000 lines, SPIRV-Cross is 7 files and about 54,500 lines. Header files come on top; the exact list is produced in step 1.

dxbc-spirv translates the older DXBC shaders. Many shipping D3D12 titles still use shader model 5.x, so it matters for coverage (`coverage.md` section 8), but it is a separate module and can come second.

## Licences in the closure

| Code | Licence | Evidence in the upstream tree |
|------|---------|-------------------------------|
| dxil-spirv | MIT | `LICENSE.MIT` |
| bit-code decoder | MIT, Baldur Karlsson | header block in the files, no licence file in the folder |
| SPIR-V builder from glslang | BSD 3-clause (LunarG, Google, 3Dlabs) | header block in the files, no licence file in the folder |
| dxbc-spirv | its own `LICENSE` | to be read in step 2 |
| SPIRV-Cross | Apache-2.0, with a `LICENSES` folder | `LICENSE`, `LICENSES/` |
| SPIRV-Headers | Khronos MIT-style | `LICENSE` |
| DirectX-Headers | MIT | `LICENSE` |

All are permissive. The obligation is to keep each copyright block and licence text with the code. The files stay byte-identical so those blocks are untouched.

## Layout

```
third_party/
  README.md                provenance table: module, upstream, commit, date, licence
  manifest.sha256          path and hash of every transplanted file
  dxil-spirv/              verbatim files plus LICENSE.MIT
  spirv-cross/             verbatim files plus LICENSE and LICENSES/
  spirv-headers/           headers plus LICENSE
  directx-headers/         headers, stubs, the two sources, LICENSE
  dxbc-spirv/              optional, added in its own step
  CMakeLists.txt           one static library per module, no network
THIRD_PARTY_NOTICES.md     all licence texts, for people who ship a build
tools/vendor-sync.sh       refresh a module from upstream at a given commit
tools/verify-vendor.sh     check every file against the manifest
```

Each module also records its modifications. The rule is none. If a patch is ever unavoidable it lives as a `.patch` file beside the module and is applied by the sync script, so the upstream files stay recognizable.

## Steps

Each step has an exit test. The estimate is one to one and a half working days in total, using the pace measured on the other projects.

1. **Freeze the file list.** From a reference build, list every source and header the DXIL path compiles, using the compiler's dependency output. Check the list for files that only a CLI or test needs. Exit: `third_party/manifest.sha256` and a file list that a clean build of only those files confirms is complete. About 2 hours.
2. **Licence audit.** Read every licence and header block in the list, including dxbc-spirv. Write `THIRD_PARTY_NOTICES.md` and `third_party/README.md`. Exit: every transplanted file is covered by a licence text that is in the repository. About 2 hours.
3. **Sync and verify tools.** `vendor-sync.sh` downloads upstream into its own empty directory outside the repository, checks out the pinned commit, copies the listed files and updates the manifest. It never runs upstream scripts. `verify-vendor.sh` recomputes the hashes. Exit: syncing twice gives identical output and verify passes. About 2 hours.
4. **Build integration.** `third_party/CMakeLists.txt` builds the libraries with vendored warnings switched off and our own warnings left as errors. The root `CMakeLists.txt` stops using FetchContent. Exit: a clean Linux build with the network disabled passes all unit tests. About 2 hours.
5. **Mac offline build and timing.** Build on the Mac with networking blocked for CMake (`FETCHCONTENT_FULLY_DISCONNECTED` is not enough proof, so the check removes the dependency cache first). Record clean and incremental build times against today's numbers. Exit: Mac unit and GPU tests pass, our warnings are clean, times are noted in this file. About 2 hours.
6. **Rework the triangle branch.** The shader module `src/shader/translate.cpp` keeps its interface; only its CMake changes. Rebase `feat/triangle` onto the transplant, rerun the sample, compare the saved image with the reference image. Exit: triangle renders identically. About 2 hours.
7. **Optional: dxbc-spirv.** Same steps 1 to 5 for that module, behind an option until a DXBC shader test passes. Decided separately.

## Checks that keep it honest

- `verify-vendor.sh` runs in the gate script, so an edited vendored file fails the gate.
- The translation tests (triangle shaders and later a set of reference shaders) run on Linux and the Mac.
- An offline build check is part of the Mac build script.
- Every update is a single commit that changes only `third_party/` and records the old and new commits.

## Risks and what we do about them

| Risk | Response |
|------|----------|
| The copied file list misses a header and the build breaks later | Step 1 builds from the list alone on a clean tree before anything is committed |
| Upstream moves on and we fall behind | Updates happen when a fix is needed, through the sync script, each reviewed as one diff |
| About 165,000 lines in the tree | Accepted. Trimming features out creates a patch burden and is left until a profile or a reviewer asks for it. |
| A licence block is missing or unclear in a bundled file | Found in step 2; the file is replaced, rewritten, or the module is dropped before it is committed |
| The converters turn out too weak for real shaders | The translator is behind one interface; Apple's converter or a translator of our own can replace it. Real shaders are tested early. |
| Users want a build with no third-party code at all | Out of reach near-term; the notices file and the closed file list make the dependency easy to audit |

## State of the repository after the unmerge

- `main` has a revert commit (`04e7dc3`) that withdraws the earlier decision to fetch the converters. History was not rewritten.
- `feat/triangle` still holds the working, fetching implementation and the triangle sample. It stays as the reference until step 6.
- Nothing has been pushed.

## Decisions taken

1. DXBC later. The module stays out of the transplant until a DXBC shader test exists.
2. DirectX-Headers is transplanted in the same pass, so the build needs no network at all.
3. The vendored code is not left as it is. Warnings are fixed in the sources with patches, and files the engine does not need are not copied. The patches are the only change to upstream code (`third_party/README.md`).

## Results

Measured after the transplant, on 2026-12-01.

| Item | Before | After |
|------|--------|-------|
| Network access at configure time | GitHub, with submodules | none |
| Files in the tree for these modules | 0 (fetched) | 158 files, 9.3 MB |
| Compiled translation units | 116 | 52 (no DXBC, no disassembler) |
| Compiler warnings under `-Wall -Wextra -Wpedantic -Werror`, GCC and Clang | suppressed or ignored | none, no suppression flags |
| Clean build and test on the Mac | not measured | 10 seconds |
| Triangle output | reference | byte-identical PNG |

Changes to upstream code: three patches. The first leaves out DXBC and the disassembler (4 files, DXBC containers are rejected), the second fixes six clang warnings, the third comments out 33 unused parameter names and writes out the 16 aggregate initializers that gave 21 warnings. Together they touch 13 files. `third_party/README.md` lists them.

What was not trimmed: the DXIL opcode handlers for features the engine does not use yet (geometry shaders, vendor extensions from NVIDIA and AMD, work graphs, mesh and ray tracing). They are woven into the converter's resource, buffer and sampling code, so removing them means editing the converter's core rather than leaving whole files out. A DXIL shader that uses them converts to SPIR-V and then fails at the Metal step with an error, which the pipeline code reports. If you want them removed, it is a separate and riskier piece of work, since each removal changes code that the supported shaders also pass through.

## Static analysis and fuzzing of the transplanted code

clang-tidy with the project's check set, run over 47 of the 50 vendored source files, gave 394 distinct findings. Most are style (pointer-conversion warnings, duplicate branches, enum casts) and are not gated. Twenty were analyzer findings and were read in context:

| Finding | Verdict |
|---------|---------|
| `bc/module.cpp` select instruction: null type used when its last operand is missing | Real. Fixed in patch 0004. A truncated shader crashed the parser. |
| `dxil_converter.cpp` `repack_sparse_feedback`: uninitialized array entries | Not reachable. All six callers pass one or four components. |
| `dxil_sampling.cpp`: null `dimensions_op` | Not reachable. Every path assigns it before the use. |
| `dxil_workgraph.cpp`: array bound | Not reachable from this engine. Pipelines accept only vertex and pixel shaders, and the stage is checked first. |
| `spirv_cross_c.cpp`: null `resources` | The C API contract for a caller that passes null. The engine does not call that function. |
| `spirv_cross.cpp`: out of bound on a fixed-size field | Path-sensitivity false positive; indexes are enumerators of the array's own enum. |
| `spirv_common.hpp`: `strcat` | Bounded by the preceding format string; the buffer has room. |

The corruption test then found the real problems that the analyzer had not: it damages bytes of a real shader, converts the result in a child process under the sanitizers, and counts clean rejections, deliberate stops and unsafe outcomes. The first run gave 49 unsafe outcomes in 3000. They were an unbounded bit width in the decoder that overran a stack buffer, abbreviation ids, array and blob lengths, block nesting and record counts the decoder trusted, an allocation sized by an unchecked count in the container parser, an integer overflow in the stream bounds check, a dependency cycle in SPIRV-Cross, and a long run of unchecked null pointers in the metadata readers and the input and output instructions. All are fixed in patches `dxil-spirv/0004` and `spirv-cross/0001`. Nine seeds of 3000 damaged shaders now give no unsafe outcome. Deliberate stops (`std::terminate` on a type mismatch) remain by the authors' design, at 0.2 to 0.7 percent; they are listed in `third_party/README.md`.

Sanitizers on the engine's own code found one more problem, reading an out-of-range enumeration from a caller's descriptor, fixed in `src/` with `core/raw.h`, and `tests/unit/hostile_test.cpp` now corrupts every descriptor type the layer accepts.

The campaigns use a corpus of two shaders, the triangle's. The corpus grows with the resource binding work, which needs shaders with constants and textures anyway.
