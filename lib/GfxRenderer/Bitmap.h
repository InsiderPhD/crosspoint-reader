#pragma once

#include <HalStorage.h>

#include <cstdint>

#include "BitmapHelpers.h"

#pragma pack(push, 1)
struct BmpHeader {
  struct {
    uint16_t bfType;
    uint32_t bfSize;
    uint16_t bfReserved1;
    uint16_t bfReserved2;
    uint32_t bfOffBits;
  } fileHeader;
  struct {
    uint32_t biSize;
    int32_t biWidth;
    int32_t biHeight;
    uint16_t biPlanes;
    uint16_t biBitCount;
    uint32_t biCompression;
    uint32_t biSizeImage;
    int32_t biXPelsPerMeter;
    int32_t biYPelsPerMeter;
    uint32_t biClrUsed;
    uint32_t biClrImportant;
  } infoHeader;
  struct RgbQuad {
    uint8_t rgbBlue;
    uint8_t rgbGreen;
    uint8_t rgbRed;
    uint8_t rgbReserved;
  };
  RgbQuad colors[2];
};
#pragma pack(pop)

enum class BmpReaderError : uint8_t {
  Ok = 0,
  FileInvalid,
  SeekStartFailed,

  NotBMP,
  DIBTooSmall,

  BadPlanes,
  UnsupportedBpp,
  UnsupportedCompression,

  BadDimensions,
  ImageTooLarge,
  PaletteTooLarge,

  SeekPixelDataFailed,
  BufferTooSmall,
  OomRowBuffer,
  ShortReadRow,
};

class Bitmap {
 public:
  static const char* errorToString(BmpReaderError err);

  explicit Bitmap(FsFile& file, bool dithering = false) : file(file), dithering(dithering) {}
  ~Bitmap();
  BmpReaderError parseHeaders();
  BmpReaderError readNextRow(uint8_t* data, uint8_t* rowBuffer) const;
  // Next row as one luminance byte per pixel (0 = black .. 255 = white), as
  // stored in the file: no tone curve, adjustment or dithering. For the
  // Picco's 16-level sleep screen, which quantizes to its own levels; an 8-bit
  // cover BMP already carries the cover tone curve from its conversion.
  BmpReaderError readNextRowLum(uint8_t* lum, uint8_t* rowBuffer) const;
  BmpReaderError rewindToData() const;

  // The 1-bit fast path (GfxRenderer::drawBitmap1Bit), for is1Bit() only. A 1-bit
  // image is always on the native palette, never dithered and never tone-mapped,
  // so readNextRow() gives every pixel a 2-bit value that depends on its palette
  // index alone: `zero` / `one` are that value for index 0 / 1, repeated in all
  // four slots of a byte (what readNextRow() computes per row).
  void oneBitLevels(uint8_t& zero, uint8_t& one) const;
  // `rows` raw pixel rows, rowBytes each, in one read, advancing exactly as many
  // readNextRow() calls would: a cover's rows in a few reads through the storage
  // lock instead of one ~25-byte read per row.
  BmpReaderError readRawRows(uint8_t* buffer, int rows) const;
  // One raw 1-bit row expanded into readNextRow()'s 2-bit packing, byte for
  // byte: the unused slots of a partial last byte are 0, as readNextRow() leaves
  // them. `out` holds (width + 3) / 4 bytes.
  static void expandOneBitRow(uint8_t zero, uint8_t one, const uint8_t* raw, uint8_t* out, int width);
  // Measures the image's tonal range and, when it is worth it, stretches the
  // 1st-99th percentile towards the panel's full black-to-white span before
  // dithering, so a flat or dim photo is not squeezed into two of the four
  // grey levels. Costs one sampled pass over the file (at most a few hundred
  // rows) and a 256-byte table held until the Bitmap is destroyed. Call after
  // parseHeaders(). False (image drawn unchanged) for sources already in the
  // panel's native greys, a range too narrow to stretch safely, or no memory.
  bool analyzeAdaptiveTone();
  int getWidth() const { return width; }
  int getHeight() const { return height; }
  bool isTopDown() const { return topDown; }
  bool hasGreyscale() const { return bpp > 1; }
  int getRowBytes() const { return rowBytes; }
  bool is1Bit() const { return bpp == 1; }
  uint16_t getBpp() const { return bpp; }

 private:
  static uint16_t readLE16(FsFile& f);
  static uint32_t readLE32(FsFile& f);

  FsFile& file;
  bool dithering = false;
  int width = 0;
  int height = 0;
  bool topDown = false;
  uint32_t bfOffBits = 0;
  uint16_t bpp = 0;
  uint32_t colorsUsed = 0;
  bool nativePalette = false;  // true if all palette entries map to native gray levels
  int rowBytes = 0;
  uint8_t paletteLum[256] = {};
  // Luminance remap built by analyzeAdaptiveTone(); null = draw unchanged.
  uint8_t* toneLut = nullptr;

  // Dithering state (mutable for const methods)
  mutable int16_t* errorCurRow = nullptr;
  mutable int16_t* errorNextRow = nullptr;
  mutable int prevRowY = -1;  // Track row progression for error propagation

  mutable AtkinsonDitherer* atkinsonDitherer = nullptr;
  mutable FloydSteinbergDitherer* fsDitherer = nullptr;
};
