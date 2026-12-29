#!/usr/bin/env bash
# Sync the source to the Mac and build and test it there.
# Host and path come from "Non Commited Files/mac.env" (MAC_HOST, MAC_DIR).
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck disable=SC1091
source "$root/Non Commited Files/mac.env"

rsync -a --delete \
    --exclude '.git/' --exclude 'build/' --exclude 'cmake-build-*/' --exclude 'Non Commited Files/' \
    "$root/" "$MAC_HOST:$MAC_DIR/"

ssh "$MAC_HOST" "export PATH=\$HOME/tools/bin:\$PATH; cd '$MAC_DIR' \
    && cmake -S . -B build -G Ninja \
    && nice cmake --build build -j2 \
    && ctest --test-dir build --output-on-failure \
    && tools/package-test.sh build"
