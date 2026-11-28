#pragma once

#include <BitmapHelpers.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <PackedPlaneTiles.h>
#include <stdint.h>

#include <cassert>
#include <cstddef>

#include "DitherUtils.h"

// Direct framebuffer writer that eliminates per-pixel overhead from the image
// rendering hot path.  Pre-computes orientation transform as linear coefficients
// and caches render-mode state so the inner loop is: one multiply, one add,
// one shift, and one AND per pixel — no branches, no method calls.
//
// Caller is responsible for ensuring (outX, outY) are within screen bounds.
// ImageBlock::render() already validates this before entering the pixel loop,
// and the JPEG/PNG callbacks pre-clamp destination ranges to screen bounds.
struct DirectPixelWriter {
  uint8_t* fb;
  GfxRenderer::RenderMode mode;
  // Latched with the rest of the per-pass state: an absolute pass writes every
  // pixel into the planes, an overlay pass only the two intermediate levels.
  bool absolute = false;
  uint16_t displayWidthBytes;  // Runtime framebuffer stride (X4: 100, X3: 99)
  // Active write target: for tiled grayscale, fb is the band scratch, originY is
  // the band's top physical row, and clipRows is the band height. Off-band
  // pixels are dropped. With no strip active these collapse to the full frame
  // (originY 0, clipRows panelHeight) so the clip doubles as a bounds guard.
  int originY;
  int clipRows;

  // Orientation is collapsed into a linear transform:
  //   phyX = phyXBase + x * phyXStepX + y * phyXStepY
  //   phyY = phyYBase + x * phyYStepX + y * phyYStepY
  int phyXBase, phyYBase;
  int phyXStepX, phyYStepX;  // per logical-X step
  int phyXStepY, phyYStepY;  // per logical-Y step

  // Row-precomputed: the Y-dependent portion of the physical coords
  int rowPhyXBase, rowPhyYBase;
  int logicalRow = 0;  // current row, for the B/W dither phase
  bool bwDither = false;
  // GRAY16_PLANE: the plane's level mask (GfxRenderer::setGray16LevelMask); a
  // pixel's four cached tones sit on Gray16Planes.h's ink anchors.
  uint16_t gray16Mask = 0;
  // Set by the caller after init(): pixel values are 4-bit ink levels (0 white
  // .. 15 black, the .px4 cache / RenderConfig::levels4Bit) rather than 2-bit
  // tones (0 black .. 3 white).
  bool levels4Bit = false;

  void init(GfxRenderer& renderer) {
    fb = renderer.getWriteTarget();
    originY = renderer.getWriteOriginY();
    clipRows = renderer.getWriteRows();
    mode = renderer.getRenderMode();
    absolute = renderer.grayPlanesAreAbsolute();
    bwDither = renderer.areImagesBwDithered();
    gray16Mask = renderer.getGray16LevelMask();
    displayWidthBytes = renderer.getDisplayWidthBytes();

    const int phyW = renderer.getDisplayWidth();
    const int phyH = renderer.getDisplayHeight();

    switch (renderer.getOrientation()) {
      case GfxRenderer::Portrait:
        // phyX = y, phyY = (phyH-1) - x
        phyXBase = 0;
        phyYBase = phyH - 1;
        phyXStepX = 0;
        phyYStepX = -1;
        phyXStepY = 1;
        phyYStepY = 0;
        break;
      case GfxRenderer::LandscapeClockwise:
        // phyX = (phyW-1) - x, phyY = (phyH-1) - y
        phyXBase = phyW - 1;
        phyYBase = phyH - 1;
        phyXStepX = -1;
        phyYStepX = 0;
        phyXStepY = 0;
        phyYStepY = -1;
        break;
      case GfxRenderer::PortraitInverted:
        // phyX = (phyW-1) - y, phyY = x
        phyXBase = phyW - 1;
        phyYBase = 0;
        phyXStepX = 0;
        phyYStepX = 1;
        phyXStepY = -1;
        phyYStepY = 0;
        break;
      case GfxRenderer::LandscapeCounterClockwise:
        // phyX = x, phyY = y
        phyXBase = 0;
        phyYBase = 0;
        phyXStepX = 1;
        phyYStepX = 0;
        phyXStepY = 0;
        phyYStepY = 1;
        break;
      default:
        // Fallback to LandscapeCounterClockwise (identity transform)
        phyXBase = 0;
        phyYBase = 0;
        phyXStepX = 1;
        phyYStepX = 0;
        phyXStepY = 0;
        phyYStepY = 1;
        break;
    }
  }

  // Call once per row before the column loop.
  // Pre-computes the Y-dependent portion so writePixel() only needs the X part.
  inline void beginRow(int logicalY) {
    logicalRow = logicalY;
    rowPhyXBase = phyXBase + logicalY * phyXStepY;
    rowPhyYBase = phyYBase + logicalY * phyYStepY;
  }

  // For the current row (set via beginRow), narrow [colStart, colEnd) to the
  // columns whose pixels fall inside the active strip band. writePixel() would
  // clip the rest anyway, but on a strip pass that is most of a full-page image
  // (only ~one strip-height worth of columns survive in portrait); skipping them
  // here avoids the per-pixel unpack+transform entirely. For full-frame passes
  // (clipRows == panel height) the range is unchanged. xBase is the logical X of
  // column 0; the band test mirrors writePixel(): 0 <= phyY - originY < clipRows.
  inline void bandColRange(int xBase, int width, int& colStart, int& colEnd) const {
    // init() only ever sets phyYStepX to 0, +1, or -1; the +1/-1 solve below
    // relies on that.
    assert(phyYStepX == 0 || phyYStepX == 1 || phyYStepX == -1);
    colStart = 0;
    colEnd = width;
    if (phyYStepX == 0) {
      // phyY is constant across the row: the whole row is in-band or out.
      const int sy = rowPhyYBase - originY;
      if (static_cast<unsigned>(sy) >= static_cast<unsigned>(clipRows)) colEnd = 0;
      return;
    }
    // phyY = rowPhyYBase + logicalX * phyYStepX (phyYStepX is +1 or -1).
    // Solve originY <= phyY <= originY + clipRows - 1 for logicalX.
    const int loY = originY;
    const int hiY = originY + clipRows - 1;
    int xLo, xHi;
    if (phyYStepX > 0) {
      xLo = loY - rowPhyYBase;
      xHi = hiY - rowPhyYBase;
    } else {
      xLo = rowPhyYBase - hiY;
      xHi = rowPhyYBase - loY;
    }
    const int cs = xLo - xBase;
    const int ce = xHi - xBase + 1;  // exclusive
    if (cs > colStart) colStart = cs;
    if (ce < colEnd) colEnd = ce;
    if (colStart < 0) colStart = 0;
    if (colEnd > width) colEnd = width;
    if (colStart > colEnd) colStart = colEnd;
  }

  // Write a single cached pixel value (a 2-bit tone or, with levels4Bit, a 4-bit
  // ink level) to the framebuffer. Must be called after beginRow() for the current row.
  // No bounds checking — caller guarantees coordinates are valid.
  // writeWhiteInBw makes the B/W pass paint white pixels too, instead of
  // leaving them as whatever was underneath. Needed when an image is composed
  // over existing content rather than onto a cleared page.
  // The B/W dither: a pixel's whiteness 0..255 against a Bayer threshold whose
  // phase shifts every 4 px so it cannot beat against the pattern the cache was
  // itself quantised with.
  inline int lightness(const uint8_t pixelValue) const { return levels4Bit ? (15 - pixelValue) * 17 : pixelValue * 85; }
  inline int bwThreshold(const int logicalX) const {
    return bayer4x4[(logicalRow + (logicalX >> 2)) & 3][(logicalX + (logicalRow >> 2)) & 3] * 16 + 8;
  }

  inline void writePixel(int logicalX, uint8_t pixelValue, bool writeWhiteInBw = false) const {
    // Determine whether to draw based on render mode
    bool draw;
    bool state;
    switch (mode) {
      case GfxRenderer::BW:
        // Followed by grayscale planes, the B/W pass is only their dark base:
        // everything but white. When it is the final image (Image Grayscale
        // off), ordered-dither the same four cached levels instead. The phase
        // shifts every 4 px so it cannot beat against the Bayer pattern the
        // four-level cache was itself quantised with.
        state =
            bwDither ? lightness(pixelValue) < bwThreshold(logicalX) : (levels4Bit ? pixelValue != 0 : pixelValue < 3);
        draw = writeWhiteInBw || state;
        break;
      case GfxRenderer::GRAYSCALE_MSB:
      case GfxRenderer::GRAYSCALE_LSB: {
        // Shared with text and bitmap rendering so a single pass cannot mix
        // plane encodings. A 4-bit level folds onto the four tones.
        const uint8_t tone = levels4Bit ? static_cast<uint8_t>((15 - pixelValue) >> 2) : pixelValue;
        const auto pixel = grayPlanePixel(tone, mode == GfxRenderer::GRAYSCALE_MSB, absolute);
        draw = pixel.write;
        state = pixel.black;
        break;
      }
      case GfxRenderer::GRAY16_PLANE: {
        // The X3's two-pass planes: the pixel's level (its .px4 ink level, a
        // 2-bit tone's split-rail anchor, or the B/W dither's black 15 / white 0
        // when Image Grayscale is off) is ink where this plane's mask has it.
        // White pixels follow the B/W rule.
        const uint8_t level = bwDither     ? (lightness(pixelValue) < bwThreshold(logicalX) ? 15 : 0)
                              : levels4Bit ? pixelValue
                                           : gray16planes::kImage2BitInk[pixelValue & 3];
        state = (gray16Mask >> level) & 1;
        draw = writeWhiteInBw || state;
        break;
      }
      default:
        return;
    }

    if (!draw) return;

    const int phyX = rowPhyXBase + logicalX * phyXStepX;
    const int phyY = rowPhyYBase + logicalX * phyYStepX;

    // Band-local row. The unsigned compare drops both off-band pixels (strip
    // mode) and any out-of-frame row (full-frame mode) in one branch.
    const int sy = phyY - originY;
    if (static_cast<unsigned>(sy) >= static_cast<unsigned>(clipRows)) return;

    const uint16_t byteIndex = static_cast<uint16_t>(sy * displayWidthBytes + (phyX >> 3));
    const uint8_t bitMask = 1 << (7 - (phyX & 7));

    if (state) {
      fb[byteIndex] &= ~bitMask;  // Clear bit (draw black)
    } else {
      fb[byteIndex] |= bitMask;  // Set bit (draw white)
    }
  }

  // --- Byte-at-a-time rows (PackedPlaneTiles.h) --------------------------------
  // What writePixel() does to each 2-bit tone in this mode, as the two pens the
  // tile blitters merge in one write. False when a pixel's fate depends on more
  // than its tone: the B/W Bayer dither (threshold per position) and 4-bit .px4
  // levels stay per-pixel.
  bool packedPens(packedPlane::Pens& pens, const bool writeWhiteInBw = false) const {
    if (bwDither || levels4Bit) return false;
    uint8_t set = 0;
    uint8_t clear = 0;
    switch (mode) {
      case GfxRenderer::BW:
        clear = 0x07;  // tones 0..2 are ink; white is left unless the caller paints it
        if (writeWhiteInBw) set = 0x08;
        break;
      case GfxRenderer::GRAYSCALE_MSB:
      case GfxRenderer::GRAYSCALE_LSB:
        for (uint8_t tone = 0; tone < 4; tone++) {
          const auto pixel = grayPlanePixel(tone, mode == GfxRenderer::GRAYSCALE_MSB, absolute);
          if (!pixel.write) continue;
          (pixel.black ? clear : set) |= static_cast<uint8_t>(1u << tone);
        }
        break;
      case GfxRenderer::GRAY16_PLANE:
        for (uint8_t tone = 0; tone < 4; tone++) {
          const bool ink = (gray16Mask >> gray16planes::kImage2BitInk[tone]) & 1;
          if (ink) {
            clear |= static_cast<uint8_t>(1u << tone);
          } else if (writeWhiteInBw) {
            set |= static_cast<uint8_t>(1u << tone);
          }
        }
        break;
      default:
        return false;
    }
    pens = packedPlane::pensOf(set, clear);
    return true;
  }

  // A picture row runs down one physical column (portrait, either way up): rows are drawn a byte column at a time.
  bool drawsByteColumns() const { return phyXStepX == 0; }

  // How many rows from logical row y drawRows() takes in one call (at most 8): in portrait the rows up to the edge
  // of the framebuffer byte column row y lies in, so one call fills whole bytes; in landscape eight.
  int rowRun(const int y, const int maxRows) const {
    int run = 8;
    if (drawsByteColumns()) {
      const int phyX = phyXBase + y * phyXStepY;
      run = phyXStepY > 0 ? 8 - (phyX & 7) : (phyX & 7) + 1;
    }
    return run < maxRows ? run : maxRows;
  }

  // For a loop that reads rows in batches: the most rows, up to maxRows, from logical row y whose end is the edge of
  // a byte column, so a column is not split between two reads (each half would merge the same bytes again). maxRows
  // itself where it cannot or need not.
  int alignedRowCount(const int y, const int maxRows) const {
    if (!drawsByteColumns() || maxRows < 8) return maxRows;
    for (int n = maxRows; n > maxRows - 8; n--) {
      const int nextPhyX = phyXBase + (y + n) * phyXStepY;
      if ((nextPhyX & 7) == (phyXStepY > 0 ? 0 : 7)) return n;
    }
    return maxRows;
  }

  // Draw `count` (1..8, as rowRun() gives) rows of 2-bit tones (MSB first), rows[i] holding logical row y + i,
  // columns [colStart, colEnd) of each with the picture's left edge at logical x: the same bits as beginRow() +
  // writePixel() for every pixel of them, under `pens` (packedPens()). Columns the band does not hold are skipped.
  void drawRows(const uint8_t* const* rows, const int count, const int x, const int y, const int colStart,
                const int colEnd, const packedPlane::Pens& pens) {
    if (count <= 0 || colStart >= colEnd || !pens.any()) return;
    const int frameBits = static_cast<int>(displayWidthBytes) * 8;
    const int rowBytes = (colEnd + 3) / 4;  // the bytes a row needs for columns < colEnd
    if (!drawsByteColumns()) {
      // Landscape: a picture row runs along one physical row, which it lies on wholly or not at all.
      for (int r = 0; r < count; r++) {
        beginRow(y + r);
        int first = colStart, end = colEnd;
        int bandStart, bandEnd;
        bandColRange(x, colEnd, bandStart, bandEnd);
        if (bandStart > first) first = bandStart;
        if (bandEnd < end) end = bandEnd;
        if (first >= end) continue;
        packedPlane::drawRowSpan(rows[r], rowBytes, first, end,
                                 fb + static_cast<ptrdiff_t>(rowPhyYBase - originY) * displayWidthBytes,
                                 rowPhyXBase + x * phyXStepX, phyXStepX, frameBits, pens);
      }
      return;
    }
    // Portrait: every row here shares one physical byte column (rowRun()); the rows beyond it, should a caller pass
    // more, go round again.
    const ptrdiff_t columnStep = static_cast<ptrdiff_t>(phyYStepX) * displayWidthBytes;
    for (int r = 0; r < count;) {
      beginRow(y + r);
      const int phyX = rowPhyXBase;
      int run = phyXStepY > 0 ? 8 - (phyX & 7) : (phyX & 7) + 1;
      if (run > count - r) run = count - r;
      if (phyX >= 0 && phyX < frameBits) {
        int first = colStart, end = colEnd;
        int bandStart, bandEnd;
        bandColRange(x, colEnd, bandStart, bandEnd);
        if (bandStart > first) first = bandStart;
        if (bandEnd < end) end = bandEnd;
        if (first < end) {
          const uint8_t* lanes[8] = {};
          for (int i = 0; i < run; i++) {
            lanes[(phyX + i * phyXStepY) & 7] = rows[r + i];
          }
          const int sy = rowPhyYBase + (x + first) * phyYStepX - originY;
          packedPlane::drawByteColumn(lanes, rowBytes, first, end,
                                      fb + static_cast<ptrdiff_t>(sy) * displayWidthBytes + (phyX >> 3), columnStep,
                                      pens);
        }
      }
      r += run;
    }
  }
};

// Direct cache writer that eliminates per-pixel overhead from PixelCache::setPixel().
// Pre-computes row pointer so the inner loop is just byte index + bit manipulation.
//
// The cache buffer is a small streaming band (e.g. 16 rows), not the full image,
// so a band-relative row/column that lands outside it would corrupt adjacent
// heap. This writer therefore bounds-checks every access: beginRow() invalidates
// the row when it falls outside the band, and writePixel() drops out-of-range
// columns. This path only runs during the single decode that populates the
// cache, never on the screen render hot path, so the checks are cheap.
struct DirectCacheWriter {
  uint8_t* buffer;
  int bytesPerRow;
  int bandRows;
  int originX;
  bool nibbles;     // 4-bit values, two per byte, high nibble first (the .px4)
  uint8_t* rowPtr;  // Pre-computed for current row; nullptr if row is out of band

  void init(uint8_t* cacheBuffer, int cacheBytesPerRow, int cacheBandRows, int cacheOriginX, int bitsPerPixel = 2) {
    buffer = cacheBuffer;
    bytesPerRow = cacheBytesPerRow;
    bandRows = cacheBandRows;
    originX = cacheOriginX;
    nibbles = bitsPerPixel == 4;
    rowPtr = nullptr;
  }

  // Call once per row before the column loop. Drops rows outside the band.
  inline void beginRow(int screenY, int cacheOriginY) {
    const int localRow = screenY - cacheOriginY;
    rowPtr = (static_cast<unsigned>(localRow) < static_cast<unsigned>(bandRows))
                 ? buffer + (size_t)localRow * bytesPerRow
                 : nullptr;
  }

  // Write a 2-bit (or, with nibbles, 4-bit) pixel value. Drops the write if the
  // row is out of band or the column is out of range.
  inline void writePixel(int screenX, uint8_t value) const {
    if (!rowPtr) return;
    const int localX = screenX - originX;
    if (nibbles) {
      const int nibbleIdx = localX >> 1;
      if (static_cast<unsigned>(nibbleIdx) >= static_cast<unsigned>(bytesPerRow)) return;
      rowPtr[nibbleIdx] = (localX & 1) ? static_cast<uint8_t>((rowPtr[nibbleIdx] & 0xF0) | (value & 0x0F))
                                       : static_cast<uint8_t>((rowPtr[nibbleIdx] & 0x0F) | (value << 4));
      return;
    }
    const int byteIdx = localX >> 2;  // localX / 4
    if (static_cast<unsigned>(byteIdx) >= static_cast<unsigned>(bytesPerRow)) return;
    const int bitShift = 6 - (localX & 3) * 2;  // MSB first: pixel 0 at bits 6-7
    rowPtr[byteIdx] = (rowPtr[byteIdx] & ~(0x03 << bitShift)) | ((value & 0x03) << bitShift);
  }
};
