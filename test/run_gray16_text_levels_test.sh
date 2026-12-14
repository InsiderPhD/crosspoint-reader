#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build/gray16_text_levels"
BINARY="$BUILD_DIR/Gray16TextLevelsTest"

mkdir -p "$BUILD_DIR"

SOURCES=(
  "$ROOT_DIR/test/gray16_text_levels/Gray16TextLevelsTest.cpp"
)

CXXFLAGS=(
  -std=c++20
  -O2
  -Wall
  -Wextra
  -pedantic
  -I"$ROOT_DIR"
)

c++ "${CXXFLAGS[@]}" "${SOURCES[@]}" -o "$BINARY"

"$BINARY" "$@"
