# Contributing

Thank you for helping. This page explains what to check before you start, how to build and test, how to submit changes, and what a good contribution looks like.

- Questions and ideas can go to the community chat (see `docs/community.md`).
- Bugs, feature requests, and design decisions go in GitHub issues so they are not lost.

---

## Before you write code

- **No leaked or proprietary code.** Do not copy, paste, or adapt source code you are not allowed to share: Microsoft's closed-source runtime or drivers, leaked or decompiled code, game engines and samples under an incompatible licence, or code from your employer. Do not ask for it either. Work from the public D3D12 documentation, the public headers, and your own observations of behaviour. A change that includes such code will be removed, history included.
- **Licence.** The project is MIT licensed. By sending a change, you confirm that you wrote it (or have the right to send it) and that it may be distributed under that licence. Code taken from another open-source project goes in `third_party/` with its licence and patches—not into `src/`. Ask first.
- **Look first.** `docs/coverage.md` says what exists, and `docs/deviations.md` says what differs from Windows and why. If a feature cannot be implemented on Metal, it is listed there with the reason; check that before spending time on it.
- **Large changes: open an issue first.** A new feature, a change to how shaders are translated, or a change to the public headers is easier to review if the approach is agreed on before the code is written.

---

## How to submit a change

1. **Create a branch.** Do not commit large or experimental changes directly to `main`. Give your branch a short, descriptive name (for example, `docs/update-contributing` or `fix/swapchain-resize`).
2. **Make one focused change.** Keep each pull request scoped to a single fix, feature, or documentation update.
3. **Run the checks and tests** listed below (for documentation-only changes, verify that your Markdown links and formatting are clean).
4. **Open a pull request.** Describe the problem, what you changed, and the output of the tests you ran.

---

## AI-assisted contributions

AI tools (such as Claude, ChatGPT, or Copilot) are welcome as helpers, provided you follow these rules:

- **You are responsible for every line you submit.** Do not paste code or documentation you have not read, understood, and tested yourself.
- **Disclose AI use in the pull request.** Briefly note in your PR description which tool you used and what it helped with (for example, drafting prose or suggesting a test).
- **No unverified "AI slop."** Do not submit walls of generic, bloated, or hallucinated documentation and code. Keep changes concise, accurate, and grounded in the actual codebase.
- **Verify against the repo and public docs.** AI models frequently invent Direct3D 12 or Metal details—always check generated code or docs against the repository files and official public documentation.
- **No attribution trailers in commits.** As noted below, do not add AI co-author trailers or tool credits to your commit messages; the repository check fails on them.

---

## Building and testing

You need a Mac with Apple silicon, macOS 14 or newer, Xcode's command line tools, CMake 3.25 or newer, and Ninja.

```bash
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
tools/run-samples.sh build
```

`tools/run-samples.sh` runs every sample with Metal's validation enabled and compares the rendered output with the saved images in `tests/golden`. A sample that needs a feature your GPU lacks will report that and pass; it must not fail.

On Linux, the same commands build and test the portable parts without Metal, and `tools/check.sh` runs the full gate: formatting, a build with warnings as errors, the unit tests, `clang-tidy`, and a scan for things that must not be published.

---

## What a good change looks like

- **It has a test that fails without it.** A feature comes with a small D3D12 program in `samples/` that checks its own results (values read back, or an image compared against an exact expectation), or with a unit test in `tests/unit/`. Say how you checked it and on which GPU.
- **It follows the style around it.** C++20, formatted by `clang-format` with the repository's `.clang-format` (4 spaces, 100 columns). Format only C++ files; running it on Markdown, CMake files, or `.inc` files damages them. Warnings are errors.
- **Only `src/metal/` calls Metal.** The rest stays portable so that it builds and is tested on Linux.
- **It documents what it does not do.** If your change is partial, or Metal behaves differently from Direct3D 12, add a line to `docs/deviations.md` and update `docs/coverage.md`.
- **Commits are small and say what and why.** Use a prefix: `feat:`, `fix:`, `docs:`, `test:`, `perf:`, or `refactor:`, followed by a sentence in the present tense. Do not add attribution lines (a co-author trailer or a tool credit); the scan fails on them.
- **A pull request is one thing.** Describe the problem, what you changed, and the output of the tests you ran.

---

## Reporting a bug

Open an issue with:
- Your macOS version and chip.
- What you expected and what happened.
- The smallest program or sample that reproduces it.
- The messages from `ME_SetLogCallback` (refused shaders, textures, and states are explained there; see `docs/getting-started.md`).

Running with `MTL_DEBUG_LAYER=1` often names the cause. A crash in a program that is not yours needs the same details, plus the name of the program.

**Security problems** should not be filed as public issues. See the contact in `SECURITY.md` once it exists; until then, ask a maintainer for a private way to report it.

---

## Behaviour

Everyone taking part follows the [code of conduct](CODE_OF_CONDUCT.md).
