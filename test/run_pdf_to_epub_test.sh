#!/usr/bin/env bash
# Host test for the PDF -> EPUB converter (lib/Pdf). Fixtures: test/pdf_to_epub/fixtures
# (regenerate with test/pdf_to_epub/make_fixtures.py). Pass a fixture name to dump its EPUB.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build/pdf_to_epub"
BINARY="$BUILD_DIR/PdfToEpubTest"

mkdir -p "$BUILD_DIR"

# tinflate.c references checksum helpers lib/uzlib does not ship; the converter never calls
# uzlib_uncompress_chksum, so drop it at link time (as the firmware link does).
cc -O2 -ffunction-sections -c "$ROOT_DIR/lib/uzlib/src/tinflate.c" -I"$ROOT_DIR/lib/uzlib/src" -o "$BUILD_DIR/tinflate.o"

SOURCES=(
  "$ROOT_DIR/test/pdf_to_epub/PdfToEpubTest.cpp"
  "$ROOT_DIR/lib/Pdf/PdfStream.cpp"
  "$ROOT_DIR/lib/Pdf/PdfObject.cpp"
  "$ROOT_DIR/lib/Pdf/PdfDocument.cpp"
  "$ROOT_DIR/lib/Pdf/PdfFont.cpp"
  "$ROOT_DIR/lib/Pdf/PdfText.cpp"
  "$ROOT_DIR/lib/Pdf/PdfZipWriter.cpp"
  "$ROOT_DIR/lib/Pdf/PdfToEpub.cpp"
)

CXXFLAGS=(
  -std=c++20
  -Wall
  -Wextra
  -Wno-mismatched-new-delete  # the test's counting operator new/delete pair malloc/free on purpose
  -pthread
  -I"$ROOT_DIR/lib/Pdf"
  -I"$ROOT_DIR/lib/Memory"
  -I"$ROOT_DIR/lib/uzlib/src"
)

# Drop unreferenced code at link time: GNU ld and lld take --gc-sections, Apple's ld -dead_strip.
GC_SECTIONS="-Wl,--gc-sections"
if [ "$(uname -s)" = "Darwin" ]; then GC_SECTIONS="-Wl,-dead_strip"; fi

# 1. Sanitized build: memory errors and undefined behaviour.
c++ "${CXXFLAGS[@]}" -O1 -g -fsanitize=address,undefined "${SOURCES[@]}" "$BUILD_DIR/tinflate.o" \
  "$GC_SECTIONS" -o "$BINARY-asan"
echo "== sanitized"
"$BINARY-asan" "$ROOT_DIR/test/pdf_to_epub/fixtures" "$BUILD_DIR" "$@"

# 2. Plain build: also measures the conversion's stack high-water (ASAN hides it).
c++ "${CXXFLAGS[@]}" -O2 "${SOURCES[@]}" "$BUILD_DIR/tinflate.o" "$GC_SECTIONS" -o "$BINARY"
echo "== stack"
"$BINARY" "$ROOT_DIR/test/pdf_to_epub/fixtures" "$BUILD_DIR" "$@"
