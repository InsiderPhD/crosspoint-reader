// 16-level text on the Picco maps each glyph pixel's coverage to one of the
// panel's 16 levels (src/platform/Gray16Levels.h). Two earlier curves failed in
// opposite ways: the plain ink/paper mix printed black only at 99 % coverage,
// so the page read thin and soft; a ramp even in lightness fixed the weight but
// put half as much ink again where a thin stroke straddled two pixels as where
// it filled one, and diagonals stepped. Pinned here: ink in proportion to
// coverage (in reflectance, which is what the eye averages), full ink from the
// 2-bit format's black cut, a stroke inked evenly wherever the grid cuts it, a
// pixel that never gets lighter as its coverage rises, one base split for 4-
// and 8-bit glyphs, and the table of the built-in fonts' 4-bit values (8-bit
// coverage >> 4), which stand for a range of coverage each, not for v / 15.

#include <cmath>
#include <cstdint>
#include <cstdio>

#include "src/platform/Gray16Levels.h"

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

// The Picco driver's defaults (freeink-sdk Ssd2677Driver.cpp
// kGray16DefaultLstar, Ssd2677Gray16Luts.h kGray16DefaultPaths): L* of each
// level, and the levels whose path starts with the deep black. Copy both again
// when they change there.
constexpr float kLstar[16] = {70.6f, 64.9f, 61.4f, 57.2f, 54.4f, 49.1f, 42.6f, 38.3f,
                              33.6f, 25.8f, 23.8f, 18.7f, 16.0f, 13.4f, 11.6f, 7.9f};
constexpr uint16_t kDeep = (1u << 6) | (1u << 9) | (1u << 10) | (1u << 12) | (1u << 15);

bool isDeep(const uint8_t level) { return (kDeep >> level) & 1; }

// Share of full ink `level` prints, in reflectance: what a pixel adds to the
// ink the eye sums across a stroke.
float inkShare(const uint8_t level) {
  const float yPaper = gray16::lstarToY(kLstar[0]);
  return (yPaper - gray16::lstarToY(kLstar[level])) / (yPaper - gray16::lstarToY(kLstar[15]));
}

struct StrokeInk {
  float least;
  float most;
  float mean;
  float uneven;  // standard deviation over the mean
};

// Ink a vertical stroke `width` pixels wide puts down per row, at 64 positions
// of its left edge across a pixel: the ink shares of the pixels it covers.
// levelOf(c) is the level of a pixel whose 8-bit coverage is c.
template <typename LevelOf>
StrokeInk strokeInkAcrossGrid(const float width, const LevelOf levelOf) {
  constexpr int kSteps = 64;
  float inks[kSteps];
  StrokeInk result{1e9f, 0.0f, 0.0f, 0.0f};
  for (int k = 0; k < kSteps; k++) {
    const float offset = static_cast<float>(k) / kSteps;
    float ink = 0.0f;
    for (int px = 0; px < 4; px++) {
      const float left = std::fmax(static_cast<float>(px), offset);
      const float right = std::fmin(static_cast<float>(px + 1), offset + width);
      const float covered = std::fmax(0.0f, right - left);
      ink += inkShare(levelOf(static_cast<int>(std::lround(covered * 255.0f))));
    }
    inks[k] = ink;
    result.least = std::fmin(result.least, ink);
    result.most = std::fmax(result.most, ink);
    result.mean += ink / kSteps;
  }
  float variance = 0.0f;
  for (const float ink : inks) variance += (ink - result.mean) * (ink - result.mean) / kSteps;
  result.uneven = std::sqrt(variance) / result.mean;
  return result;
}

// An 8-bit glyph's pixels, and a built-in 4-bit glyph's (8-bit coverage >> 4).
StrokeInk strokeInk8(const uint8_t levels8[256], const float width) {
  return strokeInkAcrossGrid(width, [levels8](const int c) { return levels8[c]; });
}
StrokeInk strokeInkTopBits(const uint8_t levels[16], const float width) {
  return strokeInkAcrossGrid(width, [levels](const int c) { return levels[c >> 4]; });
}

void testInkIsProportionalToCoverage() {
  // In reflectance, the ink a pixel aims at is its coverage over
  // TEXT_INK_FULL: a straight line from paper to full ink.
  const float yPaper = gray16::lstarToY(70.6f);
  const float yInk = gray16::lstarToY(7.9f);
  for (const float coverage : {0.15f, 0.30f, 0.45f, 0.60f}) {
    const float share = (yPaper - gray16::lstarToY(gray16::textTone(coverage, 70.6f, 7.9f))) / (yPaper - yInk);
    ASSERT_TRUE(std::fabs(share - coverage / gray16::TEXT_INK_FULL) < 0.005f);
  }
  // Paper with no coverage, full ink from TEXT_INK_FULL up.
  ASSERT_TRUE(std::fabs(gray16::textTone(0.0f, 70.6f, 7.9f) - 70.6f) < 0.01f);
  ASSERT_TRUE(std::fabs(gray16::textTone(gray16::TEXT_INK_FULL, 70.6f, 7.9f) - 7.9f) < 0.01f);
  ASSERT_TRUE(std::fabs(gray16::textTone(1.0f, 70.6f, 7.9f) - 7.9f) < 0.01f);
  PASS();
}

void testPiccoTableIsPinned() {
  uint8_t levels[16];
  gray16::textCoverageLevels(levels, kLstar, kDeep);
  constexpr uint8_t kExpected[16] = {0, 0, 1, 2, 3, 4, 5, 5, 7, 7, 9, 12, 15, 15, 15, 15};
  for (int c = 0; c < 16; c++) ASSERT_EQ(levels[c], kExpected[c]);
  PASS();
}

void testTwoBitTonesKeepTheirLevels() {
  // A 2-bit font takes table entries 5 and 10 for its two grays: levels 4 and
  // 9 (L* 54.4 and 25.8), a little under half and nine tenths inked.
  uint8_t levels[16];
  gray16::textCoverageLevels(levels, kLstar, kDeep);
  ASSERT_EQ(levels[0], 0);
  ASSERT_EQ(levels[5], 4);
  ASSERT_EQ(levels[10], 9);
  ASSERT_EQ(levels[15], 15);
  PASS();
}

void testThinStrokeInksEvenly() {
  // A stroke 0.9 pixels wide (the thin arm of a v at the default size) should
  // get the same ink wherever the pixel grid cuts it; what is left is the
  // spacing of the panel's 16 levels and the pixel that cannot go past black.
  // Between the lightest and the heaviest position the plain mix gave 44 %
  // and the lightness ramp 49 % (14 % as a deviation); the plain mix was even
  // (7 %) only because it was thin, 0.92 of ink for 0.9 of stroke.
  uint8_t levels8[256];
  gray16::textCoverageLevels8(levels8, kLstar, kDeep);
  const StrokeInk thin = strokeInk8(levels8, 0.9f);
  ASSERT_TRUE((thin.most - thin.least) / thin.mean < 0.30f);
  ASSERT_TRUE(thin.uneven < 0.10f);
  ASSERT_TRUE(thin.mean > 1.05f);
  PASS();
}

void testStemKeepsItsWeight() {
  uint8_t levels8[256];
  gray16::textCoverageLevels8(levels8, kLstar, kDeep);
  // A pixel the 2-bit format calls black (75 % and up) is black.
  for (int c = 192; c < 256; c++) ASSERT_EQ(levels8[c], 15);
  // No dead zone under it: a pixel a tenth covered already carries ink.
  ASSERT_TRUE(levels8[26] >= 1);
  ASSERT_EQ(levels8[0], 0);
  // A 1.7 pixel stem is drawn with more ink than it covers, not less (the
  // plain mix averaged 1.72 and left its single dark pixel gray).
  const StrokeInk stem = strokeInk8(levels8, 1.7f);
  ASSERT_TRUE(stem.mean > 1.85f && stem.mean < 2.05f);
  PASS();
}

void testToneNeverLightensWithCoverage() {
  // A pixel covered more than its neighbour must not print lighter: the deep
  // and the other levels interleave in lightness, so a base split in the wrong
  // place reverses the edge (TEXT_BASE_COVERAGE).
  uint8_t levels8[256];
  gray16::textCoverageLevels8(levels8, kLstar, kDeep);
  for (int c = 1; c < 256; c++) ASSERT_TRUE(kLstar[levels8[c]] <= kLstar[levels8[c - 1]]);
  uint8_t levels[16];
  gray16::textCoverageLevels(levels, kLstar, kDeep);
  for (int c = 1; c < 16; c++) ASSERT_TRUE(kLstar[levels[c]] <= kLstar[levels[c - 1]]);
  PASS();
}

void testBaseSplitsAtTheSameCoverage() {
  // The base draws the deep levels black. Both tables must call the same
  // coverages deep, or a page mixing 2-bit and TrueType glyphs gets two bases.
  uint8_t levels[16];
  uint8_t levels8[256];
  gray16::textCoverageLevels(levels, kLstar, kDeep);
  gray16::textCoverageLevels8(levels8, kLstar, kDeep);
  for (int c = 0; c < 16; c++) ASSERT_EQ(isDeep(levels[c]), c >= gray16::TEXT_BASE_COVERAGE);
  for (int c = 0; c < 256; c++) ASSERT_EQ(isDeep(levels8[c]), c * 15 >= gray16::TEXT_BASE_COVERAGE * 255);
  PASS();
}

void testTopBitsTableIsPinned() {
  // Value v of a built-in 4-bit glyph is 8-bit coverage 16v .. 16v + 15: the
  // level of the middle of that range. Against the v / 15 table, value 1 (6 to
  // 12 % covered) carries ink and value 10 (63 to 69 %) stays under the split.
  uint8_t levels[16];
  gray16::textCoverageLevelsTopBits(levels, kLstar, kDeep);
  constexpr uint8_t kExpected[16] = {0, 1, 1, 2, 3, 4, 5, 5, 7, 7, 8, 12, 15, 15, 15, 15};
  for (int v = 0; v < 16; v++) ASSERT_EQ(levels[v], kExpected[v]);
  PASS();
}

void testTopBitsTableFollowsTheEightBitOne() {
  // Each value sits between the 8-bit table's levels either side of the middle
  // of its range, splits the base at the same coverage, and never lightens.
  uint8_t levels[16];
  uint8_t levels8[256];
  gray16::textCoverageLevelsTopBits(levels, kLstar, kDeep);
  gray16::textCoverageLevels8(levels8, kLstar, kDeep);
  ASSERT_EQ(levels[0], 0);
  for (int v = 1; v < 16; v++) {
    ASSERT_TRUE(kLstar[levels[v]] <= kLstar[levels8[16 * v + 7]]);
    ASSERT_TRUE(kLstar[levels[v]] >= kLstar[levels8[16 * v + 8]]);
    ASSERT_EQ(isDeep(levels[v]), (32 * v + 15) * 15 >= gray16::TEXT_BASE_COVERAGE * 510);
    ASSERT_TRUE(kLstar[levels[v]] <= kLstar[levels[v - 1]]);
  }
  // The values the 2-bit font draws black (12 and up: coverage 75 % and up).
  for (int v = 12; v < 16; v++) ASSERT_EQ(levels[v], 15);
  PASS();
}

void testTopBitsStrokeInksEvenly() {
  // The thin stroke again, through the built-in fonts' 4-bit values: 9 % of
  // deviation against the 8-bit glyphs' 8 %, where the same values read as
  // v / 15 give 10 % and the 2-bit font's four tones 18 %.
  uint8_t levels[16];
  uint8_t plain[16];
  gray16::textCoverageLevelsTopBits(levels, kLstar, kDeep);
  gray16::textCoverageLevels(plain, kLstar, kDeep);
  const StrokeInk thin = strokeInkTopBits(levels, 0.9f);
  ASSERT_TRUE(thin.uneven < 0.10f);
  ASSERT_TRUE(thin.uneven < strokeInkTopBits(plain, 0.9f).uneven);
  uint8_t twoBit[16];  // the 2-bit font: tone = value >> 2, at table entries 0 / 5 / 10 / 15
  for (int v = 0; v < 16; v++) twoBit[v] = plain[(v >> 2) * 5];
  ASSERT_TRUE(thin.uneven < 0.6f * strokeInkTopBits(twoBit, 0.9f).uneven);
  const StrokeInk stem = strokeInkTopBits(levels, 1.7f);
  ASSERT_TRUE(stem.mean > 1.85f && stem.mean < 2.05f);
  PASS();
}

}  // namespace

int main() {
  testInkIsProportionalToCoverage();
  testPiccoTableIsPinned();
  testTwoBitTonesKeepTheirLevels();
  testThinStrokeInksEvenly();
  testStemKeepsItsWeight();
  testToneNeverLightensWithCoverage();
  testBaseSplitsAtTheSameCoverage();
  testTopBitsTableIsPinned();
  testTopBitsTableFollowsTheEightBitOne();
  testTopBitsStrokeInksEvenly();

  printf("%d passed, %d failed\n", testsPassed, testsFailed);
  return testsFailed == 0 ? 0 : 1;
}
