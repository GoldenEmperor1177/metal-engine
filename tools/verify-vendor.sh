#!/usr/bin/env bash
# Check every transplanted file against third_party/manifest.sha256. With --update, rewrite the
# manifest from the files as they are.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
manifest=third_party/manifest.sha256

list_files() {
    find third_party -type f \
        ! -path third_party/lists/'*' ! -path third_party/patches/'*' \
        ! -name manifest.sha256 ! -name SOURCES ! -name README.md ! -name CMakeLists.txt ! -name .clang-format \
        | LC_ALL=C sort
}

if [ "${1:-}" = "--update" ]; then
    list_files | xargs sha256sum > "$manifest"
    exit 0
fi

sha256sum --quiet -c "$manifest"
if ! diff <(list_files) <(awk '{ print $2 }' "$manifest" | LC_ALL=C sort) > /dev/null; then
    echo "third_party contains files that are not in the manifest" >&2
    exit 1
fi
