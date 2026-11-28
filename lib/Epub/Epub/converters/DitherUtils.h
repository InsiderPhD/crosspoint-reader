#pragma once

#include <stdint.h>

// 4x4 Bayer matrix for ordered dithering
inline constexpr uint8_t bayer4x4[4][4] = {
    {0, 8, 2, 10},
    {12, 4, 14, 6},
    {3, 11, 1, 9},
    {15, 7, 13, 5},
};

namespace bayer4Detail {

// A cell's offset, (bayer - 8) * 5, is -40..35: about half the quantization step of 64 either way.
constexpr int kLowestOffset = -40;
constexpr int kOffsetSpan = 75;

// What applyBayerDither4Level() reads. The level of clamp(gray + offset) depends on the sum alone: the steps at 64, 128
// and 192 all lie inside 0..255, so the clamp never moves a sum across one. So a cell keeps its offset, shifted to
// 0..75, and `level` holds the level of every sum from -40 to 290, shifted the same way: per pixel two table reads
// (91 bytes, in flash) where the clamps and the quantization took compares and branches, for every pixel of every
// decoded picture. Ported from Witchhunt Reader (4ceab1368) with our thresholds, so the .pxc bytes do not change.
struct Tables {
  uint8_t offset[4][4];
  uint8_t level[256 + kOffsetSpan];
};

constexpr uint8_t quantizeGray4Level(const int gray) { return gray < 64 ? 0 : gray < 128 ? 1 : gray < 192 ? 2 : 3; }

constexpr Tables makeTables() {
  Tables t{};
  for (int y = 0; y < 4; y++) {
    for (int x = 0; x < 4; x++) {
      t.offset[y][x] = static_cast<uint8_t>((bayer4x4[y][x] - 8) * 5 - kLowestOffset);
    }
  }
  for (int i = 0; i < 256 + kOffsetSpan; i++) {
    int sum = i + kLowestOffset;
    if (sum < 0) sum = 0;
    if (sum > 255) sum = 255;
    t.level[i] = quantizeGray4Level(sum);
  }
  return t;
}

inline constexpr Tables kTables = makeTables();

}  // namespace bayer4Detail

// Apply Bayer dithering and quantize to 4 levels (0-3): the level of clamp(gray + (bayer - 8) * 5) with steps at
// 64, 128 and 192. Stateless - works correctly with any pixel processing order.
inline uint8_t applyBayerDither4Level(uint8_t gray, int x, int y) {
  return bayer4Detail::kTables.level[gray + bayer4Detail::kTables.offset[y & 3][x & 3]];
}

// Bayer-dithered 4-bit ink level (0 white .. 15 black) for the 16-level planes'
// .px4 cache: floor(ink * 15 / 255 + (t + 0.5) / 16) with t the 0..15 matrix
// entry, in 1/4080ths so it stays integer. A flat tone lands on its level; a
// tone between two levels mixes them in the Bayer pattern.
inline uint8_t applyBayerDither16Level(uint8_t gray, int x, int y) {
  const int ink = 255 - gray;
  const int t = bayer4x4[y & 3][x & 3];
  const int level = (ink * 240 + (2 * t + 1) * 128) / 4080;
  return level > 15 ? 15 : static_cast<uint8_t>(level);
}

// A decoded pixel's cache value: the 2-bit tone (0 black .. 3 white) of the
// .pxc, or with levels4 the 4-bit ink level of the .px4.
inline uint8_t quantizeImagePixel(uint8_t gray, int x, int y, bool useDithering, bool levels4) {
  if (levels4) {
    return useDithering ? applyBayerDither16Level(gray, x, y) : static_cast<uint8_t>(((255 - gray) * 15 + 127) / 255);
  }
  if (useDithering) return applyBayerDither4Level(gray, x, y);
  const uint8_t tone = gray / 85;
  return tone > 3 ? 3 : tone;
}
