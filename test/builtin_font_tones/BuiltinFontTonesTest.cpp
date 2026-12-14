// The built-in reader fonts come in two renders (lib/EpdFont/builtinFonts/all.h):
// 2-bit glyphs, and 4-bit ones (4bit/) for a board that draws 16-level text
// from them. The 4-bit render must be the 2-bit one with more tones, never a
// different font: outside the 16-level planes the renderer takes a 4-bit
// value's top two bits (EpdFontData::toneInTopBits, epdFontTone4), and what
// that draws has to be the 2-bit glyph pixel for pixel.
//
// Checked here on the generated headers themselves, through the code the
// firmware decodes them with: each group is inflated as FontDecompressor does
// (uzlib, one shot), laid out as getAlignedOffset() expects, and every glyph is
// repacked by glyphRows::compact() and read by glyphBitmap::valueAt().

#include <uzlib.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "EpdFontData.h"
#include "GlyphBitmap.h"
#include "GlyphRows.h"

// Both renders define the same objects (all.h links one of them), so each set
// gets a namespace. EpdFontData.h is already in, above, at global scope.
namespace two {
#include "builtinFonts/bookerly_10_bold.h"
#include "builtinFonts/bookerly_10_italic.h"
#include "builtinFonts/bookerly_10_regular.h"
#include "builtinFonts/bookerly_12_bold.h"
#include "builtinFonts/bookerly_12_italic.h"
#include "builtinFonts/bookerly_12_regular.h"
#include "builtinFonts/bookerly_14_bold.h"
#include "builtinFonts/bookerly_14_italic.h"
#include "builtinFonts/bookerly_14_regular.h"
#include "builtinFonts/bookerly_8_bold.h"
#include "builtinFonts/bookerly_8_italic.h"
#include "builtinFonts/bookerly_8_regular.h"
}  // namespace two
namespace four {
#include "builtinFonts/4bit/bookerly_10_bold.h"
#include "builtinFonts/4bit/bookerly_10_italic.h"
#include "builtinFonts/4bit/bookerly_10_regular.h"
#include "builtinFonts/4bit/bookerly_12_bold.h"
#include "builtinFonts/4bit/bookerly_12_italic.h"
#include "builtinFonts/4bit/bookerly_12_regular.h"
#include "builtinFonts/4bit/bookerly_14_bold.h"
#include "builtinFonts/4bit/bookerly_14_italic.h"
#include "builtinFonts/4bit/bookerly_14_regular.h"
#include "builtinFonts/4bit/bookerly_8_bold.h"
#include "builtinFonts/4bit/bookerly_8_italic.h"
#include "builtinFonts/4bit/bookerly_8_regular.h"
}  // namespace four

static int testsPassed = 0;
static int testsFailed = 0;

#define ASSERT_TRUE(cond)                                                \
  do {                                                                   \
    if (!(cond)) {                                                       \
      fprintf(stderr, "  FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      testsFailed++;                                                     \
      return;                                                            \
    }                                                                    \
  } while (0)

#define ASSERT_EQ(a, b)                                                                                      \
  do {                                                                                                       \
    if ((a) != (b)) {                                                                                        \
      fprintf(stderr, "  FAIL: %s:%d: %s == %d, expected %d\n", __FILE__, __LINE__, #a, (int)(a), (int)(b)); \
      testsFailed++;                                                                                         \
      return;                                                                                                \
    }                                                                                                        \
  } while (0)

#define PASS() testsPassed++

namespace {

struct FontPair {
  const char* name;
  const EpdFontData* two;
  const EpdFontData* four;
};

#define FONT_PAIR(font) {#font, &two::font, &four::font}
const FontPair kFonts[] = {
    FONT_PAIR(bookerly_8_regular),  FONT_PAIR(bookerly_8_italic),  FONT_PAIR(bookerly_8_bold),
    FONT_PAIR(bookerly_10_regular), FONT_PAIR(bookerly_10_italic), FONT_PAIR(bookerly_10_bold),
    FONT_PAIR(bookerly_12_regular), FONT_PAIR(bookerly_12_italic), FONT_PAIR(bookerly_12_bold),
    FONT_PAIR(bookerly_14_regular), FONT_PAIR(bookerly_14_italic), FONT_PAIR(bookerly_14_bold),
};

uint32_t glyphCount(const EpdFontData* font) {
  const EpdUnicodeInterval& last = font->intervals[font->intervalCount - 1];
  return last.offset + (last.last - last.first + 1);
}

// One group, inflated the way FontDecompressor::decompressGroup() does it:
// one shot, back-references against the output itself.
bool inflateGroup(const EpdFontData* font, const uint16_t groupIndex, std::vector<uint8_t>& out) {
  const EpdFontGroup& group = font->groups[groupIndex];
  out.assign(group.uncompressedSize, 0);
  uzlib_uncomp decomp = {};
  uzlib_uncompress_init(&decomp, nullptr, 0);
  decomp.source = &font->bitmap[group.compressedOffset];
  decomp.source_limit = decomp.source + group.compressedSize;
  decomp.dest_start = out.data();
  decomp.dest = out.data();
  decomp.dest_limit = out.data() + out.size();
  return uzlib_uncompress(&decomp) >= 0 && decomp.dest == decomp.dest_limit;
}

// Every glyph of `font` in the packed layout the renderer reads, decoded as
// the firmware decodes it. False if a group does not inflate to its stated
// size or its glyphs do not add up to it.
bool decodeFont(const EpdFontData* font, const uint8_t bits, std::vector<std::vector<uint8_t>>& glyphs) {
  const uint32_t count = glyphCount(font);
  glyphs.assign(count, {});
  std::vector<uint8_t> group;
  for (uint16_t g = 0; g < font->groupCount; g++) {
    if (!inflateGroup(font, g, group)) return false;
    uint32_t offset = 0;  // getAlignedOffset(): the aligned sizes of the group's earlier glyphs
    const auto take = [&](const uint32_t i) {
      const EpdGlyph& glyph = font->glyph[i];
      if (glyph.width == 0 || glyph.height == 0) return true;
      const uint32_t aligned = glyphRows::alignedBytes(glyph.width, glyph.height, bits);
      if (offset + aligned > group.size()) return false;
      if (glyph.dataLength != glyphRows::packedBytes(glyph.width, glyph.height, bits)) return false;
      glyphs[i].assign(glyph.dataLength, 0xA5);
      glyphRows::compact(&group[offset], glyphs[i].data(), glyph.width, glyph.height, bits);
      offset += aligned;
      return true;
    };
    if (font->glyphToGroup) {
      for (uint32_t i = 0; i < count; i++)
        if (font->glyphToGroup[i] == g && !take(i)) return false;
    } else {
      const EpdFontGroup& info = font->groups[g];
      for (uint32_t i = info.firstGlyphIndex; i < info.firstGlyphIndex + info.glyphCount; i++)
        if (!take(i)) return false;
    }
    if (offset != group.size()) return false;
  }
  return true;
}

void testRowLayouts() {
  // Aligned rows start on a byte, packed pixels run on: the same values either
  // way, at every width around a byte boundary, for both depths.
  uint32_t seed = 12345;
  const auto next = [&seed]() {
    seed = seed * 1664525u + 1013904223u;
    return static_cast<uint8_t>(seed >> 24);
  };
  for (const uint8_t bits : {uint8_t{2}, uint8_t{4}}) {
    const uint8_t perByte = static_cast<uint8_t>(8 / bits);
    const uint8_t mask = static_cast<uint8_t>((1u << bits) - 1);
    for (uint8_t width = 1; width <= 13; width++) {
      for (uint8_t height = 1; height <= 5; height++) {
        ASSERT_EQ(glyphRows::alignedRowBytes(width, bits), (width + perByte - 1) / perByte);
        ASSERT_EQ(glyphRows::packedBytes(width, height, bits), (width * height + perByte - 1) / perByte);
        std::vector<uint8_t> values(width * height);
        std::vector<uint8_t> aligned(glyphRows::alignedBytes(width, height, bits), 0);
        const uint32_t stride = glyphRows::alignedRowBytes(width, bits);
        for (int y = 0; y < height; y++) {
          for (int x = 0; x < width; x++) {
            const uint8_t v = next() & mask;
            values[y * width + x] = v;
            aligned[y * stride + x / perByte] |= static_cast<uint8_t>(v << ((perByte - 1 - x % perByte) * bits));
          }
        }
        // One guard byte either side: compact() writes packedBytes() and no more.
        const uint32_t packedLen = glyphRows::packedBytes(width, height, bits);
        std::vector<uint8_t> packed(packedLen + 2, 0x5A);
        glyphRows::compact(aligned.data(), packed.data() + 1, width, height, bits);
        ASSERT_EQ(packed.front(), 0x5A);
        ASSERT_EQ(packed.back(), 0x5A);
        for (int i = 0; i < width * height; i++) ASSERT_EQ(glyphBitmap::valueAt(packed.data() + 1, i, bits), values[i]);
        // Bits past the last pixel are zero, as the converter leaves them.
        const int usedBits = width * height * bits;
        if (usedBits % 8) ASSERT_EQ(packed[packedLen] & ((1 << (8 - usedBits % 8)) - 1), 0);
      }
    }
  }
  // Nothing to do, nothing written.
  uint8_t untouched = 0x77;
  glyphRows::compact(&untouched, &untouched, 0, 5, 4);
  glyphRows::compact(&untouched, &untouched, 5, 0, 2);
  ASSERT_EQ(untouched, 0x77);
  PASS();
}

void testToneOfAFourBitValue() {
  // Cut from 2-bit coverage: the top two bits, so the tones change at 4, 8, 12.
  for (int v = 0; v < 16; v++) ASSERT_EQ(epdFontTone4(static_cast<uint8_t>(v), true), v / 4);
  // A 4-bit .cpfont (round(15 x coverage)): the nearest of 0 / 5 / 10 / 15.
  constexpr uint8_t kNearest[16] = {0, 0, 0, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3};
  for (int v = 0; v < 16; v++) ASSERT_EQ(epdFontTone4(static_cast<uint8_t>(v), false), kNearest[v]);
  PASS();
}

void testFlags() {
  for (const FontPair& font : kFonts) {
    ASSERT_TRUE(font.two->is2Bit && !font.two->is4Bit && !font.two->toneInTopBits);
    ASSERT_TRUE(font.four->is4Bit && font.four->toneInTopBits && !font.four->is2Bit);
    ASSERT_TRUE(font.two->groups != nullptr && font.four->groups != nullptr);
  }
  PASS();
}

void testFourBitRenderIsTheTwoBitFont() {
  uint64_t pixels = 0;
  uint64_t histogram[16] = {};
  uint32_t largestGroup2 = 0, largestGroup4 = 0;
  std::vector<std::vector<uint8_t>> glyphs2, glyphs4;
  for (const FontPair& font : kFonts) {
    const uint32_t count = glyphCount(font.two);
    ASSERT_EQ(glyphCount(font.four), count);
    // Same layout: line metrics, and the tables a page is measured with.
    ASSERT_EQ(font.four->advanceY, font.two->advanceY);
    ASSERT_EQ(font.four->ascender, font.two->ascender);
    ASSERT_EQ(font.four->descender, font.two->descender);
    ASSERT_EQ(font.four->intervalCount, font.two->intervalCount);
    ASSERT_EQ(font.four->kernLeftEntryCount, font.two->kernLeftEntryCount);
    ASSERT_EQ(font.four->kernRightEntryCount, font.two->kernRightEntryCount);
    ASSERT_EQ(font.four->kernLeftClassCount, font.two->kernLeftClassCount);
    ASSERT_EQ(font.four->kernRightClassCount, font.two->kernRightClassCount);
    ASSERT_EQ(font.four->ligaturePairCount, font.two->ligaturePairCount);
    ASSERT_TRUE(
        memcmp(font.four->intervals, font.two->intervals, font.two->intervalCount * sizeof(EpdUnicodeInterval)) == 0);
    ASSERT_TRUE(memcmp(font.four->kernMatrix, font.two->kernMatrix,
                       static_cast<size_t>(font.two->kernLeftClassCount) * font.two->kernRightClassCount) == 0);
    ASSERT_TRUE(memcmp(font.four->kernLeftClasses, font.two->kernLeftClasses,
                       font.two->kernLeftEntryCount * sizeof(EpdKernClassEntry)) == 0);
    ASSERT_TRUE(memcmp(font.four->kernRightClasses, font.two->kernRightClasses,
                       font.two->kernRightEntryCount * sizeof(EpdKernClassEntry)) == 0);
    ASSERT_TRUE(memcmp(font.four->ligaturePairs, font.two->ligaturePairs,
                       font.two->ligaturePairCount * sizeof(EpdLigaturePair)) == 0);

    ASSERT_TRUE(decodeFont(font.two, 2, glyphs2));
    ASSERT_TRUE(decodeFont(font.four, 4, glyphs4));
    for (uint16_t g = 0; g < font.two->groupCount; g++)
      if (font.two->groups[g].uncompressedSize > largestGroup2) largestGroup2 = font.two->groups[g].uncompressedSize;
    for (uint16_t g = 0; g < font.four->groupCount; g++)
      if (font.four->groups[g].uncompressedSize > largestGroup4) largestGroup4 = font.four->groups[g].uncompressedSize;

    for (uint32_t i = 0; i < count; i++) {
      const EpdGlyph& a = font.two->glyph[i];
      const EpdGlyph& b = font.four->glyph[i];
      ASSERT_TRUE(a.width == b.width && a.height == b.height && a.advanceX == b.advanceX && a.left == b.left &&
                  a.top == b.top);
      const int area = a.width * a.height;
      for (int p = 0; p < area; p++) {
        const uint8_t value = glyphBitmap::valueAt(glyphs4[i].data(), p, 4);
        if (epdFontTone4(value, true) != glyphBitmap::valueAt(glyphs2[i].data(), p, 2)) {
          fprintf(stderr, "  FAIL: %s glyph %u pixel %d: 4-bit %u is tone %u, 2-bit font has %u\n", font.name,
                  static_cast<unsigned>(i), p, value, epdFontTone4(value, true),
                  glyphBitmap::valueAt(glyphs2[i].data(), p, 2));
          testsFailed++;
          return;
        }
        histogram[value]++;
      }
      pixels += static_cast<uint64_t>(area);
    }
  }
  // Sixteen tones, all in use: the render is not the 2-bit font spread out.
  for (int v = 0; v < 16; v++) ASSERT_TRUE(histogram[v] > 0);
  printf("  %llu glyph pixels in %d fonts: every 4-bit value's top two bits are the 2-bit font's tone\n",
         static_cast<unsigned long long>(pixels), static_cast<int>(sizeof(kFonts) / sizeof(kFonts[0])));
  printf("  largest decompressed group: %u bytes at 2 bits, %u at 4\n", static_cast<unsigned>(largestGroup2),
         static_cast<unsigned>(largestGroup4));
  PASS();
}

}  // namespace

int main() {
  testRowLayouts();
  testToneOfAFourBitValue();
  testFlags();
  testFourBitRenderIsTheTwoBitFont();

  printf("%d passed, %d failed\n", testsPassed, testsFailed);
  return testsFailed == 0 ? 0 : 1;
}
