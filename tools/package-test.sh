#!/usr/bin/env bash
# Installs a finished Mac build into a temporary folder, builds a program against the installed
# package only, and runs it. Usage: tools/package-test.sh [build folder]
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
build="$(cd "${1:-$root/build}" && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cmake --install "$build" --prefix "$work/prefix" > "$work/install.log"
cmake -S "$root/tests/package" -B "$work/build" -DCMAKE_PREFIX_PATH="$work/prefix" \
    -DME_SOURCE_DIR="$root" > "$work/configure.log"
cmake --build "$work/build" > "$work/build.log" || { tail -20 "$work/build.log"; exit 1; }
(cd "$work" && MTL_DEBUG_LAYER=1 build/triangle triangle.png > run.log 2>&1) ||
    { tail -5 "$work/run.log"; exit 1; }
echo "package ok"
