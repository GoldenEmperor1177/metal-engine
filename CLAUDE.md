# Metal Engine

A Direct3D 12 to Metal translation layer for macOS: programs written against D3D12 run on Apple
GPUs. MIT licensed. Start with `README.md`, then `docs/getting-started.md`; what is and is not
supported is in `docs/coverage.md` and `docs/deviations.md`, and the plan is `docs/roadmap.md`.

## Rules for commits

- Commit messages and pull request descriptions carry no attribution lines: no co-author trailer
  and no tool credit line. `tools/scan.sh` fails on them.
- Run `tools/check.sh` before a commit (formatting, a Linux build, unit tests, static analysis, the
  scan). On a Mac it cannot run all of it; there build with `cmake -S . -B build -G Ninja`, run
  `ctest --test-dir build`, and run the samples with `tools/run-samples.sh build`.
- Never run `clang-format` on files that are not C++ (`.md`, `CMakeLists.txt`, `.inc`).
- Keep personal details, hostnames and credentials out of the repository.

## Checking on a real screen

The windowed viewer was watched on a MacBook screen on 29 December 2026, with vsync on and off.
[`docs/mac-viewer-check.md`](docs/mac-viewer-check.md) has the steps for doing it again.
