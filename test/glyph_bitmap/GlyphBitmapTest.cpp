// Host test for glyphBitmap::draw (lib/GfxRenderer/GlyphBitmap.h): the 1/2-bit
// paths every board uses, and the 4-bit path the Picco's 16-level text uses
// (one 1 bpp plane per level bit, folded back into levels). Whole glyphs of
// all three depths go out through the byte blit (GlyphBlit.h), which is checked
// against a pixel-at-a-time reference.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "GlyphBitmap.h"

using glyphBitmap::Clip;
using glyphBitmap::Frame;
using glyphBitmap::Levels;
using glyphBitmap::Target;

namespace {
constexpr int W = 16, H = 4, STRIDE = W / 8;

bool ink(const std::vector<uint8_t>& fb, int x, int y) { return !((fb[y * STRIDE + x / 8] >> (7 - x % 8)) & 1); }

std::vector<uint8_t> drawGlyph(const uint8_t* bitmap, int w, int h, uint8_t bits, Levels levels, Clip clip) {
  std::vector<uint8_t> fb(STRIDE * H, 0xFF);  // white
  const Target t{fb.data(), W, STRIDE, 0, H, Frame{1, 0, 1, 0, 0, 1}};
  glyphBitmap::draw(bitmap, w, h, bits, levels, t, clip);
  return fb;
}

// Pack 4-bit values, rows bit-contiguous, high nibble first.
std::vector<uint8_t> pack4(const std::vector<uint8_t>& v) {
  std::vector<uint8_t> out((v.size() + 1) / 2, 0);
  for (size_t i = 0; i < v.size(); ++i) out[i / 2] |= static_cast<uint8_t>(v[i] << ((i & 1) ? 0 : 4));
  return out;
}

// Whole 1-, 2- and 4-bit glyphs through draw() (the byte blit) against one
// pixel at a time: random glyphs, pens (set, clear or leave, per value), glyph
// axes (every rotation and mirror), row bands and backgrounds. The glyph is on
// the panel horizontally, as GfxRenderer guarantees, and may hang over either
// edge of the band. Bitmaps are exact-size and the band is fenced, so the
// sanitized run catches a read or a write past either.
bool blitMatchesReference(const int rounds) {
  constexpr int PW = 64, PSTRIDE = PW / 8, FENCE = 16;
  static constexpr int kAxes[8][4] = {{1, 0, 0, 1}, {1, 0, 0, -1}, {-1, 0, 0, 1}, {-1, 0, 0, -1},
                                      {0, 1, 1, 0}, {0, 1, -1, 0}, {0, -1, 1, 0}, {0, -1, -1, 0}};
  uint32_t seed = 0x2545F491u;
  const auto rnd = [&seed](const int n) {
    seed = seed * 1664525u + 1013904223u;
    return static_cast<int>((seed >> 8) % static_cast<uint32_t>(n));
  };
  for (int round = 0; round < rounds; ++round) {
    const uint8_t bits = static_cast<uint8_t>(1u << rnd(3));
    const int w = 1 + rnd(21), h = 1 + rnd(21);
    std::vector<uint8_t> bitmap((w * h * bits + 7) / 8);
    const bool sparse = rnd(3) == 0;  // mostly white, so the all-white skips run too
    for (auto& b : bitmap) b = (sparse && rnd(4)) ? 0 : static_cast<uint8_t>(rnd(256));
    Levels levels{0, 0};
    for (int v = 0; v < (1 << bits); ++v) {
      const int pen = rnd(4);
      if (pen == 0) levels.setBits |= static_cast<uint16_t>(1u << v);
      if (pen == 1 || pen == 2) levels.clearBits |= static_cast<uint16_t>(1u << v);
    }
    const int* axes = kAxes[rnd(8)];
    const int dxX = axes[0], dxY = axes[1], dyX = axes[2], dyY = axes[3];
    // Glyph extent along physical x, and where the origin may sit to keep it on the panel.
    const int spanX = dxX != 0 ? w : h;
    const int stepX = dxX != 0 ? dxX : dyX;
    const int minX = stepX < 0 ? spanX - 1 : 0;
    const int maxX = stepX < 0 ? PW - 1 : PW - spanX;
    const int originY = rnd(7), rows = 1 + rnd(40);
    const Frame frame{minX + rnd(maxX - minX + 1), originY - 24 + rnd(rows + 48), dxX, dxY, dyX, dyY};

    std::vector<uint8_t> drawn(FENCE + rows * PSTRIDE + FENCE);
    for (auto& b : drawn) b = static_cast<uint8_t>(rnd(256));
    std::vector<uint8_t> expected = drawn;

    const Target target{drawn.data() + FENCE, PW, PSTRIDE, originY, rows, frame};
    glyphBitmap::draw(bitmap.data(), w, h, bits, levels, target, Clip{0, 0, w, h});

    for (int gy = 0; gy < h; ++gy) {
      for (int gx = 0; gx < w; ++gx) {
        const uint16_t bit = static_cast<uint16_t>(1u << glyphBitmap::valueAt(bitmap.data(), gy * w + gx, bits));
        const int px = frame.x + gx * dxX + gy * dyX;
        const int row = frame.y + gx * dxY + gy * dyY - originY;
        if (row < 0 || row >= rows) continue;
        uint8_t& byte = expected[FENCE + row * PSTRIDE + px / 8];
        const uint8_t mask = static_cast<uint8_t>(0x80u >> (px % 8));
        if (levels.clearBits & bit) byte &= static_cast<uint8_t>(~mask);
        if (levels.setBits & bit) byte |= mask;
      }
    }
    if (drawn != expected) {
      std::printf(
          "blit differs: round %d, %d-bit %dx%d at (%d, %d) axes {%d, %d, %d, %d}, band %d+%d, pens %04x/%04x\n", round,
          bits, w, h, frame.x, frame.y, dxX, dxY, dyX, dyY, originY, rows, levels.setBits, levels.clearBits);
      return false;
    }
  }
  return true;
}
}  // namespace

int main() {
  // 2-bit: values 0..3 in one row; BW-style masks ink every non-white value.
  {
    const uint8_t glyph[] = {0b00011011};  // 0, 1, 2, 3
    const auto fb = drawGlyph(glyph, 4, 1, 2, Levels{0, 0b1110}, Clip{0, 0, 4, 1});
    assert(!ink(fb, 1, 0) && ink(fb, 2, 0) && ink(fb, 3, 0) && ink(fb, 4, 0));
    // Overlay-style: only value 1 paints, white (set) instead of black.
    std::vector<uint8_t> pre(STRIDE * H, 0x00);
    const Target t{pre.data(), W, STRIDE, 0, H, Frame{1, 0, 1, 0, 0, 1}};
    glyphBitmap::draw(glyph, 4, 1, 2, Levels{0b0010, 0}, t, Clip{0, 0, 4, 1});
    assert(!ink(pre, 2, 0) && ink(pre, 1, 0) && ink(pre, 3, 0));
  }
  // 1-bit unchanged.
  {
    const uint8_t glyph[] = {0b10100000};
    const auto fb = drawGlyph(glyph, 3, 1, 1, Levels{0, 0b10}, Clip{0, 0, 3, 1});
    assert(ink(fb, 1, 0) && !ink(fb, 2, 0) && ink(fb, 3, 0));
  }
  // 4-bit decode, odd width so rows run through a byte: 5 x 3.
  std::vector<uint8_t> values;
  for (int i = 0; i < 15; ++i) values.push_back(static_cast<uint8_t>(i + 1));  // 1..15
  const auto glyph4 = pack4(values);
  for (int i = 0; i < 15; ++i) assert(glyphBitmap::valueAt(glyph4.data(), i, 4) == values[i]);
  // Planes: value v inks in plane p iff bit p of v; the four planes rebuild v.
  int rebuilt[15] = {};
  for (int plane = 0; plane < 4; ++plane) {
    Levels lv{0, 0};
    for (int v = 1; v < 16; ++v)
      if ((v >> plane) & 1) lv.clearBits |= static_cast<uint16_t>(1u << v);
    const auto fb = drawGlyph(glyph4.data(), 5, 3, 4, lv, Clip{0, 0, 5, 3});
    for (int i = 0; i < 15; ++i)
      if (ink(fb, 1 + i % 5, i / 5)) rebuilt[i] |= 1 << plane;
  }
  for (int i = 0; i < 15; ++i) assert(rebuilt[i] == values[i]);
  // Clipping on the 4-bit path: only glyph columns 1..2 of rows 0..1.
  {
    Levels all{0, 0xFFFE};
    const auto fb = drawGlyph(glyph4.data(), 5, 3, 4, all, Clip{1, 0, 3, 2});
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) assert(ink(fb, x, y) == (y < 2 && x >= 2 && x <= 3));
  }
  // 8-bit: one byte per pixel; draw8 follows the per-value action table and
  // clips like draw(). 4 x 2 glyph, values 0, 64, 128, 255 per row.
  {
    const uint8_t glyph8[] = {0, 64, 128, 255, 255, 128, 64, 0};
    for (int i = 0; i < 8; ++i) assert(glyphBitmap::valueAt(glyph8, i, 8) == glyph8[i]);
    uint8_t action[256] = {};
    for (int v = 128; v < 256; ++v) action[v] = 2;  // ink from half coverage
    action[64] = 1;                                 // 64 sets (white) on a black page
    std::vector<uint8_t> fb(STRIDE * H, 0xFF);
    const Target t{fb.data(), W, STRIDE, 0, H, Frame{1, 0, 1, 0, 0, 1}};
    glyphBitmap::draw8(glyph8, 4, 2, action, t, Clip{0, 0, 4, 2});
    assert(!ink(fb, 1, 0) && !ink(fb, 2, 0) && ink(fb, 3, 0) && ink(fb, 4, 0));
    assert(ink(fb, 1, 1) && ink(fb, 2, 1) && !ink(fb, 3, 1) && !ink(fb, 4, 1));
    std::vector<uint8_t> black(STRIDE * H, 0x00);
    const Target tb{black.data(), W, STRIDE, 0, H, Frame{1, 0, 1, 0, 0, 1}};
    glyphBitmap::draw8(glyph8, 4, 2, action, tb, Clip{0, 0, 4, 2});
    assert(!ink(black, 2, 0) && ink(black, 1, 0));  // 64 -> white, 0 untouched
    // Clipped to glyph column 3 of row 0 only.
    std::vector<uint8_t> clipped(STRIDE * H, 0xFF);
    const Target tc{clipped.data(), W, STRIDE, 0, H, Frame{1, 0, 1, 0, 0, 1}};
    glyphBitmap::draw8(glyph8, 4, 2, action, tc, Clip{3, 0, 4, 1});
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) assert(ink(clipped, x, y) == (y == 0 && x == 4));
  }
  // The byte blit, at every depth it takes.
  {
    const bool blitMatches = blitMatchesReference(200000);
    assert(blitMatches);
    (void)blitMatches;
  }
  std::printf("GlyphBitmapTest: 1/2-bit paths, 4/8-bit decode, plane fold, clipping and the byte blit passed\n");
  return 0;
}
