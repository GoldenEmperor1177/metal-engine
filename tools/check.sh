#!/usr/bin/env bash
# The gate: formatting, the transplanted files, a Linux build, the unit tests, static analysis and
# the scan for things that must not leave the machine. Add --mac to also
# build and test on the Mac, --san to also run the unit tests under the address and undefined
# behavior sanitizers, or --tsan to run the multi-threading test under the thread sanitizer. Run it before every commit.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

# Heavy steps run in a scope limited to one core and 3 GiB, at the lowest priority and idle I/O.
# They also wait until at least 8 GiB of memory is free, so a busy desktop is never starved.
capped() {
    while [ "$(awk '/MemAvailable/ {print int($2/1048576)}' /proc/meminfo)" -lt 8 ]; do
        echo "waiting for 8 GiB of free memory"
        sleep 20
    done
    if command -v systemd-run > /dev/null; then
        systemd-run --user --scope -q -p CPUQuota=100% -p MemoryHigh=2G -p MemoryMax=3G -p MemorySwapMax=0 -p TasksMax=64 -p IOWeight=10 \
            ionice -c3 nice -n 19 "$@"
    else
        nice -n 19 "$@"
    fi
}

echo "format"
find src tests samples include ports -name '*.cpp' -o -name '*.h' -o -name '*.mm' \
    | grep -v '/generated/' | grep -v 'include/d3d12_uuids.h' \
    | xargs clang-format --dry-run -Werror

echo "third_party"
tools/verify-vendor.sh

echo "generated tables"
python3 tools/gen-spirv-grammar.py --check

echo "build and test"
capped cmake -S . -B build -G Ninja > /dev/null
capped cmake --build build -j1
capped ctest --test-dir build --output-on-failure

if command -v clang-tidy > /dev/null; then
    echo "tidy"
    # Tracked and new files alike. clang-tidy's own exit status is ignored on purpose: a diagnostic
    # in its output is what fails the gate, and the status cannot be trusted through the pipe.
    tidy_out=$(git ls-files -co --exclude-standard 'src/*.cpp' 'tests/*.cpp' 'samples/*.cpp' \
        | grep -v '/generated/' \
        | xargs systemd-run --user --scope -q -p CPUQuota=100% -p MemoryHigh=2G -p MemoryMax=3G -p MemorySwapMax=0 -p TasksMax=64 -p IOWeight=10 \
            ionice -c3 nice -n 19 clang-tidy -p build --quiet --warnings-as-errors='*' 2>&1 || true)
    if printf '%s\n' "$tidy_out" | grep -E 'warning:|error:'; then
        exit 1
    fi
fi

echo "scan"
tools/scan.sh

if [ "${1:-}" = "--san" ]; then
    echo "sanitizers"
    capped cmake -S . -B cmake-build-san -G Ninja -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined" \
        -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined" > /dev/null
    capped cmake --build cmake-build-san -j1
    ASAN_OPTIONS=detect_leaks=1 capped cmake-build-san/tests/unit/me_unit_tests
fi

if [ "${1:-}" = "--tsan" ]; then
    # The thread sanitizer runs the threads test alone: it cannot take the fuzz tests in its memory.
    echo "thread sanitizer"
    CC=clang CXX=clang++ capped cmake -S . -B cmake-build-tsan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer" \
        -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread" > /dev/null
    capped cmake --build cmake-build-tsan -j1
    ME_UNIT_ONLY=threads TSAN_OPTIONS="halt_on_error=1" capped cmake-build-tsan/tests/unit/me_unit_tests
fi

if [ "${1:-}" = "--mac" ]; then
    echo "mac"
    tools/mac-build.sh
fi
echo "ok"
