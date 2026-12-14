#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build/glyph_bitmap"
BINARY="$BUILD_DIR/GlyphBitmapTest"

mkdir -p "$BUILD_DIR"

CXXFLAGS=(-std=c++20 -Wall -Wextra -pedantic -I"$ROOT_DIR/lib/GfxRenderer")
SOURCE="$ROOT_DIR/test/glyph_bitmap/GlyphBitmapTest.cpp"

# 1. Sanitized build: the blit reads glyph bitmaps and writes row bands at their very ends.
c++ "${CXXFLAGS[@]}" -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined "$SOURCE" -o "$BINARY-asan"
"$BINARY-asan" "$@"

# 2. Optimized build, as the firmware compiles it.
c++ "${CXXFLAGS[@]}" -O2 "$SOURCE" -o "$BINARY"
"$BINARY" "$@"
