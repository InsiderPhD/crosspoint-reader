#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "PackedPlaneTiles.h"

// Unscaled bitmap rows (Bitmap::readNextRow's 2-bit packing, 0 black .. 3 white) drawn a framebuffer byte at a time
// (PackedPlaneTiles.h): the bits GfxRenderer::drawPixel() would write for each value under `pens`.
//
// In portrait a row runs down one physical column, so rows are gathered eight to a framebuffer byte column in
// `lanes` (8 x rowBytes, caller-owned) and go out through the 8 x 8 transpose; a lane met twice, or a new byte column,
// flushes first, so a later row is written later, as the per-pixel path writes it. Rows of an unscaled draw land on
// distinct columns, so the order they arrive in (a bottom-up BMP comes last row first) does not matter. In landscape a
// row is one physical row and goes out in bytes of eight pixels, no lanes needed.
//
// Source columns [first, end) are drawn; column `first` is at logical x screenX0, and the caller has clipped them to
// the logical screen. The band [originY, originY + rows) of physical rows is the strip target's or the whole panel's.
//
// Ported from Witchhunt Reader's PortraitRowBatch (GfxRenderer.cpp, 054df6216) with the landscape spans folded in and
// no dependency on GfxRenderer, so the host test can hold it to a per-pixel draw.
namespace packedBitmap {

// GfxRenderer::Orientation, in its order (GfxRenderer.cpp asserts it).
enum class Turn : uint8_t { Portrait, LandscapeClockwise, PortraitInverted, LandscapeCounterClockwise };

class Rows {
 public:
  Rows(uint8_t* buffer, const int stride, const int originY, const int rows, const int panelW, const int panelH,
       const Turn turn, const packedPlane::Pens& pens, const int rowBytes, uint8_t* lanes, const int first,
       const int end, const int screenX0)
      : buffer_(buffer),
        stride_(stride),
        originY_(originY),
        rows_(rows),
        panelW_(panelW),
        panelH_(panelH),
        turn_(turn),
        pens_(pens),
        rowBytes_(rowBytes),
        lanes_(lanes),
        first_(first),
        end_(end),
        screenX0_(screenX0) {
    if (!portrait()) return;
    // In portrait the band bounds the COLUMNS (logical x -> physical row). Narrow [first, end) to it once.
    // Portrait: phyY = panelH - 1 - screenX; PortraitInverted: phyY = screenX.
    const int bandLo = originY_;
    const int bandHi = originY_ + rows_ - 1;
    const int xLo = turn_ == Turn::Portrait ? panelH_ - 1 - bandHi : bandLo;
    const int xHi = turn_ == Turn::Portrait ? panelH_ - 1 - bandLo : bandHi;
    const int cLo = first_ + (xLo - screenX0_);
    const int cHi = first_ + (xHi - screenX0_) + 1;
    if (cLo > first_) {
      screenX0_ += cLo - first_;
      first_ = cLo;
    }
    if (cHi < end_) end_ = cHi;
  }
  Rows(const Rows&) = delete;
  Rows& operator=(const Rows&) = delete;

  bool portrait() const { return turn_ == Turn::Portrait || turn_ == Turn::PortraitInverted; }
  // False when this target cannot take rows: no buffer, nothing the pens draw, no visible column, or no lanes for a
  // portrait batch.
  bool usable() const { return buffer_ != nullptr && pens_.any() && first_ < end_ && (!portrait() || lanes_); }

  // One packed row (rowBytes long) at logical row screenY, inside the logical screen.
  void add(const uint8_t* row, const int screenY) {
    if (!portrait()) {
      const bool ccw = turn_ == Turn::LandscapeCounterClockwise;
      const int phyY = ccw ? screenY : panelH_ - 1 - screenY;
      const int rowY = phyY - originY_;
      if (static_cast<unsigned>(rowY) >= static_cast<unsigned>(rows_)) return;
      // Column c lands on physical bit screenX0 + (c - first) counter-clockwise, mirrored clockwise.
      const int origin = ccw ? screenX0_ - first_ : panelW_ - 1 - screenX0_ + first_;
      packedPlane::drawRowSpan(row, rowBytes_, first_, end_, buffer_ + static_cast<ptrdiff_t>(rowY) * stride_, origin,
                               ccw ? 1 : -1, panelW_, pens_);
      return;
    }
    const int phyX = turn_ == Turn::Portrait ? screenY : panelW_ - 1 - screenY;
    if (phyX < 0 || phyX >= panelW_) return;
    const int byteCol = phyX >> 3;
    const auto laneBit = static_cast<uint8_t>(0x80u >> (phyX & 7));
    if (filled_ && (byteCol != byteCol_ || (filled_ & laneBit))) flush();
    byteCol_ = byteCol;
    memcpy(lanes_ + static_cast<size_t>(phyX & 7) * rowBytes_, row, rowBytes_);
    filled_ |= laneBit;
  }

  void flush() {
    if (!filled_) return;
    const uint8_t* rows[8];
    for (int lane = 0; lane < 8; lane++) {
      rows[lane] = (filled_ & (0x80u >> lane)) ? lanes_ + static_cast<size_t>(lane) * rowBytes_ : nullptr;
    }
    // Column `first` is at logical x screenX0: physical row panelH - 1 - screenX0 (Portrait, the next column one row
    // up) or screenX0 (PortraitInverted, one row down), band-relative.
    const bool up = turn_ == Turn::Portrait;
    const int phyY0 = up ? panelH_ - 1 - screenX0_ : screenX0_;
    packedPlane::drawByteColumn(rows, rowBytes_, first_, end_,
                                buffer_ + static_cast<ptrdiff_t>(phyY0 - originY_) * stride_ + byteCol_,
                                static_cast<ptrdiff_t>(up ? -stride_ : stride_), pens_);
    filled_ = 0;
  }

 private:
  uint8_t* buffer_;
  int stride_;
  int originY_;
  int rows_;
  int panelW_;
  int panelH_;
  Turn turn_;
  packedPlane::Pens pens_;
  int rowBytes_;
  uint8_t* lanes_;
  int first_;
  int end_;
  int screenX0_;
  int byteCol_ = 0;
  uint8_t filled_ = 0;
};

}  // namespace packedBitmap
