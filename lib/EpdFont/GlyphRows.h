#pragma once

#include <cstdint>
#include <cstring>

// The two layouts a compressed font's glyph bitmaps take, at 2 or 4 bits per
// pixel, the first pixel in the high bits of each byte:
//  * aligned: every row starts on a byte. This is what a compressed group
//    holds: equal rows give equal bytes wherever they fall, which DEFLATE
//    rewards (fontconvert.py to_byte_aligned);
//  * packed: pixels run on across rows. This is what EpdGlyph::dataLength
//    counts and the renderer reads (GlyphBitmap.h valueAt()).
// No dependency on the decompressor, so the host tests cover it.
namespace glyphRows {

// Bytes in one aligned row.
constexpr uint32_t alignedRowBytes(const uint32_t width, const uint8_t bits) { return (width * bits + 7) / 8; }

// Bytes in an aligned glyph.
constexpr uint32_t alignedBytes(const uint32_t width, const uint32_t height, const uint8_t bits) {
  return alignedRowBytes(width, bits) * height;
}

// Bytes in a packed glyph.
constexpr uint32_t packedBytes(const uint32_t width, const uint32_t height, const uint8_t bits) {
  return (width * height * bits + 7) / 8;
}

// Repack an aligned glyph into packedDst, which holds packedBytes() bytes.
inline void compact(const uint8_t* alignedSrc, uint8_t* packedDst, const uint8_t width, const uint8_t height,
                    const uint8_t bits) {
  if (width == 0 || height == 0) return;
  const uint32_t rowStride = alignedRowBytes(width, bits);
  if ((width * bits) % 8 == 0) {
    // Rows end on a byte: the two layouts are the same bytes.
    memcpy(packedDst, alignedSrc, rowStride * height);
    return;
  }
  const uint8_t perByte = static_cast<uint8_t>(8 / bits);
  const uint8_t mask = static_cast<uint8_t>((1u << bits) - 1);
  uint8_t outByte = 0, outBits = 0;
  uint32_t writeIdx = 0;
  for (uint8_t y = 0; y < height; y++) {
    const uint8_t* row = alignedSrc + y * rowStride;
    for (uint8_t x = 0; x < width; x++) {
      const uint8_t value = static_cast<uint8_t>((row[x / perByte] >> ((perByte - 1 - (x % perByte)) * bits)) & mask);
      outByte = static_cast<uint8_t>((outByte << bits) | value);
      outBits = static_cast<uint8_t>(outBits + bits);
      if (outBits == 8) {
        packedDst[writeIdx++] = outByte;
        outByte = 0;
        outBits = 0;
      }
    }
  }
  if (outBits > 0) packedDst[writeIdx] = static_cast<uint8_t>(outByte << (8 - outBits));
}

}  // namespace glyphRows
