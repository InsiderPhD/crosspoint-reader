#pragma once

// Glyph coverage -> panel level for the 16-level paths
// (GfxRenderer::setGray16Levels). Each coverage value gets the driver level
// nearest in lightness (L*) to the tone it stands for, using the levels'
// measured L*. A clean image draw takes the ink/paper mix for that tone
// (coverageLevels); the Picco's text turn takes textTone(), which is the same
// mix reaching full ink early (TEXT_INK_FULL).

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gray16 {

// The levels' tones and which of them start with the deep black come from the
// display driver at runtime (HalDisplay::gray16LevelLstar, gray16DeepLevels,
// gray16TextSoftLevel): they follow the paths in force, which have changed
// (jpirnay's re-spread paths replaced picco-gray-cal's design set, whose levels
// 8-15 sat within 7 L* of black). Only the soft pull-back's frame count stays here.

// Frames of the in-turn pull-back for paths that have a soft level (deep black,
// then the largest pull-back). Straight after the deep black the pull is steep:
// 3 frames left the design paths' level at L* ~49, 6 at ~84 (CMD:TEXT16GRID,
// 2026-11-18); 5 lands it near 72.
constexpr uint8_t TEXT_SOFT_PULL = 5;

inline float lstarToY(float L) {
  const float f = (L + 16.0f) / 116.0f;
  return f > 6.0f / 29.0f ? f * f * f : 3.0f * (6.0f / 29.0f) * (6.0f / 29.0f) * (f - 4.0f / 29.0f);
}

inline float yToLstar(float Y) {
  const float f = Y > 0.008856f ? cbrtf(Y) : Y / (3.0f * (6.0f / 29.0f) * (6.0f / 29.0f)) + 4.0f / 29.0f;
  return 116.0f * f - 16.0f;
}

// out[c] = level for 4-bit coverage c (0 = no ink .. 15 = full ink) in a clean
// image draw (the X4 Pro's picture pages): c/15 stands for that share of ink
// over paper, a mix linear in reflectance.
inline void coverageLevels(uint8_t out[16], const float lstar[16]) {
  const float yWhite = lstarToY(lstar[0]);
  const float yInk = lstarToY(lstar[15]);
  for (int c = 0; c < 16; ++c) {
    const float target = yToLstar(yWhite - (yWhite - yInk) * (c / 15.0f));
    uint8_t best = 0;
    for (uint8_t l = 1; l < 16; ++l)
      if (std::fabs(lstar[l] - target) < std::fabs(lstar[best] - target)) best = l;
    out[c] = best;
  }
}

// The same for 8-bit coverage (TrueType glyphs kept at 8 bpp), c = 0..255.
inline void coverageLevels8(uint8_t out[256], const float lstar[16]) {
  const float yWhite = lstarToY(lstar[0]);
  const float yInk = lstarToY(lstar[15]);
  for (int c = 0; c < 256; ++c) {
    const float target = yToLstar(yWhite - (yWhite - yInk) * (c / 255.0f));
    uint8_t best = 0;
    for (uint8_t l = 1; l < 16; ++l)
      if (std::fabs(lstar[l] - target) < std::fabs(lstar[best] - target)) best = l;
    out[c] = best;
  }
}

// 16-level text: a glyph pixel carries ink in proportion to its coverage, as in
// the mix above, but is full ink from TEXT_INK_FULL of coverage instead of from
// all of it:
//
//   ink share, in reflectance = min(1, coverage / TEXT_INK_FULL)
//
// The proportion keeps a slanted stroke straight. At 235 ppi the eye averages
// neighbouring pixels, and it averages reflectance: a stroke reads even, and
// where it was drawn, when the ink across it adds up the same wherever the
// pixel grid cuts it. A curve that bends does not give that. A ramp even in
// lightness (tried first, with no ink at all under 12.5 % coverage) gives a
// 0.9 pixel stroke half as much ink again in the rows where it straddles two
// pixels as in the rows where it fills one, and the arms of a v come out in
// steps.
//
// The early full-ink point keeps the page from reading thin. With the plain
// mix only a pixel covered 99 % printed black on the Picco's levels, so one-
// and two-pixel strokes never reached it. 0.75 is the 2-bit glyph format's
// black cut: a stem gets the weight the 4-tone modes draw it with, and the
// 2-bit tones (table entries 5 and 10) keep levels 4 and 9.
constexpr float TEXT_INK_FULL = 0.75f;

// L* a 16-level text pixel aims at, for `coverage` 0..1 of it inside the glyph.
inline float textTone(const float coverage, const float lstarPaper, const float lstarInk) {
  const float ink = std::clamp(coverage / TEXT_INK_FULL, 0.0f, 1.0f);
  const float yPaper = lstarToY(lstarPaper);
  return yToLstar(yPaper - (yPaper - lstarToY(lstarInk)) * ink);
}

// Coverage (of 15) at or above which a pixel starts black in the 16-level text
// base, as on a B/W page. It sits between two neighbouring tones of the paths
// in force: level 8 (L* 33.6, not deep) just below it and level 9 (25.8, deep)
// from it up; textTone() passes between the two at 65 % coverage. One step
// lower and the deep side opens on level 6 (42.6), lighter than the pixels
// just under the split. The 2-bit dark tone (entry 10) is on the deep side, so
// a 2-bit font's base is its dark and black pixels. Check it again when the
// paths or their L* change (test/gray16_text_levels pins the table).
constexpr int TEXT_BASE_COVERAGE = 10;

// The level a 16-level text pixel of `coverage` (0..1) takes: the nearest in L*
// to textTone(), among the deep-path levels (deepLevels bits) when `deep`, the
// others when not, so the base (the deep levels, black) reads on its own.
inline uint8_t textLevel(const float coverage, const bool deep, const float lstar[16], const uint16_t deepLevels) {
  const float target = textTone(coverage, lstar[0], lstar[15]);
  int best = -1;
  for (int l = 0; l < 16; ++l) {
    if (((deepLevels >> l) & 1) != deep) continue;
    if (best < 0 || std::fabs(lstar[l] - target) < std::fabs(lstar[best] - target)) best = l;
  }
  return static_cast<uint8_t>(best);
}

// out[c] = level for 4-bit coverage c in 16-level text, c standing for c / 15
// (a 4-bit .cpfont): deep from TEXT_BASE_COVERAGE up.
inline void textCoverageLevels(uint8_t out[16], const float lstar[16], const uint16_t deepLevels) {
  for (int c = 0; c < 16; ++c) out[c] = textLevel(c / 15.0f, c >= TEXT_BASE_COVERAGE, lstar, deepLevels);
}

// The same for 8-bit coverage (TrueType glyphs kept at 8 bpp): out[c] for
// c = 0..255, the base split at the same coverage (TEXT_BASE_COVERAGE / 15).
inline void textCoverageLevels8(uint8_t out[256], const float lstar[16], const uint16_t deepLevels) {
  for (int c = 0; c < 256; ++c) out[c] = textLevel(c / 255.0f, c * 15 >= TEXT_BASE_COVERAGE * 255, lstar, deepLevels);
}

// The same for a 4-bit value that is 8-bit coverage >> 4: the built-in reader
// fonts of a CROSSPOINT_BUILTIN_FONTS_4BIT board (EpdFontData::toneInTopBits).
// Value v stands for the coverages 16v .. 16v + 15 of 255, not for v / 15, so
// it takes the level of the middle of that range, and the base split falls
// where that middle passes TEXT_BASE_COVERAGE / 15. Read as v / 15 these glyphs
// lose their lightest edge pixels (value 1, 6 to 12 % covered, rounds to paper)
// and a thin slanted stroke's ink varies a quarter more from row to row.
inline void textCoverageLevelsTopBits(uint8_t out[16], const float lstar[16], const uint16_t deepLevels) {
  out[0] = textLevel(0.0f, false, lstar, deepLevels);  // no ink; never drawn
  for (int v = 1; v < 16; ++v) {
    const int middle2 = 32 * v + 15;  // twice the middle of the range, of 510
    out[v] = textLevel(middle2 / 510.0f, middle2 * 15 >= TEXT_BASE_COVERAGE * 510, lstar, deepLevels);
  }
}

}  // namespace gray16
