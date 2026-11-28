#include "Bitmap.h"

#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>

// ============================================================================
// IMAGE PROCESSING OPTIONS
// ============================================================================
// Dithering is applied when converting high-color BMPs to the display's native
// 2-bit (4-level) grayscale. Images whose palette entries all map to native
// gray levels (0, 85, 170, 255 ±21) are mapped directly without dithering.
// For cover images, dithering is done in JpegToBmpConverter.cpp instead.
constexpr bool USE_ATKINSON = true;  // Use Atkinson dithering instead of Floyd-Steinberg
// ============================================================================

// Adaptive tone mapping (ported from YACP): the black and white points are the
// 1st and 99th luminance percentiles, so a few stray pixels cannot pin them.
constexpr uint32_t ADAPTIVE_TONE_LOW_PERMILLE = 10;
constexpr uint32_t ADAPTIVE_TONE_HIGH_PERMILLE = 990;
// A narrower range than this is a near-flat image; stretching it only
// amplifies noise and banding.
constexpr int ADAPTIVE_TONE_MIN_RANGE = 96;
// The stretched value is blended 3:1 with the original to keep the image's
// own character.
constexpr int ADAPTIVE_TONE_BLEND_NUM = 3;
constexpr int ADAPTIVE_TONE_BLEND_DEN = 4;
// Rows sampled for the histogram. Bounds the extra card reads on an image
// much larger than the screen; a few hundred rows give the same percentiles.
constexpr int ADAPTIVE_TONE_MAX_ROWS = 240;

Bitmap::~Bitmap() {
  delete[] errorCurRow;
  delete[] errorNextRow;

  delete atkinsonDitherer;
  delete fsDitherer;
  free(toneLut);
}

uint16_t Bitmap::readLE16(FsFile& f) {
  const int c0 = f.read();
  const int c1 = f.read();
  const auto b0 = static_cast<uint8_t>(c0 < 0 ? 0 : c0);
  const auto b1 = static_cast<uint8_t>(c1 < 0 ? 0 : c1);
  return static_cast<uint16_t>(b0) | (static_cast<uint16_t>(b1) << 8);
}

uint32_t Bitmap::readLE32(FsFile& f) {
  const int c0 = f.read();
  const int c1 = f.read();
  const int c2 = f.read();
  const int c3 = f.read();

  const auto b0 = static_cast<uint8_t>(c0 < 0 ? 0 : c0);
  const auto b1 = static_cast<uint8_t>(c1 < 0 ? 0 : c1);
  const auto b2 = static_cast<uint8_t>(c2 < 0 ? 0 : c2);
  const auto b3 = static_cast<uint8_t>(c3 < 0 ? 0 : c3);

  return static_cast<uint32_t>(b0) | (static_cast<uint32_t>(b1) << 8) | (static_cast<uint32_t>(b2) << 16) |
         (static_cast<uint32_t>(b3) << 24);
}

const char* Bitmap::errorToString(BmpReaderError err) {
  switch (err) {
    case BmpReaderError::Ok:
      return "Ok";
    case BmpReaderError::FileInvalid:
      return "FileInvalid";
    case BmpReaderError::SeekStartFailed:
      return "SeekStartFailed";
    case BmpReaderError::NotBMP:
      return "NotBMP (missing 'BM')";
    case BmpReaderError::DIBTooSmall:
      return "DIBTooSmall (<40 bytes)";
    case BmpReaderError::BadPlanes:
      return "BadPlanes (!= 1)";
    case BmpReaderError::UnsupportedBpp:
      return "UnsupportedBpp (expected 1, 2, 4, 8, 24, or 32)";
    case BmpReaderError::UnsupportedCompression:
      return "UnsupportedCompression (expected BI_RGB or BI_BITFIELDS for 32bpp)";
    case BmpReaderError::BadDimensions:
      return "BadDimensions";
    case BmpReaderError::ImageTooLarge:
      return "ImageTooLarge (max 2048x3072)";
    case BmpReaderError::PaletteTooLarge:
      return "PaletteTooLarge";

    case BmpReaderError::SeekPixelDataFailed:
      return "SeekPixelDataFailed";
    case BmpReaderError::BufferTooSmall:
      return "BufferTooSmall";

    case BmpReaderError::OomRowBuffer:
      return "OomRowBuffer";
    case BmpReaderError::ShortReadRow:
      return "ShortReadRow";
  }
  return "Unknown";
}

BmpReaderError Bitmap::parseHeaders() {
  if (!file) return BmpReaderError::FileInvalid;
  if (!file.seek(0)) return BmpReaderError::SeekStartFailed;

  // --- BMP FILE HEADER ---
  const uint16_t bfType = readLE16(file);
  if (bfType != 0x4D42) return BmpReaderError::NotBMP;

  file.seekCur(8);
  bfOffBits = readLE32(file);

  // --- DIB HEADER ---
  const uint32_t biSize = readLE32(file);
  if (biSize < 40) return BmpReaderError::DIBTooSmall;

  width = static_cast<int32_t>(readLE32(file));
  const auto rawHeight = static_cast<int32_t>(readLE32(file));
  topDown = rawHeight < 0;
  height = topDown ? -rawHeight : rawHeight;

  const uint16_t planes = readLE16(file);
  bpp = readLE16(file);
  const uint32_t comp = readLE32(file);
  const bool validBpp = bpp == 1 || bpp == 2 || bpp == 4 || bpp == 8 || bpp == 24 || bpp == 32;

  if (planes != 1) return BmpReaderError::BadPlanes;
  if (!validBpp) return BmpReaderError::UnsupportedBpp;
  // Allow BI_RGB (0) for all, and BI_BITFIELDS (3) for 32bpp which is common for BGRA masks.
  if (!(comp == 0 || (bpp == 32 && comp == 3))) return BmpReaderError::UnsupportedCompression;

  file.seekCur(12);  // biSizeImage, biXPelsPerMeter, biYPelsPerMeter
  colorsUsed = readLE32(file);
  // BMP spec: colorsUsed==0 means default (2^bpp for paletted formats)
  if (colorsUsed == 0 && bpp <= 8) colorsUsed = 1u << bpp;
  if (colorsUsed > 256u) return BmpReaderError::PaletteTooLarge;
  file.seekCur(4);  // biClrImportant

  if (width <= 0 || height <= 0) return BmpReaderError::BadDimensions;

  // Safety limits to prevent memory issues on ESP32
  constexpr int MAX_IMAGE_WIDTH = 2048;
  constexpr int MAX_IMAGE_HEIGHT = 3072;
  if (width > MAX_IMAGE_WIDTH || height > MAX_IMAGE_HEIGHT) {
    return BmpReaderError::ImageTooLarge;
  }

  // Pre-calculate Row Bytes to avoid doing this every row
  rowBytes = (width * bpp + 31) / 32 * 4;
  LOG_DBG("BMP", "Parsed BMP: %dx%d, bpp=%d, rowBytes=%d", width, height, bpp, rowBytes);

  for (int i = 0; i < 256; i++) paletteLum[i] = static_cast<uint8_t>(i);
  if (colorsUsed > 0) {
    for (uint32_t i = 0; i < colorsUsed; i++) {
      uint8_t rgb[4];
      file.read(rgb, 4);  // Read B, G, R, Reserved in one go
      paletteLum[i] = (77u * rgb[2] + 150u * rgb[1] + 29u * rgb[0]) >> 8;
    }
  }

  if (!file.seek(bfOffBits)) {
    return BmpReaderError::SeekPixelDataFailed;
  }

  // Validate file size to detect truncated BMPs
  const uint32_t expectedImageSize = rowBytes * height;
  const uint32_t expectedFileSize = bfOffBits + expectedImageSize;
  const uint32_t actualFileSize = file.size();
  if (actualFileSize < expectedFileSize) {
    LOG_ERR("BMP", "Truncated file: expected %u bytes, got %u bytes (image: %u, header: %u)", expectedFileSize,
            actualFileSize, expectedImageSize, bfOffBits);
    return BmpReaderError::FileInvalid;
  }

  // Check if palette luminances map cleanly to the display's 4 native gray levels.
  // Native levels are 0, 85, 170, 255 — i.e. values where (lum >> 6) is lossless.
  // If all palette entries are near a native level, we can skip dithering entirely.
  nativePalette = bpp <= 2;  // 1-bit and 2-bit are always native
  if (!nativePalette && colorsUsed > 0) {
    nativePalette = true;
    for (uint32_t i = 0; i < colorsUsed; i++) {
      const uint8_t lum = paletteLum[i];
      const uint8_t level = lum >> 6;            // quantize to 0-3
      const uint8_t reconstructed = level * 85;  // back to 0, 85, 170, 255
      if (lum > reconstructed + 21 || lum + 21 < reconstructed) {
        nativePalette = false;  // luminance is too far from any native level
        break;
      }
    }
  }

  // Decide pixel processing strategy:
  //  - Native palette → direct mapping, no processing needed
  //  - High-color + dithering enabled → error-diffusion dithering (Atkinson or Floyd-Steinberg)
  //  - High-color + dithering disabled → simple quantization (no error diffusion)
  const bool highColor = !nativePalette;
  if (highColor && dithering) {
    // OOM here is not fatal: readNextRow() falls back to plain quantization
    // when no ditherer is installed, so the image still draws (undithered).
    if (USE_ATKINSON) {
      atkinsonDitherer = new (std::nothrow) AtkinsonDitherer(width);
      if (!atkinsonDitherer || !atkinsonDitherer->isValid()) {
        delete atkinsonDitherer;
        atkinsonDitherer = nullptr;
        LOG_ERR("BMP", "OOM: Atkinson ditherer (width %d); drawing undithered", width);
      }
    } else {
      fsDitherer = new (std::nothrow) FloydSteinbergDitherer(width);
      if (!fsDitherer || !fsDitherer->isValid()) {
        delete fsDitherer;
        fsDitherer = nullptr;
        LOG_ERR("BMP", "OOM: Floyd-Steinberg ditherer (width %d); drawing undithered", width);
      }
    }
  }

  return BmpReaderError::Ok;
}

bool Bitmap::analyzeAdaptiveTone() {
  if (toneLut) {
    return true;
  }
  // Native-grey sources (our own cover thumbnails, hand-prepared 4-level
  // images) are already exactly what the panel shows; remapping would only
  // move pixels off their levels.
  if (!file || width <= 0 || height <= 0 || rowBytes <= 0 || nativePalette) {
    return false;
  }

  // Heap, not stack: 1KB of counters plus a row (1.4KB for a 480px 24-bit
  // image) is far past the 256-byte stack budget. Both are freed on return.
  auto histogram = makeUniqueNoThrow<uint32_t[]>(256);
  auto rowBuffer = makeUniqueNoThrow<uint8_t[]>(rowBytes);
  if (!histogram || !rowBuffer) {
    LOG_ERR("BMP", "Adaptive tone: no memory for analysis (%d byte row)", rowBytes);
    return false;
  }
  std::fill_n(histogram.get(), 256, 0U);

  const int rowStep = std::max(1, height / ADAPTIVE_TONE_MAX_ROWS);
  uint32_t total = 0;
  for (int row = 0; row < height; row += rowStep) {
    if (!file.seek(bfOffBits + static_cast<uint32_t>(row) * static_cast<uint32_t>(rowBytes)) ||
        file.read(rowBuffer.get(), rowBytes) != rowBytes) {
      LOG_ERR("BMP", "Adaptive tone: short read at row %d", row);
      rewindToData();
      return false;
    }

    const uint8_t* p = rowBuffer.get();
    switch (bpp) {
      case 32:
      case 24: {
        const int pixelBytes = bpp / 8;
        for (int x = 0; x < width; x++, p += pixelBytes) {
          histogram[(77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8]++;
        }
        break;
      }
      case 8:
        for (int x = 0; x < width; x++) {
          histogram[paletteLum[p[x]]]++;
        }
        break;
      case 4:
        for (int x = 0; x < width; x++) {
          histogram[paletteLum[(x & 1) ? (p[x >> 1] & 0x0F) : (p[x >> 1] >> 4)]]++;
        }
        break;
      case 2:
        for (int x = 0; x < width; x++) {
          histogram[paletteLum[(p[x >> 2] >> (6 - ((x & 3) * 2))) & 0x03]]++;
        }
        break;
      case 1:
        for (int x = 0; x < width; x++) {
          histogram[paletteLum[(p[x >> 3] & (0x80 >> (x & 7))) ? 1 : 0]]++;
        }
        break;
      default:
        rewindToData();
        return false;
    }
    total += static_cast<uint32_t>(width);
  }

  const uint64_t lowTarget = (static_cast<uint64_t>(total) * ADAPTIVE_TONE_LOW_PERMILLE + 999u) / 1000u;
  const uint64_t highTarget = (static_cast<uint64_t>(total) * ADAPTIVE_TONE_HIGH_PERMILLE + 999u) / 1000u;
  uint64_t cumulative = 0;
  int low = 0;
  int high = 255;
  bool foundLow = false;
  for (int i = 0; i < 256; i++) {
    cumulative += histogram[i];
    if (!foundLow && cumulative >= lowTarget) {
      low = i;
      foundLow = true;
    }
    if (cumulative >= highTarget) {
      high = i;
      break;
    }
  }

  if (rewindToData() != BmpReaderError::Ok) {
    return false;
  }
  if (total == 0 || high - low < ADAPTIVE_TONE_MIN_RANGE) {
    LOG_DBG("BMP", "Adaptive tone skipped: black=%d white=%d", low, high);
    return false;
  }

  // One table lookup per pixel while drawing instead of a divide per pixel
  // (no fast divide on the C3). 256 bytes: too large to add to an object that
  // lives on the caller's stack, so it is heap-held and freed in ~Bitmap.
  toneLut = static_cast<uint8_t*>(malloc(256));
  if (!toneLut) {
    LOG_ERR("BMP", "Adaptive tone: no memory for the tone table");
    return false;
  }
  for (int lum = 0; lum < 256; lum++) {
    const int leveled = std::clamp((lum - low) * 255 / (high - low), 0, 255);
    int adjusted = (lum * (ADAPTIVE_TONE_BLEND_DEN - ADAPTIVE_TONE_BLEND_NUM) + leveled * ADAPTIVE_TONE_BLEND_NUM) /
                   ADAPTIVE_TONE_BLEND_DEN;
    // Never darken near-white: paper-white backgrounds must stay clean.
    if (lum > 242 && adjusted < lum) {
      adjusted = lum;
    }
    toneLut[lum] = static_cast<uint8_t>(adjusted);
  }
  LOG_DBG("BMP", "Adaptive tone enabled: black=%d white=%d", low, high);
  return true;
}

// packed 2bpp output, 0 = black, 1 = dark gray, 2 = light gray, 3 = white
BmpReaderError Bitmap::readNextRowLum(uint8_t* lum, uint8_t* rowBuffer) const {
  if (file.read(rowBuffer, rowBytes) != rowBytes) {
    LOG_ERR("BMP", "ShortReadRow: expected %d bytes, row %d", rowBytes, prevRowY);
    return BmpReaderError::ShortReadRow;
  }
  prevRowY += 1;
  switch (bpp) {
    case 32:
    case 24: {
      const int step = bpp / 8;
      const uint8_t* p = rowBuffer;
      for (int x = 0; x < width; x++, p += step)
        lum[x] = static_cast<uint8_t>((77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8);
      break;
    }
    case 8:
      for (int x = 0; x < width; x++) lum[x] = paletteLum[rowBuffer[x]];
      break;
    case 4:
      for (int x = 0; x < width; x++)
        lum[x] = paletteLum[(x & 1) ? (rowBuffer[x >> 1] & 0x0F) : (rowBuffer[x >> 1] >> 4)];
      break;
    case 2:
      for (int x = 0; x < width; x++) lum[x] = paletteLum[(rowBuffer[x >> 2] >> (6 - ((x & 3) * 2))) & 0x03];
      break;
    case 1:
      for (int x = 0; x < width; x++) lum[x] = paletteLum[(rowBuffer[x >> 3] & (0x80 >> (x & 7))) ? 1 : 0];
      break;
    default:
      return BmpReaderError::UnsupportedBpp;
  }
  return BmpReaderError::Ok;
}

void Bitmap::oneBitLevels(uint8_t& zero, uint8_t& one) const {
  // readNextRow()'s native-palette mapping for a 1-bit image: adjustPixel(lum) >> 6, the same level in every slot.
  zero = static_cast<uint8_t>(((adjustPixel(paletteLum[0]) >> 6) & 0x03) * 0x55);
  one = static_cast<uint8_t>(((adjustPixel(paletteLum[1]) >> 6) & 0x03) * 0x55);
}

BmpReaderError Bitmap::readRawRows(uint8_t* buffer, const int rows) const {
  if (rows <= 0) return BmpReaderError::Ok;
  const size_t bytes = static_cast<size_t>(rows) * static_cast<size_t>(rowBytes);
  const int got = file.read(buffer, bytes);
  if (got < 0 || static_cast<size_t>(got) != bytes) {
    LOG_ERR("BMP", "ShortReadRow: expected %u bytes for %d rows, got %d, row %d", static_cast<unsigned>(bytes), rows,
            got, prevRowY);
    return BmpReaderError::ShortReadRow;
  }
  prevRowY += rows;
  return BmpReaderError::Ok;
}

void Bitmap::expandOneBitRow(const uint8_t zero, const uint8_t one, const uint8_t* raw, uint8_t* out, const int width) {
  // expanded[n] has 0b11 in each 2-bit slot whose source bit is set, so
  // (zero ^ (expanded & difference)) selects level 1 there and level 0
  // elsewhere, four pixels per lookup. The table is flash-resident.
  static constexpr uint8_t expanded[16] = {0x00, 0x03, 0x0C, 0x0F, 0x30, 0x33, 0x3C, 0x3F,
                                           0xC0, 0xC3, 0xCC, 0xCF, 0xF0, 0xF3, 0xFC, 0xFF};
  const uint8_t difference = zero ^ one;
  const int outputBytes = (width + 3) / 4;
  for (int i = 0; i < outputBytes; ++i) {
    const uint8_t nibble = (raw[i >> 1] >> ((i & 1) ? 0 : 4)) & 0x0F;
    out[i] = zero ^ (expanded[nibble] & difference);
  }
  // The generic path leaves the unused low slots of a partial last byte at 0.
  if (width & 3) out[outputBytes - 1] &= static_cast<uint8_t>(0xFF << (2 * (4 - (width & 3))));
}

BmpReaderError Bitmap::readNextRow(uint8_t* data, uint8_t* rowBuffer) const {
  // Note: rowBuffer should be pre-allocated by the caller to size 'rowBytes'
  int bytesRead = file.read(rowBuffer, rowBytes);
  if (bytesRead != rowBytes) {
    LOG_ERR("BMP", "ShortReadRow: expected %d bytes, got %d bytes, row %d", rowBytes, bytesRead, prevRowY);
    return BmpReaderError::ShortReadRow;
  }

  prevRowY += 1;

  if (bpp == 1 && nativePalette && !atkinsonDitherer && !fsDitherer) {
    // 1-bit sources (home thumbnails, sleep wallpapers) only ever produce two
    // output levels, so the per-pixel path computed adjustPixel(lum) >> 6 for
    // one of two inputs, width times. Resolve both levels once per row and
    // expand four source pixels per table lookup (expandOneBitRow). Output is
    // byte-identical to the generic path.
    uint8_t zero, one;
    oneBitLevels(zero, one);
    expandOneBitRow(zero, one, rowBuffer, data, width);
    return BmpReaderError::Ok;
  }

  uint8_t* outPtr = data;
  uint8_t currentOutByte = 0;
  int bitShift = 6;
  int currentX = 0;

  // Helper lambda to pack 2bpp color into the output stream
  auto packPixel = [&](const uint8_t sourceLum) {
    const uint8_t lum = toneLut ? toneLut[sourceLum] : sourceLum;
    uint8_t color;
    if (atkinsonDitherer) {
      color = atkinsonDitherer->processPixel(adjustPixel(lum), currentX);
    } else if (fsDitherer) {
      color = fsDitherer->processPixel(adjustPixel(lum), currentX);
    } else {
      if (nativePalette) {
        // Palette matches native gray levels: direct mapping (still apply brightness/contrast/gamma)
        color = static_cast<uint8_t>(adjustPixel(lum) >> 6);
      } else {
        // Non-native palette with dithering disabled: simple quantization
        color = quantize(adjustPixel(lum), currentX, prevRowY);
      }
    }
    currentOutByte |= (color << bitShift);
    if (bitShift == 0) {
      *outPtr++ = currentOutByte;
      currentOutByte = 0;
      bitShift = 6;
    } else {
      bitShift -= 2;
    }
    currentX++;
  };

  uint8_t lum;

  switch (bpp) {
    case 32: {
      const uint8_t* p = rowBuffer;
      for (int x = 0; x < width; x++) {
        lum = (77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8;
        packPixel(lum);
        p += 4;
      }
      break;
    }
    case 24: {
      const uint8_t* p = rowBuffer;
      for (int x = 0; x < width; x++) {
        lum = (77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8;
        packPixel(lum);
        p += 3;
      }
      break;
    }
    case 8: {
      for (int x = 0; x < width; x++) {
        packPixel(paletteLum[rowBuffer[x]]);
      }
      break;
    }
    case 4: {
      for (int x = 0; x < width; x++) {
        const uint8_t nibble = (x & 1) ? (rowBuffer[x >> 1] & 0x0F) : (rowBuffer[x >> 1] >> 4);
        packPixel(paletteLum[nibble]);
      }
      break;
    }
    case 2: {
      for (int x = 0; x < width; x++) {
        lum = paletteLum[(rowBuffer[x >> 2] >> (6 - ((x & 3) * 2))) & 0x03];
        packPixel(lum);
      }
      break;
    }
    case 1: {
      for (int x = 0; x < width; x++) {
        // Get palette index (0 or 1) from bit at position x
        const uint8_t palIndex = (rowBuffer[x >> 3] & (0x80 >> (x & 7))) ? 1 : 0;
        // Use palette lookup for proper black/white mapping
        lum = paletteLum[palIndex];
        packPixel(lum);
      }
      break;
    }
    default:
      return BmpReaderError::UnsupportedBpp;
  }

  if (atkinsonDitherer)
    atkinsonDitherer->nextRow();
  else if (fsDitherer)
    fsDitherer->nextRow();

  // Flush remaining bits if width is not a multiple of 4
  if (bitShift != 6) *outPtr = currentOutByte;

  return BmpReaderError::Ok;
}

BmpReaderError Bitmap::rewindToData() const {
  if (!file.seek(bfOffBits)) {
    return BmpReaderError::SeekPixelDataFailed;
  }

  // Reset dithering when rewinding
  if (fsDitherer) fsDitherer->reset();
  if (atkinsonDitherer) atkinsonDitherer->reset();

  return BmpReaderError::Ok;
}
