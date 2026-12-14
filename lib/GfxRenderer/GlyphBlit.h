#pragma once

#include <algorithm>
#include <cstdint>

#include "BitMatrix8.h"

// Byte-at-a-time glyph blitters for 1-bit, 2-bit and 4-bit packed glyphs. glyphBitmap::draw() (GlyphBitmap.h) hands
// a glyph here when it is whole (no caller clip); 8-bit glyphs and clipped glyphs keep the per-pixel path.
//
// The per-pixel path costs one read-modify-write of a framebuffer byte per inked pixel. Here a glyph row is read
// eight pixels at a time and merged into a physical row as one or two byte writes:
//
//  - Glyph x along physical x (landscape, or portrait text rotated 90 degrees): each glyph row is one physical row.
//    Eight pixels become one byte of flags per pen and go in with one merge (two bytes when the chunk straddles a
//    byte boundary). A chunk that runs right to left is bit-reversed first.
//  - Glyph x along physical y (portrait, or landscape rotated text): each glyph COLUMN is one physical row. An 8 x 8
//    block of the glyph is read as eight row bytes of flags, transposed (BitMatrix8.h) into eight column bytes, and
//    each column byte goes to its physical row with one merge. The bitmap is still read sequentially, a row at a
//    time; only the flags are turned.
//
// Pens: the caller's Levels say, per source value, whether the framebuffer bit is set (white), cleared (ink) or left
// alone. Both pens are computed for every chunk and merged together, so an absolute grey plane (every value writes,
// some set and others clear) is one call, the same as a sparse B/W or overlay-mask glyph where one pen is empty.
//
// Row addressing is band-relative: `buffer` holds physical rows [originY, originY + rows) and rows outside the band
// are dropped, which is the strip-target clip the per-pixel path applies. The caller guarantees the glyph lies on the
// panel horizontally; chunks are still bounded by the row's bytes so a stray placement cannot write past a row.
//
// Ported from Witchhunt Reader's GlyphBlit.h (one pen, one function per orientation) and recast on the physical
// frame GfxRenderer already derives for every glyph, so the two rotation cases cover all four orientations and both
// text rotations.
namespace glyphBlit {

// Physical placement of glyph pixel (0, 0) and the physical step for one move along the glyph's x and y axes: an
// orthogonal unit rotation, each axis +/-1 on exactly one component.
struct Placement {
  uint8_t* buffer;  // first byte of physical row originY
  int width;        // panel width in pixels
  int stride;       // bytes per physical row
  int originY;      // first physical row held by buffer
  int rows;         // rows held by buffer
  int x, y;
  int dxX, dxY;
  int dyX, dyY;
};

// Merge eight MSB-aligned flag bits into a physical row at bit position `pos` (bit 7 of the flags lands on pixel
// `pos`): `clearBits` clear their framebuffer bits (ink), `setBits` set them (white). The two never overlap. A
// negative `pos` drops the off-row leading pixels; nothing is written past the row's last byte.
inline void mergeRow(uint8_t* const row, int pos, uint8_t setBits, uint8_t clearBits, const int stride) {
  int byteIdx;
  int shift;
  if (pos < 0) {
    const int neg = -pos;
    if (neg >= 8) return;
    setBits = static_cast<uint8_t>(setBits << neg);
    clearBits = static_cast<uint8_t>(clearBits << neg);
    byteIdx = 0;
    shift = 0;
  } else {
    byteIdx = pos >> 3;
    shift = pos & 7;
  }
  if (byteIdx >= stride) return;
  row[byteIdx] = static_cast<uint8_t>((row[byteIdx] & ~(clearBits >> shift)) | (setBits >> shift));
  if (shift > 0 && byteIdx + 1 < stride) {
    const auto spillClear = static_cast<uint8_t>(clearBits << (8 - shift));
    const auto spillSet = static_cast<uint8_t>(setBits << (8 - shift));
    row[byteIdx + 1] = static_cast<uint8_t>((row[byteIdx + 1] & ~spillClear) | spillSet);
  }
}

// Up to 8 bits of a 1-bit MSB-first packed bitmap from bit `bitPos`, MSB-aligned (bit 7 = first pixel), the lower
// (8 - count) bits zero. All `count` bits lie inside the bitmap.
inline uint8_t bits1(const uint8_t* bitmap, const int bitPos, const int count) {
  const int byteIdx = bitPos >> 3;
  const int bitOff = bitPos & 7;
  uint8_t result;
  if (bitOff == 0) {
    result = bitmap[byteIdx];
  } else if (count <= 8 - bitOff) {
    result = static_cast<uint8_t>(bitmap[byteIdx] << bitOff);
  } else {
    result = static_cast<uint8_t>((static_cast<uint16_t>(bitmap[byteIdx]) << 8 | bitmap[byteIdx + 1]) >> (8 - bitOff));
  }
  if (count < 8) result &= static_cast<uint8_t>(0xFF << (8 - count));
  return result;
}

// Eight pixels of a 2-bit glyph from pixel `p` on, as a 16-bit word (pixel k in bits 15 - 2k and 14 - 2k): the first
// `count` of them (1..8) and 0 for the rest, whatever follows in the bitmap. Rows are packed tight, so a row may start
// anywhere in a byte. Nothing at or past byte `bytes` is read.
inline uint32_t word2(const uint8_t* const bitmap, const int bytes, const int p, const int count) {
  const int b = p >> 2;
  uint32_t w = static_cast<uint32_t>(bitmap[b]) << 16;
  if (b + 2 < bytes) {
    w |= (static_cast<uint32_t>(bitmap[b + 1]) << 8) | bitmap[b + 2];
  } else if (b + 1 < bytes) {
    w |= static_cast<uint32_t>(bitmap[b + 1]) << 8;
  }
  w = ((w << ((p & 3) * 2)) >> 8) & 0xFFFFu;
  return w & (0xFFFFu << (16 - 2 * count));
}

// The low-bit positions (14 - 2k) of the first `count` pixels of a 16-bit word: where a pixel exists at all. A white
// pen must not paint the padding past a short row or glyph edge.
inline uint32_t valid2(const int count) { return 0x5555u & (0xFFFFu << (16 - 2 * count)); }

// A pen over 2-bit values as whole-word selectors: v[n] is all ones when source value n takes the pen.
struct Select {
  uint32_t v[4];
  bool any() const { return (v[0] | v[1] | v[2] | v[3]) != 0; }
};

inline Select selectOf(const uint16_t bits) {
  return {{(bits & 0x1) ? ~0u : 0u, (bits & 0x2) ? ~0u : 0u, (bits & 0x4) ? ~0u : 0u, (bits & 0x8) ? ~0u : 0u}};
}

// For two 16-bit words of 2-bit pixels (one in each half of `w`, their existing pixels in `valid`): a flag in each
// pixel's low bit where its value takes the pen. Garbage in the high-bit positions is harmless, gatherPairs() masks
// it.
inline uint32_t penFlags(const uint32_t w, const uint32_t valid, const Select& s) {
  const uint32_t h = w >> 1;  // each pixel's high bit moved onto its low bit
  uint32_t f = (s.v[3] & w & h) | (s.v[2] & h & ~w) | (s.v[1] & w & ~h);
  if (s.v[0]) f |= ~(w | h) & valid;
  return f;
}

// One pen's byte for a 1-bit row chunk: `ink` has bit 7 - k set where pixel k is 1, `present` where pixel k exists.
inline uint8_t pen1(const uint8_t ink, const uint8_t present, const uint16_t bits) {
  uint8_t f = 0;
  if (bits & 0x2) f |= ink;
  if (bits & 0x1) f |= static_cast<uint8_t>(~ink & present);
  return f;
}

// Both pens' bytes for up to eight pixels of a 4-bit glyph from pixel `p` on (two pixels a byte, high nibble first,
// rows packed tight so a row may start on either nibble): bit 7 - k set where pixel k's value takes the pen, the
// lower (8 - count) bits zero. Sixteen values do not fold into word-wide selectors as four do (penFlags), so the
// values are read one by one; what the chunk saves is the framebuffer side, one merge instead of a read-modify-write
// per painted pixel.
struct Pens {
  uint8_t set;
  uint8_t clear;
};

inline Pens pens4(const uint8_t* const bitmap, int p, const int count, const uint16_t setBits,
                  const uint16_t clearBits) {
  uint32_t set = 0;
  uint32_t clear = 0;
  for (int k = 0; k < count; k++, p++) {
    const uint32_t value = (bitmap[p >> 1] >> ((p & 1) ? 0 : 4)) & 0x0Fu;
    set = (set << 1) | ((setBits >> value) & 1u);
    clear = (clear << 1) | ((clearBits >> value) & 1u);
  }
  return {static_cast<uint8_t>(set << (8 - count)), static_cast<uint8_t>(clear << (8 - count))};
}

// Glyph x runs along physical x: each glyph row is one physical row, drawn in chunks of eight pixels.
inline void blitRows(const uint8_t* bitmap, const int width, const int height, const uint8_t bits,
                     const uint16_t setBits, const uint16_t clearBits, const Placement& p) {
  const int bytes2 = (width * height + 3) / 4;
  const Select setSel = selectOf(setBits);
  const Select clearSel = selectOf(clearBits);
  for (int gy = 0; gy < height; gy++) {
    const int rowY = p.y + gy * p.dyY - p.originY;
    if (static_cast<unsigned>(rowY) >= static_cast<unsigned>(p.rows)) continue;
    uint8_t* const row = p.buffer + rowY * p.stride;
    const int rowStart = gy * width;
    for (int gx = 0; gx < width; gx += 8) {
      const int count = std::min(8, width - gx);
      uint8_t set8;
      uint8_t clear8;
      if (bits == 2) {
        const uint32_t w = word2(bitmap, bytes2, rowStart + gx, count);
        const uint32_t valid = valid2(count);
        set8 = static_cast<uint8_t>(bitMatrix::gatherPairs(penFlags(w, valid, setSel)));
        clear8 = static_cast<uint8_t>(bitMatrix::gatherPairs(penFlags(w, valid, clearSel)));
      } else if (bits == 4) {
        const Pens pens = pens4(bitmap, rowStart + gx, count, setBits, clearBits);
        set8 = pens.set;
        clear8 = pens.clear;
      } else {
        const uint8_t ink = bits1(bitmap, rowStart + gx, count);
        const auto present = static_cast<uint8_t>(0xFF << (8 - count));
        set8 = pen1(ink, present, setBits);
        clear8 = pen1(ink, present, clearBits);
      }
      if ((set8 | clear8) == 0) continue;
      int pos;
      if (p.dxX > 0) {
        pos = p.x + gx;
      } else {
        // The chunk's last pixel is its leftmost physical one: reverse the flags.
        pos = p.x - (gx + count - 1);
        set8 = bitMatrix::reverse8(static_cast<uint8_t>(set8 >> (8 - count)));
        clear8 = bitMatrix::reverse8(static_cast<uint8_t>(clear8 >> (8 - count)));
      }
      if (pos + count <= 0 || pos >= p.width) continue;
      mergeRow(row, pos, set8, clear8, p.stride);
    }
  }
}

// Glyph x runs along physical y: each glyph column is one physical row. Blocks of eight glyph rows by eight columns
// are turned with the bit-matrix transpose; matrix row r is glyph row gy + r, or gy + count - 1 - r when glyph y runs
// against physical x, so that bit 7 of a column's byte is its leftmost physical pixel either way.
inline void blitColumns(const uint8_t* bitmap, const int width, const int height, const uint8_t bits,
                        const uint16_t setBits, const uint16_t clearBits, const Placement& p) {
  const int bytes2 = (width * height + 3) / 4;
  const Select setSel = selectOf(setBits);
  const Select clearSel = selectOf(clearBits);
  const bool wantSet = setSel.any();
  const bool wantClear = clearSel.any();
  for (int gy = 0; gy < height; gy += 8) {
    const int count = std::min(8, height - gy);
    const int pos = p.dyX > 0 ? p.x + gy : p.x - (gy + count - 1);
    if (pos + count <= 0 || pos >= p.width) continue;
    for (int gx = 0; gx < width; gx += 8) {
      const int cols = std::min(8, width - gx);
      uint32_t hiS = 0, loS = 0, hiC = 0, loC = 0;
      if (bits == 2) {
        uint32_t words[8] = {};
        uint32_t valid[8] = {};
        uint32_t any = 0;
        const uint32_t rowValid = valid2(cols);
        int pix = gy * width + gx;
        for (int r = 0; r < count; r++, pix += width) {
          const int slot = p.dyX > 0 ? r : count - 1 - r;
          words[slot] = word2(bitmap, bytes2, pix, cols);
          valid[slot] = rowValid;
          any |= words[slot];
        }
        if (any == 0 && !setSel.v[0] && !clearSel.v[0]) continue;  // all white, white not painted
        uint32_t pairS[4];
        uint32_t pairC[4];
        for (int i = 0; i < 4; i++) {
          const uint32_t w = (words[2 * i] << 16) | words[2 * i + 1];
          const uint32_t v = (valid[2 * i] << 16) | valid[2 * i + 1];
          pairS[i] = wantSet ? bitMatrix::gatherPairs(penFlags(w, v, setSel)) : 0;
          pairC[i] = wantClear ? bitMatrix::gatherPairs(penFlags(w, v, clearSel)) : 0;
        }
        hiS = bitMatrix::rowsFromPairs(pairS[0], pairS[1]);
        loS = bitMatrix::rowsFromPairs(pairS[2], pairS[3]);
        hiC = bitMatrix::rowsFromPairs(pairC[0], pairC[1]);
        loC = bitMatrix::rowsFromPairs(pairC[2], pairC[3]);
      } else {
        const auto present = static_cast<uint8_t>(0xFF << (8 - cols));
        int bit = gy * width + gx;  // the row's first pixel: a bit position at 1 bit, a pixel index at 4
        for (int r = 0; r < count; r++, bit += width) {
          const int slot = p.dyX > 0 ? r : count - 1 - r;
          uint32_t s;
          uint32_t c;
          if (bits == 4) {
            const Pens pens = pens4(bitmap, bit, cols, setBits, clearBits);
            s = pens.set;
            c = pens.clear;
          } else {
            const uint8_t ink = bits1(bitmap, bit, cols);
            s = pen1(ink, present, setBits);
            c = pen1(ink, present, clearBits);
          }
          if (slot < 4) {
            hiS |= s << (24 - 8 * slot);
            hiC |= c << (24 - 8 * slot);
          } else {
            loS |= s << (56 - 8 * slot);
            loC |= c << (56 - 8 * slot);
          }
        }
      }
      if ((hiS | loS | hiC | loC) == 0) continue;
      bitMatrix::transpose(hiS, loS);
      bitMatrix::transpose(hiC, loC);
      for (int k = 0; k < cols; k++) {
        const uint8_t sb = bitMatrix::byteAt(hiS, loS, k);
        const uint8_t cb = bitMatrix::byteAt(hiC, loC, k);
        if ((sb | cb) == 0) continue;
        const int rowY = p.y + (gx + k) * p.dxY - p.originY;
        if (static_cast<unsigned>(rowY) >= static_cast<unsigned>(p.rows)) continue;
        mergeRow(p.buffer + rowY * p.stride, pos, sb, cb, p.stride);
      }
    }
  }
}

// Draw a whole 1-bit, 2-bit or 4-bit glyph (rows contiguous, MSB first) into the band `p` describes. Pens as
// GlyphBitmap.h's Levels: bit n of setBits / clearBits for source value n.
inline void blit(const uint8_t* bitmap, const int width, const int height, const uint8_t bits, const uint16_t setBits,
                 const uint16_t clearBits, const Placement& p) {
  if (p.dxX != 0) {
    blitRows(bitmap, width, height, bits, setBits, clearBits, p);
  } else {
    blitColumns(bitmap, width, height, bits, setBits, clearBits, p);
  }
}

}  // namespace glyphBlit
