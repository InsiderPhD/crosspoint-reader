#include "JpegToBmpConverter.h"

#include <DevicePolicy.h>
#include <HalDisplay.h>
#include <HalStorage.h>
#include <JPEGDEC.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <new>

#include "BitmapHelpers.h"
#include "BufferedPrint.h"
#include "CoverToneCurve.h"

// ============================================================================
// IMAGE PROCESSING OPTIONS - Toggle these to test different configurations
// ============================================================================
constexpr bool USE_8BIT_OUTPUT = false;  // true: 8-bit grayscale (no quantization), false: 2-bit (4 levels)
// Dithering method selection (only one should be true, or all false for simple quantization):
constexpr bool USE_ATKINSON = true;          // Atkinson dithering (cleaner than F-S, less error diffusion)
constexpr bool USE_FLOYD_STEINBERG = false;  // Floyd-Steinberg error diffusion (can cause "worm" artifacts)
constexpr bool USE_NOISE_DITHERING = false;  // Hash-based noise dithering (good for downsampling)
// Pre-resize to target display size (CRITICAL: avoids dithering artifacts from post-downsampling)
constexpr bool USE_PRESCALE = true;  // true: scale image to target size before dithering
// ============================================================================

inline bool write16(Print& out, const uint16_t value) {
  return (out.write(value & 0xFF) == 1) && (out.write((value >> 8) & 0xFF) == 1);
}

inline bool write32(Print& out, const uint32_t value) {
  return (out.write(value & 0xFF) == 1) && (out.write((value >> 8) & 0xFF) == 1) &&
         (out.write((value >> 16) & 0xFF) == 1) && (out.write((value >> 24) & 0xFF) == 1);
}

inline bool write32Signed(Print& out, const int32_t value) {
  return (out.write(value & 0xFF) == 1) && (out.write((value >> 8) & 0xFF) == 1) &&
         (out.write((value >> 16) & 0xFF) == 1) && (out.write((value >> 24) & 0xFF) == 1);
}

// Helper function: Write BMP header with 8-bit grayscale (256 levels)
void writeBmpHeader8bit(Print& bmpOut, const int width, const int height) {
  // Calculate row padding (each row must be multiple of 4 bytes)
  const int bytesPerRow = (width + 3) / 4 * 4;  // 8 bits per pixel, padded
  const int imageSize = bytesPerRow * height;
  const uint32_t paletteSize = 256 * 4;  // 256 colors * 4 bytes (BGRA)
  const uint32_t fileSize = 14 + 40 + paletteSize + imageSize;

  // BMP File Header (14 bytes)
  bmpOut.write('B');
  bmpOut.write('M');
  write32(bmpOut, fileSize);
  write16(bmpOut, GRAY8_COVER_STAMP);      // Reserved1: source tones, no shadow lift
  write16(bmpOut, 0);                      // Reserved2
  write32(bmpOut, 14 + 40 + paletteSize);  // Offset to pixel data

  // DIB Header (BITMAPINFOHEADER - 40 bytes)
  write32(bmpOut, 40);
  write32Signed(bmpOut, width);
  write32Signed(bmpOut, -height);  // Negative height = top-down bitmap
  write16(bmpOut, 1);              // Color planes
  write16(bmpOut, 8);              // Bits per pixel (8 bits)
  write32(bmpOut, 0);              // BI_RGB (no compression)
  write32(bmpOut, imageSize);
  write32(bmpOut, 2835);  // xPixelsPerMeter (72 DPI)
  write32(bmpOut, 2835);  // yPixelsPerMeter (72 DPI)
  write32(bmpOut, 256);   // colorsUsed
  write32(bmpOut, 256);   // colorsImportant

  // Color Palette (256 grayscale entries x 4 bytes = 1024 bytes)
  for (int i = 0; i < 256; i++) {
    bmpOut.write(static_cast<uint8_t>(i));  // Blue
    bmpOut.write(static_cast<uint8_t>(i));  // Green
    bmpOut.write(static_cast<uint8_t>(i));  // Red
    bmpOut.write(static_cast<uint8_t>(0));  // Reserved
  }
}

// Helper function: Write BMP header with 1-bit color depth (black and white)
static void writeBmpHeader1bit(Print& bmpOut, const int width, const int height) {
  // Calculate row padding (each row must be multiple of 4 bytes)
  const int bytesPerRow = (width + 31) / 32 * 4;  // 1 bit per pixel, round up to 4-byte boundary
  const int imageSize = bytesPerRow * height;
  const uint32_t fileSize = 62 + imageSize;  // 14 (file header) + 40 (DIB header) + 8 (palette) + image

  // BMP File Header (14 bytes)
  bmpOut.write('B');
  bmpOut.write('M');
  write32(bmpOut, fileSize);  // File size
  write32(bmpOut, 0);         // Reserved
  write32(bmpOut, 62);        // Offset to pixel data (14 + 40 + 8)

  // DIB Header (BITMAPINFOHEADER - 40 bytes)
  write32(bmpOut, 40);
  write32Signed(bmpOut, width);
  write32Signed(bmpOut, -height);  // Negative height = top-down bitmap
  write16(bmpOut, 1);              // Color planes
  write16(bmpOut, 1);              // Bits per pixel (1 bit)
  write32(bmpOut, 0);              // BI_RGB (no compression)
  write32(bmpOut, imageSize);
  write32(bmpOut, 2835);  // xPixelsPerMeter (72 DPI)
  write32(bmpOut, 2835);  // yPixelsPerMeter (72 DPI)
  write32(bmpOut, 2);     // colorsUsed
  write32(bmpOut, 2);     // colorsImportant

  // Color Palette (2 colors x 4 bytes = 8 bytes)
  // Format: Blue, Green, Red, Reserved (BGRA)
  // Note: In 1-bit BMP, palette index 0 = black, 1 = white
  uint8_t palette[8] = {
      0x00, 0x00, 0x00, 0x00,  // Color 0: Black
      0xFF, 0xFF, 0xFF, 0x00   // Color 1: White
  };
  for (const uint8_t i : palette) {
    bmpOut.write(i);
  }
}

// Helper function: Write BMP header with 2-bit color depth
static bool writeBmpHeader2bit(Print& bmpOut, const int width, const int height) {
  // Calculate row padding (each row must be multiple of 4 bytes)
  const int bytesPerRow = (width * 2 + 31) / 32 * 4;  // 2 bits per pixel, round up
  const int imageSize = bytesPerRow * height;
  const uint32_t fileSize = 70 + imageSize;  // 14 (file header) + 40 (DIB header) + 16 (palette) + image

  // BMP File Header (14 bytes)
  if (bmpOut.write('B') != 1 || bmpOut.write('M') != 1) {
    LOG_ERR("JPG", "Failed to write BMP signature");
    return false;
  }

  if (!write32(bmpOut, fileSize) || !write32(bmpOut, 0) || !write32(bmpOut, 70)) {
    LOG_ERR("JPG", "Failed to write BMP file header");
    return false;
  }

  // DIB Header (BITMAPINFOHEADER - 40 bytes)
  if (!write32(bmpOut, 40) || !write32Signed(bmpOut, width) || !write32Signed(bmpOut, -height) || !write16(bmpOut, 1) ||
      !write16(bmpOut, 2) || !write32(bmpOut, 0) || !write32(bmpOut, imageSize) || !write32(bmpOut, 2835) ||
      !write32(bmpOut, 2835) || !write32(bmpOut, 4) || !write32(bmpOut, 4)) {
    LOG_ERR("JPG", "Failed to write BMP DIB header");
    return false;
  }

  // Color Palette (4 colors x 4 bytes = 16 bytes)
  // Format: Blue, Green, Red, Reserved (BGRA)
  uint8_t palette[16] = {
      0x00, 0x00, 0x00, 0x00,  // Color 0: Black
      0x55, 0x55, 0x55, 0x00,  // Color 1: Dark gray (85)
      0xAA, 0xAA, 0xAA, 0x00,  // Color 2: Light gray (170)
      0xFF, 0xFF, 0xFF, 0x00   // Color 3: White
  };
  for (const uint8_t i : palette) {
    if (bmpOut.write(i) != 1) {
      LOG_ERR("JPG", "Failed to write BMP palette");
      return false;
    }
  }

  LOG_DBG("JPG", "Successfully wrote BMP header and palette (%d bytes)", 70);
  return true;
}

namespace {

// Max MCU height supported by any JPEG (4:2:0 chroma = 16 rows, 4:4:4 = 8 rows)
constexpr int MAX_MCU_HEIGHT = 16;
constexpr size_t JPEG_DECODER_SIZE = 20 * 1024;
constexpr size_t MIN_FREE_HEAP = JPEG_DECODER_SIZE + 32 * 1024;
// With a scratch lease carrying the decoder object and MCU buffer, the heap
// only serves the small allocations (bmpRow, scaling accumulators, ditherer):
// a few KB even at the 2048px effective-width bound. 16KB keeps a margin.
constexpr size_t MIN_FREE_HEAP_WITH_SCRATCH = 16 * 1024;

// Single global slot for a caller-lent scratch region (see JpegScratchLease).
// Layout while a conversion runs: [JPEGDEC object][MCU row buffer].
uint8_t* g_scratch = nullptr;
size_t g_scratchLen = 0;
bool g_scratchInUse = false;

// Align the JPEGDEC placement address up; the framebuffer pointer itself may
// not be aligned for a class type.
uint8_t* scratchAlignedBase() {
  const uintptr_t raw = reinterpret_cast<uintptr_t>(g_scratch);
  const uintptr_t aligned = (raw + alignof(std::max_align_t) - 1) & ~(alignof(std::max_align_t) - 1);
  return reinterpret_cast<uint8_t*>(aligned);
}

size_t scratchUsableLen() {
  if (g_scratch == nullptr) return 0;
  const size_t skip = static_cast<size_t>(scratchAlignedBase() - g_scratch);
  return skip >= g_scratchLen ? 0 : g_scratchLen - skip;
}

// Static file pointer for JPEGDEC open callback.
// Safe in single-threaded embedded context; never accessed concurrently.
static FsFile* s_jpegFile = nullptr;

void* bmpJpegOpen(const char* /*filename*/, int32_t* size) {
  if (!s_jpegFile || !*s_jpegFile) return nullptr;
  s_jpegFile->seek(0);
  *size = static_cast<int32_t>(s_jpegFile->size());
  return s_jpegFile;
}

void bmpJpegClose(void* /*handle*/) {
  // Caller owns the file — do not close it here
}

int32_t bmpJpegRead(JPEGFILE* pFile, uint8_t* pBuf, int32_t len) {
  auto* f = reinterpret_cast<FsFile*>(pFile->fHandle);
  if (!f) return 0;
  int32_t n = f->read(pBuf, len);
  if (n < 0) n = 0;
  pFile->iPos += n;
  return n;
}

int32_t bmpJpegSeek(JPEGFILE* pFile, int32_t pos) {
  auto* f = reinterpret_cast<FsFile*>(pFile->fHandle);
  if (!f || !f->seek(pos)) return -1;
  pFile->iPos = pos;
  return pos;
}

// Context passed to the JPEGDEC draw callback via setUserPointer()
struct BmpConvertCtx {
  Print* bmpOut;
  int srcWidth;
  int srcHeight;
  int outWidth;
  int outHeight;
  bool oneBit;
  bool eightBit;  // 8-bit grayscale output (full tones, no dithering): jpegFileToGrayBmpStream
  int bytesPerRow;
  bool needsScaling;
  uint32_t scaleX_fp;  // source pixels per output pixel, 16.16 fixed-point
  uint32_t scaleY_fp;

  // Accumulates one MCU row (up to MAX_MCU_HEIGHT source rows × srcWidth pixels)
  // Filled column-by-column as JPEGDEC callbacks arrive for the same MCU row
  uint8_t* mcuBuf;
  // Optional second output fed the same source rows (two thumbnail sizes from
  // one decode). Owns its own scaling/dither state, never the MCU buffer.
  BmpConvertCtx* second;

  // Y-axis area averaging accumulators (needsScaling only)
  int currentOutY;
  uint32_t nextOutY_srcStart;  // 16.16 fixed-point boundary for the next output row
  uint32_t* rowAccum;
  uint32_t* rowCount;

  // Progressive smoothing (upstream #2214): JPEGDEC decodes progressive JPEGs at
  // 1/8 (DC only), and area averaging degenerates to nearest neighbour when
  // stretching that back up, so each source pixel became an 8x8 block.
  bool smoothUpscale;
  uint32_t smoothScaleX_fp;
  uint32_t smoothScaleY_fp;
  int smoothNextOutY;
  int smoothPrevY;
  uint8_t* smoothRows;  // one block: prev + curr + out rows, outWidth bytes each
  uint8_t* smoothPrevRow;
  uint8_t* smoothCurrRow;
  uint8_t* smoothOutRow;

  uint8_t* bmpRow;

  AtkinsonDitherer* atkinsonDitherer;
  FloydSteinbergDitherer* fsDitherer;
  Atkinson1BitDitherer* atkinson1BitDitherer;

  // Per-cover tone table (CoverToneCurve), applied to every source gray ahead
  // of the ditherer. Always valid; identity for light covers.
  const uint8_t* toneLut;

  int rowsWritten;
  int callbackCount;
  bool error;
};

static int scaledDecodeDimension(const int value, const int scaleShift) {
  if (scaleShift <= 0) return value;
  return (value + (1 << scaleShift) - 1) >> scaleShift;
}

// Write a fully-assembled output row (grayscale bytes, length outWidth) to BMP
static void writeOutputRow(BmpConvertCtx* ctx, const uint8_t* srcRow, int outY) {
  memset(ctx->bmpRow, 0, ctx->bytesPerRow);

  if ((USE_8BIT_OUTPUT || ctx->eightBit) && !ctx->oneBit) {
    // Source tones as they are: the 8-bit cover feeds a 16-level draw, which
    // shows them; the shadow lift is for the dithered outputs below.
    memcpy(ctx->bmpRow, srcRow, ctx->outWidth);
  } else if (ctx->oneBit) {
    for (int x = 0; x < ctx->outWidth; x++) {
      const uint8_t gray = ctx->toneLut[srcRow[x]];
      const uint8_t bit =
          ctx->atkinson1BitDitherer ? ctx->atkinson1BitDitherer->processPixel(gray, x) : quantize1bit(gray, x, outY);
      ctx->bmpRow[x / 8] |= (bit << (7 - (x % 8)));
    }
    if (ctx->atkinson1BitDitherer) ctx->atkinson1BitDitherer->nextRow();
  } else {
    for (int x = 0; x < ctx->outWidth; x++) {
      const uint8_t gray = adjustPixel(ctx->toneLut[srcRow[x]]);
      uint8_t twoBit;
      if (ctx->atkinsonDitherer) {
        twoBit = ctx->atkinsonDitherer->processPixel(gray, x);
      } else if (ctx->fsDitherer) {
        twoBit = ctx->fsDitherer->processPixel(gray, x);
      } else {
        twoBit = quantize(gray, x, outY);
      }
      ctx->bmpRow[(x * 2) / 8] |= (twoBit << (6 - ((x * 2) % 8)));
    }
    if (ctx->atkinsonDitherer)
      ctx->atkinsonDitherer->nextRow();
    else if (ctx->fsDitherer)
      ctx->fsDitherer->nextRow();
  }

  int bytesWritten = ctx->bmpOut->write(ctx->bmpRow, ctx->bytesPerRow);
  if (bytesWritten != ctx->bytesPerRow) {
    LOG_ERR("JPG", "Row write failed: expected %d bytes, wrote %d bytes, freeHeap=%d", ctx->bytesPerRow, bytesWritten,
            ESP.getFreeHeap());
    ctx->error = true;
  } else {
    ctx->rowsWritten++;
  }
}

// Area-averaged source gray for output column x, run through the cover tone table.
static inline uint8_t scaledGray(const BmpConvertCtx* ctx, const int x) {
  const uint8_t avg = (ctx->rowCount[x] > 0) ? static_cast<uint8_t>(ctx->rowAccum[x] / ctx->rowCount[x]) : 0;
  return ctx->toneLut[avg];
}

// Flush one scaled output row from Y-axis accumulators and advance currentOutY
static void flushScaledRow(BmpConvertCtx* ctx) {
  memset(ctx->bmpRow, 0, ctx->bytesPerRow);

  if ((USE_8BIT_OUTPUT || ctx->eightBit) && !ctx->oneBit) {
    // Source tones (area-averaged) as they are, as in writeOutputRow.
    for (int x = 0; x < ctx->outWidth; x++) {
      ctx->bmpRow[x] = (ctx->rowCount[x] > 0) ? static_cast<uint8_t>(ctx->rowAccum[x] / ctx->rowCount[x]) : 0;
    }
  } else if (ctx->oneBit) {
    for (int x = 0; x < ctx->outWidth; x++) {
      const uint8_t gray = scaledGray(ctx, x);
      const uint8_t bit = ctx->atkinson1BitDitherer ? ctx->atkinson1BitDitherer->processPixel(gray, x)
                                                    : quantize1bit(gray, x, ctx->currentOutY);
      ctx->bmpRow[x / 8] |= (bit << (7 - (x % 8)));
    }
    if (ctx->atkinson1BitDitherer) ctx->atkinson1BitDitherer->nextRow();
  } else {
    for (int x = 0; x < ctx->outWidth; x++) {
      const uint8_t gray = adjustPixel(scaledGray(ctx, x));
      uint8_t twoBit;
      if (ctx->atkinsonDitherer) {
        twoBit = ctx->atkinsonDitherer->processPixel(gray, x);
      } else if (ctx->fsDitherer) {
        twoBit = ctx->fsDitherer->processPixel(gray, x);
      } else {
        twoBit = quantize(gray, x, ctx->currentOutY);
      }
      ctx->bmpRow[(x * 2) / 8] |= (twoBit << (6 - ((x * 2) % 8)));
    }
    if (ctx->atkinsonDitherer)
      ctx->atkinsonDitherer->nextRow();
    else if (ctx->fsDitherer)
      ctx->fsDitherer->nextRow();
  }

  int bytesWritten = ctx->bmpOut->write(ctx->bmpRow, ctx->bytesPerRow);
  if (bytesWritten != ctx->bytesPerRow) {
    LOG_ERR("JPG", "Row write failed: expected %d bytes, wrote %d bytes, freeHeap=%d", ctx->bytesPerRow, bytesWritten,
            ESP.getFreeHeap());
    ctx->error = true;
  } else {
    ctx->rowsWritten++;
  }
  ctx->currentOutY++;
}

// Matches the progressive-JPEG smoothing used by JpegToFramebufferConverter, but stays
// local because cover generation streams dithered BMP rows instead of framebuffer pixels.
// Ported from upstream crosspoint-reader #2214.
constexpr uint32_t SMOOTH_FP_ONE = 1UL << 16;

static uint32_t interpolationStep(const int srcSize, const int outSize) {
  if (srcSize <= 1 || outSize <= 1) return 0;
  return (static_cast<uint32_t>(srcSize - 1) << 16) / static_cast<uint32_t>(outSize - 1);
}

static uint32_t interpolatedSourceFp(const int outIndex, const int outSize, const int srcSize, const uint32_t step) {
  if (srcSize <= 1 || outSize <= 1) return 0;
  if (outIndex >= outSize - 1) return static_cast<uint32_t>(srcSize - 1) << 16;
  return static_cast<uint32_t>(outIndex) * step;
}

static void scaleRowLinear(BmpConvertCtx* ctx, const uint8_t* srcRow, uint8_t* dstRow) {
  for (int outX = 0; outX < ctx->outWidth; outX++) {
    const uint32_t srcX_fp = interpolatedSourceFp(outX, ctx->outWidth, ctx->srcWidth, ctx->smoothScaleX_fp);
    const int x0 = srcX_fp >> 16;
    const int x1 = (x0 + 1 < ctx->srcWidth) ? (x0 + 1) : x0;
    const uint32_t fx = srcX_fp & (SMOOTH_FP_ONE - 1);
    dstRow[outX] = static_cast<uint8_t>((srcRow[x0] * (SMOOTH_FP_ONE - fx) + srcRow[x1] * fx) >> 16);
  }
}

static void writeBlendedRow(BmpConvertCtx* ctx, const uint8_t* row0, const uint8_t* row1, const uint32_t fy,
                            const int outY) {
  const uint32_t invFy = SMOOTH_FP_ONE - fy;
  for (int outX = 0; outX < ctx->outWidth; outX++) {
    ctx->smoothOutRow[outX] = static_cast<uint8_t>((row0[outX] * invFy + row1[outX] * fy) >> 16);
  }
  writeOutputRow(ctx, ctx->smoothOutRow, outY);
}

static void processSmoothSourceRow(BmpConvertCtx* ctx, const uint8_t* srcRow, const int srcY) {
  scaleRowLinear(ctx, srcRow, ctx->smoothCurrRow);

  if (ctx->smoothPrevY < 0) {
    uint8_t* tmp = ctx->smoothPrevRow;
    ctx->smoothPrevRow = ctx->smoothCurrRow;
    ctx->smoothCurrRow = tmp;
    ctx->smoothPrevY = srcY;
    if (ctx->srcHeight <= 1) {
      while (ctx->smoothNextOutY < ctx->outHeight) {
        writeOutputRow(ctx, ctx->smoothPrevRow, ctx->smoothNextOutY);
        ctx->smoothNextOutY++;
      }
    }
    return;
  }

  while (ctx->smoothNextOutY < ctx->outHeight) {
    const uint32_t srcY_fp =
        interpolatedSourceFp(ctx->smoothNextOutY, ctx->outHeight, ctx->srcHeight, ctx->smoothScaleY_fp);
    const int y0 = srcY_fp >> 16;
    const int y1 = (y0 + 1 < ctx->srcHeight) ? (y0 + 1) : y0;
    if (y1 > srcY) break;

    const uint8_t* row0 = (y0 == srcY) ? ctx->smoothCurrRow : ctx->smoothPrevRow;
    const uint8_t* row1 = (y1 == srcY) ? ctx->smoothCurrRow : ctx->smoothPrevRow;
    writeBlendedRow(ctx, row0, row1, srcY_fp & (SMOOTH_FP_ONE - 1), ctx->smoothNextOutY);
    ctx->smoothNextOutY++;
  }

  uint8_t* tmp = ctx->smoothPrevRow;
  ctx->smoothPrevRow = ctx->smoothCurrRow;
  ctx->smoothCurrRow = tmp;
  ctx->smoothPrevY = srcY;
}

static void finishSmoothUpscale(BmpConvertCtx* ctx) {
  if (ctx->smoothPrevY < 0) {
    LOG_ERR("JPG", "No progressive rows decoded for smoothing");
    ctx->error = true;
    return;
  }

  while (ctx->smoothNextOutY < ctx->outHeight) {
    writeOutputRow(ctx, ctx->smoothPrevRow, ctx->smoothNextOutY);
    ctx->smoothNextOutY++;
  }
}

// One complete source row into one output: smoothing, 1:1, or area averaging
// with the Y-boundary flush. Shared by the primary and the optional second output.
static void processSourceRow(BmpConvertCtx* ctx, const uint8_t* srcRow, const int y) {
  if (ctx->smoothUpscale) {
    processSmoothSourceRow(ctx, srcRow, y);
  } else if (!ctx->needsScaling) {
    // 1:1 — outWidth == srcWidth, write directly
    writeOutputRow(ctx, srcRow, y);
  } else {
    // Fixed-point area averaging on X axis
    for (int outX = 0; outX < ctx->outWidth; outX++) {
      const int srcXStart = (static_cast<uint32_t>(outX) * ctx->scaleX_fp) >> 16;
      const int srcXEnd = (static_cast<uint32_t>(outX + 1) * ctx->scaleX_fp) >> 16;
      int sum = 0;
      int count = 0;
      for (int srcX = srcXStart; srcX < srcXEnd && srcX < ctx->srcWidth; srcX++) {
        sum += srcRow[srcX];
        count++;
      }
      if (count == 0 && srcXStart < ctx->srcWidth) {
        sum = srcRow[srcXStart];
        count = 1;
      }
      ctx->rowAccum[outX] += sum;
      ctx->rowCount[outX] += count;
    }

    // Flush output row(s) whose Y boundary we've crossed
    const uint32_t srcY_fp = static_cast<uint32_t>(y + 1) << 16;
    while (srcY_fp >= ctx->nextOutY_srcStart && ctx->currentOutY < ctx->outHeight) {
      flushScaledRow(ctx);
      ctx->nextOutY_srcStart = static_cast<uint32_t>(ctx->currentOutY + 1) * ctx->scaleY_fp;
      if (srcY_fp >= ctx->nextOutY_srcStart) continue;
      memset(ctx->rowAccum, 0, ctx->outWidth * sizeof(uint32_t));
      memset(ctx->rowCount, 0, ctx->outWidth * sizeof(uint32_t));
    }
  }
}

// JPEGDEC draw callback — receives one MCU-width × MCU-height block at a time,
// in left-to-right, top-to-bottom order (baseline JPEG).
// Accumulates columns into mcuBuf; once the last column arrives (completing the MCU
// row), applies scaling + dithering and writes packed BMP rows to bmpOut.
int bmpDrawCallback(JPEGDRAW* pDraw) {
  auto* ctx = reinterpret_cast<BmpConvertCtx*>(pDraw->pUser);
  if (!ctx || ctx->error) {
    LOG_ERR("JPG", "Draw callback: ctx=%p, error=%d", ctx, ctx ? ctx->error : -1);
    return 0;
  }

  if (ctx->callbackCount++ < 3) {
    LOG_DBG("JPG", "Draw callback %d: %dx%d block at (%d,%d)", ctx->callbackCount, pDraw->iWidth, pDraw->iHeight,
            pDraw->x, pDraw->y);
  }

  const uint8_t* pixels = reinterpret_cast<uint8_t*>(pDraw->pPixels);
  const int stride = pDraw->iWidth;
  const int validW = pDraw->iWidthUsed;
  const int blockH = pDraw->iHeight;
  const int blockX = pDraw->x;
  const int blockY = pDraw->y;

  // Copy block pixels into MCU row buffer
  for (int r = 0; r < blockH && r < MAX_MCU_HEIGHT; r++) {
    const int copyW = (blockX + validW <= ctx->srcWidth) ? validW : (ctx->srcWidth - blockX);
    if (copyW <= 0) continue;
    memcpy(ctx->mcuBuf + r * ctx->srcWidth + blockX, pixels + r * stride, copyW);
  }

  // Wait for the last MCU column before processing any rows
  if (blockX + validW < ctx->srcWidth) return 1;

  // Process each complete source row in this MCU row
  const int endRow = blockY + blockH;

  for (int y = blockY; y < endRow && y < ctx->srcHeight; y++) {
    const uint8_t* srcRow = ctx->mcuBuf + (y - blockY) * ctx->srcWidth;
    processSourceRow(ctx, srcRow, y);
    if (ctx->second) processSourceRow(ctx->second, srcRow, y);
  }

  return !ctx->error && (!ctx->second || !ctx->second->error);
}

// Per-output geometry, BMP header, row buffer, scaling state and ditherer.
// Source geometry and the tone table are shared with every output of one
// decode; the MCU row buffer stays with the primary context.
static bool setupOutput(BmpConvertCtx& ctx, Print& out, const int targetWidth, const int targetHeight,
                        const int srcWidth, const int srcHeight, const bool oneBit, const bool crop,
                        const bool eightBit, const bool progressive, const uint8_t* toneLut) {
  // Calculate output dimensions (pre-scale to fit display exactly)
  int outWidth = srcWidth;
  int outHeight = srcHeight;
  uint32_t scaleX_fp = 65536;  // 1.0 in 16.16 fixed point
  uint32_t scaleY_fp = 65536;
  bool needsScaling = false;

  if (targetWidth > 0 && targetHeight > 0 && (srcWidth != targetWidth || srcHeight != targetHeight)) {
    const float scaleToFitWidth = static_cast<float>(targetWidth) / srcWidth;
    const float scaleToFitHeight = static_cast<float>(targetHeight) / srcHeight;
    float scale = 1.0f;
    if (crop) {
      scale = (scaleToFitWidth > scaleToFitHeight) ? scaleToFitWidth : scaleToFitHeight;
    } else {
      scale = (scaleToFitWidth < scaleToFitHeight) ? scaleToFitWidth : scaleToFitHeight;
    }

    outWidth = static_cast<int>(srcWidth * scale);
    outHeight = static_cast<int>(srcHeight * scale);
    if (outWidth < 1) outWidth = 1;
    if (outHeight < 1) outHeight = 1;

    scaleX_fp = (static_cast<uint32_t>(srcWidth) << 16) / outWidth;
    scaleY_fp = (static_cast<uint32_t>(srcHeight) << 16) / outHeight;
    needsScaling = true;

    LOG_DBG("JPG", "Scaling %dx%d -> %dx%d (target %dx%d)", srcWidth, srcHeight, outWidth, outHeight, targetWidth,
            targetHeight);
  }

  // Write BMP header with output dimensions
  int bytesPerRow;
  if ((USE_8BIT_OUTPUT || eightBit) && !oneBit) {
    writeBmpHeader8bit(out, outWidth, outHeight);
    bytesPerRow = (outWidth + 3) / 4 * 4;
  } else if (oneBit) {
    writeBmpHeader1bit(out, outWidth, outHeight);
    bytesPerRow = (outWidth + 31) / 32 * 4;
  } else {
    bytesPerRow = (outWidth * 2 + 31) / 32 * 4;
    const int expectedImageSize = bytesPerRow * outHeight;
    const int expectedFileSize = 70 + expectedImageSize;
    LOG_DBG("JPG", "Writing 2-bit BMP: %dx%d, bytesPerRow=%d, imageSize=%d, fileSize=%d, freeHeap=%d", outWidth,
            outHeight, bytesPerRow, expectedImageSize, expectedFileSize, ESP.getFreeHeap());

    if (!writeBmpHeader2bit(out, outWidth, outHeight)) {
      LOG_ERR("JPG", "Failed to write BMP header - buffer may be full");
      return false;
    }
  }

  ctx.bmpOut = &out;
  ctx.srcWidth = srcWidth;
  ctx.srcHeight = srcHeight;
  ctx.outWidth = outWidth;
  ctx.outHeight = outHeight;
  ctx.oneBit = oneBit;
  ctx.eightBit = eightBit && !oneBit;
  ctx.bytesPerRow = bytesPerRow;
  ctx.needsScaling = needsScaling;
  ctx.scaleX_fp = scaleX_fp;
  ctx.scaleY_fp = scaleY_fp;
  ctx.smoothUpscale = progressive && needsScaling && srcWidth <= outWidth && srcHeight <= outHeight;
  ctx.smoothScaleX_fp = interpolationStep(srcWidth, outWidth);
  ctx.smoothScaleY_fp = interpolationStep(srcHeight, outHeight);
  ctx.smoothNextOutY = 0;
  ctx.smoothPrevY = -1;
  ctx.toneLut = toneLut;
  ctx.rowsWritten = 0;
  ctx.callbackCount = 0;
  ctx.error = false;

  ctx.bmpRow = static_cast<uint8_t*>(malloc(bytesPerRow));
  if (!ctx.bmpRow) {
    LOG_ERR("JPG", "Failed to allocate BMP row buffer");
    return false;
  }

  if (ctx.smoothUpscale) {
    // One contiguous allocation avoids three heap blocks while keeping smoothing line-buffered.
    // 3 * outWidth bytes (a few KB) replaces the 8 * outWidth area-averaging accumulators.
    const size_t smoothRowsBytes = static_cast<size_t>(outWidth) * 3;
    ctx.smoothRows = static_cast<uint8_t*>(malloc(smoothRowsBytes));
    if (!ctx.smoothRows) {
      LOG_ERR("JPG", "OOM: progressive smoothing buffers (%u bytes)", static_cast<unsigned>(smoothRowsBytes));
      return false;
    }
    ctx.smoothPrevRow = ctx.smoothRows;
    ctx.smoothCurrRow = ctx.smoothPrevRow + outWidth;
    ctx.smoothOutRow = ctx.smoothCurrRow + outWidth;
    LOG_DBG("JPG", "Progressive smoothing: %dx%d -> %dx%d, buffers=%u bytes", srcWidth, srcHeight, outWidth, outHeight,
            static_cast<unsigned>(smoothRowsBytes));
  } else if (needsScaling) {
    ctx.rowAccum = new (std::nothrow) uint32_t[outWidth]();
    ctx.rowCount = new (std::nothrow) uint32_t[outWidth]();
    if (!ctx.rowAccum || !ctx.rowCount) {
      LOG_ERR("JPG", "Failed to allocate scaling buffers");
      return false;
    }
    ctx.nextOutY_srcStart = scaleY_fp;
  }

  // releaseOutput() deletes whichever ditherer object was created.
  if (oneBit) {
    ctx.atkinson1BitDitherer = new (std::nothrow) Atkinson1BitDitherer(outWidth);
    if (!ctx.atkinson1BitDitherer || !ctx.atkinson1BitDitherer->isValid()) {
      LOG_ERR("JPG", "OOM: Atkinson1BitDitherer or row buffers");
      return false;
    }
  } else if (!USE_8BIT_OUTPUT && !eightBit) {
    if (USE_ATKINSON) {
      ctx.atkinsonDitherer = new (std::nothrow) AtkinsonDitherer(outWidth);
      if (!ctx.atkinsonDitherer || !ctx.atkinsonDitherer->isValid()) {
        LOG_ERR("JPG", "OOM: AtkinsonDitherer or row buffers");
        return false;
      }
    } else if (USE_FLOYD_STEINBERG) {
      ctx.fsDitherer = new (std::nothrow) FloydSteinbergDitherer(outWidth);
      if (!ctx.fsDitherer || !ctx.fsDitherer->isValid()) {
        LOG_ERR("JPG", "OOM: FloydSteinbergDitherer or row buffers");
        return false;
      }
    }
  }
  return true;
}

// Frees what setupOutput() allocated (not the MCU buffer, which the primary
// context owns). Safe on a context setupOutput() never reached.
static void releaseOutput(BmpConvertCtx& ctx) {
  delete[] ctx.rowAccum;
  delete[] ctx.rowCount;
  free(ctx.smoothRows);
  delete ctx.atkinsonDitherer;
  delete ctx.fsDitherer;
  delete ctx.atkinson1BitDitherer;
  free(ctx.bmpRow);
}

// After a successful decode: drain the smoothing tail and check the row count.
static bool finishOutput(BmpConvertCtx& ctx) {
  if (ctx.smoothUpscale && !ctx.error) finishSmoothUpscale(&ctx);
  if (ctx.error) {
    LOG_ERR("JPG", "JPEG output failed (ctx.error)");
    return false;
  }
  if (ctx.rowsWritten != ctx.outHeight) {
    LOG_ERR("JPG", "JPEG decode incomplete: wrote %d/%d BMP rows", ctx.rowsWritten, ctx.outHeight);
    return false;
  }
  return true;
}

// Draw callback for the luminance pre-pass: the 1/8-scale decode lands here one
// block at a time and only feeds the histogram.
int lumaStatsCallback(JPEGDRAW* pDraw) {
  auto* hist = reinterpret_cast<LumaHistogram*>(pDraw->pUser);
  const auto* pixels = reinterpret_cast<const uint8_t*>(pDraw->pPixels);
  for (int r = 0; r < pDraw->iHeight; r++) hist->addRow(pixels + r * pDraw->iWidth, pDraw->iWidthUsed);
  return 1;
}

// Free a JPEGDEC allocated by the block below: placement-destroy when it lives
// in the scratch lease (the scratch slot is released with it), delete when it
// came from the heap.
void freeJpegDec(JPEGDEC* jpeg, const bool fromScratch) {
  if (jpeg == nullptr) return;
  if (fromScratch) {
    jpeg->~JPEGDEC();
    g_scratchInUse = false;
  } else {
    delete jpeg;
  }
}

}  // namespace

JpegScratchLease::JpegScratchLease(uint8_t* buffer, size_t length) {
#if !CROSSPOINT_FB_SCRATCH_BORROW
  // PSRAM-equipped board: the decoder's allocations fit the normal heap, so
  // don't clobber the framebuffer for them. See DevicePolicy.h.
  (void)buffer;
  (void)length;
  return;
#else
  if (g_scratch != nullptr || buffer == nullptr) return;
  g_scratch = buffer;
  g_scratchLen = length;
  if (scratchUsableLen() < sizeof(JPEGDEC)) {
    g_scratch = nullptr;
    g_scratchLen = 0;
    return;
  }
  registered = true;
#endif
}

JpegScratchLease::~JpegScratchLease() {
  if (registered) {
    g_scratch = nullptr;
    g_scratchLen = 0;
    g_scratchInUse = false;
  }
}

// Internal implementation with configurable target size and bit depth
bool JpegToBmpConverter::jpegFileToBmpStreamInternal(FsFile& jpegFile, Print& sink, int targetWidth, int targetHeight,
                                                     bool oneBit, bool crop, bool eightBit, Print* secondSink,
                                                     int secondWidth, int secondHeight) {
  LOG_DBG("JPG", "Converting JPEG to %s BMP (target: %dx%d%s)",
          oneBit     ? "1-bit"
          : eightBit ? "8-bit"
                     : "2-bit",
          targetWidth, targetHeight, secondSink ? ", plus a second size" : "");
  if (secondSink && (secondWidth <= 0 || secondHeight <= 0)) {
    LOG_ERR("JPG", "Second output needs a positive size (%dx%d)", secondWidth, secondHeight);
    return false;
  }
  // The native 1/N decode must leave enough source for the larger output.
  const int scaleTargetWidth = std::max(targetWidth, secondSink ? secondWidth : 0);
  const int scaleTargetHeight = std::max(targetHeight, secondSink ? secondHeight : 0);

  // The decoder object (and, below, the MCU buffer) comes from the scratch
  // lease when one is active, so the heap only has to cover the small buffers.
  const bool useScratch = g_scratch != nullptr && !g_scratchInUse && scratchUsableLen() >= sizeof(JPEGDEC);
  const size_t minFreeHeap = useScratch ? MIN_FREE_HEAP_WITH_SCRATCH : MIN_FREE_HEAP;
  if (ESP.getFreeHeap() < minFreeHeap) {
    LOG_ERR("JPG", "Not enough heap for JPEG decoder (%u free, need %u)", ESP.getFreeHeap(), (unsigned)minFreeHeap);
    return false;
  }

  s_jpegFile = &jpegFile;

  JPEGDEC* jpeg = nullptr;
  if (useScratch) {
    g_scratchInUse = true;
    jpeg = new (scratchAlignedBase()) JPEGDEC();
    LOG_DBG("JPG", "JPEG decoder in %u-byte scratch lease", (unsigned)scratchUsableLen());
  } else {
    jpeg = new (std::nothrow) JPEGDEC();
  }
  if (!jpeg) {
    LOG_ERR("JPG", "Failed to allocate JPEG decoder");
    return false;
  }

  // Opened first for the luminance pre-pass; re-opened below for the real pass.
  int rc = jpeg->open("", bmpJpegOpen, bmpJpegClose, bmpJpegRead, bmpJpegSeek, lumaStatsCallback);
  if (rc != 1) {
    LOG_ERR("JPG", "JPEG open failed (err=%d)", jpeg->getLastError());
    freeJpegDec(jpeg, useScratch);
    return false;
  }

  int srcWidth = jpeg->getWidth();
  int srcHeight = jpeg->getHeight();
  const bool progressive = jpeg->getJPEGType() == JPEG_MODE_PROGRESSIVE;

  LOG_DBG("JPG", "JPEG dimensions: %dx%d%s", srcWidth, srcHeight, progressive ? " (progressive)" : "");

  // Sanity bound to reject malformed JPEGs / overflow-prone headers up front.
  // The real memory-budget bound is applied after native scaled-decode below, since
  // 1/8-scale decode can bring an iPad-class 6000x9000 cover down to 750x1125 well
  // within budget. BookFusion covers in particular routinely exceed the old
  // 2048x3072 raw bound, which would otherwise reject them before scaling rescues them.
  constexpr int RAW_SANITY_WIDTH = 16384;
  constexpr int RAW_SANITY_HEIGHT = 24576;
  if (srcWidth <= 0 || srcHeight <= 0 || srcWidth > RAW_SANITY_WIDTH || srcHeight > RAW_SANITY_HEIGHT) {
    LOG_DBG("JPG", "Image invalid or insanely large (%dx%d)", srcWidth, srcHeight);
    jpeg->close();
    freeJpegDec(jpeg, useScratch);
    return false;
  }

  // Luminance pre-pass for the cover tone curve (see CoverToneCurve.h): a
  // 1/8-scale decode — JPEGDEC skips the IDCT for all but the DC terms, so it
  // costs a fraction of the real pass — into a histogram, then the decoder is
  // re-opened for the real pass. A failure here is not fatal: the cover simply
  // converts with the identity curve.
  // An 8-bit cover keeps the source tones (its 16-level draw shows them), so
  // it skips the pre-pass and takes the identity curve an empty histogram builds.
  LumaHistogram hist;
  if (!(eightBit && !oneBit)) {
    jpeg->setPixelType(EIGHT_BIT_GRAYSCALE);
    jpeg->setUserPointer(&hist);
    if (jpeg->decode(0, 0, JPEG_SCALE_EIGHTH) != 1) {
      LOG_ERR("JPG", "Luminance pre-pass failed (err=%d); converting without tone curve", jpeg->getLastError());
      hist.reset();
    }
  }
  jpeg->close();
  CoverToneCurve& toneCurve = sharedCoverToneCurve();
  toneCurve.build(hist);
  LOG_DBG("JPG", "Cover luma: mean=%u gain=%u/256 black=%u%s", (unsigned)hist.mean(), (unsigned)toneCurve.gain256(),
          (unsigned)toneCurve.blackPoint(), toneCurve.isIdentity() ? " (identity)" : "");

  rc = jpeg->open("", bmpJpegOpen, bmpJpegClose, bmpJpegRead, bmpJpegSeek, bmpDrawCallback);
  if (rc != 1) {
    LOG_ERR("JPG", "JPEG re-open failed (err=%d)", jpeg->getLastError());
    freeJpegDec(jpeg, useScratch);
    return false;
  }

  // Native scaled-decode: pick the largest 1/N (N=2,4,8) that still produces an image
  // at least as wide and tall as the target. JPEGDEC's _HALF/_QUARTER/_EIGHTH flags
  // skip DCT coefficients during decode — both decode time and the MCU buffer scale
  // down with N². Existing area-averaging downstream polishes to exact target dims.
  int scaleFlag = 0;
  int scaleShift = 0;
  if (progressive) {
    // JPEGDEC only decodes the first DC scan of progressive JPEGs and forces
    // 1/8 output internally. Mirror that here so callback row assembly waits
    // for the width JPEGDEC actually emits, not the full source width.
    scaleFlag = JPEG_SCALE_EIGHTH;
    scaleShift = 3;
  } else if (scaleTargetWidth > 0 && scaleTargetHeight > 0) {
    if ((srcWidth >> 3) >= scaleTargetWidth && (srcHeight >> 3) >= scaleTargetHeight) {
      scaleFlag = JPEG_SCALE_EIGHTH;
      scaleShift = 3;
    } else if ((srcWidth >> 2) >= scaleTargetWidth && (srcHeight >> 2) >= scaleTargetHeight) {
      scaleFlag = JPEG_SCALE_QUARTER;
      scaleShift = 2;
    } else if ((srcWidth >> 1) >= scaleTargetWidth && (srcHeight >> 1) >= scaleTargetHeight) {
      scaleFlag = JPEG_SCALE_HALF;
      scaleShift = 1;
    }
  }
  if (scaleShift > 0) {
    const int scaledWidth = scaledDecodeDimension(srcWidth, scaleShift);
    const int scaledHeight = scaledDecodeDimension(srcHeight, scaleShift);
    LOG_DBG("JPG", "Native scaled decode 1/%d: %dx%d -> %dx%d effective", 1 << scaleShift, srcWidth, srcHeight,
            scaledWidth, scaledHeight);
    srcWidth = scaledWidth;
    srcHeight = scaledHeight;
  }

  // Memory-budget bound on the *post-scale* dimensions — these drive the MCU
  // buffer alloc (MAX_MCU_HEIGHT * srcWidth) and the per-row scaling buffers below.
  constexpr int MAX_EFFECTIVE_WIDTH = 2048;
  constexpr int MAX_EFFECTIVE_HEIGHT = 3072;
  if (srcWidth > MAX_EFFECTIVE_WIDTH || srcHeight > MAX_EFFECTIVE_HEIGHT) {
    LOG_DBG("JPG", "Image still too large after 1/%d scale (%dx%d effective, max %dx%d)", 1 << scaleShift, srcWidth,
            srcHeight, MAX_EFFECTIVE_WIDTH, MAX_EFFECTIVE_HEIGHT);
    jpeg->close();
    freeJpegDec(jpeg, useScratch);
    return false;
  }

  // Coalesces the one-write-per-row output into 2 KB SD writes. Taken after the decoder
  // object so it cannot split the block that needs. Degrades to pass-through if the nothrow
  // allocation fails, so a tight heap costs speed, never output.
  BufferedPrint bmpOut(sink);
  // Same for the second output; its buffer is optional, the raw sink is the fallback.
  std::unique_ptr<BufferedPrint> secondBuffered;
  if (secondSink) secondBuffered = makeUniqueNoThrow<BufferedPrint>(*secondSink);

  // Zero-initialised: releaseOutput() may run on a context setupOutput() never reached.
  BmpConvertCtx ctx = {};
  BmpConvertCtx secondCtx = {};

  // RAII guard: frees all heap resources on any return path. Scratch-lease
  // residents (decoder object, possibly the MCU buffer) are released back to
  // the lease instead of the heap.
  struct Cleanup {
    BmpConvertCtx& ctx;
    BmpConvertCtx& secondCtx;
    JPEGDEC* jpeg;
    bool jpegFromScratch;
    bool mcuFromScratch;
    ~Cleanup() {
      releaseOutput(ctx);
      releaseOutput(secondCtx);
      if (!mcuFromScratch) free(ctx.mcuBuf);
      jpeg->close();
      freeJpegDec(jpeg, jpegFromScratch);
    }
  } cleanup{ctx, secondCtx, jpeg, useScratch, false};

  // MCU row buffer: MAX_MCU_HEIGHT rows × srcWidth columns of grayscale.
  // Carved from the scratch lease after the decoder object when it fits — the
  // two big blocks together are what a fragmented heap cannot serve.
  const size_t mcuBytes = static_cast<size_t>(MAX_MCU_HEIGHT) * srcWidth;
  if (useScratch && scratchUsableLen() >= sizeof(JPEGDEC) + mcuBytes) {
    ctx.mcuBuf = scratchAlignedBase() + sizeof(JPEGDEC);
    cleanup.mcuFromScratch = true;
  } else {
    ctx.mcuBuf = static_cast<uint8_t*>(malloc(mcuBytes));
  }
  if (!ctx.mcuBuf) {
    LOG_ERR("JPG", "Failed to allocate MCU buffer (%u bytes)", (unsigned)mcuBytes);
    return false;
  }
  memset(ctx.mcuBuf, 0, mcuBytes);

  if (!setupOutput(ctx, bmpOut, targetWidth, targetHeight, srcWidth, srcHeight, oneBit, crop, eightBit, progressive,
                   toneCurve.table())) {
    return false;
  }
  if (secondSink) {
    Print& secondOut = secondBuffered ? static_cast<Print&>(*secondBuffered) : *secondSink;
    if (!setupOutput(secondCtx, secondOut, secondWidth, secondHeight, srcWidth, srcHeight, oneBit, crop, eightBit,
                     progressive, toneCurve.table())) {
      return false;
    }
    ctx.second = &secondCtx;
  }

  jpeg->setPixelType(EIGHT_BIT_GRAYSCALE);
  jpeg->setUserPointer(&ctx);

  LOG_DBG("JPG", "Starting JPEG decode for %dx%d -> %dx%d", srcWidth, srcHeight, ctx.outWidth, ctx.outHeight);

  rc = jpeg->decode(0, 0, scaleFlag);

  if (rc != 1) {
    LOG_ERR("JPG", "JPEG decode failed (rc=%d, err=%d, ctx.error=%d)", rc, jpeg->getLastError(), ctx.error);
    return false;
  }
  if (!finishOutput(ctx) || (secondSink && !finishOutput(secondCtx))) return false;

  if (!bmpOut.flushBuffer() || (secondBuffered && !secondBuffered->flushBuffer())) {
    LOG_ERR("JPG", "Failed to flush buffered BMP output");
    return false;
  }

  LOG_DBG("JPG", "Successfully converted JPEG to BMP: %d rows written", ctx.rowsWritten);
  return true;
}

// Core function: Convert JPEG file to 2-bit BMP (uses default target size)
bool JpegToBmpConverter::jpegFileToBmpStream(FsFile& jpegFile, Print& bmpOut, bool crop) {
  // Use runtime display dimensions (swapped for portrait cover sizing)
  const int targetWidth = display.getDisplayHeight();
  const int targetHeight = display.getDisplayWidth();
  return jpegFileToBmpStreamInternal(jpegFile, bmpOut, targetWidth, targetHeight, false, crop);
}

bool JpegToBmpConverter::jpegFileToGrayBmpStream(FsFile& jpegFile, Print& bmpOut, bool crop) {
  const int targetWidth = display.getDisplayHeight();
  const int targetHeight = display.getDisplayWidth();
  return jpegFileToBmpStreamInternal(jpegFile, bmpOut, targetWidth, targetHeight, false, crop, /*eightBit=*/true);
}

bool JpegToBmpConverter::jpegFileIsProgressive(FsFile& jpegFile) {
  if (!jpegFile.seek(0)) return false;
  uint8_t soi[2];
  if (jpegFile.read(soi, 2) != 2 || soi[0] != 0xFF || soi[1] != 0xD8) return false;
  // Marker segments: 0xFF (fill bytes allowed), marker, then a big-endian
  // length (including itself) for every marker that carries a payload.
  for (int segment = 0; segment < 64; ++segment) {
    int b = jpegFile.read();
    if (b != 0xFF) return false;
    while (b == 0xFF) b = jpegFile.read();
    if (b < 0) return false;
    const uint8_t marker = static_cast<uint8_t>(b);
    if (marker == 0xC2 || marker == 0xC6 || marker == 0xCA) return true;  // SOF2/6/10: progressive
    if ((marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) || marker == 0xDA ||
        marker == 0xD9)
      return false;  // any other frame header, or the scan / end before one
    if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;  // TEM, RSTn: no payload
    uint8_t len[2];
    if (jpegFile.read(len, 2) != 2) return false;
    const uint16_t segLen = static_cast<uint16_t>(len[0] << 8 | len[1]);
    if (segLen < 2 || !jpegFile.seekCur(segLen - 2)) return false;
  }
  return false;
}

// Convert with custom target size (for thumbnails, 2-bit)
bool JpegToBmpConverter::jpegFileToBmpStreamWithSize(FsFile& jpegFile, Print& bmpOut, int targetMaxWidth,
                                                     int targetMaxHeight) {
  return jpegFileToBmpStreamInternal(jpegFile, bmpOut, targetMaxWidth, targetMaxHeight, false);
}

// Two thumbnail sizes from one decode (2-bit, cropped like jpegFileToBmpStreamWithSize)
bool JpegToBmpConverter::jpegFileToBmpStreamsWithSizes(FsFile& jpegFile, Print& first, int firstMaxWidth,
                                                       int firstMaxHeight, Print& second, int secondMaxWidth,
                                                       int secondMaxHeight) {
  return jpegFileToBmpStreamInternal(jpegFile, first, firstMaxWidth, firstMaxHeight, false, true, false, &second,
                                     secondMaxWidth, secondMaxHeight);
}

// Convert to 1-bit BMP (black and white only, no grays) for fast home screen rendering
bool JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(FsFile& jpegFile, Print& bmpOut, int targetMaxWidth,
                                                         int targetMaxHeight) {
  return jpegFileToBmpStreamInternal(jpegFile, bmpOut, targetMaxWidth, targetMaxHeight, true, true);
}
