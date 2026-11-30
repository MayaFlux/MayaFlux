#!/usr/bin/env bash
set -euo pipefail

REPO="https://github.com/BinomialLLC/basis_universal"
API="https://api.github.com/repos/BinomialLLC/basis_universal"
TAG="v2_50"
DEST="$(cd "$(dirname "$0")/.." && pwd)/third_party/basisu"

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

mkdir "$TMP/source"
curl -fsSL "$REPO/archive/refs/tags/$TAG.tar.gz" -o "$TMP/basisu.tar.gz"
tar -xzf "$TMP/basisu.tar.gz" -C "$TMP/source" --strip-components=1
SHA=$(curl -fsSL -H "Accept: application/vnd.github.sha" "$API/commits/$TAG")

rm -rf "$DEST"
mkdir -p "$DEST/zstd"

# Only the transcoder; the encoder and tools are not used.
cp -R "$TMP/source/transcoder" "$DEST/"
cp "$TMP/source/LICENSE" "$TMP/source/NOTICE" "$DEST/"

# The transcoder includes "../zstd/zstd.h". Point that at the system zstd.
printf '#pragma once\n\n#include <zstd.h>\n' >"$DEST/zstd/zstd.h"

{
    echo "name:     basis_universal (transcoder only)"
    echo "repo:     $REPO.git"
    echo "ref:      $TAG"
    echo "commit:   $SHA"
    echo "license:  Apache-2.0"
    echo "vendored: $(date -u +%Y-%m-%d)"
} >"$DEST/VENDOR"

echo "Vendored basis_universal ($TAG @ ${SHA:0:8}) -> $DEST"
