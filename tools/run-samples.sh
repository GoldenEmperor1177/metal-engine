#!/usr/bin/env bash
# Run every sample with Metal's validation layer and fail if any of them fails. Needs a Mac.
# Then compare the pictures they drew with the saved ones in tests/golden.
# Usage: tools/run-samples.sh [build folder] [--update-golden]
#   --update-golden saves the new pictures as the references; look at them first.
set -euo pipefail

update=0
args=()
for arg in "$@"; do
    if [ "$arg" = "--update-golden" ]; then update=1; else args+=("$arg"); fi
done

root="$(cd "$(dirname "$0")/.." && pwd)"
build="$(cd "${args[0]:-$root/build}" && pwd)"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
cd "$out" # the samples that draw write their picture here

ran=0
failed=0
for folder in "$root"/samples/*/; do
    name="$(basename "$folder")"
    program="$build/samples/$name/$name"
    if [ ! -x "$program" ]; then
        echo "FAIL $name: not built"
        failed=$((failed + 1))
        continue
    fi
    ran=$((ran + 1))
    if ! MTL_DEBUG_LAYER=1 "$program" > "$name.log" 2>&1; then
        echo "FAIL $name"
        tail -5 "$name.log"
        failed=$((failed + 1))
    fi
done
# A sample with a DXBC twin runs it too, in its own folder, and its picture is compared with the
# same reference as the one the DXIL version drew.
mkdir -p "$out/dxbc"
for program in "$build"/samples/*/*_dxbc; do
    [ -x "$program" ] || continue
    name="$(basename "$program")"
    ran=$((ran + 1))
    if ! (cd "$out/dxbc" && MTL_DEBUG_LAYER=1 "$program" > "$name.log" 2>&1); then
        echo "FAIL $name"
        tail -5 "$out/dxbc/$name.log"
        failed=$((failed + 1))
    fi
done
echo "$ran samples run, $failed failed"
[ "$ran" -gt 0 ] && [ "$failed" -eq 0 ] || exit 1

if [ "$update" -eq 1 ]; then
    python3 "$root/tools/compare-images.py" "$root/tests/golden" "$out" --update
else
    # A sample that found this GPU lacks what it needs says "nothing to check" and draws no picture.
    skips=()
    for log in "$out"/*.log; do
        if grep -q "nothing to check" "$log"; then
            echo "skipped: $(basename "$log" .log)"
            skips+=(--skip "$(basename "$log" .log)")
        fi
    done
    python3 "$root/tools/compare-images.py" "$root/tests/golden" "$out" ${skips[@]+"${skips[@]}"}
    # Only the pictures a DXBC twin drew: the folder holds no others.
    python3 "$root/tools/compare-images.py" "$root/tests/golden" "$out/dxbc" --only-present
fi
