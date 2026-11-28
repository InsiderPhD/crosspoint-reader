#pragma once

#include <cstddef>
#include <cstdint>

#include "BitMatrix8.h"
#include "GlyphBlit.h"

// 2-bit picture rows (MSB first, 0 black .. 3 white: the layout of a .pxc cache and of Bitmap::readNextRow) drawn
// into a 1-bit plane a whole framebuffer byte at a time.
//
// In portrait a picture row runs down one physical column of the frame, so a per-pixel writer touches one bit of
// every physical row it crosses, a whole frame stride apart. drawByteColumn() takes the eight rows that share a
// framebuffer byte column together, turns each 8 x 8 block of pixels into the eight bytes it lands in with the
// bit-matrix transpose (BitMatrix8.h), and merges each byte once. In landscape a row runs along one physical row, and
// drawRowSpan() turns eight pixels into the byte they land in.
//
// Pens: what each 2-bit value does is a pair of 4-bit masks (Pens), bit v for value v: set the framebuffer bit
// (white), clear it (ink) or leave it. Both pens are merged in one write, so the absolute grey planes (every value
// writes, some set and some clear), the overlay masks (one value sets) and the B/W pass (three values clear) are the
// same two functions; the caller derives the masks from the render mode exactly as its per-pixel writer decides each
// pixel (DirectPixelWriter::packedPens, GfxRenderer::drawBitmap).
//
// Ported from Witchhunt Reader's PackedPlaneTiles.h (one templated op per plane); the two-pen form reuses the glyph
// blitter's level selectors. Idea from crosspoint-reader PR #4575 (gkaindl, "accelerated image rendering"), which
// does the transpose with ESP32-S3 SIMD; this is the scalar form, the same on every board.
namespace packedPlane {

struct Pens {
  glyphBlit::Select set;
  glyphBlit::Select clear;
  bool anySet;
  bool anyClear;
  bool any() const { return anySet || anyClear; }
};

// setMask / clearMask: bit v for 2-bit value v (0 black .. 3 white). The two must be disjoint.
inline Pens pensOf(const uint8_t setMask, const uint8_t clearMask) {
  Pens p{glyphBlit::selectOf(setMask), glyphBlit::selectOf(clearMask), setMask != 0, clearMask != 0};
  return p;
}

namespace detail {

// Every pixel of two words exists: picture rows are padded with white and the callers mask padding columns off by
// position, so no pixel-existence mask is needed here.
constexpr uint32_t kAllPixels = 0x55555555u;

// Eight pixels of a row from column `column` (a multiple of 8), as a 16-bit word; past the row's end reads as white.
inline uint32_t tileWord(const uint8_t* row, const int rowBytes, const int column) {
  const int b = column >> 2;
  const uint32_t first = row[b];
  const uint32_t second = b + 1 < rowBytes ? row[b + 1] : 0xFFu;
  return (first << 8) | second;
}

// Eight pixels of a row from any column, negative included, as a 16-bit word; outside the row they read as white.
inline uint32_t wordAt(const uint8_t* row, const int rowBytes, const int column) {
  const int b = column >> 2;  // floor, also below 0
  uint32_t w;
  if (b >= 0 && b + 2 < rowBytes) {
    w = (static_cast<uint32_t>(row[b]) << 16) | (static_cast<uint32_t>(row[b + 1]) << 8) | row[b + 2];
  } else {
    const auto byteAt = [&](const int i) -> uint32_t { return i >= 0 && i < rowBytes ? row[i] : 0xFFu; };
    w = (byteAt(b) << 16) | (byteAt(b + 1) << 8) | byteAt(b + 2);
  }
  return (w << ((column & 3) * 2) >> 8) & 0xFFFFu;
}

// Flags of the pen for two words (one in each half of `w`), gathered to one byte per word.
inline uint32_t penBytes(const uint32_t w, const glyphBlit::Select& s) {
  return bitMatrix::gatherPairs(glyphBlit::penFlags(w, kAllPixels, s));
}

// One framebuffer byte: `set` bits set and `clear` bits cleared where `valid` is, as a per-pixel writer writes each.
inline void merge(uint8_t& dest, const uint8_t set, const uint8_t clear, const uint8_t valid) {
  dest = static_cast<uint8_t>((dest & ~(clear & valid)) | (set & valid));
}

}  // namespace detail

// rows[lane]: the row whose pixels go to bit (7 - lane) of each byte, or null for a lane this call leaves alone.
// Columns [first, end) of the rows are drawn; column c goes to firstByte[(c - first) * columnStep].
inline void drawByteColumn(const uint8_t* const (&rows)[8], const int rowBytes, const int first, const int end,
                           uint8_t* const firstByte, const ptrdiff_t columnStep, const Pens& pens) {
  if (first >= end || !pens.any()) return;
  uint8_t valid = 0;
  for (int lane = 0; lane < 8; lane++) {
    if (rows[lane]) valid |= static_cast<uint8_t>(0x80u >> lane);
  }
  if (!valid) return;

  for (int column = first & ~7; column < end; column += 8) {
    uint32_t words[8];
    for (int lane = 0; lane < 8; lane++) {
      words[lane] = rows[lane] ? detail::tileWord(rows[lane], rowBytes, column) : 0xFFFFu;
    }
    // Row `lane` of the matrix: bit (7 - k) for pixel k of that lane. Transposed, byte k holds pixel k of every lane.
    uint32_t hiS = 0, loS = 0, hiC = 0, loC = 0;
    const uint32_t w01 = (words[0] << 16) | words[1];
    const uint32_t w23 = (words[2] << 16) | words[3];
    const uint32_t w45 = (words[4] << 16) | words[5];
    const uint32_t w67 = (words[6] << 16) | words[7];
    if (pens.anySet) {
      hiS = bitMatrix::rowsFromPairs(detail::penBytes(w01, pens.set), detail::penBytes(w23, pens.set));
      loS = bitMatrix::rowsFromPairs(detail::penBytes(w45, pens.set), detail::penBytes(w67, pens.set));
      bitMatrix::transpose(hiS, loS);
    }
    if (pens.anyClear) {
      hiC = bitMatrix::rowsFromPairs(detail::penBytes(w01, pens.clear), detail::penBytes(w23, pens.clear));
      loC = bitMatrix::rowsFromPairs(detail::penBytes(w45, pens.clear), detail::penBytes(w67, pens.clear));
      bitMatrix::transpose(hiC, loC);
    }
    if ((hiS | loS | hiC | loC) == 0) continue;

    const int from = column < first ? first - column : 0;
    const int to = end - column < 8 ? end - column : 8;
    for (int k = from; k < to; k++) {
      detail::merge(firstByte[(column + k - first) * columnStep], bitMatrix::byteAt(hiS, loS, k),
                    bitMatrix::byteAt(hiC, loC, k), valid);
    }
  }
}

// Columns [first, end) of one row along one physical row `line`: column c lands on physical bit origin + c * step
// (step +1 or -1). Bits outside [0, frameBits) are left alone, as a per-pixel writer's guard leaves them.
inline void drawRowSpan(const uint8_t* row, const int rowBytes, const int first, const int end, uint8_t* const line,
                        const int origin, const int step, const int frameBits, const Pens& pens) {
  if (first >= end || !pens.any()) return;
  int lo = origin + first * step;
  int hi = origin + (end - 1) * step;
  if (lo > hi) {
    const int t = lo;
    lo = hi;
    hi = t;
  }
  if (lo < 0) lo = 0;
  if (hi > frameBits - 1) hi = frameBits - 1;
  if (lo > hi) return;
  for (int byte = lo >> 3; byte <= hi >> 3; byte++) {
    const int p0 = byte * 8;
    const int jFirst = lo > p0 ? lo - p0 : 0;
    const int jLast = hi < p0 + 7 ? hi - p0 : 7;
    const auto valid = static_cast<uint8_t>((0xFFu >> jFirst) & (0xFFu << (7 - jLast)));
    // Physical bit p is column (p - origin) * step: ascending from p0 going right, descending going left.
    const uint32_t w =
        step > 0 ? detail::wordAt(row, rowBytes, p0 - origin) : detail::wordAt(row, rowBytes, origin - p0 - 7);
    uint8_t set = pens.anySet ? static_cast<uint8_t>(detail::penBytes(w, pens.set)) : 0;
    uint8_t clear = pens.anyClear ? static_cast<uint8_t>(detail::penBytes(w, pens.clear)) : 0;
    if (step < 0) {
      set = bitMatrix::reverse8(set);
      clear = bitMatrix::reverse8(clear);
    }
    if ((set | clear) == 0) continue;
    detail::merge(line[byte], set, clear, valid);
  }
}

}  // namespace packedPlane
