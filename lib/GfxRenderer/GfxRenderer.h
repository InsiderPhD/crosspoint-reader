#pragma once

#include <EpdFontFamily.h>
#include <HalDisplay.h>

class FontCacheManager;
class SdCardFont;

#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "Bitmap.h"

namespace glyphBitmap {
struct Frame;
}

#include "Gray16Planes.h"
#include "TextDarkness.h"

// Color representation: uint8_t mapped to 4x4 Bayer matrix dithering levels
// 0 = transparent, 1-16 = gray levels (white to black)
enum Color : uint8_t { Clear = 0x00, White = 0x01, LightGray = 0x05, DarkGray = 0x0A, Black = 0x10 };

class GfxRenderer {
 public:
  // GRAY16_PLANE: one plane of a 16-level page. Every pixel has a 4-bit ink
  // level (glyph coverage through setGray16Levels; black 15, white 0; 2-bit
  // images on Gray16Planes.h's anchors) and is drawn as ink (bit cleared) when
  // the plane's level mask (setGray16LevelMask / setGray16Plane) has that
  // level, as white otherwise. Glyph pixels whose level the mask misses are
  // left untouched, like white glyph pixels in BW. Four bit-plane masks fold
  // into the Picco's 4 bpp page (HalDisplay::displayGray16Image); the X3's
  // five masks are its two-pass planes (HalDisplay::displayGray16BaseAsync).
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB, GRAY16_PLANE };

  // Logical screen orientation from the perspective of callers
  enum Orientation {
    Portrait,                  // 480x800 logical coordinates (current default)
    LandscapeClockwise,        // 800x480 logical coordinates, rotated 180° (swap top/bottom)
    PortraitInverted,          // 480x800 logical coordinates, inverted
    LandscapeCounterClockwise  // 800x480 logical coordinates, native panel orientation
  };

 private:
  static constexpr size_t BW_BUFFER_CHUNK_SIZE = 8000;  // 8KB chunks to allow for non-contiguous memory

  // Whether letter spacing goes between leftCp and rightCp (see setTrackSpaces()).
  bool trackingBoundary(uint32_t leftCp, uint32_t rightCp) const;

  HalDisplay& display;
  RenderMode renderMode;
  // Text Darkness level (textDarkness::NORMAL/DARK/DARKER) the gray passes remap
  // 2-bit glyph coverage with. Set only through TextDarknessScope, by the
  // readers, so menus and every other screen draw their text as converted.
  uint8_t textDarkness = 0;
  // True only between a successful displayGrayscaleBase(Absolute) and the
  // displayGrayBuffer() that commits it. Mutable because the whole render path
  // is const, like the strip-target state below.
  mutable bool absoluteGrayPlanes = false;
  // GRAY16_PLANE: the levels this plane draws as ink (bit l = level l), and the
  // level for each 4-bit glyph coverage value (0 = white .. 15 = full coverage).
  uint16_t gray16Mask = gray16planes::bitPlaneMask(0);
  uint8_t gray16Level[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  // The same for a 4-bit glyph whose values are coverage >> 4
  // (EpdFontData::toneInTopBits): setGray16Levels copies gray16Level into it
  // unless setGray16LevelsTopBits says otherwise.
  uint8_t gray16LevelTopBits[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  // The level for each 2-bit glyph tone (0 = white .. 3 = black); setGray16Levels
  // derives it from entries 0/5/10/15 unless setGray16Levels2Bit says otherwise.
  uint8_t gray16Level2Bit[4] = {0, 5, 10, 15};
  // GRAY16_PLANE: book pictures are left out of the planes (the Picco paints
  // them afterwards in 8 bits from the 4 bpp page); false draws their cached
  // 2-bit pixels into every plane (the X3, which has no page buffer).
  bool gray16ImagesDeferred_ = false;
#if CROSSPOINT_VECTOR_FONTS
  // 8-bit TrueType glyphs (16-level path): level per coverage 0..255, and the
  // per-value action table drawGlyphBitmap() last built, keyed by what it
  // depends on so it is rebuilt only when the mode, plane or table changes.
  uint8_t gray16Level8[256] = {};
  uint16_t gray16Level8Gen = 1;
  mutable uint8_t glyphAction8[256] = {};
  mutable uint64_t glyphAction8Key = 0;
#endif
  // Off-panel drawPixel calls since the last displayBuffer(). Only the first few
  // are logged: one misplaced string is hundreds of pixels, and logging each
  // one floods serial and stalls the render.
  mutable uint32_t outOfRangePixels = 0;
  // Set by ExpectOverhang: off-panel pixels are clipped without being counted.
  mutable bool overhangExpected = false;
  Orientation orientation;
  bool fadingFix;
  bool imagesSuppressed = false;
  bool imagesBwDither = false;
  bool darkModeActive = false;
  bool trackSpaces = false;  // setTrackSpaces()
  uint8_t* frameBuffer = nullptr;
  uint16_t panelWidth = HalDisplay::DISPLAY_WIDTH;
  uint16_t panelHeight = HalDisplay::DISPLAY_HEIGHT;
  uint16_t panelWidthBytes = HalDisplay::DISPLAY_WIDTH_BYTES;
  uint32_t frameBufferSize = HalDisplay::BUFFER_SIZE;
  std::vector<uint8_t*> bwBufferChunks;
  std::map<int, EpdFontFamily> fontMap;
  // Mutable because ensureSdCardFontReady() is const (called from layout code
  // that holds a const GfxRenderer&) but triggers SD card reads and heap
  // allocation inside the SdCardFont objects. Same pragmatic compromise as
  // fontCacheManager_ below.
  mutable std::map<int, SdCardFont*> sdCardFonts_;

  // Mutable because drawText() is const but needs to delegate scan-mode
  // recording to the (non-const) FontCacheManager. Same pragmatic compromise
  // as before, concentrated in a single pointer instead of four fields.
  mutable FontCacheManager* fontCacheManager_ = nullptr;

  // Tiled grayscale strip target. When active, drawPixel()/clearScreen()
  // operate on a caller-owned scratch holding one horizontal band of physical
  // rows [_stripY0, _stripY0 + _stripRows) (panelWidthBytes wide) instead of
  // the shared framebuffer, clipping pixels outside the band. Lets grayscale
  // planes render band-by-band straight to the controller without destroying
  // the BW framebuffer (no storeBwBuffer). Mutable because the render path is
  // const. See beginStripTarget()/endStripTarget().
  mutable uint8_t* _stripBuf = nullptr;
  mutable int _stripY0 = 0;
  mutable int _stripRows = 0;
  mutable bool _stripActive = false;

  void renderChar(const EpdFontFamily& fontFamily, uint32_t cp, int* x, int* y, bool pixelState,
                  EpdFontFamily::Style style) const;
  void freeBwBufferChunks();
  template <Color color>
  void drawPixelDither(int x, int y) const;
  template <Color color>
  void fillArc(int maxRadius, int cx, int cy, int xDir, int yDir) const;
  // Byte-aligned rectangle fill. Clips in logical space, rotates the rect's two
  // opposite corners into physical-framebuffer space once, then walks each
  // physical row with head-mask / middle memset / tail-mask byte writes: no
  // per-pixel rotation, bounds check or read-modify-write. Honours the strip
  // target exactly as drawPixel() does.
  template <Color color>
  void fillRectImpl(int x, int y, int width, int height) const;
  // drawPixel() without the GRAY16_PLANE level remap: for callers that already
  // resolved a pixel's level to its plane bit.
  void drawPixelRaw(int x, int y, bool state) const;

 public:
  explicit GfxRenderer(HalDisplay& halDisplay)
      : display(halDisplay), renderMode(BW), orientation(Portrait), fadingFix(false) {}
  ~GfxRenderer() { freeBwBufferChunks(); }

  // Scope in which draws are EXPECTED to run off the panel, e.g. a scrolling
  // ribbon whose edge cells are cut by the screen edge. Pixels are clipped as
  // always, but not reported as a misplaced string.
  class ExpectOverhang {
   public:
    explicit ExpectOverhang(const GfxRenderer& renderer) : renderer(renderer), previous(renderer.overhangExpected) {
      renderer.overhangExpected = true;
    }
    ~ExpectOverhang() { renderer.overhangExpected = previous; }
    ExpectOverhang(const ExpectOverhang&) = delete;
    ExpectOverhang& operator=(const ExpectOverhang&) = delete;

   private:
    const GfxRenderer& renderer;
    const bool previous;
  };

  static constexpr int VIEWABLE_MARGIN_TOP = 9;
  static constexpr int VIEWABLE_MARGIN_RIGHT = 3;
  static constexpr int VIEWABLE_MARGIN_BOTTOM = 3;  // classic value; boards with a deeper bezel report more below
  // The portrait bottom inset for this board (VIEWABLE_MARGIN_BOTTOM unless
  // the bezel hides more of the bottom edge, as on the EEGO A4).
  int getViewableMarginBottom() const;
  static constexpr int VIEWABLE_MARGIN_LEFT = 3;

  // Setup
  void begin();  // must be called right after display.begin()

  // Give the framebuffer's ~48KB back to the heap for a session that has
  // painted its final screen. The panel holds that image on its own (e-ink is
  // bistable), so the memory is otherwise idle — on this board that is the
  // difference between ~20KB and ~68KB free, which is what decides whether
  // lwIP can get pbufs or every TCP write stalls for tens of seconds.
  //
  // One-way: rendering stays unavailable until the device reboots. Callers
  // must restart on exit, and everything that draws has to check
  // isRenderable() first.
  void releaseFrameBuffer();

  // False once releaseFrameBuffer() has run. Every drawing entry point that
  // can fire from the main loop (activity renders, the POWER chords, the
  // serial screenshot command) must gate on this.
  bool isRenderable() const { return frameBuffer != nullptr; }
  void insertFont(int fontId, EpdFontFamily font);
  // Clears both the flash-font map and any SD-font registration for fontId.
  // Coupled to avoid dangling SdCardFont* in sdCardFonts_ when callers free
  // the underlying SdCardFont and forget the SD-side unregister.
  void removeFont(int fontId) {
    fontMap.erase(fontId);
    sdCardFonts_.erase(fontId);
  }
  void setFontCacheManager(FontCacheManager* m) { fontCacheManager_ = m; }
  FontCacheManager* getFontCacheManager() const { return fontCacheManager_; }
  const std::map<int, EpdFontFamily>& getFontMap() const { return fontMap; }
  void registerSdCardFont(int fontId, SdCardFont* font) { sdCardFonts_[fontId] = font; }
  void unregisterSdCardFont(int fontId) { removeFont(fontId); }
  void clearSdCardFonts() { sdCardFonts_.clear(); }
  const std::map<int, SdCardFont*>& getSdCardFonts() const { return sdCardFonts_; }
  bool isSdCardFont(int fontId) const { return sdCardFonts_.count(fontId) > 0; }
  // Ensure SD card font glyph data is loaded for the given text. Called from layout code
  // (which holds a const GfxRenderer&) before measuring word widths. Safe to call on non-SD fonts (no-op).
  // styleMask: bitmask of styles to prepare (bit 0=regular, 1=bold, 2=italic, 3=bold-italic).
  void ensureSdCardFontReady(int fontId, const char* utf8Text, uint8_t styleMask = 0x0F) const;

  // Orientation control (affects logical width/height and coordinate transforms)
  void setOrientation(const Orientation o) { orientation = o; }
  Orientation getOrientation() const { return orientation; }

  // Fading fix control
  void setFadingFix(const bool enabled) { fadingFix = enabled; }

  // Suppress image decoding during page render (layout is unaffected — the space
  // an image occupies is fixed at build time and stays reserved, it just draws
  // blank). Used when the BLE stack is up: the JPEG decoder needs ~36KB and only
  // ~10-20KB is free with a remote connected, so every image decode fails — and
  // because an uncacheable image re-decodes on each of the BW and grayscale
  // passes, that is roughly ten guaranteed failures per page.
  void setImagesSuppressed(const bool suppressed) { imagesSuppressed = suppressed; }
  bool areImagesSuppressed() const { return imagesSuppressed; }
  // Book images drawn in the B/W pass are ordered-dithered from their four cached
  // levels instead of thresholded to a silhouette. Set by the reader when it will
  // NOT follow up with grayscale planes; read by DirectPixelWriter.
  void setImagesBwDither(const bool dither) { imagesBwDither = dither; }
  bool areImagesBwDithered() const { return imagesBwDither; }

  // Dark mode is applied by inverting the whole framebuffer just before display,
  // so the renderer itself has to know it is coming in order to exempt content
  // images from it (see preserveImagePolarity). Mirrored here rather than read
  // from settings because lib/ must not depend on src/.
  void setDarkMode(const bool dark) { darkModeActive = dark; }
  bool isDarkMode() const { return darkModeActive; }

  // Pre-invert a content image's rectangle so the whole-screen dark-mode invert
  // that follows cancels out over it, leaving the photo the right way round
  // while the page around it turns light-on-dark. No-op unless dark mode is on
  // and we are drawing the B/W frame. Coordinates are LOGICAL screen space.
  void preserveImagePolarity(int x, int y, int width, int height) const;
  // Flip every pixel of a LOGICAL-space rectangle in the B/W frame, clipped to
  // the panel and pixel-exact. In place and allocation-free, so a highlight can
  // be drawn over text that is already rendered (and removed by flipping again).
  // No-op outside the B/W frame (grayscale planes, strip passes).
  void invertRect(int x, int y, int width, int height) const;

  // Screen ops
  int getScreenWidth() const;
  int getScreenHeight() const;
  // powerOffAfter collapses the EPD analog rails (POWER_OFF) once the refresh
  // completes, in addition to the user's fadingFix preference. Use it before a
  // long blocking operation (e.g. a network call that can hang for tens of
  // seconds) so the charge pump isn't held powered the whole time. The next
  // paint wakes from off and is auto-promoted to a HALF refresh by the SDK.
  void displayBuffer(HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH, bool powerOffAfter = false) const;
  // EXPERIMENTAL: Windowed update - display only a rectangular region
  // void displayWindow(int x, int y, int width, int height) const;
  void invertScreen() const;
  void clearScreen(uint8_t color = 0xFF) const;
  void getOrientedViewableTRBL(int* outTop, int* outRight, int* outBottom, int* outLeft) const;
  // How far from the left/right screen edges chrome on the top line and on the
  // bottom line must stay to clear the panel's rounded corners (0 on flat
  // panels). Landscape puts one corner of each kind on both lines, so both get
  // the larger clearance.
  void getOrientedCornerClearance(int* outTop, int* outBottom) const;

  // Tiled grayscale strip target. While active, drawPixel() and clearScreen()
  // operate on `scratch` (panelWidthBytes * stripRows bytes, holding physical
  // rows [stripY0, stripY0 + stripRows)) instead of the framebuffer; pixels
  // whose physical row falls outside the band are clipped. The clip is applied
  // after the orientation rotate, so it is orientation-agnostic. Used to render
  // grayscale planes band-by-band without a full second buffer.
  void beginStripTarget(uint8_t* scratch, int stripY0, int stripRows) const;
  void endStripTarget() const;

  // Band culling for tiled grayscale. Takes a glyph bounding box in logical
  // screen coords and returns false only when a strip is active AND the box's
  // physical y-extent lies entirely outside the active band, letting callers
  // skip an expensive bitmap decode. Returns true when no strip is active.
  // Corners are rotated to physical, so it is orientation-aware.
  bool glyphIntersectsStrip(int x0, int y0, int x1, int y1) const;

  // Active pixel-write target for raw writers (DirectPixelWriter) that bypass
  // drawPixel for speed. When a strip target is active these return the band
  // scratch plus its physical-row origin and extent; otherwise the full
  // framebuffer ([0, panelHeight)). Writers subtract the origin and clip to the
  // extent, so they honor tiled-grayscale banding without per-pixel method calls.
  uint8_t* getWriteTarget() const { return _stripActive ? _stripBuf : frameBuffer; }
  int getWriteOriginY() const { return _stripActive ? _stripY0 : 0; }
  int getWriteRows() const { return _stripActive ? _stripRows : panelHeight; }
  // Distinguishes "no strip" from "a strip that happens to span the panel", which
  // getWriteOriginY/getWriteRows alone cannot. Callers that skip whole SD reads
  // for off-band rows need the real answer, not the equivalent-looking one.
  bool isStripTargetActive() const { return _stripActive; }

  // Drawing
  void drawPixel(int x, int y, bool state = true) const;
  // Paint one unscaled glyph placed by a logical frame. Same framebuffer result
  // as calling drawPixel() for every pixel the glyph writes in `mode` (B/W ink,
  // overlay gray masks or absolute gray planes), but orientation, strip band and
  // address math are resolved once per glyph instead of once per pixel.
#if CROSSPOINT_VECTOR_FONTS
  const uint8_t* glyphActions8(RenderMode mode, bool state) const;
#endif
  // `toneInTopBits`: the font's EpdFontData::toneInTopBits, for a 4-bit glyph.
  void drawGlyphBitmap(const uint8_t* bitmap, int width, int height, const glyphBitmap::Frame& frame, uint8_t bits,
                       RenderMode mode, bool state, bool toneInTopBits = false) const;
  void drawLine(int x1, int y1, int x2, int y2, bool state = true) const;
  void drawLine(int x1, int y1, int x2, int y2, int lineWidth, bool state) const;
  void drawArc(int maxRadius, int cx, int cy, int xDir, int yDir, int lineWidth, bool state) const;
  void drawRect(int x, int y, int width, int height, bool state = true) const;
  void drawRect(int x, int y, int width, int height, int lineWidth, bool state) const;
  void drawRoundedRect(int x, int y, int width, int height, int lineWidth, int cornerRadius, bool state) const;
  void drawRoundedRect(int x, int y, int width, int height, int lineWidth, int cornerRadius, bool roundTopLeft,
                       bool roundTopRight, bool roundBottomLeft, bool roundBottomRight, bool state) const;
  void fillRect(int x, int y, int width, int height, bool state = true) const;
  void fillRectDither(int x, int y, int width, int height, Color color) const;
  void fillRoundedRect(int x, int y, int width, int height, int cornerRadius, Color color) const;
  void fillRoundedRect(int x, int y, int width, int height, int cornerRadius, bool roundTopLeft, bool roundTopRight,
                       bool roundBottomLeft, bool roundBottomRight, Color color) const;
  void drawImage(const uint8_t bitmap[], int x, int y, int width, int height) const;
  void drawIcon(const uint8_t bitmap[], int x, int y, int width, int height) const;
  void drawBitmap(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight, float cropX = 0,
                  float cropY = 0) const;
  void drawBitmap1Bit(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight) const;
  // Draws bitmap into a trapezoid w px wide whose left edge is hL tall and right
  // edge hR tall, both vertically centred on max(hL, hR). Used for the angled
  // side covers of the Lyra Carousel home theme.
  void drawPerspectiveBitmap(const Bitmap& bitmap, int x, int y, int w, int hL, int hR) const;
  // Precomputed per-destination-column geometry for drawPerspectiveBitmap.
  struct PerspectiveColumn {
    int16_t height;
    int16_t top;
    int16_t srcX;
  };
  // Draws bitmap resampled to exactly w x h (up or down) for the BW pass:
  // box-averages every source pixel that lands in a destination pixel, then
  // re-dithers the average with a 4x4 ordered matrix. drawBitmap instead
  // paints any non-white source pixel black, so a heavily shrunk dithered
  // cover comes out almost solid black. Only black is drawn (the target is
  // assumed cleared); a no-op in the grayscale passes.
  // How a resampled image's averaged greys become 1 bit.
  enum class ResampleFilter : uint8_t {
    Dither,     // 4x4 ordered dither
    Lighter,    // dither, greys lifted towards white
    Darker,     // dither, greys pushed towards black
    Threshold,  // hard black and white at mid-grey, no dither
    Invert,     // dither of the negative
  };
  // The part of the source image to resample, in source pixels; width 0 = all
  // of it. A zoomed (object-fit: cover) image passes the centre crop.
  struct SourceRect {
    int x, y, width, height;
  };
  void drawBitmapResampled(const Bitmap& bitmap, int x, int y, int w, int h,
                           ResampleFilter filter = ResampleFilter::Dither, SourceRect source = {0, 0, 0, 0}) const;
  // Same resample into a packed 1-bit buffer (MSB first, 1 = white, rows of
  // rowBytes), for caching a shrunk image as a 1-bit BMP that later draws 1:1.
  // bits must hold rowBytes * h bytes. False on allocation or read failure.
  static bool resampleBitmapTo1Bit(const Bitmap& bitmap, int w, int h, uint8_t* bits, int rowBytes,
                                   ResampleFilter filter = ResampleFilter::Dither, SourceRect source = {0, 0, 0, 0});
  // Paints over the four corner squares of an already-drawn rect so artwork
  // blitted by drawBitmap picks up rounded corners.
  void maskRoundedRectOutsideCorners(int x, int y, int width, int height, int radius, Color color) const;
  void fillPolygon(const int* xPoints, const int* yPoints, int numPoints, bool state = true) const;

  // Text
  int getTextWidth(int fontId, const char* text, EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  void drawCenteredText(int fontId, int y, const char* text, bool black = true,
                        EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  // `tracking` is extra letter spacing in HALF-pixel steps (negative tightens), added at every
  // boundary between two visible glyphs; see trackingPixels(). 0 is the plain path, byte for
  // byte what it always drew. Any other value also turns ligatures off, since a ligature is one
  // glyph and could not be spaced, and so measurement and drawing count the same boundaries.
  void drawText(int fontId, int x, int y, const char* text, bool black = true,
                EpdFontFamily::Style style = EpdFontFamily::REGULAR, int8_t tracking = 0) const;
  int getSpaceWidth(int fontId, EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  /// Returns the total inter-word advance: fp4::toPixel(spaceAdvance + kern(leftCp,' ') + kern(' ',rightCp)).
  /// Using a single snap avoids the +/-1 px rounding error that arises when space advance and kern are
  /// snapped separately and then added as integers.
  int getSpaceAdvance(int fontId, uint32_t leftCp, uint32_t rightCp, EpdFontFamily::Style style) const;
  /// Returns the kerning adjustment between two adjacent codepoints, plus one boundary's worth
  /// of \p tracking when both are visible glyphs.
  int getKerning(int fontId, uint32_t leftCp, uint32_t rightCp, EpdFontFamily::Style style, int8_t tracking = 0) const;
  /// Advance of \p text as drawText(..., tracking) lays it out.
  int getTextAdvanceX(int fontId, const char* text, EpdFontFamily::Style style, int8_t tracking = 0) const;
  /// Sleep themes space letters the CSS way: every boundary gets the tracking, spaces included,
  /// so a letter-spaced "PUT DOWN AT" keeps its word gaps. Off (the reader's rule, no tracking
  /// beside a space) unless a caller turns it on for its own drawing and back off after.
  void setTrackSpaces(const bool on) { trackSpaces = on; }
  /// Whole pixels that \p tracking (half-pixel steps) adds over \p gaps glyph boundaries. The
  /// running total is snapped, not each step, so an odd setting alternates 0/1 px along a word
  /// instead of rounding every boundary the same way. Integer only: no FPU on the C3.
  static constexpr int trackingPixels(const int gaps, const int8_t tracking) {
    return fp4::toPixel(gaps * static_cast<int>(tracking) * fp4::HALF);
  }
  int getFontAscenderSize(int fontId) const;
  int getLineHeight(int fontId) const;
  // Reader line spacing: distance between baselines as `spacing` times the font size in
  // pixels (its point size at 150 DPI), independent of the font's own advanceY. A family
  // registered without a point size uses advanceY / 1.2, so +20% is its natural spacing.
  int getLineHeight(int fontId, float spacing) const;
  std::string truncatedText(int fontId, const char* text, int maxWidth,
                            EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  /// Word-wrap \p text into at most \p maxLines lines, each no wider than
  /// \p maxWidth pixels. Overflowing words and excess lines are UTF-8-safely
  /// truncated with an ellipsis (U+2026).
  std::vector<std::string> wrappedText(int fontId, const char* text, int maxWidth, int maxLines,
                                       EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;

  // Helper for drawing rotated text (90 degrees clockwise, for side buttons)
  void drawTextRotated90CW(int fontId, int x, int y, const char* text, bool black = true,
                           EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  int getTextHeight(int fontId) const;

  // Grayscale functions
  // Out-of-line: switching back to BW mid-pass has to cancel an armed absolute
  // pass, or the panel keeps waiting for planes that are never coming.
  void setRenderMode(RenderMode mode);
  // Bit-plane `plane` of the level (the Picco's four planes).
  void setGray16Plane(uint8_t plane) { gray16Mask = gray16planes::bitPlaneMask(plane); }
  // Any set of levels drawn as ink in this plane (the X3's pass masks).
  void setGray16LevelMask(uint16_t mask) { gray16Mask = mask; }
  uint16_t getGray16LevelMask() const { return gray16Mask; }
  // Whether a pixel of `level` is ink in the current GRAY16_PLANE plane.
  bool gray16PlaneInk(uint8_t level) const { return (gray16Mask >> (level & 15)) & 1; }
  void setGray16ImagesDeferred(bool deferred) { gray16ImagesDeferred_ = deferred; }
  bool gray16ImagesDeferred() const { return gray16ImagesDeferred_; }
  // Level (0..15) for each 4-bit glyph coverage value; 2-bit glyphs take
  // entries 0/5/10/15 until setGray16Levels2Bit gives them their own, 1-bit
  // glyphs 15. A 4-bit glyph whose values are coverage >> 4
  // (EpdFontData::toneInTopBits) takes the same table until
  // setGray16LevelsTopBits gives it one built for those values.
  void setGray16Levels(const uint8_t levels[16]);
  void setGray16Levels2Bit(const uint8_t levels[4]);
  void setGray16LevelsTopBits(const uint8_t levels[16]);
#if CROSSPOINT_VECTOR_FONTS
  // Level (0..15) for each 8-bit glyph coverage value (TrueType glyphs kept at
  // 8 bpp, TtfEpdFont::setGray16Glyphs).
  void setGray16Levels8(const uint8_t levels[256]);
#endif
  // Panel (physical framebuffer) coordinates of logical pixel (x, y) in the
  // current orientation, as drawPixel() maps it.
  void logicalToPanel(int x, int y, int* panelX, int* panelY) const;
  RenderMode getRenderMode() const { return renderMode; }
  uint8_t getTextDarkness() const { return textDarkness; }

  // Scopes Text Darkness to one reader paint, grayscale replays included, and
  // restores the previous level on every return path. Stack object, no heap.
  class TextDarknessScope {
   public:
    TextDarknessScope(GfxRenderer& renderer, const uint8_t level)
        : renderer_(renderer), previous_(renderer.textDarkness) {
      renderer_.textDarkness = level < textDarkness::COUNT ? level : textDarkness::NORMAL;
    }
    ~TextDarknessScope() { renderer_.textDarkness = previous_; }
    TextDarknessScope(const TextDarknessScope&) = delete;
    TextDarknessScope& operator=(const TextDarknessScope&) = delete;

   private:
    GfxRenderer& renderer_;
    uint8_t previous_;
  };

  // What the panel can do for `mode`. fadingFix forces a synchronous base, so
  // it is folded in here rather than at each call site.
  HalDisplay::GrayscaleCapabilities grayscaleCapabilities(
      HalDisplay::GrayscaleMode mode = HalDisplay::GrayscaleMode::Overlay) const;

  // Arm the panel for `mode` and display the current B/W frame as its base.
  // False means the panel refused; the caller must display normally and skip
  // the grayscale pass.
  bool displayGrayscaleBase(HalDisplay::GrayscaleMode mode,
                            HalDisplay::RefreshMode fallback = HalDisplay::HALF_REFRESH) const;

  // Which plane encoding the current pass must emit. Everything that writes a
  // grayscale plane asks this, so the answer stays consistent across text,
  // images and bitmaps within one pass.
  bool grayPlanesAreAbsolute() const { return absoluteGrayPlanes; }
  void copyGrayscaleLsbBuffers() const;
  void copyGrayscaleMsbBuffers() const;
  void displayGrayBuffer() const;

  // Tiled grayscale (X4): stream one band of a plane straight to controller RAM
  // from `scratch` (panelWidthBytes * numRows, physical rows [yStart, yStart+
  // numRows)), bypassing the framebuffer. supportsStripGrayscale() gates use.
  void writeGrayscalePlaneStrip(bool lsbPlane, const uint8_t* scratch, int yStart, int numRows) const;
  bool supportsStripGrayscale() const;
  bool storeBwBuffer();    // Returns true if buffer was stored successfully
  void restoreBwBuffer();  // Restore and free the stored buffer
  void cleanupGrayscaleWithFrameBuffer() const;

  // Two-pass 16-level planes (UC8253 X3, freeink-sdk PR #220), each plane the
  // framebuffer as rendered in GRAY16_PLANE mode (Gray16Planes.h). The base
  // starts asynchronously; the plane copies (copyGrayscaleLsb/MsbBuffers) wait
  // it out. beginGray16Cleanup() sends the framebuffer as the B/W baseline; the
  // caller then copies the cleanup DTM1 plane and calls finishGray16Cleanup().
  bool supportsGray16Planes() const;
  bool displayGray16BaseAsync(HalDisplay::RefreshMode fallback) const;
  bool displayGray16Pass1Async() const;
  bool displayGray16Pass2Async() const;
  void beginGray16Cleanup() const;
  void finishGray16Cleanup() const;
  // Start the X3's HV rails on a page-turn press edge so the base does not pay
  // for the boost ramp. False when the driver has nothing to pre-warm.
  bool prewarmPowerOn() const;

  // Font helpers
  const uint8_t* getGlyphBitmap(const EpdFontData* fontData, const EpdGlyph* glyph) const;

  // Low level functions
  uint8_t* getFrameBuffer() const;

  // Collapse the panel's analog rails now (no-op if already off). For code
  // that holds the render lock through a long non-drawing stretch (section
  // builds), where the main loop's idle rail collapse cannot run.
  void powerOffScreen() const;
  size_t getBufferSize() const;
  uint16_t getDisplayWidth() const { return panelWidth; }
  uint16_t getDisplayHeight() const { return panelHeight; }
  uint16_t getDisplayWidthBytes() const { return panelWidthBytes; }

  // Region cache: take a logical (orientation-aware) rect, hit the framebuffer
  // bytes that the rect can have touched, and pump them in or out of a caller-
  // supplied buffer. Used by HomeActivity to snapshot just the cover tile
  // (~16 KB in Portrait) instead of cloning the entire 48 KB framebuffer.
  //
  // getRegionByteSize: required buffer length for the rect at current orientation.
  // copyRegionToBuffer / copyBufferToRegion: false if `bufSize` is smaller than that.
  size_t getRegionByteSize(int logicalX, int logicalY, int logicalW, int logicalH) const;
  bool copyRegionToBuffer(int logicalX, int logicalY, int logicalW, int logicalH, uint8_t* buf, size_t bufSize) const;
  bool copyBufferToRegion(int logicalX, int logicalY, int logicalW, int logicalH, const uint8_t* buf,
                          size_t bufSize) const;

  // Two-call refresh split (HalDisplay::triggerDisplay/completeDisplay): the
  // frame goes out and the waveform starts; completeDisplay() waits it out. On
  // the X3 the call returns while the panel refreshes, so CPU-only work (strip
  // renders into a scratch via beginStripTarget) can run meanwhile. The
  // framebuffer must not be written before completeDisplay(). Elsewhere the
  // refresh completes inside triggerDisplay() and completeDisplay() is a no-op.
  // Same frame bookkeeping and fading-fix power-off as displayBuffer().
  void triggerDisplay(HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH) const;
  void completeDisplay() const;
};
