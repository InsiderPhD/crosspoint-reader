#include "GfxRenderer.h"

#include <FontDecompressor.h>
#include <HalGPIO.h>
#include <Logging.h>
#include <SdCardFont.h>
#include <Utf8.h>

#include "../Memory/Memory.h"
#include "BitmapHelpers.h"
#include "FontCacheManager.h"

#if __has_include(<GrayscaleCapabilities.h>)
// Gray16Planes.h mirrors the SDK's plane masks for lib/ and the simulator; they must not drift.
#include <GrayscaleCapabilities.h>
static_assert(gray16planes::kMaskBwClear == freeink::gray16::kMaskBwClear);
static_assert(gray16planes::kMaskPass1Dtm1 == freeink::gray16::kMaskPass1Dtm1);
static_assert(gray16planes::kMaskPass1Dtm2 == freeink::gray16::kMaskPass1Dtm2);
static_assert(gray16planes::kMaskPass2Dtm1 == freeink::gray16::kMaskPass2Dtm1);
static_assert(gray16planes::kMaskPass2Dtm2 == freeink::gray16::kMaskPass2Dtm2);
static_assert(gray16planes::kMaskCleanupBlack == freeink::gray16::kMaskCleanupBlack);
static_assert(gray16planes::kImage2BitInk[1] == freeink::gray16::image2BitToInk4(1) &&
              gray16planes::kImage2BitInk[2] == freeink::gray16::image2BitToInk4(2));
#endif
#include "GlyphBitmap.h"
#include "PackedBitmapRows.h"

namespace {
// Letter spacing goes between two visible glyphs only: never beside a space (word gaps have
// their own control, and the paragraph-indent em-space must keep its width) and never around
// a zero-width mark.
constexpr bool isTrackedGlyph(const uint32_t cp) {
  return cp > 0x20 && cp != 0xA0 && !(cp >= 0x2000 && cp <= 0x200B) && cp != 0x202F && cp != 0x3000;
}
constexpr bool isTrackingBoundary(const uint32_t leftCp, const uint32_t rightCp) {
  return isTrackedGlyph(leftCp) && isTrackedGlyph(rightCp);
}
// Pixels the boundary after `gapsSoFar` earlier ones contributes; see GfxRenderer::trackingPixels.
constexpr int trackingStep(const int gapsSoFar, const int8_t tracking) {
  return GfxRenderer::trackingPixels(gapsSoFar + 1, tracking) - GfxRenderer::trackingPixels(gapsSoFar, tracking);
}

uint8_t resolveSdCardStyle(const SdCardFont& font, const EpdFontFamily::Style style) {
  return font.resolveStyle(static_cast<uint8_t>(style));
}

// 12.4 fixed-point advance of ' ' for an SD card font in layout mode.
uint16_t getSdCardSpaceAdvance(SdCardFont& font, const EpdFontFamily::Style style) {
  const uint8_t resolvedStyle = resolveSdCardStyle(font, style);
  const uint16_t advance = font.getAdvance(' ', resolvedStyle);
  if (advance != 0) return advance;

  // getAdvance() returns 0 for "not in the table" (table full, style not
  // prewarmed, or a failed preparation), which would lay every word out with
  // zero-width spaces. Read the glyph instead, as the per-codepoint slow path does.
  const EpdFont* epdFont = font.getEpdFont(resolvedStyle);
  const EpdGlyph* glyph = epdFont ? epdFont->getGlyph(' ') : nullptr;
  return glyph ? glyph->advanceX : 0;
}
}  // namespace

const uint8_t* GfxRenderer::getGlyphBitmap(const EpdFontData* fontData, const EpdGlyph* glyph) const {
#if CROSSPOINT_VECTOR_FONTS
  // Runtime vector font (TtfEpdFont): the glyph was rasterised into the font's
  // own arena, which EpdFontData::bitmap points at. Checked first because its
  // glyphMissCtx is not an SdCardFont, so it must never reach the cast below.
  // nullptr when the arena has been released or the glyph has no outline.
  if (fontData->kernHandler != nullptr) {
    return (fontData->bitmap && glyph->dataLength > 0) ? &fontData->bitmap[glyph->dataOffset] : nullptr;
  }
#endif
  if (fontData->groups != nullptr) {
    auto* fd = fontCacheManager_ ? fontCacheManager_->getDecompressor() : nullptr;
    if (!fd) {
      LOG_ERR("GFX", "Compressed font but no FontDecompressor set");
      return nullptr;
    }
    uint32_t glyphIndex = static_cast<uint32_t>(glyph - fontData->glyph);
    // For page-buffer hits the pointer is stable for the page lifetime.
    // For hot-group hits it is valid only until the next getBitmap() call — callers
    // must consume it (draw the glyph) before requesting another bitmap.
    return fd->getBitmap(fontData, glyph, glyphIndex);
  }
  // For SD card fonts, check if the glyph was loaded on demand into the overflow
  // buffer.  getOverflowBitmap() returns:
  //   - bitmap pointer for overflow glyphs with bitmap data
  //   - nullptr for overflow glyphs without bitmap data (e.g. space: width=0, height=0)
  //   - nullptr for non-overflow glyphs (normal prewarmed path)
  // We distinguish overflow-with-no-bitmap from non-overflow by checking isOverflowGlyph().
  if (fontData->glyphMissCtx) {
    auto* sdFont = SdCardFont::fromMissCtx(fontData->glyphMissCtx);
    if (sdFont->isOverflowGlyph(glyph)) {
      return sdFont->getOverflowBitmap(glyph);  // may be nullptr for zero-width glyphs
    }
  }
  return &fontData->bitmap[glyph->dataOffset];
}

void GfxRenderer::ensureSdCardFontReady(int fontId, const char* utf8Text, uint8_t styleMask) const {
  auto it = sdCardFonts_.find(fontId);
  if (it != sdCardFonts_.end()) {
    // Augment the persistent advance-only table for layout measurement.
    // The table survives across paragraphs/sections (capped per font), so
    // repeated indexing of the same SD font amortizes glyph-metric SD reads.
    int missed = it->second->buildAdvanceTable(utf8Text, styleMask);
    if (missed > 0) {
      LOG_DBG("GFX", "ensureSdCardFontReady: %d glyph(s) not found", missed);
    }
  }
}

void GfxRenderer::begin() {
  frameBuffer = display.getFrameBuffer();
  if (!frameBuffer) {
    LOG_ERR("GFX", "!! No framebuffer");
    assert(false);
  }
  panelWidth = display.getDisplayWidth();
  panelHeight = display.getDisplayHeight();
  panelWidthBytes = display.getDisplayWidthBytes();
  frameBufferSize = display.getBufferSize();
  bwBufferChunks.assign((frameBufferSize + BW_BUFFER_CHUNK_SIZE - 1) / BW_BUFFER_CHUNK_SIZE, nullptr);
}

void GfxRenderer::releaseFrameBuffer() {
  if (!frameBuffer) return;  // already released
  // Drain any deferred refresh first: the panel pipeline may still be reading
  // the buffer we are about to free.
  display.waitRefreshComplete();
  // Grayscale chunks are separate allocations that only make sense alongside a
  // framebuffer; drop them too rather than stranding them for the session.
  cleanupGrayscaleWithFrameBuffer();
  const uint32_t freed = frameBufferSize;
  display.releaseBuffers();
  frameBuffer = nullptr;  // our cached copy would dangle otherwise
  LOG_INF("GFX", "Framebuffer released: %u bytes returned, free heap now %u", (unsigned)freed,
          (unsigned)ESP.getFreeHeap());
}

void GfxRenderer::insertFont(const int fontId, EpdFontFamily font) {
  auto result = fontMap.insert({fontId, font});
  if (!result.second) {
    LOG_ERR("GFX", "Font ID %d already registered, ignoring duplicate", fontId);
  }
}

// Translate logical (x,y) coordinates to physical panel coordinates based on current orientation
// This should always be inlined for better performance
static inline void rotateCoordinates(const GfxRenderer::Orientation orientation, const int x, const int y, int* phyX,
                                     int* phyY, const uint16_t panelWidth, const uint16_t panelHeight) {
  switch (orientation) {
    case GfxRenderer::Portrait: {
      // Logical portrait (480x800) → panel (800x480)
      // Rotation: 90 degrees clockwise
      *phyX = y;
      *phyY = panelHeight - 1 - x;
      break;
    }
    case GfxRenderer::LandscapeClockwise: {
      // Logical landscape (800x480) rotated 180 degrees (swap top/bottom and left/right)
      *phyX = panelWidth - 1 - x;
      *phyY = panelHeight - 1 - y;
      break;
    }
    case GfxRenderer::PortraitInverted: {
      // Logical portrait (480x800) → panel (800x480)
      // Rotation: 90 degrees counter-clockwise
      *phyX = panelWidth - 1 - y;
      *phyY = x;
      break;
    }
    case GfxRenderer::LandscapeCounterClockwise: {
      // Logical landscape (800x480) aligned with panel orientation
      *phyX = x;
      *phyY = y;
      break;
    }
  }
}

void GfxRenderer::logicalToPanel(const int x, const int y, int* panelX, int* panelY) const {
  rotateCoordinates(orientation, x, y, panelX, panelY, panelWidth, panelHeight);
}

enum class TextRotation { None, Rotated90CW };

// Shared glyph rendering logic for normal and rotated text.
// Coordinate mapping and cursor advance direction are selected at compile time via the template parameter.
// Render a glyph at num/den scale: 1/2 for the SUP/SUB style bits, 3/4 for small caps.
//
// Each destination pixel represents its block of source pixels. Drawing when that block
// contains ink preserves thin strokes that nearest-neighbor sampling can skip.
//
// The advance width is scaled the same way in drawText() so layout reserves exactly the
// right horizontal space for the scaled glyph.
namespace {
// Bits per glyph pixel: 8 for TrueType glyphs kept at full coverage, 4 for a
// 4-bit .cpfont or TrueType face, otherwise the font's 2-bit or 1-bit format.
uint8_t glyphBits(const EpdFontData* data) {
#if CROSSPOINT_VECTOR_FONTS
  if (data->is8Bit) return 8;
#endif
  if (data->is4Bit) return 4;
  return data->is2Bit ? 2 : 1;
}
}  // namespace

static void renderCharScaled(const GfxRenderer& renderer, GfxRenderer::RenderMode renderMode,
                             const EpdFontFamily& fontFamily, const uint32_t cp, int cursorX, int cursorY,
                             const bool pixelState, const EpdFontFamily::Style style, const int num = 1,
                             const int den = 2) {
  const EpdGlyph* glyph = fontFamily.getGlyph(cp, style);
  if (!glyph) return;

  const EpdFontData* fontData = fontFamily.getData(style);
  const uint8_t* bitmap = renderer.getGlyphBitmap(fontData, glyph);
  if (!bitmap) return;

  const int srcW = glyph->width;
  const int srcH = glyph->height;
  const int dstW = (srcW * num + den - 1) / den;  // ceil so odd-width glyphs aren't clipped
  const int dstH = (srcH * num + den - 1) / den;
  // Scale the glyph bearing by the same factor so the scaled glyph sits at the correct
  // pixel offset from the (already-shifted) cursor position.
  const int baseX = cursorX + glyph->left * num / den;
  const int baseY = cursorY - glyph->top * num / den;
  // Source block of destination pixel d along one axis: [d*den/num, (d+1)*den/num), at least 1.
  const auto blockStart = [num, den](const int d) { return d * den / num; };
  const auto blockSize = [num, den](const int d) { return std::max(1, (d + 1) * den / num - d * den / num); };

  const uint8_t bits = glyphBits(fontData);
  if (bits >= 2) {
    // 2-bit packed format: 4 pixels per byte, MSB first, 2 bits per pixel.
    // raw value: 0=white, 1=light-gray, 2=dark-gray, 3=black. 4-bit TrueType
    // glyphs (16-level path) fold their coverage 0..15 onto the same scale.
    for (int dstY = 0; dstY < dstH; dstY++) {
      const int srcY = blockStart(dstY);
      const int rowsY = blockSize(dstY);
      for (int dstX = 0; dstX < dstW; dstX++) {
        const int srcX = blockStart(dstX);
        const int colsX = blockSize(dstX);
        uint8_t coverage = 0;
        uint8_t maxRaw = 0;
        for (int sampleY = 0; sampleY < rowsY && srcY + sampleY < srcH; sampleY++) {
          for (int sampleX = 0; sampleX < colsX && srcX + sampleX < srcW; sampleX++) {
            const int pos = (srcY + sampleY) * srcW + srcX + sampleX;
            uint8_t raw;
            if (bits == 8) {
              const uint8_t alpha = bitmap[pos];  // the 2-bit converter's 25/50/75% thresholds
              raw = alpha < 64 ? 0 : alpha < 128 ? 1 : alpha < 192 ? 2 : 3;
            } else if (bits == 4) {
              raw = epdFontTone4(glyphBitmap::valueAt(bitmap, pos, 4), fontData->toneInTopBits);
            } else {
              raw = static_cast<uint8_t>((bitmap[pos >> 2] >> ((3 - (pos & 3)) * 2)) & 0x3);
            }
            coverage += raw;
            if (raw > maxRaw) maxRaw = raw;
          }
        }
        if (maxRaw >= 2 || coverage >= 2) {
          renderer.drawPixel(baseX + dstX, baseY + dstY, pixelState);
        }
      }
    }
  } else {
    // 1-bit packed format: 8 pixels per byte, MSB first.
    for (int dstY = 0; dstY < dstH; dstY++) {
      const int srcY = blockStart(dstY);
      const int rowsY = blockSize(dstY);
      for (int dstX = 0; dstX < dstW; dstX++) {
        const int srcX = blockStart(dstX);
        const int colsX = blockSize(dstX);
        bool hasInk = false;
        for (int sampleY = 0; sampleY < rowsY && srcY + sampleY < srcH; sampleY++) {
          for (int sampleX = 0; sampleX < colsX && srcX + sampleX < srcW; sampleX++) {
            const int pos = (srcY + sampleY) * srcW + srcX + sampleX;
            const uint8_t byte = bitmap[pos >> 3];
            const uint8_t bit = 7 - (pos & 7);
            if ((byte >> bit) & 1) {
              hasInk = true;
            }
          }
        }
        if (hasInk) {
          renderer.drawPixel(baseX + dstX, baseY + dstY, pixelState);
        }
      }
    }
  }
}

template <TextRotation rotation = TextRotation::None>
static void renderCharImpl(const GfxRenderer& renderer, GfxRenderer::RenderMode renderMode,
                           const EpdFontFamily& fontFamily, const uint32_t cp, int cursorX, int cursorY,
                           const bool pixelState, const EpdFontFamily::Style style) {
  const EpdGlyph* glyph = fontFamily.getGlyph(cp, style);
  if (!glyph) {
    LOG_ERR("GFX", "No glyph for codepoint %d", cp);
    return;
  }

  const EpdFontData* fontData = fontFamily.getData(style);
  const uint8_t bits = glyphBits(fontData);
  const uint8_t width = glyph->width;
  const uint8_t height = glyph->height;
  const int left = glyph->left;
  const int top = glyph->top;

  // Tiled-grayscale band culling: if this glyph's physical y-extent is entirely
  // outside the active strip, skip it before the expensive bitmap decode. This
  // is what makes per-band re-rendering cheap. No-op outside strip mode.
  if constexpr (rotation == TextRotation::Rotated90CW) {
    const int ob = cursorX + fontData->ascender - top;
    const int ib = cursorY - left;
    if (!renderer.glyphIntersectsStrip(ob, ib - (width - 1), ob + height - 1, ib)) {
      return;
    }
  } else {
    const int gx0 = cursorX + left;
    const int gy0 = cursorY - top;
    if (!renderer.glyphIntersectsStrip(gx0, gy0, gx0 + width - 1, gy0 + height - 1)) {
      return;
    }
  }

  const uint8_t* bitmap = renderer.getGlyphBitmap(fontData, glyph);
  if (bitmap == nullptr) return;

  // Logical placement of glyph pixel (0, 0) and the logical step for one move
  // along each glyph axis.
  //   Normal:  screenX = (cursorX + left) + glyphX,           screenY = (cursorY - top) + glyphY
  //   Rotated: screenX = (cursorX + ascender - top) + glyphY, screenY = (cursorY - left) - glyphX
  glyphBitmap::Frame frame;
  if constexpr (rotation == TextRotation::Rotated90CW) {
    frame = {cursorX + fontData->ascender - top, cursorY - left, 0, -1, 1, 0};
  } else {
    frame = {cursorX + left, cursorY - top, 1, 0, 0, 1};
  }
  renderer.drawGlyphBitmap(bitmap, width, height, frame, bits, renderMode, pixelState, fontData->toneInTopBits);
}

static constexpr uint32_t MAX_LOGGED_OUT_OF_RANGE = 4;

namespace {
// What each packed glyph value does in `mode`, as destination set/clear masks.
// Derived from the same predicates the per-pixel loop used, so the two cannot
// drift: BW paints every non-white value with `state`; the gray planes ask
// grayPlanePixel(), which owns the overlay-mask vs absolute-plane difference.
//
// `darkness` (textDarkness::*) remaps a 2-bit tone before it is resolved, so
// Text Darkness costs one table lookup per glyph VALUE here, never per pixel.
// It applies wherever a 2-bit tone is resolved: the gray overlay passes, the
// 4- and 8-bit folds onto 2-bit below, and the 16-level planes' 2-bit fonts.
// B/W frames are left alone (there is no edge to darken), and so are 4-bit
// glyphs inside the 16-level planes, whose coverage is not a 2-bit tone.
//
// `toneInTopBits` (EpdFontData): a 4-bit glyph cut from a 2-bit font's
// coverage. It folds by its top two bits, and Text Darkness still reaches it in
// the 16-level planes: the remap is defined on the font's four tones, so with
// it on the glyph draws those, darkened, as its 2-bit build does. The caller
// passes such a glyph its own `gray16Level` (gray16LevelTopBits).
glyphBitmap::Levels glyphLevels(const uint8_t bits, const GfxRenderer::RenderMode mode, const bool state,
                                const bool absolutePlanes, const uint16_t planeMask, const uint8_t* gray16Level,
                                const uint8_t* gray16Level2Bit, const uint8_t darkness, const bool toneInTopBits) {
  glyphBitmap::Levels levels{0, 0};
  if (mode == GfxRenderer::GRAY16_PLANE && state) {
    // Ink where the plane's mask has the pixel's level; the others stay untouched.
    const int values = 1 << bits;
    const bool fourAsTones = bits == 4 && toneInTopBits && darkness != textDarkness::NORMAL;
    for (int v = 1; v < values; v++) {
      uint8_t level = 15;
      if (fourAsTones) {
        const uint8_t tone = epdFontTone4(static_cast<uint8_t>(v), true);
        if (tone == 0) continue;  // white in the 2-bit font: not drawn
        level = gray16Level2Bit[textDarkness::coverage(tone, darkness)];
      } else if (bits == 4) {
        level = gray16Level[v];
      } else if (bits == 2) {
        level = gray16Level2Bit[textDarkness::coverage(static_cast<uint8_t>(v), darkness)];
      }
      if ((planeMask >> level) & 1) levels.clearBits |= static_cast<uint16_t>(1u << v);
    }
    return levels;
  }
  if (bits == 4) {
    // Outside the 16-level planes a 4-bit glyph behaves like a 2-bit one:
    // fold coverage 0..15 onto white / light / dark / black.
    const glyphBitmap::Levels two =
        glyphLevels(2, mode, state, absolutePlanes, planeMask, gray16Level, gray16Level2Bit, darkness, false);
    for (int v = 1; v < 16; v++) {
      const uint16_t from = static_cast<uint16_t>(1u << epdFontTone4(static_cast<uint8_t>(v), toneInTopBits));
      const uint16_t to = static_cast<uint16_t>(1u << v);
      if (two.setBits & from) levels.setBits |= to;
      if (two.clearBits & from) levels.clearBits |= to;
    }
    return levels;
  }
  if (bits == 1) {
    // 1bpp: value 1 is ink, drawn with `state` in every render mode.
    (state ? levels.clearBits : levels.setBits) = 0x02;
    return levels;
  }
  for (uint8_t raw = 0; raw < 4; raw++) {
    // Font data is 0 = white .. 3 = black; images and the panel use the
    // reverse (0 = black, 1 = dark, 2 = light, 3 = white). The gray passes
    // paint the darkened tone; the source value `raw` still selects the bit.
    const uint8_t tone = mode == GfxRenderer::BW ? raw : textDarkness::coverage(raw, darkness);
    const uint8_t bmpVal = 3 - tone;
    const uint8_t bit = static_cast<uint8_t>(1u << raw);
    if (mode == GfxRenderer::BW) {
      // Black (also paints over the grays in BW mode)
      if (bmpVal < 3) (state ? levels.clearBits : levels.setBits) |= bit;
    } else if (mode == GfxRenderer::GRAYSCALE_LSB || mode == GfxRenderer::GRAYSCALE_MSB) {
      // Overlay masks only flag the two intermediate levels and leave
      // black/white to the B/W base; absolute planes carry every pixel.
      const auto pixel = grayPlanePixel(bmpVal, mode == GfxRenderer::GRAYSCALE_MSB, absolutePlanes);
      if (pixel.write) (pixel.black ? levels.clearBits : levels.setBits) |= bit;
    }
  }
  return levels;
}
}  // namespace

#if CROSSPOINT_VECTOR_FONTS
// What each 8-bit coverage value does in `mode` (draw8's action table). In the
// 16-level planes it follows gray16Level8; everywhere else it folds onto the
// 2-bit format with the converter's 25/50/75% thresholds, so B/W frames and
// the 4-shade planes draw these glyphs at the 2-bit stroke weight.
const uint8_t* GfxRenderer::glyphActions8(const RenderMode mode, const bool state) const {
  const uint64_t key = static_cast<uint64_t>(mode) | (state ? 0x10u : 0u) | (absoluteGrayPlanes ? 0x20u : 0u) |
                       (static_cast<uint64_t>(gray16Mask) << 6) | (static_cast<uint64_t>(gray16Level8Gen) << 22) |
                       (static_cast<uint64_t>(textDarkness) << 40);
  if (key == glyphAction8Key) return glyphAction8;
  glyphAction8Key = key;
  if (mode == GRAY16_PLANE && state) {
    glyphAction8[0] = 0;
    for (int v = 1; v < 256; v++) glyphAction8[v] = ((gray16Mask >> gray16Level8[v]) & 1) ? 2 : 0;
    return glyphAction8;
  }
  const glyphBitmap::Levels two =
      glyphLevels(2, mode, state, absoluteGrayPlanes, gray16Mask, gray16Level, gray16Level2Bit, textDarkness, false);
  for (int v = 0; v < 256; v++) {
    const uint16_t bit = static_cast<uint16_t>(1u << (v < 64 ? 0 : v < 128 ? 1 : v < 192 ? 2 : 3));
    glyphAction8[v] = (two.clearBits & bit) ? 2 : (two.setBits & bit) ? 1 : 0;
  }
  return glyphAction8;
}

void GfxRenderer::setGray16Levels8(const uint8_t levels[256]) {
  for (int i = 0; i < 256; i++) gray16Level8[i] = levels[i] & 15;
  if (++gray16Level8Gen == 0) gray16Level8Gen = 1;
}
#endif

void GfxRenderer::drawGlyphBitmap(const uint8_t* bitmap, const int width, const int height,
                                  const glyphBitmap::Frame& frame, const uint8_t bits, const RenderMode mode,
                                  const bool state, const bool toneInTopBits) const {
  if (bitmap == nullptr || width <= 0 || height <= 0) return;

#if CROSSPOINT_VECTOR_FONTS
  const uint8_t* const action8 = bits == 8 ? glyphActions8(mode, state) : nullptr;
#else
  const uint8_t* const action8 = nullptr;
#endif
  const glyphBitmap::Levels levels = action8 ? glyphBitmap::Levels{0, 0}
                                             : glyphLevels(bits, mode, state, absoluteGrayPlanes, gray16Mask,
                                                           toneInTopBits ? gray16LevelTopBits : gray16Level,
                                                           gray16Level2Bit, textDarkness, toneInTopBits);

  // Rotate the glyph origin once, then derive the two physical axes by
  // rotating its neighbours along each logical axis. rotateCoordinates() is an
  // axis-aligned flip/transpose in every orientation, so together these encode
  // the text rotation and the panel orientation as one orthogonal transform.
  glyphBitmap::Target target{getWriteTarget(), panelWidth, panelWidthBytes, getWriteOriginY(), getWriteRows(), {}};
  glyphBitmap::Frame& physical = target.frame;
  rotateCoordinates(orientation, frame.x, frame.y, &physical.x, &physical.y, panelWidth, panelHeight);
  int nextX = 0, nextY = 0;
  rotateCoordinates(orientation, frame.x + frame.dxX, frame.y + frame.dxY, &nextX, &nextY, panelWidth, panelHeight);
  physical.dxX = nextX - physical.x;
  physical.dxY = nextY - physical.y;
  rotateCoordinates(orientation, frame.x + frame.dyX, frame.y + frame.dyY, &nextX, &nextY, panelWidth, panelHeight);
  physical.dyX = nextX - physical.x;
  physical.dyY = nextY - physical.y;

  // Physical position of the glyph corner opposite its origin.
  const int farX = physical.x + (width - 1) * physical.dxX + (height - 1) * physical.dyX;
  const int farY = physical.y + (width - 1) * physical.dxY + (height - 1) * physical.dyY;
  const bool onPanel = std::min(physical.x, farX) >= 0 && std::max(physical.x, farX) < panelWidth &&
                       std::min(physical.y, farY) >= 0 && std::max(physical.y, farY) < panelHeight;

  if (!onPanel || target.buffer == nullptr) {
    // The glyph overhangs the panel. Rare (a misplaced string), and drawPixel()
    // both clips it and feeds the off-panel diagnostics in displayBuffer(), so
    // take the per-pixel route rather than clip silently.
    const uint16_t painted = levels.setBits | levels.clearBits;
    int pixelPosition = 0;
    for (int glyphY = 0; glyphY < height; glyphY++) {
      for (int glyphX = 0; glyphX < width; glyphX++, pixelPosition++) {
        const uint8_t value = glyphBitmap::valueAt(bitmap, pixelPosition, bits);
        if (action8) {
          if (action8[value])
            drawPixel(frame.x + glyphX * frame.dxX + glyphY * frame.dyX,
                      frame.y + glyphX * frame.dxY + glyphY * frame.dyY, action8[value] == 2);
          continue;
        }
        const uint16_t bit = static_cast<uint16_t>(1u << value);
        if ((painted & bit) == 0) continue;
        drawPixel(frame.x + glyphX * frame.dxX + glyphY * frame.dyX, frame.y + glyphX * frame.dxY + glyphY * frame.dyY,
                  (levels.clearBits & bit) != 0);
      }
    }
    return;
  }

  // Fully on the panel: the only clipping left is the strip band, which
  // glyphBitmap::draw() applies from target.originY/rows -- the same rows
  // drawPixel() would have dropped.
  if (action8) {
    glyphBitmap::draw8(bitmap, width, height, action8, target, glyphBitmap::Clip{0, 0, width, height});
    return;
  }
  glyphBitmap::draw(bitmap, width, height, bits, levels, target, glyphBitmap::Clip{0, 0, width, height});
}

void GfxRenderer::setGray16Levels(const uint8_t levels[16]) {
  for (int i = 0; i < 16; i++) gray16Level[i] = gray16LevelTopBits[i] = levels[i] & 15;
  for (int v = 0; v < 4; v++) gray16Level2Bit[v] = gray16Level[v * 5];
}

void GfxRenderer::setGray16Levels2Bit(const uint8_t levels[4]) {
  for (int v = 0; v < 4; v++) gray16Level2Bit[v] = levels[v] & 15;
}

void GfxRenderer::setGray16LevelsTopBits(const uint8_t levels[16]) {
  for (int i = 0; i < 16; i++) gray16LevelTopBits[i] = levels[i] & 15;
}

// IMPORTANT: This function is in critical rendering path and is called for every pixel. Please keep it as simple and
// efficient as possible.
void GfxRenderer::drawPixel(const int x, const int y, const bool state) const {
  // In a 16-level plane a black pixel is level 15 and a white one level 0; the
  // plane's mask decides whether either is ink here.
  drawPixelRaw(x, y, renderMode == GRAY16_PLANE ? gray16PlaneInk(state ? 15 : 0) : state);
}

void GfxRenderer::drawPixelRaw(const int x, const int y, const bool state) const {
  int phyX = 0;
  int phyY = 0;

  // Note: this call should be inlined for better performance
  rotateCoordinates(orientation, x, y, &phyX, &phyY, panelWidth, panelHeight);

  // Bounds checking against runtime panel dimensions
  if (phyX < 0 || phyX >= panelWidth || phyY < 0 || phyY >= panelHeight) {
    if (!overhangExpected && outOfRangePixels++ < MAX_LOGGED_OUT_OF_RANGE) {
      LOG_ERR("GFX", "!! Outside range (%d, %d) -> (%d, %d)", x, y, phyX, phyY);
    }
    return;
  }

  // Tiled grayscale: redirect writes to the strip scratch and clip to the
  // current band. Single predictable branch on the hot per-pixel path.
  uint8_t* target = frameBuffer;
  uint32_t rowY = static_cast<uint32_t>(phyY);
  if (_stripActive) {
    if (phyY < _stripY0 || phyY >= _stripY0 + _stripRows) {
      return;  // pixel outside the band currently being rendered
    }
    target = _stripBuf;
    rowY = static_cast<uint32_t>(phyY - _stripY0);
  }

  // Calculate byte position and bit position
  const uint32_t byteIndex = rowY * panelWidthBytes + (phyX / 8);
  const uint8_t bitPosition = 7 - (phyX % 8);  // MSB first

  if (state) {
    target[byteIndex] &= ~(1 << bitPosition);  // Clear bit
  } else {
    target[byteIndex] |= 1 << bitPosition;  // Set bit
  }
}

int GfxRenderer::getTextWidth(const int fontId, const char* text, const EpdFontFamily::Style style) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  int w = 0, h = 0;
  fontIt->second.getTextDimensions(text, &w, &h, style);
  return w;
}

void GfxRenderer::drawCenteredText(const int fontId, const int y, const char* text, const bool black,
                                   const EpdFontFamily::Style style) const {
  const int x = (getScreenWidth() - getTextWidth(fontId, text, style)) / 2;
  drawText(fontId, x, y, text, black, style);
}

bool GfxRenderer::trackingBoundary(const uint32_t leftCp, const uint32_t rightCp) const {
  // CSS letter-spacing follows every character, spaces included.
  if (trackSpaces) return leftCp != 0 && rightCp != 0;
  return isTrackingBoundary(leftCp, rightCp);
}

void GfxRenderer::drawText(const int fontId, const int x, const int y, const char* text, const bool black,
                           const EpdFontFamily::Style style, const int8_t tracking) const {
  const int yPos = y + getFontAscenderSize(fontId);
  int lastBaseX = x;
  int trackingGaps = 0;  // glyph boundaries spaced so far (tracking != 0 only)
  int lastBaseLeft = 0;
  int lastBaseWidth = 0;
  int lastBaseTop = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: prev glyph's advance + next kern for snap

  // cannot draw a NULL / empty string
  if (text == nullptr || *text == '\0') {
    return;
  }

  if (fontCacheManager_ && fontCacheManager_->isScanning()) {
    fontCacheManager_->recordText(text, fontId, style);
    return;
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return;
  }
  const auto& font = fontIt->second;

  uint32_t cp;
  uint32_t prevCp = 0;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text)))) {
    // Variation selectors draw nothing and take no advance. Skipping here, before
    // any state is touched, leaves prevCp / prevAdvanceFP / lastBase* on the base
    // character, so the kern between the selector's neighbours is unchanged.
    // getTextAdvanceX and EpdFont::getTextBounds skip at the same point.
    if (utf8IsVariationSelector(cp)) continue;

    if (utf8IsCombiningMark(cp)) {
      const EpdGlyph* combiningGlyph = font.getGlyph(cp, style);
      if (!combiningGlyph) continue;
      const int raiseBy = combiningMark::raiseAboveBase(combiningGlyph->top, combiningGlyph->height, lastBaseTop);
      const int combiningX = combiningMark::centerOver(lastBaseX, lastBaseLeft, lastBaseWidth, combiningGlyph->left,
                                                       combiningGlyph->width);
      renderCharImpl<TextRotation::None>(*this, renderMode, font, cp, combiningX, yPos - raiseBy, black, style);
      continue;
    }

    // Small caps: a lowercase letter is drawn as its uppercase glyph at 3/4 scale. No
    // ligatures there (the uppercase pair has none).
    const uint32_t smallCap = (style & EpdFontFamily::SMALL_CAPS) ? utf8SmallCapsUpper(cp) : 0;
    if (smallCap != 0) {
      cp = smallCap;
    } else if (tracking == 0) {
      cp = font.applyLigatures(cp, text, style);
    }

    // Differential rounding: snap (previous advance + current kern) as one unit so
    // identical character pairs always produce the same pixel step regardless of
    // where they fall on the line.
    if (prevCp != 0) {
      const auto kernFP = font.getKerning(prevCp, cp, style);  // 4.4 fixed-point kern
      lastBaseX += fp4::toPixel(prevAdvanceFP + kernFP);       // snap 12.4 fixed-point to nearest pixel
      if (tracking != 0 && trackingBoundary(prevCp, cp)) {
        lastBaseX += trackingStep(trackingGaps++, tracking);
      }
    }

    const EpdGlyph* glyph = font.getGlyph(cp, style);

    lastBaseLeft = glyph ? glyph->left : 0;
    lastBaseWidth = glyph ? glyph->width : 0;
    lastBaseTop = glyph ? glyph->top : 0;
    prevAdvanceFP = glyph ? glyph->advanceX : 0;  // 12.4 fixed-point

    const bool isSupSub = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
    if (isSupSub) {
      // Halve the advance so the cursor advances by the same amount the scaled glyph
      // actually occupies, keeping spacing correct without needing a separate smaller font.
      prevAdvanceFP = (prevAdvanceFP + 1) / 2;
    }

    if (smallCap != 0) prevAdvanceFP = (prevAdvanceFP * 3 + 2) / 4;

    if (isSupSub) {
      // yPos already carries the vertical offset applied by TextBlock::render().
      renderCharScaled(*this, renderMode, font, cp, lastBaseX, yPos, black, style);
    } else if (smallCap != 0) {
      renderCharScaled(*this, renderMode, font, cp, lastBaseX, yPos, black, style, 3, 4);
    } else {
      renderCharImpl<TextRotation::None>(*this, renderMode, font, cp, lastBaseX, yPos, black, style);
    }
    prevCp = cp;
  }
}

void GfxRenderer::drawLine(int x1, int y1, int x2, int y2, const bool state) const {
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return;
  if (x1 == x2) {
    if (y2 < y1) {
      std::swap(y1, y2);
    }
    for (int y = y1; y <= y2; y++) {
      drawPixel(x1, y, state);
    }
  } else if (y1 == y2) {
    if (x2 < x1) {
      std::swap(x1, x2);
    }
    for (int x = x1; x <= x2; x++) {
      drawPixel(x, y1, state);
    }
  } else {
    // Bresenham's line algorithm — integer arithmetic only
    int dx = x2 - x1;
    int dy = y2 - y1;
    int sx = (dx > 0) ? 1 : -1;
    int sy = (dy > 0) ? 1 : -1;
    dx = sx * dx;  // abs
    dy = sy * dy;  // abs

    int err = dx - dy;
    while (true) {
      drawPixel(x1, y1, state);
      if (x1 == x2 && y1 == y2) break;
      int e2 = 2 * err;
      if (e2 > -dy) {
        err -= dy;
        x1 += sx;
      }
      if (e2 < dx) {
        err += dx;
        y1 += sy;
      }
    }
  }
}

void GfxRenderer::drawLine(int x1, int y1, int x2, int y2, const int lineWidth, const bool state) const {
  for (int i = 0; i < lineWidth; i++) {
    drawLine(x1, y1 + i, x2, y2 + i, state);
  }
}

void GfxRenderer::drawRect(const int x, const int y, const int width, const int height, const bool state) const {
  drawLine(x, y, x + width - 1, y, state);
  drawLine(x + width - 1, y, x + width - 1, y + height - 1, state);
  drawLine(x + width - 1, y + height - 1, x, y + height - 1, state);
  drawLine(x, y, x, y + height - 1, state);
}

// Border is inside the rectangle
void GfxRenderer::drawRect(const int x, const int y, const int width, const int height, const int lineWidth,
                           const bool state) const {
  for (int i = 0; i < lineWidth; i++) {
    drawLine(x + i, y + i, x + width - i, y + i, state);
    drawLine(x + width - i, y + i, x + width - i, y + height - i, state);
    drawLine(x + width - i, y + height - i, x + i, y + height - i, state);
    drawLine(x + i, y + height - i, x + i, y + i, state);
  }
}

void GfxRenderer::drawArc(const int maxRadius, const int cx, const int cy, const int xDir, const int yDir,
                          const int lineWidth, const bool state) const {
  const int stroke = std::min(lineWidth, maxRadius);
  const int innerRadius = std::max(maxRadius - stroke, 0);
  const int outerRadius = maxRadius;

  if (outerRadius <= 0) {
    return;
  }

  const int outerRadiusSq = outerRadius * outerRadius;
  const int innerRadiusSq = innerRadius * innerRadius;

  int xOuter = outerRadius;
  int xInner = innerRadius;

  for (int dy = 0; dy <= outerRadius; ++dy) {
    while (xOuter > 0 && (xOuter * xOuter + dy * dy) > outerRadiusSq) {
      --xOuter;
    }
    // Keep the smallest x that still lies outside/at the inner radius,
    // i.e. (x^2 + y^2) >= innerRadiusSq.
    while (xInner > 0 && ((xInner - 1) * (xInner - 1) + dy * dy) >= innerRadiusSq) {
      --xInner;
    }

    if (xOuter < xInner) {
      continue;
    }

    const int x0 = cx + xDir * xInner;
    const int x1 = cx + xDir * xOuter;
    const int left = std::min(x0, x1);
    const int width = std::abs(x1 - x0) + 1;
    const int py = cy + yDir * dy;

    if (width > 0) {
      fillRect(left, py, width, 1, state);
    }
  }
};

// Border is inside the rectangle, rounded corners
void GfxRenderer::drawRoundedRect(const int x, const int y, const int width, const int height, const int lineWidth,
                                  const int cornerRadius, bool state) const {
  drawRoundedRect(x, y, width, height, lineWidth, cornerRadius, true, true, true, true, state);
}

// Border is inside the rectangle, rounded corners
void GfxRenderer::drawRoundedRect(const int x, const int y, const int width, const int height, const int lineWidth,
                                  const int cornerRadius, bool roundTopLeft, bool roundTopRight, bool roundBottomLeft,
                                  bool roundBottomRight, bool state) const {
  if (lineWidth <= 0 || width <= 0 || height <= 0) {
    return;
  }

  const int maxRadius = std::min({cornerRadius, width / 2, height / 2});
  if (maxRadius <= 0) {
    drawRect(x, y, width, height, lineWidth, state);
    return;
  }

  const int stroke = std::min(lineWidth, maxRadius);
  const int right = x + width - 1;
  const int bottom = y + height - 1;

  const int horizontalWidth = width - 2 * maxRadius;
  if (horizontalWidth > 0) {
    if (roundTopLeft || roundTopRight) {
      fillRect(x + maxRadius, y, horizontalWidth, stroke, state);
    }
    if (roundBottomLeft || roundBottomRight) {
      fillRect(x + maxRadius, bottom - stroke + 1, horizontalWidth, stroke, state);
    }
  }

  const int verticalHeight = height - 2 * maxRadius;
  if (verticalHeight > 0) {
    if (roundTopLeft || roundBottomLeft) {
      fillRect(x, y + maxRadius, stroke, verticalHeight, state);
    }
    if (roundTopRight || roundBottomRight) {
      fillRect(right - stroke + 1, y + maxRadius, stroke, verticalHeight, state);
    }
  }

  if (roundTopLeft) {
    drawArc(maxRadius, x + maxRadius, y + maxRadius, -1, -1, lineWidth, state);
  }
  if (roundTopRight) {
    drawArc(maxRadius, right - maxRadius, y + maxRadius, 1, -1, lineWidth, state);
  }
  if (roundBottomRight) {
    drawArc(maxRadius, right - maxRadius, bottom - maxRadius, 1, 1, lineWidth, state);
  }
  if (roundBottomLeft) {
    drawArc(maxRadius, x + maxRadius, bottom - maxRadius, -1, 1, lineWidth, state);
  }
}

template <Color C>
void GfxRenderer::fillRectImpl(const int x, const int y, const int width, const int height) const {
  if constexpr (C == Color::Clear) {
    return;
  }
  if (width <= 0 || height <= 0) return;
  if constexpr (C == Color::Black || C == Color::White) {
    // Solid fills used to go through drawLine(), which is a no-op while the
    // font cache is scanning. The dithered fills never had that gate; keep both.
    if (fontCacheManager_ && fontCacheManager_->isScanning()) return;
  }

  // Clip in logical space. For every orientation rotateCoordinates() maps the
  // logical screen rect one-to-one onto the panel rect, so this is the same
  // pixel set drawPixel()'s physical bounds check would have let through.
  const int lx0 = std::max(0, x);
  const int ly0 = std::max(0, y);
  const int lx1 = std::min(getScreenWidth(), x + width);    // exclusive
  const int ly1 = std::min(getScreenHeight(), y + height);  // exclusive
  if (lx0 >= lx1 || ly0 >= ly1) return;

  // Every orientation is an axis-aligned flip/transpose, so the physical bbox
  // of two opposite corners is exactly the image of the logical rect.
  int paX = 0, paY = 0, pbX = 0, pbY = 0;
  rotateCoordinates(orientation, lx0, ly0, &paX, &paY, panelWidth, panelHeight);
  rotateCoordinates(orientation, lx1 - 1, ly1 - 1, &pbX, &pbY, panelWidth, panelHeight);
  const int phyX0 = std::min(paX, pbX);
  const int phyX1 = std::max(paX, pbX);  // inclusive
  int phyY0 = std::min(paY, pbY);
  int phyY1 = std::max(paY, pbY);  // inclusive

  // Same target selection and band clip as drawPixel(): in strip mode writes go
  // to the band scratch, rows outside [origin, origin + rows) are dropped.
  uint8_t* const target = getWriteTarget();
  if (!target) return;
  const int originY = getWriteOriginY();
  phyY0 = std::max(phyY0, originY);
  phyY1 = std::min(phyY1, originY + getWriteRows() - 1);
  if (phyY0 > phyY1) return;

  // 1bpp, MSB first: physical x lives in byte (x >> 3), bit (7 - (x & 7)).
  // headMask/tailMask select the in-rect bits of the first/last byte of a row.
  const int byteStart = phyX0 >> 3;
  const int byteEnd = phyX1 >> 3;  // inclusive
  const uint8_t headMask = static_cast<uint8_t>(0xFFu >> (phyX0 & 7));
  const uint8_t tailMask = static_cast<uint8_t>(0xFFu << (7 - (phyX1 & 7)));
  const size_t stride = panelWidthBytes;
  const size_t middleBytes = byteEnd > byteStart + 1 ? static_cast<size_t>(byteEnd - byteStart - 1) : 0;

  if constexpr (C == Color::Black || C == Color::White) {
    // Framebuffer polarity: 0 = black, 1 = white (drawPixel(true) clears the bit).
    // A 16-level plane inks black (level 15) or white (level 0) only where its
    // mask has that level, so the ink is decided once per fill here.
    const bool paintBlack =
        renderMode == GRAY16_PLANE ? gray16PlaneInk(C == Color::Black ? 15 : 0) : (C == Color::Black);
    for (int py = phyY0; py <= phyY1; ++py) {
      uint8_t* row = target + static_cast<size_t>(py - originY) * stride;
      if (byteStart == byteEnd) {
        const uint8_t mask = headMask & tailMask;
        if (paintBlack) {
          row[byteStart] &= static_cast<uint8_t>(~mask);
        } else {
          row[byteStart] |= mask;
        }
      } else if (paintBlack) {
        row[byteStart] &= static_cast<uint8_t>(~headMask);
        if (middleBytes) memset(row + byteStart + 1, 0x00, middleBytes);
        row[byteEnd] &= static_cast<uint8_t>(~tailMask);
      } else {
        row[byteStart] |= headMask;
        if (middleBytes) memset(row + byteStart + 1, 0xFF, middleBytes);
        row[byteEnd] |= tailMask;
      }
    }
  } else {
    // LightGray / DarkGray. Both patterns have period 2 in logical x and y, and
    // a byte spans 8 (even) physical pixels, so along one physical row every
    // byte carries the same 8-bit pattern, and that pattern alternates with
    // the parity of the physical row. Two bytes describe the whole fill.
    //
    // Inverse of rotateCoordinates(), as (logical at bit 0 of the byte, step
    // per physical x):
    uint8_t whiteMasks[2];
    for (int parityIdx = 0; parityIdx < 2; ++parityIdx) {
      const int samplePy = phyY0 + parityIdx;
      int lxBase = 0, lyBase = 0, dlx = 0, dly = 0;
      switch (orientation) {
        case Portrait:  // phyX = y, phyY = panelHeight - 1 - x
          lxBase = panelHeight - 1 - samplePy;
          lyBase = byteStart * 8;
          dly = 1;
          break;
        case PortraitInverted:  // phyX = panelWidth - 1 - y, phyY = x
          lxBase = samplePy;
          lyBase = panelWidth - 1 - byteStart * 8;
          dly = -1;
          break;
        case LandscapeClockwise:  // phyX = panelWidth - 1 - x, phyY = panelHeight - 1 - y
          lxBase = panelWidth - 1 - byteStart * 8;
          lyBase = panelHeight - 1 - samplePy;
          dlx = -1;
          break;
        case LandscapeCounterClockwise:  // identity
          lxBase = byteStart * 8;
          lyBase = samplePy;
          dlx = 1;
          break;
      }
      uint8_t blackMask = 0;
      for (int b = 0; b < 8; ++b) {
        const int lx = lxBase + b * dlx;
        const int ly = lyBase + b * dly;
        bool isBlack;
        if constexpr (C == Color::LightGray) {
          isBlack = ((lx & 1) == 0) && ((ly & 1) == 0);  // drawPixelDither<LightGray>
        } else {
          isBlack = (((lx + ly) & 1) == 0);  // drawPixelDither<DarkGray>
        }
        // A 16-level plane: the lattice's black pixels are level 15, the rest level 0.
        if (renderMode == GRAY16_PLANE) isBlack = gray16PlaneInk(isBlack ? 15 : 0);
        if (isBlack) blackMask |= static_cast<uint8_t>(0x80u >> b);
      }
      whiteMasks[samplePy & 1] = static_cast<uint8_t>(~blackMask);
    }

    // The per-pixel path wrote BOTH inks (drawPixel set or cleared every pixel
    // in the rect), so inside the rect mask the byte is replaced outright.
    for (int py = phyY0; py <= phyY1; ++py) {
      const uint8_t whiteMask = whiteMasks[py & 1];
      uint8_t* row = target + static_cast<size_t>(py - originY) * stride;
      if (byteStart == byteEnd) {
        const uint8_t rectMask = headMask & tailMask;
        row[byteStart] = static_cast<uint8_t>((row[byteStart] & ~rectMask) | (rectMask & whiteMask));
      } else {
        row[byteStart] = static_cast<uint8_t>((row[byteStart] & ~headMask) | (headMask & whiteMask));
        if (middleBytes) memset(row + byteStart + 1, whiteMask, middleBytes);
        row[byteEnd] = static_cast<uint8_t>((row[byteEnd] & ~tailMask) | (tailMask & whiteMask));
      }
    }
  }
}

// The only instantiations: keeps the template body out of every other caller.
template void GfxRenderer::fillRectImpl<Color::Black>(int, int, int, int) const;
template void GfxRenderer::fillRectImpl<Color::White>(int, int, int, int) const;
template void GfxRenderer::fillRectImpl<Color::LightGray>(int, int, int, int) const;
template void GfxRenderer::fillRectImpl<Color::DarkGray>(int, int, int, int) const;

void GfxRenderer::fillRect(const int x, const int y, const int width, const int height, const bool state) const {
  if (state) {
    fillRectImpl<Color::Black>(x, y, width, height);
  } else {
    fillRectImpl<Color::White>(x, y, width, height);
  }
}

// NOTE: Those are in critical path, and need to be templated to avoid runtime checks for every pixel.
// Any branching must be done outside the loops to avoid performance degradation.
template <>
void GfxRenderer::drawPixelDither<Color::Clear>(const int x, const int y) const {
  // Do nothing
}

template <>
void GfxRenderer::drawPixelDither<Color::Black>(const int x, const int y) const {
  drawPixel(x, y, true);
}

template <>
void GfxRenderer::drawPixelDither<Color::White>(const int x, const int y) const {
  drawPixel(x, y, false);
}

template <>
void GfxRenderer::drawPixelDither<Color::LightGray>(const int x, const int y) const {
  drawPixel(x, y, x % 2 == 0 && y % 2 == 0);
}

template <>
void GfxRenderer::drawPixelDither<Color::DarkGray>(const int x, const int y) const {
  drawPixel(x, y, (x + y) % 2 == 0);  // TODO: maybe find a better pattern?
}

void GfxRenderer::fillRectDither(const int x, const int y, const int width, const int height, Color color) const {
  switch (color) {
    case Color::Clear:
      break;
    case Color::Black:
      fillRectImpl<Color::Black>(x, y, width, height);
      break;
    case Color::White:
      fillRectImpl<Color::White>(x, y, width, height);
      break;
    case Color::LightGray:
      fillRectImpl<Color::LightGray>(x, y, width, height);
      break;
    case Color::DarkGray:
      fillRectImpl<Color::DarkGray>(x, y, width, height);
      break;
  }
}

template <Color color>
void GfxRenderer::fillArc(const int maxRadius, const int cx, const int cy, const int xDir, const int yDir) const {
  if (maxRadius <= 0) return;

  if constexpr (color == Color::Clear) {
    return;
  }

  const int radiusSq = maxRadius * maxRadius;

  // Avoid sqrt by scanning from outer radius inward while y grows.
  int x = maxRadius;
  for (int dy = 0; dy <= maxRadius; ++dy) {
    while (x > 0 && (x * x + dy * dy) > radiusSq) {
      --x;
    }
    if (x < 0) break;

    const int py = cy + yDir * dy;
    if (py < 0 || py >= getScreenHeight()) continue;

    int x0 = cx;
    int x1 = cx + xDir * x;
    if (x0 > x1) std::swap(x0, x1);
    const int width = x1 - x0 + 1;

    if (width <= 0) continue;

    if constexpr (color == Color::Black) {
      fillRect(x0, py, width, 1, true);
    } else if constexpr (color == Color::White) {
      fillRect(x0, py, width, 1, false);
    } else {
      // LightGray / DarkGray: use existing dithered fill path.
      fillRectDither(x0, py, width, 1, color);
    }
  }
}

void GfxRenderer::maskRoundedRectOutsideCorners(const int x, const int y, const int width, const int height,
                                                const int radius, const Color color) const {
  if (radius <= 0 || color == Color::Clear || width <= 0 || height <= 0) {
    return;
  }
  // Only the corner squares are touched, so cost is 4 * radius^2 regardless of
  // the rect size. Used to round off artwork already blitted into the buffer
  // (drawBitmap has no corner mask of its own).
  const int rr = radius - 1;
  const int rr2 = rr * rr;
  for (int dy = 0; dy < radius; dy++) {
    for (int dx = 0; dx < radius; dx++) {
      const int tx = rr - dx;
      const int ty = rr - dy;
      if (tx * tx + ty * ty <= rr2) continue;

      const int left = x + dx;
      const int right = x + width - 1 - dx;
      const int top = y + dy;
      const int bottom = y + height - 1 - dy;
      switch (color) {
        case Color::White:
        case Color::Black: {
          const bool state = color == Color::Black;
          drawPixel(left, top, state);
          drawPixel(right, top, state);
          drawPixel(left, bottom, state);
          drawPixel(right, bottom, state);
          break;
        }
        case Color::LightGray:
          drawPixelDither<Color::LightGray>(left, top);
          drawPixelDither<Color::LightGray>(right, top);
          drawPixelDither<Color::LightGray>(left, bottom);
          drawPixelDither<Color::LightGray>(right, bottom);
          break;
        case Color::DarkGray:
          drawPixelDither<Color::DarkGray>(left, top);
          drawPixelDither<Color::DarkGray>(right, top);
          drawPixelDither<Color::DarkGray>(left, bottom);
          drawPixelDither<Color::DarkGray>(right, bottom);
          break;
        default:
          break;
      }
    }
  }
}

void GfxRenderer::fillRoundedRect(const int x, const int y, const int width, const int height, const int cornerRadius,
                                  const Color color) const {
  fillRoundedRect(x, y, width, height, cornerRadius, true, true, true, true, color);
}

void GfxRenderer::fillRoundedRect(const int x, const int y, const int width, const int height, const int cornerRadius,
                                  bool roundTopLeft, bool roundTopRight, bool roundBottomLeft, bool roundBottomRight,
                                  const Color color) const {
  if (width <= 0 || height <= 0) {
    return;
  }

  // Assume if we're not rounding all corners then we are only rounding one side
  const int roundedSides = (!roundTopLeft || !roundTopRight || !roundBottomLeft || !roundBottomRight) ? 1 : 2;
  const int maxRadius = std::min({cornerRadius, width / roundedSides, height / roundedSides});
  if (maxRadius <= 0) {
    fillRectDither(x, y, width, height, color);
    return;
  }

  const int horizontalWidth = width - 2 * maxRadius;
  if (horizontalWidth > 0) {
    fillRectDither(x + maxRadius + 1, y, horizontalWidth - 2, height, color);
  }

  const int leftFillTop = y + (roundTopLeft ? (maxRadius + 1) : 0);
  const int leftFillBottom = y + height - 1 - (roundBottomLeft ? (maxRadius + 1) : 0);
  if (leftFillBottom >= leftFillTop) {
    fillRectDither(x, leftFillTop, maxRadius + 1, leftFillBottom - leftFillTop + 1, color);
  }

  const int rightFillTop = y + (roundTopRight ? (maxRadius + 1) : 0);
  const int rightFillBottom = y + height - 1 - (roundBottomRight ? (maxRadius + 1) : 0);
  if (rightFillBottom >= rightFillTop) {
    fillRectDither(x + width - maxRadius - 1, rightFillTop, maxRadius + 1, rightFillBottom - rightFillTop + 1, color);
  }

  auto fillArcTemplated = [this](int maxRadius, int cx, int cy, int xDir, int yDir, Color color) {
    switch (color) {
      case Color::Clear:
        break;
      case Color::Black:
        fillArc<Color::Black>(maxRadius, cx, cy, xDir, yDir);
        break;
      case Color::White:
        fillArc<Color::White>(maxRadius, cx, cy, xDir, yDir);
        break;
      case Color::LightGray:
        fillArc<Color::LightGray>(maxRadius, cx, cy, xDir, yDir);
        break;
      case Color::DarkGray:
        fillArc<Color::DarkGray>(maxRadius, cx, cy, xDir, yDir);
        break;
    }
  };

  if (roundTopLeft) {
    fillArcTemplated(maxRadius, x + maxRadius, y + maxRadius, -1, -1, color);
  }

  if (roundTopRight) {
    fillArcTemplated(maxRadius, x + width - maxRadius - 1, y + maxRadius, 1, -1, color);
  }

  if (roundBottomRight) {
    fillArcTemplated(maxRadius, x + width - maxRadius - 1, y + height - maxRadius - 1, 1, 1, color);
  }

  if (roundBottomLeft) {
    fillArcTemplated(maxRadius, x + maxRadius, y + height - maxRadius - 1, -1, 1, color);
  }
}

void GfxRenderer::drawImage(const uint8_t bitmap[], const int x, const int y, const int width, const int height) const {
  int rotatedX = 0;
  int rotatedY = 0;
  rotateCoordinates(orientation, x, y, &rotatedX, &rotatedY, panelWidth, panelHeight);
  // Rotate origin corner
  switch (orientation) {
    case Portrait:
      rotatedY = rotatedY - height;
      break;
    case PortraitInverted:
      rotatedX = rotatedX - width;
      break;
    case LandscapeClockwise:
      rotatedY = rotatedY - height;
      rotatedX = rotatedX - width;
      break;
    case LandscapeCounterClockwise:
      break;
  }
  // TODO: Rotate bits
  display.drawImage(bitmap, rotatedX, rotatedY, width, height);
}

void GfxRenderer::drawIcon(const uint8_t bitmap[], const int x, const int y, const int width, const int height) const {
  // Icon bitmaps are stored pre-rotated for Portrait: `width` panel rows of
  // `height` pixels each, a clear bit = ink. Portrait blits them straight in,
  // except into a 16-level plane, where ink is the plane mask's call (drawPixel).
  if (orientation == Portrait && renderMode != GRAY16_PLANE) {
    display.drawImageTransparent(bitmap, y, getScreenWidth() - width - x, height, width);
    return;
  }
  // Any other orientation: un-rotate each ink pixel back to its logical
  // position and let drawPixel() rotate it for the current orientation.
  // Icons are tiny (16-32 px), so the per-pixel path costs nothing noticeable.
  const int rowBytes = (height + 7) / 8;
  for (int row = 0; row < width; row++) {
    const uint8_t* src = bitmap + row * rowBytes;
    for (int col = 0; col < height; col++) {
      if (!(src[col >> 3] & (0x80 >> (col & 7)))) {
        drawPixel(x + width - 1 - row, y + col, true);
      }
    }
  }
}

namespace {

// PackedBitmapRows.h names the orientations in GfxRenderer's order.
static_assert(static_cast<int>(packedBitmap::Turn::Portrait) == GfxRenderer::Portrait &&
              static_cast<int>(packedBitmap::Turn::LandscapeClockwise) == GfxRenderer::LandscapeClockwise &&
              static_cast<int>(packedBitmap::Turn::PortraitInverted) == GfxRenderer::PortraitInverted &&
              static_cast<int>(packedBitmap::Turn::LandscapeCounterClockwise) ==
                  GfxRenderer::LandscapeCounterClockwise);

// What drawPixel() does to each 2-bit bitmap value (0 black .. 3 white) in the renderer's mode, as PackedPlaneTiles.h
// pens: B/W inks everything but white; the gray planes follow grayPlanePixel() (overlay masks set the two mid tones,
// absolute planes write every pixel); a 16-level plane inks the tones whose anchor level its mask has and writes the
// rest white, as drawBitmap()'s drawPixelRaw() call does.
packedPlane::Pens bitmapPens(const GfxRenderer& r) {
  const GfxRenderer::RenderMode mode = r.getRenderMode();
  uint8_t set = 0;
  uint8_t clear = 0;
  for (uint8_t val = 0; val < 4; val++) {
    const auto bit = static_cast<uint8_t>(1u << val);
    if (mode == GfxRenderer::BW) {
      if (val < 3) clear |= bit;
    } else if (mode == GfxRenderer::GRAYSCALE_LSB || mode == GfxRenderer::GRAYSCALE_MSB) {
      const auto pixel = grayPlanePixel(val, mode == GfxRenderer::GRAYSCALE_MSB, r.grayPlanesAreAbsolute());
      if (pixel.write) (pixel.black ? clear : set) |= bit;
    } else if (mode == GfxRenderer::GRAY16_PLANE) {
      (r.gray16PlaneInk(gray16planes::kImage2BitInk[val]) ? clear : set) |= bit;
    }
  }
  return packedPlane::pensOf(set, clear);
}

// drawBitmap1Bit()'s drawPixel(x, y, true) for every non-white value: ink, except in a 16-level plane whose mask
// has no black (level 15), where it writes nothing.
packedPlane::Pens bitmap1BitPens(const GfxRenderer& r) {
  const bool inks = r.getRenderMode() != GfxRenderer::GRAY16_PLANE || r.gray16PlaneInk(15);
  return packedPlane::pensOf(0, inks ? 0x07 : 0);
}

}  // namespace

void GfxRenderer::drawBitmap(const Bitmap& bitmap, const int x, const int y, const int maxWidth, const int maxHeight,
                             const float cropX, const float cropY) const {
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return;
  // For 1-bit bitmaps, use optimized 1-bit rendering path (no crop support for 1-bit)
  if (bitmap.is1Bit() && cropX == 0.0f && cropY == 0.0f) {
    drawBitmap1Bit(bitmap, x, y, maxWidth, maxHeight);
    return;
  }

  float scale = 1.0f;
  bool isScaled = false;
  int cropPixX = std::floor(bitmap.getWidth() * cropX / 2.0f);
  int cropPixY = std::floor(bitmap.getHeight() * cropY / 2.0f);
  LOG_DBG("GFX", "Cropping %dx%d by %dx%d pix, is %s", bitmap.getWidth(), bitmap.getHeight(), cropPixX, cropPixY,
          bitmap.isTopDown() ? "top-down" : "bottom-up");

  const float croppedWidth = (1.0f - cropX) * static_cast<float>(bitmap.getWidth());
  const float croppedHeight = (1.0f - cropY) * static_cast<float>(bitmap.getHeight());
  bool hasTargetBounds = false;
  float fitScale = 1.0f;

  if (maxWidth > 0 && croppedWidth > 0.0f) {
    fitScale = static_cast<float>(maxWidth) / croppedWidth;
    hasTargetBounds = true;
  }

  if (maxHeight > 0 && croppedHeight > 0.0f) {
    const float heightScale = static_cast<float>(maxHeight) / croppedHeight;
    fitScale = hasTargetBounds ? std::min(fitScale, heightScale) : heightScale;
    hasTargetBounds = true;
  }

  if (hasTargetBounds && fitScale < 1.0f) {
    scale = fitScale;
    isScaled = true;
  }
  LOG_DBG("GFX", "Scaling by %f - %s", scale, isScaled ? "scaled" : "not scaled");

  // Calculate output row size (2 bits per pixel, packed into bytes)
  // IMPORTANT: Use int, not uint8_t, to avoid overflow for images > 1020 pixels wide
  const int outputRowSize = (bitmap.getWidth() + 3) / 4;
  // One block for both row buffers (was two mallocs per draw): halves the
  // allocator traffic and leaves one hole instead of two when it is freed.
  const auto rowBytesSize = static_cast<size_t>(bitmap.getRowBytes());
  auto rowScratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(outputRowSize) + rowBytesSize);
  if (!rowScratch) {
    LOG_ERR("GFX", "!! Failed to allocate BMP row buffers");
    return;
  }
  auto* outputRow = rowScratch.get();
  auto* rowBytes = rowScratch.get() + outputRowSize;

  // Source-x -> screen-x, computed once per image instead of once per pixel.
  // The ESP32-C3 is RV32IMC with no FPU, so the `floor(screenX * scale)` this
  // replaces was four soft-float calls (__floatsisf/__mulsf3/__fixsfsi) for
  // every source pixel -- ~1M of them for a 440x600 cover, which dominated the
  // draw. Values are identical to the per-pixel form, so output is unchanged.
  // int16_t because the result is a screen coordinate; the span is a runtime
  // size well past the 256 B stack budget, so it is a heap temporary freed with
  // the row buffers. A failed alloc falls back to the per-pixel float path.
  const int xSpan = std::max(0, bitmap.getWidth() - 2 * cropPixX);
  auto* xMap = static_cast<int16_t*>(xSpan > 0 ? malloc(xSpan * sizeof(int16_t)) : nullptr);
  if (xMap) {
    for (int i = 0; i < xSpan; i++) {
      xMap[i] = static_cast<int16_t>((isScaled ? static_cast<int>(std::floor(i * scale)) : i) + x);
    }
  } else if (xSpan > 0) {
    LOG_DBG("GFX", "x-map alloc failed (%d entries); using the per-pixel path", xSpan);
  }

  // Unscaled rows go out a framebuffer byte at a time (PackedBitmapRows.h) instead of a drawPixel() per pixel: in
  // portrait eight rows per byte column, which needs 8 x outputRowSize of lanes (a heap temporary, freed with the row
  // buffers; too large for the stack at 1.6 KB for an 800 px row); in landscape a row at a time with no lanes. The
  // visible source columns are the per-pixel loop's: screen x in [0, screen width). A scaled draw, or no room for the
  // lanes, keeps the per-pixel loop.
  const int screenWidth = getScreenWidth();
  const int shownFirst = cropPixX + std::max(0, -x);
  const int shownEnd = cropPixX + std::min(xSpan, screenWidth - x);
  const bool portraitTurn = orientation == Portrait || orientation == PortraitInverted;
  uint8_t* lanes = nullptr;
  if (!isScaled && portraitTurn && shownFirst < shownEnd) {
    lanes = static_cast<uint8_t*>(malloc(static_cast<size_t>(outputRowSize) * 8));
    if (!lanes) LOG_DBG("GFX", "lane alloc failed (%d bytes); using the per-pixel path", outputRowSize * 8);
  }
  packedBitmap::Rows packed(getWriteTarget(), panelWidthBytes, getWriteOriginY(), getWriteRows(), panelWidth,
                            panelHeight, static_cast<packedBitmap::Turn>(orientation), bitmapPens(*this), outputRowSize,
                            lanes, shownFirst, shownEnd, std::max(x, 0));
  const bool usePacked = !isScaled && packed.usable();

  for (int bmpY = 0; bmpY < (bitmap.getHeight() - cropPixY); bmpY++) {
    // The BMP's (0, 0) is the bottom-left corner (if the height is positive, top-left if negative).
    // Screen's (0, 0) is the top-left corner.
    int screenY = -cropPixY + (bitmap.isTopDown() ? bmpY : bitmap.getHeight() - 1 - bmpY);
    if (isScaled) {
      screenY = std::floor(screenY * scale);
    }
    screenY += y;  // the offset should not be scaled
    if (screenY >= getScreenHeight()) {
      break;
    }

    if (bitmap.readNextRow(outputRow, rowBytes) != BmpReaderError::Ok) {
      LOG_ERR("GFX", "Failed to read row %d from bitmap", bmpY);
      packed.flush();  // the rows read so far are drawn, as the per-pixel path had drawn them
      free(lanes);
      free(xMap);
      return;
    }

    if (screenY < 0) {
      continue;
    }

    if (bmpY < cropPixY) {
      // Skip the row if it's outside the crop area
      continue;
    }

    if (usePacked) {
      packed.add(outputRow, screenY);
      continue;
    }

    for (int bmpX = cropPixX; bmpX < bitmap.getWidth() - cropPixX; bmpX++) {
      const int xIndex = bmpX - cropPixX;
      int screenX;
      if (xMap) {
        screenX = xMap[xIndex];
      } else {
        screenX = isScaled ? static_cast<int>(std::floor(xIndex * scale)) : xIndex;
        screenX += x;  // the offset should not be scaled
      }
      if (screenX >= getScreenWidth()) {
        break;
      }
      if (screenX < 0) {
        continue;
      }

      const uint8_t val = outputRow[bmpX / 4] >> (6 - ((bmpX * 2) % 8)) & 0x3;

      if (renderMode == BW && val < 3) {
        drawPixel(screenX, screenY);
      } else if (renderMode == GRAYSCALE_LSB || renderMode == GRAYSCALE_MSB) {
        const auto pixel = grayPlanePixel(val, renderMode == GRAYSCALE_MSB, absoluteGrayPlanes);
        if (pixel.write) drawPixel(screenX, screenY, pixel.black);
      } else if (renderMode == GRAY16_PLANE) {
        // The four cached tones on the split-rail anchors; every pixel written,
        // as the planes carry the whole image.
        drawPixelRaw(screenX, screenY, gray16PlaneInk(gray16planes::kImage2BitInk[val]));
      }
    }
  }

  packed.flush();
  free(lanes);
  free(xMap);
}

void GfxRenderer::drawBitmap1Bit(const Bitmap& bitmap, const int x, const int y, const int maxWidth,
                                 const int maxHeight) const {
  float scale = 1.0f;
  bool isScaled = false;
  if (maxWidth > 0 && bitmap.getWidth() > maxWidth) {
    scale = static_cast<float>(maxWidth) / static_cast<float>(bitmap.getWidth());
    isScaled = true;
  }
  if (maxHeight > 0 && bitmap.getHeight() > maxHeight) {
    scale = std::min(scale, static_cast<float>(maxHeight) / static_cast<float>(bitmap.getHeight()));
    isScaled = true;
  }

  // For 1-bit BMP, output is still 2-bit packed (for consistency with readNextRow)
  const int outputRowSize = (bitmap.getWidth() + 3) / 4;
  const auto rowBytesSize = static_cast<size_t>(bitmap.getRowBytes());
  auto rowScratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(outputRowSize) + rowBytesSize);
  if (!rowScratch) {
    LOG_ERR("GFX", "!! Failed to allocate 1-bit BMP row buffers");
    return;
  }
  auto* outputRow = rowScratch.get();
  auto* rowBytes = rowScratch.get() + outputRowSize;

  // Unscaled: rows are read a batch at a time (one read through the storage lock for ~2 KB of rows instead of one
  // ~25-byte read per row), expanded to the 2-bit packing through the image's two levels (Bitmap::expandOneBitRow,
  // the bytes readNextRow() would give), and drawn a framebuffer byte at a time (PackedBitmapRows.h). The batch
  // (2 KB) and the portrait lanes (8 x outputRowSize) are heap temporaries freed before return: a Recent Books grid
  // draws several covers in a row, and both are too large for the stack. Without the memory, or scaled, the row-by-row
  // per-pixel loop below draws as before.
  if (!isScaled && bitmap.getHeight() > 0) {
    const int srcW = bitmap.getWidth();
    const int srcH = bitmap.getHeight();
    const int srcRowBytes = bitmap.getRowBytes();
    constexpr int kBatchBytes = 2048;
    const int batchRows = std::max(1, std::min(srcH, kBatchBytes / std::max(1, srcRowBytes)));
    const int screenWidth = getScreenWidth();
    const int screenHeight = getScreenHeight();
    const int shownFirst = std::max(0, -x);
    const int shownEnd = std::min(srcW, screenWidth - x);
    const bool portraitTurn = orientation == Portrait || orientation == PortraitInverted;
    auto batch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(batchRows) * srcRowBytes);
    uint8_t* lanes = nullptr;
    if (batch && portraitTurn) lanes = static_cast<uint8_t*>(malloc(static_cast<size_t>(outputRowSize) * 8));
    packedBitmap::Rows packed(getWriteTarget(), panelWidthBytes, getWriteOriginY(), getWriteRows(), panelWidth,
                              panelHeight, static_cast<packedBitmap::Turn>(orientation), bitmap1BitPens(*this),
                              outputRowSize, lanes, shownFirst, shownEnd, std::max(x, 0));
    if (batch && (packed.usable() || shownFirst >= shownEnd)) {
      uint8_t zero, one;
      bitmap.oneBitLevels(zero, one);
      for (int bmpY = 0; bmpY < srcH && packed.usable(); bmpY += batchRows) {
        const int rows = std::min(batchRows, srcH - bmpY);
        if (bitmap.readRawRows(batch.get(), rows) != BmpReaderError::Ok) {
          LOG_ERR("GFX", "Failed to read rows %d-%d from 1-bit bitmap", bmpY, bmpY + rows - 1);
          break;
        }
        for (int r = 0; r < rows; ++r) {
          const int bmpYOffset = bitmap.isTopDown() ? bmpY + r : srcH - 1 - (bmpY + r);
          const int screenY = y + bmpYOffset;
          if (screenY < 0 || screenY >= screenHeight) continue;
          Bitmap::expandOneBitRow(zero, one, batch.get() + static_cast<size_t>(r) * srcRowBytes, outputRow, srcW);
          packed.add(outputRow, screenY);
        }
      }
      packed.flush();
      free(lanes);
      return;
    }
    free(lanes);
    LOG_DBG("GFX", "1-bit batch buffers unavailable; using the per-pixel path");
  }

  for (int bmpY = 0; bmpY < bitmap.getHeight(); bmpY++) {
    // Read rows sequentially using readNextRow
    if (bitmap.readNextRow(outputRow, rowBytes) != BmpReaderError::Ok) {
      LOG_ERR("GFX", "Failed to read row %d from 1-bit bitmap", bmpY);
      return;
    }

    // Calculate screen Y based on whether BMP is top-down or bottom-up
    const int bmpYOffset = bitmap.isTopDown() ? bmpY : bitmap.getHeight() - 1 - bmpY;
    int screenY = y + (isScaled ? static_cast<int>(std::floor(bmpYOffset * scale)) : bmpYOffset);
    if (screenY >= getScreenHeight()) {
      continue;  // Continue reading to keep row counter in sync
    }
    if (screenY < 0) {
      continue;
    }

    for (int bmpX = 0; bmpX < bitmap.getWidth(); bmpX++) {
      // Four white pixels packed in one 0xFF byte draw nothing: step over the whole byte.
      // Most of a cover tile is background, so this is most of the loop (unscaled only: a
      // scaled row maps source pixels unevenly, so it keeps the per-pixel path).
      if (!isScaled && (bmpX & 3) == 0 && outputRow[bmpX / 4] == 0xFF) {
        bmpX += 3;
        continue;
      }
      int screenX = x + (isScaled ? static_cast<int>(std::floor(bmpX * scale)) : bmpX);
      if (screenX >= getScreenWidth()) {
        break;
      }
      if (screenX < 0) {
        continue;
      }

      // Get 2-bit value (result of readNextRow quantization)
      const uint8_t val = outputRow[bmpX / 4] >> (6 - ((bmpX * 2) % 8)) & 0x3;

      // For 1-bit source: 0 or 1 -> map to black (0,1,2) or white (3)
      // val < 3 means black pixel (draw it)
      if (val < 3) {
        drawPixel(screenX, screenY, true);
      }
      // White pixels (val == 3) are not drawn (leave background)
    }
  }
}

void GfxRenderer::drawPerspectiveBitmap(const Bitmap& bitmap, const int x, const int y, const int w, const int hL,
                                        const int hR) const {
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return;
  if (w <= 0 || hL <= 0 || hR <= 0) return;

  const int srcW = bitmap.getWidth();
  const int srcH = bitmap.getHeight();
  if (srcW <= 0 || srcH <= 0) return;

  const int hMax = std::max(hL, hR);
  const int screenW = getScreenWidth();
  const int screenH = getScreenHeight();
  const bool topDown = bitmap.isTopDown();

  // Same two row buffers drawBitmap() uses: outputRow is 2bpp packed
  // (srcW / 4 bytes, ~85 B for a 340 px cover) and rowBytes is one source
  // scanline. Both are far past the 256 B stack budget for a full-size cover
  // and their size is only known at runtime, so they are heap temporaries
  // freed before return on every path.
  const int outputRowSize = (srcW + 3) / 4;
  auto* outputRow = static_cast<uint8_t*>(malloc(outputRowSize));
  auto* rowBytes = static_cast<uint8_t*>(malloc(bitmap.getRowBytes()));
  // Per-column geometry, computed once instead of once per (row, column). Each
  // entry replaced three integer divides in the inner loop, and RISC-V div is
  // multi-cycle -- for a 600-row source that was ~135k divides per cover.
  auto* columns = static_cast<PerspectiveColumn*>(malloc(w * sizeof(PerspectiveColumn)));
  if (!outputRow || !rowBytes || !columns) {
    LOG_ERR("GFX", "!! Failed to allocate perspective BMP buffers (%d + %d + %d bytes)", outputRowSize,
            static_cast<int>(bitmap.getRowBytes()), static_cast<int>(w * sizeof(PerspectiveColumn)));
    free(outputRow);
    free(rowBytes);
    free(columns);
    return;
  }

  for (int dx = 0; dx < w; dx++) {
    const int colH = (w == 1) ? hL : (hL + (hR - hL) * dx / (w - 1));
    columns[dx].height = static_cast<int16_t>(colH);
    columns[dx].top = static_cast<int16_t>((hMax - colH) / 2);
    columns[dx].srcX = static_cast<int16_t>((dx * srcW) / w);
  }

  // Walk the source top-to-bottom once (readNextRow is forward-only) and, for
  // each destination column, squeeze that row into the column's own height.
  for (int srcY = 0; srcY < srcH; srcY++) {
    if (bitmap.readNextRow(outputRow, rowBytes) != BmpReaderError::Ok) {
      LOG_ERR("GFX", "Failed to read row %d from bitmap (perspective)", srcY);
      free(outputRow);
      free(rowBytes);
      free(columns);
      return;
    }
    const int srcRowIndex = topDown ? srcY : (srcH - 1 - srcY);

    for (int dx = 0; dx < w; dx++) {
      const int colH = columns[dx].height;
      if (colH <= 0) continue;
      const int colTop = columns[dx].top;
      const int screenX = x + dx;
      if (screenX < 0 || screenX >= screenW) continue;

      const int srcX = columns[dx].srcX;
      const uint8_t val = (outputRow[srcX / 4] >> (6 - ((srcX * 2) % 8))) & 0x3;

      const int dstYStart = (srcRowIndex * colH) / srcH;
      const int dstYEnd = ((srcRowIndex + 1) * colH) / srcH;
      for (int dy = dstYStart; dy < dstYEnd; ++dy) {
        const int screenY = y + colTop + dy;
        if (screenY < 0 || screenY >= screenH) continue;

        if (renderMode == BW && val < 3) {
          drawPixel(screenX, screenY);
        } else if (renderMode == GRAYSCALE_MSB && (val == 1 || val == 2)) {
          drawPixel(screenX, screenY, false);
        } else if (renderMode == GRAYSCALE_LSB && val == 1) {
          drawPixel(screenX, screenY, false);
        }
      }
    }
  }

  free(outputRow);
  free(rowBytes);
  free(columns);
}

namespace {
// 4x4 Bayer thresholds, pre-scaled to 0..255 (index * 16 + 8). A pixel is
// black when its averaged intensity is below the threshold at its position,
// so the four 2-bit levels come out at 16/16, 11/16, 5/16 and 0/16 black.
constexpr uint8_t kResampleBayer[4][4] = {
    {8, 136, 40, 168}, {200, 72, 232, 104}, {56, 184, 24, 152}, {248, 120, 216, 88}};

// Brightness shift for the Lighter / Darker filters: about one of the
// source's four grey levels' worth, enough to visibly open up a dark cover.
constexpr int kResampleTonalShift = 48;

// Whether an averaged intensity (0 black .. 255 white) at output (dx, dy)
// comes out black under filter.
bool resampledIsBlack(const uint32_t avg, const int dx, const int dy, const GfxRenderer::ResampleFilter filter) {
  const int v = static_cast<int>(avg);
  const int bayer = kResampleBayer[dy & 3][dx & 3];
  switch (filter) {
    case GfxRenderer::ResampleFilter::Lighter:
      return std::min(255, v + kResampleTonalShift) < bayer;
    case GfxRenderer::ResampleFilter::Darker:
      return std::max(0, v - kResampleTonalShift) < bayer;
    case GfxRenderer::ResampleFilter::Threshold:
      return v < 128;
    case GfxRenderer::ResampleFilter::Invert:
      return 255 - v < bayer;
    case GfxRenderer::ResampleFilter::Dither:
      break;
  }
  return v < bayer;
}

// Box-average resample of bitmap to w x h, re-dithered to 1 bit. Calls
// emitBlack(dx, dy) for every black output pixel, in output coordinates; the
// dither pattern is keyed to those too, so a cached copy matches a direct draw.
// A template so both callers (screen, 1-bit buffer) inline their sink rather
// than paying for std::function. False if a buffer could not be allocated or
// the source could not be read.
template <typename EmitBlack>
bool resampleBitmap(const Bitmap& bitmap, const int w, const int h, const GfxRenderer::ResampleFilter filter,
                    const GfxRenderer::SourceRect& source, EmitBlack&& emitBlack) {
  const int fullW = bitmap.getWidth();
  const int fullH = bitmap.getHeight();
  if (fullW <= 0 || fullH <= 0 || w <= 0 || h <= 0) return false;
  // The source window mapped onto w x h: the whole image unless a crop is given.
  const bool whole = source.width <= 0 || source.height <= 0;
  const int srcLeft = whole ? 0 : std::max(0, std::min(fullW - 1, source.x));
  const int srcTop = whole ? 0 : std::max(0, std::min(fullH - 1, source.y));
  const int srcW = whole ? fullW : std::min(source.width, fullW - srcLeft);
  const int srcH = whole ? fullH : std::min(source.height, fullH - srcTop);

  // Heap temporaries, sized at runtime and freed on every path: the two row
  // buffers drawBitmap uses, plus per-destination-column source spans and
  // intensity sums (~10 B per column, ~2.3 KB for a 230 px cover) -- far past
  // the 256 B stack budget.
  const int outputRowSize = (fullW + 3) / 4;
  auto* outputRow = static_cast<uint8_t*>(malloc(outputRowSize));
  auto* rowBytes = static_cast<uint8_t*>(malloc(bitmap.getRowBytes()));
  auto* srcX0 = static_cast<int16_t*>(malloc(w * sizeof(int16_t)));
  auto* srcX1 = static_cast<int16_t*>(malloc(w * sizeof(int16_t)));
  auto* sums = static_cast<uint32_t*>(malloc(w * sizeof(uint32_t)));
  auto* counts = static_cast<uint16_t*>(malloc(w * sizeof(uint16_t)));
  const auto freeAll = [&] {
    free(outputRow);
    free(rowBytes);
    free(srcX0);
    free(srcX1);
    free(sums);
    free(counts);
  };
  if (!outputRow || !rowBytes || !srcX0 || !srcX1 || !sums || !counts) {
    LOG_ERR("GFX", "!! Failed to allocate resample buffers (%d px wide)", w);
    freeAll();
    return false;
  }

  // Each destination column averages the source columns [srcX0, srcX1); when
  // enlarging that span is a single nearest column.
  for (int dx = 0; dx < w; dx++) {
    const int x0 = std::min(srcW - 1, (dx * srcW) / w);
    const int x1 = std::max(x0 + 1, std::min(srcW, ((dx + 1) * srcW) / w));
    srcX0[dx] = static_cast<int16_t>(srcLeft + x0);
    srcX1[dx] = static_cast<int16_t>(srcLeft + x1);
  }

  int pendingStart = -1;  // destination rows [pendingStart, pendingEnd) being accumulated
  int pendingEnd = -1;

  const auto flush = [&] {
    if (pendingStart < 0) return;
    for (int dy = pendingStart; dy < pendingEnd && dy < h; dy++) {
      for (int dx = 0; dx < w; dx++) {
        if (counts[dx] == 0) continue;
        const uint32_t avg = sums[dx] / counts[dx];
        if (resampledIsBlack(avg, dx, dy, filter)) emitBlack(dx, dy);
      }
    }
  };

  // readNextRow is forward-only, and a bottom-up BMP visits destination rows
  // in reverse; the accumulator only cares that rows sharing a destination
  // row arrive consecutively, which holds in either direction.
  for (int fileRow = 0; fileRow < fullH; fileRow++) {
    if (bitmap.readNextRow(outputRow, rowBytes) != BmpReaderError::Ok) {
      LOG_ERR("GFX", "Failed to read row %d from bitmap (resample)", fileRow);
      freeAll();
      return false;
    }
    // Rows outside the source window are read (the reader is forward-only)
    // and dropped.
    const int srcRow = (bitmap.isTopDown() ? fileRow : (fullH - 1 - fileRow)) - srcTop;
    if (srcRow < 0 || srcRow >= srcH) continue;
    const int dstStart = (srcRow * h) / srcH;
    const int dstEnd = std::max(dstStart + 1, ((srcRow + 1) * h) / srcH);

    if (dstStart != pendingStart) {
      flush();
      memset(sums, 0, w * sizeof(uint32_t));
      memset(counts, 0, w * sizeof(uint16_t));
      pendingStart = dstStart;
      pendingEnd = dstEnd;
    } else {
      pendingEnd = std::max(pendingEnd, dstEnd);
    }

    for (int dx = 0; dx < w; dx++) {
      uint32_t sum = 0;
      for (int sx = srcX0[dx]; sx < srcX1[dx]; sx++) {
        sum += ((outputRow[sx / 4] >> (6 - ((sx * 2) % 8))) & 0x3) * 85u;  // 0 black .. 255 white
      }
      sums[dx] += sum;
      counts[dx] = static_cast<uint16_t>(counts[dx] + (srcX1[dx] - srcX0[dx]));
    }
  }
  flush();
  freeAll();
  return true;
}
}  // namespace

void GfxRenderer::drawBitmapResampled(const Bitmap& bitmap, const int x, const int y, const int w, const int h,
                                      const ResampleFilter filter, const SourceRect source) const {
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return;
  if (renderMode != BW) return;

  const int screenW = getScreenWidth();
  const int screenH = getScreenHeight();
  resampleBitmap(bitmap, w, h, filter, source, [&](const int dx, const int dy) {
    const int sx = x + dx;
    const int sy = y + dy;
    if (sx >= 0 && sx < screenW && sy >= 0 && sy < screenH) drawPixel(sx, sy);
  });
}

bool GfxRenderer::resampleBitmapTo1Bit(const Bitmap& bitmap, const int w, const int h, uint8_t* bits,
                                       const int rowBytes, const ResampleFilter filter, const SourceRect source) {
  if (bits == nullptr || rowBytes * 8 < w) return false;
  memset(bits, 0xFF, static_cast<size_t>(rowBytes) * h);  // all white; black clears a bit
  return resampleBitmap(bitmap, w, h, filter, source, [&](const int dx, const int dy) {
    bits[dy * rowBytes + dx / 8] &= static_cast<uint8_t>(~(0x80u >> (dx % 8)));
  });
}

void GfxRenderer::fillPolygon(const int* xPoints, const int* yPoints, int numPoints, bool state) const {
  if (numPoints < 3) return;

  // Find bounding box
  int minY = yPoints[0], maxY = yPoints[0];
  for (int i = 1; i < numPoints; i++) {
    if (yPoints[i] < minY) minY = yPoints[i];
    if (yPoints[i] > maxY) maxY = yPoints[i];
  }

  // Clip to screen
  if (minY < 0) minY = 0;
  if (maxY >= getScreenHeight()) maxY = getScreenHeight() - 1;

  // Allocate node buffer for scanline algorithm
  auto* nodeX = static_cast<int*>(malloc(numPoints * sizeof(int)));
  if (!nodeX) {
    LOG_ERR("GFX", "!! Failed to allocate polygon node buffer");
    return;
  }

  // Scanline fill algorithm
  for (int scanY = minY; scanY <= maxY; scanY++) {
    int nodes = 0;

    // Find all intersection points with edges
    int j = numPoints - 1;
    for (int i = 0; i < numPoints; i++) {
      if ((yPoints[i] < scanY && yPoints[j] >= scanY) || (yPoints[j] < scanY && yPoints[i] >= scanY)) {
        // Calculate X intersection using fixed-point to avoid float
        int dy = yPoints[j] - yPoints[i];
        if (dy != 0) {
          nodeX[nodes++] = xPoints[i] + (scanY - yPoints[i]) * (xPoints[j] - xPoints[i]) / dy;
        }
      }
      j = i;
    }

    // Sort nodes by X (simple bubble sort, numPoints is small)
    for (int i = 0; i < nodes - 1; i++) {
      for (int k = i + 1; k < nodes; k++) {
        if (nodeX[i] > nodeX[k]) {
          int temp = nodeX[i];
          nodeX[i] = nodeX[k];
          nodeX[k] = temp;
        }
      }
    }

    // Fill between pairs of nodes
    for (int i = 0; i < nodes - 1; i += 2) {
      int startX = nodeX[i];
      int endX = nodeX[i + 1];

      // Clip to screen
      if (startX < 0) startX = 0;
      if (endX >= getScreenWidth()) endX = getScreenWidth() - 1;

      // Draw horizontal line
      for (int x = startX; x <= endX; x++) {
        drawPixel(x, scanY, state);
      }
    }
  }

  free(nodeX);
}

// For performance measurement (using static to allow "const" methods)
static unsigned long start_ms = 0;

void GfxRenderer::clearScreen(const uint8_t color) const {
  start_ms = millis();
  if (_stripActive) {
    // Clear only the active band's scratch, not the shared framebuffer.
    memset(_stripBuf, color, static_cast<size_t>(panelWidthBytes) * _stripRows);
    return;
  }
  display.clearScreen(color);
}

void GfxRenderer::beginStripTarget(uint8_t* scratch, int stripY0, int stripRows) const {
  // Band is caller-guaranteed in-bounds (the reader's grayscale loop computes
  // it); assert catches future misuse in debug before it mis-renders or wraps
  // the downstream uint16_t cast in writeGrayscalePlaneStrip.
  assert(scratch != nullptr && stripRows > 0 && stripY0 >= 0 && stripY0 <= static_cast<int>(panelHeight) - stripRows);
  _stripBuf = scratch;
  _stripY0 = stripY0;
  _stripRows = stripRows;
  _stripActive = true;
}

void GfxRenderer::endStripTarget() const {
  _stripActive = false;
  _stripBuf = nullptr;
  _stripY0 = 0;
  _stripRows = 0;
}

bool GfxRenderer::glyphIntersectsStrip(int x0, int y0, int x1, int y1) const {
  if (!_stripActive) {
    return true;
  }
  // Rotate the two opposite bbox corners to physical coords. For 90-degree
  // orientations the physical bbox stays axis-aligned, so min/max of the two
  // rotated corners' Y bounds the glyph's physical y-extent.
  int ax, ay, bx, by;
  rotateCoordinates(orientation, x0, y0, &ax, &ay, panelWidth, panelHeight);
  rotateCoordinates(orientation, x1, y1, &bx, &by, panelWidth, panelHeight);
  const int minY = ay < by ? ay : by;
  const int maxY = ay > by ? ay : by;
  return !(maxY < _stripY0 || minY >= _stripY0 + _stripRows);
}

void GfxRenderer::invertScreen() const {
  for (uint32_t i = 0; i < frameBufferSize; i++) {
    frameBuffer[i] = ~frameBuffer[i];
  }
}

void GfxRenderer::displayBuffer(const HalDisplay::RefreshMode refreshMode, const bool powerOffAfter) const {
  auto elapsed = millis() - start_ms;
  LOG_DBG("GFX", "Time = %lu ms from clearScreen to displayBuffer", elapsed);
  if (outOfRangePixels > MAX_LOGGED_OUT_OF_RANGE) {
    LOG_ERR("GFX", "!! %lu more off-panel pixels this frame (not logged)",
            static_cast<unsigned long>(outOfRangePixels - MAX_LOGGED_OUT_OF_RANGE));
  }
  outOfRangePixels = 0;
  display.displayBuffer(refreshMode, fadingFix || powerOffAfter);
}

std::string GfxRenderer::truncatedText(const int fontId, const char* text, const int maxWidth,
                                       const EpdFontFamily::Style style) const {
  if (!text || maxWidth <= 0) return "";

  std::string item = text;
  // U+2026 HORIZONTAL ELLIPSIS (UTF-8: 0xE2 0x80 0xA6)
  const char* ellipsis = "\xe2\x80\xa6";
  int textWidth = getTextWidth(fontId, item.c_str(), style);
  if (textWidth <= maxWidth) {
    // Text fits, return as is
    return item;
  }

  // Binary-search the number of leading codepoints that still fits with the
  // ellipsis. The old loop dropped one codepoint at a time and re-measured the
  // whole remainder each time (O(n^2) glyph lookups, plus a temporary
  // std::string per step); this is O(n log n) with one reserved buffer.
  //
  // Variation selectors are not counted: they have no width, and each stays
  // glued to the character before it so a cut never separates the pair.
  const auto characterEnd = [&item](size_t pos) {
    ++pos;
    while (pos < item.size() && (static_cast<unsigned char>(item[pos]) & 0xC0) == 0x80) ++pos;
    while (pos < item.size()) {
      const auto* const start = reinterpret_cast<const unsigned char*>(item.c_str()) + pos;
      const auto* next = start;
      if (!utf8IsVariationSelector(utf8NextCodepoint(&next))) break;
      pos += static_cast<size_t>(next - start);
    }
    return pos;
  };

  size_t charCount = 0;
  for (size_t pos = 0; pos < item.size(); pos = characterEnd(pos)) ++charCount;

  std::string candidate;
  candidate.reserve(item.size() + 3);  // longest prefix + 3-byte ellipsis
  const auto setCandidate = [&](const size_t characterCount) {
    size_t end = 0;
    for (size_t count = 0; end < item.size() && count < characterCount; ++count) end = characterEnd(end);
    candidate.assign(item.data(), end);
    candidate += ellipsis;
  };

  // Invariant: `low` codepoints fit (0 = the bare ellipsis, always accepted, as before).
  size_t low = 0;
  size_t high = charCount;
  while (low < high) {
    const size_t mid = low + (high - low + 1) / 2;
    setCandidate(mid);
    if (getTextWidth(fontId, candidate.c_str(), style) < maxWidth) {
      low = mid;
    } else {
      high = mid - 1;
    }
  }

  setCandidate(low);
  return candidate;
}

std::vector<std::string> GfxRenderer::wrappedText(const int fontId, const char* text, const int maxWidth,
                                                  const int maxLines, const EpdFontFamily::Style style) const {
  std::vector<std::string> lines;

  if (!text || maxWidth <= 0 || maxLines <= 0) return lines;

  std::string remaining = text;
  std::string currentLine;

  while (!remaining.empty()) {
    if (static_cast<int>(lines.size()) == maxLines - 1) {
      // Last available line: combine any word already started on this line with
      // the rest of the text, then let truncatedText fit it with an ellipsis.
      std::string lastContent = currentLine.empty() ? remaining : currentLine + " " + remaining;
      lines.push_back(truncatedText(fontId, lastContent.c_str(), maxWidth, style));
      return lines;
    }

    // Find next word
    size_t spacePos = remaining.find(' ');
    std::string word;

    if (spacePos == std::string::npos) {
      word = remaining;
      remaining.clear();
    } else {
      word = remaining.substr(0, spacePos);
      remaining.erase(0, spacePos + 1);
    }

    std::string testLine = currentLine.empty() ? word : currentLine + " " + word;

    if (getTextWidth(fontId, testLine.c_str(), style) <= maxWidth) {
      currentLine = testLine;
    } else {
      if (!currentLine.empty()) {
        lines.push_back(currentLine);
        // If the carried-over word itself exceeds maxWidth, truncate it and
        // push it as a complete line immediately — storing it in currentLine
        // would allow a subsequent short word to be appended after the ellipsis.
        if (getTextWidth(fontId, word.c_str(), style) > maxWidth) {
          lines.push_back(truncatedText(fontId, word.c_str(), maxWidth, style));
          currentLine.clear();
          if (static_cast<int>(lines.size()) >= maxLines) return lines;
        } else {
          currentLine = word;
        }
      } else {
        // Single word wider than maxWidth: truncate and stop to avoid complicated
        // splitting rules (different between languages). Results in an aesthetically
        // pleasing end.
        lines.push_back(truncatedText(fontId, word.c_str(), maxWidth, style));
        return lines;
      }
    }
  }

  if (!currentLine.empty() && static_cast<int>(lines.size()) < maxLines) {
    lines.push_back(currentLine);
  }

  return lines;
}

// Note: Internal driver treats screen in command orientation; this library exposes a logical orientation
int GfxRenderer::getScreenWidth() const {
  switch (orientation) {
    case Portrait:
    case PortraitInverted:
      // 480px wide in portrait logical coordinates
      return panelHeight;
    case LandscapeClockwise:
    case LandscapeCounterClockwise:
      // 800px wide in landscape logical coordinates
      return panelWidth;
  }
  return panelHeight;
}

int GfxRenderer::getScreenHeight() const {
  switch (orientation) {
    case Portrait:
    case PortraitInverted:
      // 800px tall in portrait logical coordinates
      return panelWidth;
    case LandscapeClockwise:
    case LandscapeCounterClockwise:
      // 480px tall in landscape logical coordinates
      return panelHeight;
  }
  return panelWidth;
}

// Translate a logical rect through rotateCoordinates and take the bounding
// box of its four corners on the physical panel. Output coords are inclusive
// and clamped. Returns false if the rect ends up fully off-panel.
static bool logicalRectToPhysicalBounds(GfxRenderer::Orientation orientation, int lx, int ly, int lw, int lh,
                                        uint16_t panelWidth, uint16_t panelHeight, int* outX0, int* outY0, int* outX1,
                                        int* outY1) {
  if (lw <= 0 || lh <= 0) return false;
  int minX = INT32_MAX;
  int minY = INT32_MAX;
  int maxX = INT32_MIN;
  int maxY = INT32_MIN;
  const int corners[4][2] = {{lx, ly}, {lx + lw - 1, ly}, {lx, ly + lh - 1}, {lx + lw - 1, ly + lh - 1}};
  for (auto& c : corners) {
    int phyX;
    int phyY;
    rotateCoordinates(orientation, c[0], c[1], &phyX, &phyY, panelWidth, panelHeight);
    if (phyX < minX) minX = phyX;
    if (phyY < minY) minY = phyY;
    if (phyX > maxX) maxX = phyX;
    if (phyY > maxY) maxY = phyY;
  }
  if (minX < 0) minX = 0;
  if (minY < 0) minY = 0;
  if (maxX >= panelWidth) maxX = panelWidth - 1;
  if (maxY >= panelHeight) maxY = panelHeight - 1;
  if (minX > maxX || minY > maxY) return false;
  *outX0 = minX;
  *outY0 = minY;
  *outX1 = maxX;
  *outY1 = maxY;
  return true;
}

void GfxRenderer::preserveImagePolarity(const int x, const int y, const int width, const int height) const {
  // Only meaningful for the B/W frame that invertScreen() is about to flip. The
  // grayscale planes are separate mask buffers that the invert never touches, and
  // during a strip pass the live target is the band scratch, not frameBuffer.
  if (!darkModeActive) return;
  invertRect(x, y, width, height);
}

void GfxRenderer::invertRect(const int x, const int y, const int width, const int height) const {
  // B/W frame only: the grayscale planes are separate mask buffers, and during a
  // strip pass the live target is the band scratch, not frameBuffer.
  if (renderMode != BW || _stripActive || !frameBuffer) return;

  int x0, y0, x1, y1;
  if (!logicalRectToPhysicalBounds(orientation, x, y, width, height, panelWidth, panelHeight, &x0, &y0, &x1, &y1)) {
    return;
  }

  // Pixel-exact, unlike the byte-aligned region helpers: widening to whole bytes
  // here would flip up to seven columns of page background either side of the
  // image, which after the screen invert reads as bright fringes down its edges.
  for (int row = y0; row <= y1; row++) {
    uint8_t* rowData = frameBuffer + static_cast<uint32_t>(row) * panelWidthBytes;
    int col = x0;
    while (col <= x1 && (col & 7) != 0) {
      rowData[col >> 3] ^= static_cast<uint8_t>(0x80U >> (col & 7));
      col++;
    }
    while (col + 7 <= x1) {
      rowData[col >> 3] ^= 0xFF;
      col += 8;
    }
    while (col <= x1) {
      rowData[col >> 3] ^= static_cast<uint8_t>(0x80U >> (col & 7));
      col++;
    }
  }
}

size_t GfxRenderer::getRegionByteSize(int lx, int ly, int lw, int lh) const {
  int x0, y0, x1, y1;
  if (!logicalRectToPhysicalBounds(orientation, lx, ly, lw, lh, panelWidth, panelHeight, &x0, &y0, &x1, &y1)) {
    return 0;
  }
  // x bounds are in pixels; widen to byte boundaries on either side so per-row
  // memcpy stays byte-aligned even when the logical rect doesn't.
  const int byteX0 = x0 / 8;
  const int byteX1 = x1 / 8;
  const int bytesPerRow = byteX1 - byteX0 + 1;
  const int rowCount = y1 - y0 + 1;
  return static_cast<size_t>(bytesPerRow) * static_cast<size_t>(rowCount);
}

bool GfxRenderer::copyRegionToBuffer(int lx, int ly, int lw, int lh, uint8_t* buf, size_t bufSize) const {
  int x0, y0, x1, y1;
  if (!logicalRectToPhysicalBounds(orientation, lx, ly, lw, lh, panelWidth, panelHeight, &x0, &y0, &x1, &y1)) {
    return false;
  }
  const int byteX0 = x0 / 8;
  const int byteX1 = x1 / 8;
  const int bytesPerRow = byteX1 - byteX0 + 1;
  const int rowCount = y1 - y0 + 1;
  const size_t needed = static_cast<size_t>(bytesPerRow) * static_cast<size_t>(rowCount);
  if (bufSize < needed || !frameBuffer || !buf) return false;
  for (int row = 0; row < rowCount; row++) {
    const uint8_t* src = frameBuffer + (y0 + row) * panelWidthBytes + byteX0;
    memcpy(buf + row * bytesPerRow, src, bytesPerRow);
  }
  return true;
}

bool GfxRenderer::copyBufferToRegion(int lx, int ly, int lw, int lh, const uint8_t* buf, size_t bufSize) const {
  int x0, y0, x1, y1;
  if (!logicalRectToPhysicalBounds(orientation, lx, ly, lw, lh, panelWidth, panelHeight, &x0, &y0, &x1, &y1)) {
    return false;
  }
  const int byteX0 = x0 / 8;
  const int byteX1 = x1 / 8;
  const int bytesPerRow = byteX1 - byteX0 + 1;
  const int rowCount = y1 - y0 + 1;
  const size_t needed = static_cast<size_t>(bytesPerRow) * static_cast<size_t>(rowCount);
  if (bufSize < needed || !frameBuffer || !buf) return false;
  for (int row = 0; row < rowCount; row++) {
    uint8_t* dst = frameBuffer + (y0 + row) * panelWidthBytes + byteX0;
    memcpy(dst, buf + row * bytesPerRow, bytesPerRow);
  }
  return true;
}

int GfxRenderer::getSpaceWidth(const int fontId, const EpdFontFamily::Style style) const {
  // Advance table fast-path for SD card fonts during layout
  auto sdIt = sdCardFonts_.find(fontId);
  if (sdIt != sdCardFonts_.end() && sdIt->second->hasAdvanceTable()) {
    return fp4::toPixel(getSdCardSpaceAdvance(*sdIt->second, style));
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  const EpdGlyph* spaceGlyph = fontIt->second.getGlyph(' ', style);
  return spaceGlyph ? fp4::toPixel(spaceGlyph->advanceX) : 0;  // snap 12.4 fixed-point to nearest pixel
}

int GfxRenderer::getSpaceAdvance(const int fontId, const uint32_t leftCp, const uint32_t rightCp,
                                 const EpdFontFamily::Style style) const {
  // Advance table fast-path for SD card fonts during layout.
  // Kern data is not loaded during layout (consistent with previous metadataOnly behavior),
  // so we return just the space advance without kerning.
  auto sdIt = sdCardFonts_.find(fontId);
  if (sdIt != sdCardFonts_.end() && sdIt->second->hasAdvanceTable()) {
    return fp4::toPixel(getSdCardSpaceAdvance(*sdIt->second, style));
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) return 0;
  const auto& font = fontIt->second;
  const EpdGlyph* spaceGlyph = font.getGlyph(' ', style);
  const int32_t spaceAdvanceFP = spaceGlyph ? static_cast<int32_t>(spaceGlyph->advanceX) : 0;
  // Combine space advance + flanking kern into one fixed-point sum before snapping.
  // Snapping the combined value avoids the +/-1 px error from snapping each component separately.
  const int32_t kernFP = static_cast<int32_t>(font.getKerning(leftCp, ' ', style)) +
                         static_cast<int32_t>(font.getKerning(' ', rightCp, style));
  return fp4::toPixel(spaceAdvanceFP + kernFP);
}

int GfxRenderer::getKerning(const int fontId, const uint32_t leftCp, const uint32_t rightCp,
                            const EpdFontFamily::Style style, const int8_t tracking) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) return 0;
  const int kernFP = fontIt->second.getKerning(leftCp, rightCp, style);  // 4.4 fixed-point
  const int trackingPx = (tracking != 0 && trackingBoundary(leftCp, rightCp)) ? trackingPixels(1, tracking) : 0;
  return fp4::toPixel(kernFP) + trackingPx;  // snap 4.4 fixed-point to nearest pixel
}

int GfxRenderer::getTextAdvanceX(const int fontId, const char* text, EpdFontFamily::Style style,
                                 const int8_t tracking) const {
  // Advance table fast-path for SD card fonts during layout.
  // Each advance is snapped to whole pixels as drawText steps its cursor, so a word
  // measures what it draws; summing the fixed-point advances and rounding once drifted by
  // up to half a pixel per glyph (justification gaps, right-edge overruns). Kerning and
  // ligature data are not resident during layout, so a kerned pair can still differ.
  auto sdIt = sdCardFonts_.find(fontId);
  if (sdIt != sdCardFonts_.end() && sdIt->second->hasAdvanceTable()) {
    int widthPx = 0;
    int32_t prevAdvanceFP = 0;
    int trackingGaps = 0;
    uint32_t prevCp = 0;
    const bool isSupSub = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
    const uint8_t styleIdx = resolveSdCardStyle(*sdIt->second, style);
    while (uint32_t cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text))) {
      // Variation selectors and combining marks take no advance in drawText, which draws a
      // mark over its base without moving the cursor or its previous-glyph state.
      if (utf8IsVariationSelector(cp) || utf8IsCombiningMark(cp)) continue;
      if (prevCp != 0) {
        widthPx += fp4::toPixel(prevAdvanceFP);
        // Whole pixels per gap, exactly as drawText accumulates tracking.
        if (tracking != 0 && trackingBoundary(prevCp, cp)) widthPx += trackingStep(trackingGaps++, tracking);
      }
      const uint32_t smallCap = (style & EpdFontFamily::SMALL_CAPS) ? utf8SmallCapsUpper(cp) : 0;
      const int32_t advFP = sdIt->second->getAdvance(smallCap != 0 ? smallCap : cp, styleIdx);
      prevAdvanceFP = isSupSub ? (advFP + 1) / 2 : smallCap != 0 ? (advFP * 3 + 2) / 4 : advFP;
      prevCp = cp;
    }
    widthPx += fp4::toPixel(prevAdvanceFP);  // final glyph's advance
    return widthPx;
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  uint32_t cp;
  uint32_t prevCp = 0;
  int widthPx = 0;
  int trackingGaps = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: prev glyph's advance + next kern for snap
  const auto& font = fontIt->second;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text)))) {
    // Variation selectors take no advance and leave prevCp alone, exactly as in drawText.
    if (utf8IsVariationSelector(cp) || utf8IsCombiningMark(cp)) {
      continue;
    }
    const uint32_t smallCap = (style & EpdFontFamily::SMALL_CAPS) ? utf8SmallCapsUpper(cp) : 0;
    if (smallCap != 0) {
      cp = smallCap;
    } else if (tracking == 0) {
      cp = font.applyLigatures(cp, text, style);
    }

    // Differential rounding: snap (previous advance + current kern) together,
    // matching drawText so measurement and rendering agree exactly.
    if (prevCp != 0) {
      const auto kernFP = font.getKerning(prevCp, cp, style);  // 4.4 fixed-point kern
      widthPx += fp4::toPixel(prevAdvanceFP + kernFP);         // snap 12.4 fixed-point to nearest pixel
      if (tracking != 0 && trackingBoundary(prevCp, cp)) {
        widthPx += trackingStep(trackingGaps++, tracking);
      }
    }

    const EpdGlyph* glyph = font.getGlyph(cp, style);
    prevAdvanceFP = glyph ? glyph->advanceX : 0;
    if ((style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0) {
      prevAdvanceFP = (prevAdvanceFP + 1) / 2;
    } else if (smallCap != 0) {
      prevAdvanceFP = (prevAdvanceFP * 3 + 2) / 4;
    }
    prevCp = cp;
  }
  widthPx += fp4::toPixel(prevAdvanceFP);  // final glyph's advance
  return widthPx;
}

int GfxRenderer::getFontAscenderSize(const int fontId) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  return fontIt->second.getData(EpdFontFamily::REGULAR)->ascender;
}

int GfxRenderer::getLineHeight(const int fontId) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  return fontIt->second.getData(EpdFontFamily::REGULAR)->advanceY;
}

int GfxRenderer::getLineHeight(const int fontId, const float spacing) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }
  // Layout-time only (once per line or block, never per glyph): the soft-float cost on the
  // C3 is negligible here.
  const uint8_t points = fontIt->second.pointSize();
  const float sizePx = points != 0
                           ? static_cast<float>(points) * 150.0f / 72.0f
                           : static_cast<float>(fontIt->second.getData(EpdFontFamily::REGULAR)->advanceY) / 1.2f;
  return std::max(1, static_cast<int>(sizePx * spacing + 0.5f));
}

int GfxRenderer::getTextHeight(const int fontId) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }
  return fontIt->second.getData(EpdFontFamily::REGULAR)->ascender;
}

void GfxRenderer::drawTextRotated90CW(const int fontId, const int x, const int y, const char* text, const bool black,
                                      const EpdFontFamily::Style style) const {
  // Cannot draw a NULL / empty string
  if (text == nullptr || *text == '\0') {
    return;
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return;
  }

  const auto& font = fontIt->second;

  int lastBaseY = y;
  int lastBaseLeft = 0;
  int lastBaseWidth = 0;
  int lastBaseTop = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: prev glyph's advance + next kern for snap

  uint32_t cp;
  uint32_t prevCp = 0;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text)))) {
    if (utf8IsVariationSelector(cp)) continue;  // as drawText: nothing drawn, no advance, prevCp kept

    if (utf8IsCombiningMark(cp)) {
      const EpdGlyph* combiningGlyph = font.getGlyph(cp, style);
      if (!combiningGlyph) continue;
      const int raiseBy = combiningMark::raiseAboveBase(combiningGlyph->top, combiningGlyph->height, lastBaseTop);
      const int combiningX = x - raiseBy;
      const int combiningY = combiningMark::centerOverRotated90CW(lastBaseY, lastBaseLeft, lastBaseWidth,
                                                                  combiningGlyph->left, combiningGlyph->width);
      renderCharImpl<TextRotation::Rotated90CW>(*this, renderMode, font, cp, combiningX, combiningY, black, style);
      continue;
    }

    cp = font.applyLigatures(cp, text, style);

    // Differential rounding: snap (previous advance + current kern) as one unit,
    // subtracting for the rotated coordinate direction.
    if (prevCp != 0) {
      const auto kernFP = font.getKerning(prevCp, cp, style);  // 4.4 fixed-point kern
      lastBaseY -= fp4::toPixel(prevAdvanceFP + kernFP);       // snap 12.4 fixed-point to nearest pixel
    }

    const EpdGlyph* glyph = font.getGlyph(cp, style);

    lastBaseLeft = glyph ? glyph->left : 0;
    lastBaseWidth = glyph ? glyph->width : 0;
    lastBaseTop = glyph ? glyph->top : 0;
    prevAdvanceFP = glyph ? glyph->advanceX : 0;  // 12.4 fixed-point

    renderCharImpl<TextRotation::Rotated90CW>(*this, renderMode, font, cp, x, lastBaseY, black, style);
    prevCp = cp;
  }
}

uint8_t* GfxRenderer::getFrameBuffer() const {
  // Every external taker of this pointer either scribbles on the buffer
  // (TLS/inflate/JPEG scratch leases) or reads it as a settled frame
  // (screenshots, pixel post-processing). On panels with a split
  // displayStart/displayFinish (UC8179: the post-waveform DTM1 sync re-reads
  // the frame ~600ms after the refresh fires) a deferred refresh is still
  // READING these bytes — hand the pointer out mid-flight and the controller's
  // OLD plane gets synced from scratch garbage, after which every partial
  // refresh shows persistent bands/inversion until a full flash. Drain first;
  // no-op when nothing is pending. (Same guard lendBuildStorage() has in the
  // SDK — this covers the callers that take the raw pointer instead.)
  display.waitRefreshComplete();
  return frameBuffer;
}

void GfxRenderer::powerOffScreen() const {
  display.waitRefreshComplete();
  display.powerOffIdle();
}

size_t GfxRenderer::getBufferSize() const { return frameBufferSize; }

// unused
// void GfxRenderer::grayscaleRevert() const { display.grayscaleRevert(); }

void GfxRenderer::copyGrayscaleLsbBuffers() const { display.copyGrayscaleLsbBuffers(frameBuffer); }

void GfxRenderer::copyGrayscaleMsbBuffers() const { display.copyGrayscaleMsbBuffers(frameBuffer); }

void GfxRenderer::displayGrayBuffer() const {
  display.displayGrayBuffer(fadingFix);
  absoluteGrayPlanes = false;
}

void GfxRenderer::writeGrayscalePlaneStrip(bool lsbPlane, const uint8_t* scratch, int yStart, int numRows) const {
  // Guard the uint16_t casts below: a negative would wrap to a huge length.
  assert(yStart >= 0 && numRows > 0 && yStart <= static_cast<int>(panelHeight) - numRows);
  display.writeGrayscalePlaneStrip(lsbPlane, scratch, static_cast<uint16_t>(yStart), static_cast<uint16_t>(numRows));
}

HalDisplay::GrayscaleCapabilities GfxRenderer::grayscaleCapabilities(const HalDisplay::GrayscaleMode mode) const {
  auto caps = display.grayscaleCapabilities(mode);
  // fadingFix parks the rails after each refresh, so an async base is never
  // safe to overlap with.
  if (fadingFix) caps.asyncBase = false;
  return caps;
}

bool GfxRenderer::displayGrayscaleBase(const HalDisplay::GrayscaleMode mode,
                                       const HalDisplay::RefreshMode fallback) const {
  absoluteGrayPlanes = false;
  if (!display.displayGrayscaleBase(mode, fallback, fadingFix)) return false;
  absoluteGrayPlanes = mode == HalDisplay::GrayscaleMode::Absolute;
  return true;
}

void GfxRenderer::setRenderMode(const RenderMode mode) {
  // Returning to BW with an absolute pass still armed means the planes are
  // never going to arrive. Cancel it so the panel is not left waiting.
  if (mode == BW && absoluteGrayPlanes) {
    display.cleanupGrayscaleBuffers(nullptr);
    absoluteGrayPlanes = false;
  }
  renderMode = mode;
}

bool GfxRenderer::supportsStripGrayscale() const { return grayscaleCapabilities().stripUploads; }

void GfxRenderer::freeBwBufferChunks() {
  for (auto& bwBufferChunk : bwBufferChunks) {
    if (bwBufferChunk) {
      free(bwBufferChunk);
      bwBufferChunk = nullptr;
    }
  }
}

/**
 * This should be called before grayscale buffers are populated.
 * A `restoreBwBuffer` call should always follow the grayscale render if this method was called.
 * Uses chunked allocation to avoid needing 48KB of contiguous memory.
 * Returns true if buffer was stored successfully, false if allocation failed.
 */
bool GfxRenderer::storeBwBuffer() {
  // Allocate and copy each chunk
  for (size_t i = 0; i < bwBufferChunks.size(); i++) {
    // Check if any chunks are already allocated
    if (bwBufferChunks[i]) {
      LOG_ERR("GFX", "!! BW buffer chunk %zu already stored - this is likely a bug, freeing chunk", i);
      free(bwBufferChunks[i]);
      bwBufferChunks[i] = nullptr;
    }

    const size_t offset = i * BW_BUFFER_CHUNK_SIZE;
    const size_t chunkSize = std::min(BW_BUFFER_CHUNK_SIZE, static_cast<size_t>(frameBufferSize - offset));
    bwBufferChunks[i] = static_cast<uint8_t*>(malloc(chunkSize));

    if (!bwBufferChunks[i]) {
      LOG_ERR("GFX", "!! Failed to allocate BW buffer chunk %zu (%zu bytes)", i, chunkSize);
      // Free previously allocated chunks
      freeBwBufferChunks();
      return false;
    }

    memcpy(bwBufferChunks[i], frameBuffer + offset, chunkSize);
  }

  LOG_DBG("GFX", "Stored BW buffer in %zu chunks (%zu bytes each)", bwBufferChunks.size(), BW_BUFFER_CHUNK_SIZE);
  return true;
}

/**
 * This can only be called if `storeBwBuffer` was called prior to the grayscale render.
 * It should be called to restore the BW buffer state after grayscale rendering is complete.
 * Uses chunked restoration to match chunked storage.
 */
void GfxRenderer::restoreBwBuffer() {
  // Check if all chunks are allocated
  bool missingChunks = false;
  for (const auto& bwBufferChunk : bwBufferChunks) {
    if (!bwBufferChunk) {
      missingChunks = true;
      break;
    }
  }

  if (missingChunks) {
    freeBwBufferChunks();
    return;
  }

  for (size_t i = 0; i < bwBufferChunks.size(); i++) {
    const size_t offset = i * BW_BUFFER_CHUNK_SIZE;
    const size_t chunkSize = std::min(BW_BUFFER_CHUNK_SIZE, static_cast<size_t>(frameBufferSize - offset));
    memcpy(frameBuffer + offset, bwBufferChunks[i], chunkSize);
  }

  display.cleanupGrayscaleBuffers(frameBuffer);

  freeBwBufferChunks();
  LOG_DBG("GFX", "Restored and freed BW buffer chunks");
}

/**
 * Cleanup grayscale buffers using the current frame buffer.
 * Use this when BW buffer was re-rendered instead of stored/restored.
 */
void GfxRenderer::cleanupGrayscaleWithFrameBuffer() const {
  if (frameBuffer) {
    display.cleanupGrayscaleBuffers(frameBuffer);
  }
}

bool GfxRenderer::supportsGray16Planes() const { return display.supportsGray16Planes(); }

bool GfxRenderer::displayGray16BaseAsync(const HalDisplay::RefreshMode fallback) const {
  absoluteGrayPlanes = false;
  return display.displayGray16BaseAsync(fallback);
}

bool GfxRenderer::displayGray16Pass1Async() const { return display.displayGray16Pass1Async(); }

bool GfxRenderer::displayGray16Pass2Async() const { return display.displayGray16Pass2Async(false); }

void GfxRenderer::beginGray16Cleanup() const { display.beginGray16Cleanup(frameBuffer); }

void GfxRenderer::finishGray16Cleanup() const { display.finishGray16Cleanup(); }

bool GfxRenderer::prewarmPowerOn() const { return display.prewarmPowerOn(); }

int GfxRenderer::getViewableMarginBottom() const { return display.getBottomBezelInset(); }

void GfxRenderer::getOrientedViewableTRBL(int* outTop, int* outRight, int* outBottom, int* outLeft) const {
  const int marginBottom = getViewableMarginBottom();
  switch (orientation) {
    case Portrait:
      *outTop = VIEWABLE_MARGIN_TOP;
      *outRight = VIEWABLE_MARGIN_RIGHT;
      *outBottom = marginBottom;
      *outLeft = VIEWABLE_MARGIN_LEFT;
      break;
    case LandscapeClockwise:
      *outTop = VIEWABLE_MARGIN_LEFT;
      *outRight = VIEWABLE_MARGIN_TOP;
      *outBottom = VIEWABLE_MARGIN_RIGHT;
      *outLeft = marginBottom;
      break;
    case PortraitInverted:
      *outTop = marginBottom;
      *outRight = VIEWABLE_MARGIN_LEFT;
      *outBottom = VIEWABLE_MARGIN_TOP;
      *outLeft = VIEWABLE_MARGIN_RIGHT;
      break;
    case LandscapeCounterClockwise:
      *outTop = VIEWABLE_MARGIN_RIGHT;
      *outRight = marginBottom;
      *outBottom = VIEWABLE_MARGIN_LEFT;
      *outLeft = VIEWABLE_MARGIN_TOP;
      break;
  }
}

void GfxRenderer::getOrientedCornerClearance(int* outTop, int* outBottom) const {
  const int top = display.getCornerClearanceTop();
  const int bottom = display.getCornerClearanceBottom();
  switch (orientation) {
    case Portrait:
      *outTop = top;
      *outBottom = bottom;
      break;
    case PortraitInverted:
      *outTop = bottom;
      *outBottom = top;
      break;
    case LandscapeClockwise:
    case LandscapeCounterClockwise:
      *outTop = *outBottom = std::max(top, bottom);
      break;
  }
}

void GfxRenderer::triggerDisplay(const HalDisplay::RefreshMode refreshMode) const {
  // Same per-frame bookkeeping as displayBuffer(): the off-panel pixel tally
  // belongs to the frame that is leaving now.
  if (outOfRangePixels > MAX_LOGGED_OUT_OF_RANGE) {
    LOG_ERR("GFX", "!! %lu more off-panel pixels this frame (not logged)",
            static_cast<unsigned long>(outOfRangePixels - MAX_LOGGED_OUT_OF_RANGE));
  }
  outOfRangePixels = 0;
  display.triggerDisplay(refreshMode, fadingFix);
}

void GfxRenderer::completeDisplay() const { display.completeDisplay(); }
