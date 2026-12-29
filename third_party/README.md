# third_party

Code from other projects that the build needs, copied into the repository. Nothing here is fetched at configure or build time.

| Module | Upstream | Commit | Licence | Files |
|--------|----------|--------|---------|-------|
| directx-headers | microsoft/DirectX-Headers | v1.620.2 (61c7718) | MIT | 36 |
| dxil-spirv | HansKristian-Work/dxil-spirv | 993e868 | MIT, with MIT and BSD-3-Clause bundled code | 93 |
| dxbc-spirv | doitsujin/dxbc-spirv | 2ecf5bc | MIT | 107 |
| spirv-cross | KhronosGroup/SPIRV-Cross | be71ee8 | Apache-2.0 OR MIT | 25 |
| spirv-headers | KhronosGroup/SPIRV-Headers | c63848e | MIT | 4 |

`SOURCES` pins each module. `lists/<module>.txt` names the files copied from it. `patches/<module>/*.patch` are the only changes made to them. `manifest.sha256` holds the hash of every file as it is committed.

## Changes to upstream code

Applied in order by `tools/vendor-sync.sh`. The rule is that a module is upstream plus these patches and nothing else.

| Patch | Why |
|-------|-----|
| `dxil-spirv/0001-leave-out-dxbc-and-the-disassembler.patch` | The DXBC path (shader model 5.x) and the LLVM IR disassembler are not part of this build. DXBC containers are rejected with `DXIL_SPV_ERROR_UNSUPPORTED_FEATURE`; the two disassembly entry points report the same. |
| `dxil-spirv/0002-fix-clang-warnings.patch` | Two lambdas that capture `this` without using it, and four initializers that need explicit braces. |
| `dxil-spirv/0003-fix-unused-parameters-and-missing-initializers.patch` | Thirty-three unused parameter names commented out and the sixteen aggregate initializers behind twenty-one warnings written out in full, so the code builds under `-Wall -Wextra -Wpedantic -Werror` with both GCC and Clang. |
| `dxil-spirv/0004-harden-against-malformed-shaders.patch` | Found by `tests/unit/corrupt_shader_test.cpp`, which damages real shaders and converts them under the address and undefined behavior sanitizers. The bit-code decoder had no bounds checks on counts, widths, nesting or abbreviation ids and aborted or overran buffers; the container parser allocated by an unchecked count; a few null pointers were used without a check. Each now fails the parse; metadata accessors read a missing or mistyped operand as zero or empty. See the notes below on what still stops the process. |
| `dxil-spirv/0005-reject-damaged-resource-lists.patch` | A damaged shader could name a resource range it never declared, which indexed past the end of a list, or hold a missing or mistyped resource list, which was dereferenced. Both now fail the conversion. Found by the same test on the first CI run and in longer campaigns with an older libstdc++; a newer one had been stopping the process at the first, which hid it. |
| `dxil-spirv/0006-reject-values-that-are-not-resources.patch` | A damaged shader could use a value that is not an image, or a resource whose variable was never created, where the converter expected one. The SPIR-V builder then read an instruction that did not exist. Both now fail the conversion. Found by replaying the two saved inputs that still crashed. |
| `dxil-spirv/0007-reject-missing-types-in-element-pointers.patch` | A damaged shader could index into a type that does not exist, so the element-pointer type walk called a member of a null pointer. It now fails the parse. Found by the deep campaign. |
| `dxil-spirv/0008-reject-damaged-buffer-loads-and-stores.patch` | A damaged shader could load from a value with no type, or store with the value to store left out, in the buffer code. Both now fail the conversion. Found by the deep campaign. |
| `dxil-spirv/0009-reject-damaged-input-types.patch` | A damaged shader could give an input a type that is no id, which crashed the input load. The conversion fails instead. Found by a campaign that includes the tessellation stages. |
| `dxil-spirv/0010-reject-damaged-patch-constants.patch` | A damaged shader could load or store a patch constant that was never declared, which crashed in the SPIR-V builder. The conversion fails instead. |
| `dxil-spirv/0011-reject-resources-that-are-not-images.patch` | A damaged shader could use a resource that is not an image (a raw buffer) where an atomic or a size query needs an image, which crashed reading its dimensions. The conversion fails instead. |
| `dxil-spirv/0012-reject-values-with-missing-types-in-dominance-fixup.patch` | A damaged shader could give a value a type that is no id of the module, which crashed the structurizer when it asked what kind of type it was. Such a value is treated as not opaque. |
| `dxbc-spirv/0001-find-the-spir-v-headers-in-the-shared-copy.patch` | The SPIR-V headers are included from the repository's own copy, not from a submodule path. |
| `dxbc-spirv/0002-remove-an-extra-semicolon.patch` | A stray `;` in a struct, which clang's pedantic warnings reject. |
| `dxbc-spirv/0003-keep-every-component-of-an-input.patch` | The converter cut an input down to the components the shader uses. Metal wants the same type on both sides of a stage, and each shader is converted without the stage before it, so an input keeps every component of its signature entry. |
| `dxbc-spirv/0004-no-shift-by-an-unknown-shader-type.patch` | A damaged shader names a program type that is no stage, and the converter shifted by it: undefined behavior, which the sanitizer reports. The shift is left out for a type beyond the 32 bits. |
| `dxbc-spirv/0005-do-not-reserve-for-a-count-from-the-file.patch` | A damaged signature chunk names any number of entries, and the parser reserved room for them all before reading one. It reserves for at most 1024 and adds the rest as they are read. |
| `dxbc-spirv/0006-no-shift-by-a-stream-index-from-the-file.patch` | A geometry shader names the stream it writes by an index from the file, and the converter shifted by it: undefined behavior for a damaged one. An index of four or more is refused. |
| `spirv-cross/0001-stop-following-cyclic-expression-reads.patch` | Invalid SPIR-V (a damaged shader can produce a dependency cycle) made `track_expression_read` recurse until the stack ran out. It now stops with SPIRV-Cross's own error after a bounded depth, which the C API reports as a failed conversion. |
| `spirv-cross/0002-keep-access-chains-through-copies.patch` | A copy of a pointer to an array element was dereferenced a second time, so Metal rejected the source. DXC produces this for `groupshared` arrays written as another type; five MiniEngine shaders have it. |
| `spirv-cross/0003-packed-r11g11b10-storage-images.patch` | Metal has no read-write access for R11G11B10 textures. A storage image named by the caller is declared as `uint`, to be bound as an R32 view, and its loads and stores go through unpack and pack functions the caller supplies. |
| `spirv-cross/0004-ignore-output-locations-beyond-the-mask.patch` | A damaged shader could give a pixel output a location of 32 or more, which shifted a 32-bit mask by too much. Such an output is now left out. Found by the deep campaign. |
| `spirv-cross/0005-fixed-sample-mask-in-the-c-api.patch` | The pipeline's sample mask has to be applied in the pixel shader. The C++ interface has the option; this exposes it through the C one. |
| `spirv-cross/0006-size-the-workgroup-memory-clear-from-the-local-size.patch` | The loop that clears group-shared memory used `gl_WorkGroupSize`, which Metal has only when the shader uses that built-in, so a DXBC shader with group-shared arrays did not compile. A fixed group size is written as a number. |

## How this code is held to the project's standards

| Practice | Our code | Code in this directory |
|----------|----------|------------------------|
| Warnings as errors (`-Wall -Wextra -Wpedantic`), GCC and Clang, Linux and macOS | yes | yes, no suppression flags |
| Tests | unit and GPU tests | the shader conversion tests cover the paths we use; a corruption test feeds thousands of damaged shaders to the converter, in child processes, under the sanitizers |
| Formatting | `.clang-format`, checked by the gate | none: reformatting would break the patch workflow, so `third_party/.clang-format` turns it off |
| Static analysis | `.clang-tidy`, checked by the gate | measured, not gated (see `docs/transplant-plan.md`) |
| Provenance and licences | recorded in the repository | `SOURCES`, `lists/`, `patches/`, `manifest.sha256`, `THIRD_PARTY_NOTICES.md` |
| Tamper check | n/a | `tools/verify-vendor.sh` in the gate |
| Network access to build | none | none |

## What a malformed shader can still do

Damaged shaders are converted in child processes by `tests/unit/corrupt_shader_test.cpp`. The default run of 900 gives no unsafe outcome under the address and undefined behavior sanitizers. Sixteen longer campaigns of 6000 each, with GCC 13, gave three in 96000: one oversized shift in the bit-code reader and two null instructions in the SPIR-V builder; patch 0006 fixed the two null instructions. A deeper campaign then ran four seeds of 15000 rounds each (90000 damaged shaders per seed, since every round damages the saved shaders several ways) and found four more, which patches 0007, 0008 and spirv-cross 0004 fix: a missing type, a buffer load and a buffer store on values that were not what they should be, and an oversized shift on an output location. After those, the four seeds give no unsafe outcome. Four more seeds of 6000 rounds, with the three tessellation stages in the campaign, found three more unsafe inputs in a damaged input type and in patch constants (patches 0009 and 0010); after them the four seeds (168000 damaged shaders) give no unsafe outcome. The saved input for the original oversized shift in the bit-code reader still does not fail when replayed here, and its cause was not found, so it counts as open. Between 0.2 and 0.7 percent stop the process on purpose: the upstream authors treat a type mismatch inside the parsed program as fatal (`cast<T>` logs and calls `std::terminate`), and an allocation that fails stops the process. These are not memory errors. Removing them means turning each `cast` in the converter into an error return, and the shaders that reach them are ones DXC does not produce.

The conversion runs on a thread with a 128 MiB stack, because SPIRV-Cross recurses over expression chains. Studios whose shaders do not come from a trusted compiler should still run the conversion in a separate process. See `docs/deviations.md`.

## Left out on purpose

- dxbc-spirv, the DXBC translator. Planned for later as its own module (`docs/transplant-plan.md`).
- SPIRV-Tools, the upstream command line tools, tests, reference shaders and fuzzing code. None of it is compiled by the engine.

## Working with this directory

- `tools/verify-vendor.sh` checks every file against the manifest. A hand edit to a file here fails it; make the change as a patch instead.
- `tools/vendor-sync.sh <module>` rebuilds a module from upstream at the pinned commit, then applies the patches and refreshes the manifest. To update a module, change its commit in `SOURCES`, run the script, review the diff, and run the whole test suite on Linux and the Mac.
- `tools/vendor-closure.py` lists which files a configured build compiled and included, to confirm nothing unneeded is left after a change.
- Licence texts for everything here are in `THIRD_PARTY_NOTICES.md` at the repository root, produced by `tools/gen-notices.py`.
