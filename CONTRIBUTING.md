# # Contributing

Thank you for helping. This page says what to check before you start, how to build and test, and
what a good change looks like. Questions and ideas can go to the community chat (see
[`docs/community.md`](docs/community.md)); bugs, feature requests and decisions go in GitHub issues,
so that they are not lost.

## Before you write code

- **No leaked or proprietary code.** Do not copy, paste or adapt source you are not allowed to
  share: Microsoft's closed-source runtime or drivers, leaked or decompiled code, game engines and
  samples under a licence that does not allow it, or code from your employer. Do not ask for it
  either. Work from the public D3D12 documentation, the public headers and your own observations of
  behaviour. A change that includes such code will be removed, history included.
- **Licence.** The project is MIT licensed. By sending a change you say that you wrote it (or have
  the right to send it) and that it may be distributed under that licence. Code taken from another
  open source project goes in `third_party/` with its licence and patches, not into `src/`; ask
  first.
- **Look first.** [`docs/coverage.md`](docs/coverage.md) says what exists, and
  [`docs/deviations.md`](docs/deviations.md) says what differs from Windows and why. A feature that
  Metal cannot do is listed there with the reason; check that before spending time on it.
- **Large changes: open an issue first.** A new feature, a change to how shaders are translated or
  to the public headers is easier to review if the approach is agreed on before the code exists.

## Building and testing

You need a Mac with Apple silicon, macOS 14 or newer, Xcode's command line tools, CMake 3.25 or
newer and Ninja.

```
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
tools/run-samples.sh build
```

`tools/run-samples.sh` runs every sample with Metal's validation on and compares the pictures they
draw with the saved ones in `tests/golden`. A sample that needs a feature your GPU lacks says so and
passes; it must not fail. On Linux the same commands build and test the portable parts, without
Metal, and `tools/check.sh` runs the whole gate: formatting, a build with warnings as errors, the
unit tests, `clang-tidy` and a scan for things that must not be published.

## What a good change looks like

- **It has a test that fails without it.** A feature comes with a small D3D12 program in `samples/`
  that checks its own results (values read back, or a picture compared with an exact expectation),
  or with a unit test in `tests/unit/`. Say how you checked it, and on which GPU.
- **It follows the style around it.** C++20, formatted by `clang-format` with the repository's
  `.clang-format` (4 spaces, 100 columns). Format only C++ files; running it on Markdown, CMake files
  or `.inc` files damages them. Warnings are errors.
- **Only `src/metal/` calls Metal.** The rest stays portable, so that it builds and is tested on
  Linux.
- **It documents what it does not do.** If your change is partial, or Metal behaves differently from
  Direct3D 12, add a line to `docs/deviations.md` and update `docs/coverage.md`.
- **Commits are small and say what and why.** Use a prefix: `feat:`, `fix:`, `docs:`, `test:`,
  `perf:` or `refactor:`, then a sentence in the present tense. Do not add attribution lines (a
  co-author trailer or a tool credit); the scan fails on them.
- **A pull request is one thing.** Describe the problem, what you changed, and the output of the
  tests you ran.

## Reporting a bug

Open an issue with: the macOS version and the chip, what you expected and what happened, the
smallest program or sample that shows it, and the messages from `ME_SetLogCallback` (refused
shaders, textures and states are explained there; see `docs/getting-started.md`). Running with
`MTL_DEBUG_LAYER=1` often names the cause. A crash in a program that is not yours needs the same,
plus what the program is.

Security problems should not be filed as public issues; see the contact in `SECURITY.md` once it
exists, and until then ask a maintainer for a private way to send it.

## Behaviour

Everyone taking part follows the [code of conduct](CODE_OF_CONDUCT.md).
