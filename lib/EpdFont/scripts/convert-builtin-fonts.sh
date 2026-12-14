#!/bin/bash

set -e

cd "$(dirname "$0")"

# Bookerly is the only built-in reader family, at 8/10/12/14 pt (Small/Medium/Large/X-Large).
# Every other reading family (Inter, OpenDyslexic, JetBrains Mono, ...) is an SD card font:
# see sd-fonts.yaml / build-sd-fonts.py. NotoSans is a UI font only (notosans_8_regular, the
# shared SMALL_FONT).
#
# After running this, regenerate the font ids: bash build-font-ids.sh > ../../../src/fontIds.h

# Script coverage the reader family deliberately does NOT carry. These blocks are
# only ever reached by book text, and they are the two most expensive in the set:
# Cyrillic and Vietnamese together are a large share of the compressed glyph data.
#
# They also set the RAM ceiling. Compressed fonts are grouped by Unicode block and
# each group decompresses whole into one contiguous malloc, so the largest block
# fixes the peak contiguous demand.
#
# The UI fonts below (ubuntu 10/12 = UI_10/UI_12_FONT_ID, and notosans_8_regular =
# SMALL_FONT_ID) are generated WITHOUT these exclusions and WITHOUT --compress, so
# the four Cyrillic UI languages (Russian, Ukrainian, Belarusian, Kazakh) render
# exactly as before — including their own names in the language picker. Ubuntu
# covers 0x400-0x45F and 0x48A-0x4F9, which spans the Kazakh letters.
#
# What is given up: book *content* in Cyrillic or Vietnamese scripts with the
# built-in font. An SD family with the cyrillic preset covers it.
READER_EXCLUDE_INTERVALS=(
  --exclude-intervals 0x0400,0x04FF  # Cyrillic
  --exclude-intervals 0x1EA0,0x1EF9  # Vietnamese Extended (precomposed tone marks)
  --exclude-intervals 0x01A0,0x01A1  # Latin Ext-B: Ơ/ơ, Vietnamese-only
  --exclude-intervals 0x01AF,0x01B0  # Latin Ext-B: Ư/ư, Vietnamese-only
)

READER_FONT_STYLES=("Regular" "Italic" "Bold")
BOOKERLY_FONT_SIZES=(8 10 12 14)

# Each reader font is generated twice from the same FreeType render: 2-bit
# (four tones) for every board, and 4-bit (sixteen levels) under 4bit/ for
# boards that draw 16-level text from the built-in font
# (CROSSPOINT_BUILTIN_FONTS_4BIT, lib/DevicePolicy: the Picco). A build links
# one of the two (all.h). The 4-bit value's top two bits are the 2-bit tone, so
# such a board draws everything else exactly as the 2-bit font would;
# verify_compression.py --parent-of checks that pixel by pixel below.
mkdir -p ../builtinFonts/4bit

for size in ${BOOKERLY_FONT_SIZES[@]}; do
  for style in ${READER_FONT_STYLES[@]}; do
    font_name="bookerly_${size}_$(echo $style | tr '[:upper:]' '[:lower:]')"
    font_path="../builtinFonts/source/Bookerly/Bookerly-${style}.ttf"
    output_path="../builtinFonts/${font_name}.h"
    python3 fontconvert.py $font_name $size $font_path --2bit --compress --pnum "${READER_EXCLUDE_INTERVALS[@]}" > $output_path
    echo "Generated $output_path"
    output_path="../builtinFonts/4bit/${font_name}.h"
    python3 fontconvert.py $font_name $size $font_path --4bit --compress --pnum "${READER_EXCLUDE_INTERVALS[@]}" > $output_path
    echo "Generated $output_path"
  done
done

# 14 is only linked into builds with -DCROSSPOINT_UI_FONT_LARGE=1 (src/main.cpp).
UI_FONT_SIZES=(10 12 14)
UI_FONT_STYLES=("Regular" "Bold")

for size in ${UI_FONT_SIZES[@]}; do
  for style in ${UI_FONT_STYLES[@]}; do
    font_name="ubuntu_${size}_$(echo $style | tr '[:upper:]' '[:lower:]')"
    font_path="../builtinFonts/source/Ubuntu/Ubuntu-${style}.ttf"
    output_path="../builtinFonts/${font_name}.h"
    python3 fontconvert.py $font_name $size $font_path > $output_path
    echo "Generated $output_path"
  done
done

python3 fontconvert.py notosans_8_regular 8 ../builtinFonts/source/NotoSans/NotoSans-Regular.ttf > ../builtinFonts/notosans_8_regular.h

echo ""
echo "Running compression verification..."
python3 verify_compression.py ../builtinFonts/
python3 verify_compression.py ../builtinFonts/4bit/ --parent-of ../builtinFonts/
