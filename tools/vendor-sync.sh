#!/usr/bin/env bash
# Rebuild third_party/<module> from upstream: fetch the pinned commit into a temporary directory,
# copy the files named in third_party/lists/<module>.txt, apply third_party/patches/<module>/*.patch,
# then refresh third_party/manifest.sha256.
# Upstream code is only copied, never built or run from the download directory.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
module="${1:?usage: vendor-sync.sh <module>}"
read -r url commit < <(awk -v m="$module" '$1 == m { print $2, $3 }' "$root/third_party/SOURCES")
[ -n "${url:-}" ] || { echo "unknown module: $module" >&2; exit 1; }

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
git -C "$work" init -q upstream
git -C "$work/upstream" fetch -q --depth 1 "$url" "$commit"
git -C "$work/upstream" checkout -q FETCH_HEAD

dest="$root/third_party/$module"
rm -rf "$dest"
mkdir -p "$dest"
while IFS= read -r file; do
    mkdir -p "$dest/$(dirname "$file")"
    cp "$work/upstream/$file" "$dest/$file"
done < "$root/third_party/lists/$module.txt"

for patch_file in "$root/third_party/patches/$module"/*.patch; do
    [ -e "$patch_file" ] || continue
    patch -d "$dest" -p1 --no-backup-if-mismatch < "$patch_file"
done

"$root/tools/verify-vendor.sh" --update
echo "$module: $(wc -l < "$root/third_party/lists/$module.txt") files at ${commit:0:10}"
