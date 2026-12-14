#!/usr/bin/env bash
# Host test for the two renders of the built-in reader fonts (2-bit, and 4-bit under
# lib/EpdFont/builtinFonts/4bit/): decodes the generated headers with the firmware's own
# row repacking and checks the 4-bit render is the 2-bit font pixel for pixel in its top
# two bits. Run it after lib/EpdFont/scripts/convert-builtin-fonts.sh.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build/builtin_font_tones"
BINARY="$BUILD_DIR/BuiltinFontTonesTest"

mkdir -p "$BUILD_DIR"

# tinflate.c references checksum helpers lib/uzlib does not ship; nothing here calls
# uzlib_uncompress_chksum, so drop it at link time (as the firmware link does).
cc -O2 -ffunction-sections -c "$ROOT_DIR/lib/uzlib/src/tinflate.c" -I"$ROOT_DIR/lib/uzlib/src" -o "$BUILD_DIR/tinflate.o"

CXXFLAGS=(
  -std=c++20
  -O2
  -Wall
  -Wextra
  -pedantic
  -Wno-missing-field-initializers  # the 2-bit headers end their EpdFontData before the 4-bit members
  -I"$ROOT_DIR/lib/EpdFont"
  -I"$ROOT_DIR/lib/GfxRenderer"
  -I"$ROOT_DIR/lib/uzlib/src"
)

# Drop unreferenced code at link time: GNU ld and lld take --gc-sections, Apple's ld -dead_strip.
GC_SECTIONS="-Wl,--gc-sections"
if [ "$(uname -s)" = "Darwin" ]; then GC_SECTIONS="-Wl,-dead_strip"; fi

c++ "${CXXFLAGS[@]}" "$ROOT_DIR/test/builtin_font_tones/BuiltinFontTonesTest.cpp" "$BUILD_DIR/tinflate.o" \
  "$GC_SECTIONS" -o "$BINARY"

"$BINARY" "$@"
