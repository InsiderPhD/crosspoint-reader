#pragma once

// Byte sources for the PDF lexer: a buffered window onto a file range, and the stream filters
// (Flate with PNG predictors, ASCIIHex, ASCII85) stacked on top of it. All of them stream: none
// holds more than a small fixed buffer, except FlateReader's 32 KB window, which the caller lends.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "PdfIo.h"

struct uzlib_uncomp;

namespace pdf {

class ByteReader {
 public:
  virtual ~ByteReader() = default;
  // Next byte (0..255), or -1 at the end of the data or on an error.
  virtual int get() = 0;
  // True after a decode error (as opposed to a clean end).
  virtual bool failed() const { return false; }
};

// Called every ~16 KB of file reads so a long conversion can feed the task watchdog. It must not
// touch the framebuffer (it may be lent as the inflate window at that moment).
void setIdleHook(void (*hook)());

// Buffered reader over [start, end) of a file, through a caller-provided buffer. Use
// BufferedFileReader<N> for one with its own buffer: small (64 B) for object loads, which recurse
// (an object's /Length may live in an object stream) and so must keep their frames small; larger
// for the streams themselves, which are read in bulk from the heap.
class FileRangeReader : public ByteReader {
 public:
  FileRangeReader(RandomAccessFile& file, uint32_t start, uint32_t end, uint8_t* buffer, uint16_t bufferSize);
  int get() override;
  void seek(uint32_t offset);
  uint32_t tell() const { return windowStart + windowPos; }
  uint32_t end() const { return rangeEnd; }

 private:
  bool fill();
  RandomAccessFile& file;
  uint8_t* window;
  uint16_t windowSize;
  uint32_t rangeEnd;
  uint32_t windowStart = 0;
  uint16_t windowLen = 0;
  uint16_t windowPos = 0;
};

template <uint16_t N>
class BufferedFileReader final : public FileRangeReader {
 public:
  BufferedFileReader(RandomAccessFile& file, uint32_t start, uint32_t end)
      : FileRangeReader(file, start, end, storage, N) {}

 private:
  uint8_t storage[N];
};
using SmallFileReader = BufferedFileReader<64>;

// The one 32 KB LZ77 window the converter inflates through. Lent by the caller (the device lends
// its framebuffer); only one FlateReader may use it at a time, which the converter guarantees by
// never nesting stream decodes.
struct InflateWindow {
  uint8_t* buffer = nullptr;
  size_t size = 0;
  bool inUse = false;
};
constexpr size_t INFLATE_WINDOW_BYTES = 32768;

class FlateReader final : public ByteReader {
 public:
  // `source` must outlive the reader. Fails (get() == -1, failed()) when the window is busy.
  FlateReader(ByteReader& source, InflateWindow& window);
  ~FlateReader() override;
  int get() override;
  bool failed() const override { return error; }

 private:
  struct Ctx;
  static int pullSource(uzlib_uncomp* u);
  bool refill();
  std::unique_ptr<Ctx> ctx;
  InflateWindow& window;
  uint8_t out[256];
  uint16_t outLen = 0;
  uint16_t outPos = 0;
  bool done = false;
  bool error = false;
};

class AsciiHexReader final : public ByteReader {
 public:
  explicit AsciiHexReader(ByteReader& source) : source(source) {}
  int get() override;

 private:
  ByteReader& source;
  bool done = false;
};

class Ascii85Reader final : public ByteReader {
 public:
  explicit Ascii85Reader(ByteReader& source) : source(source) {}
  int get() override;

 private:
  ByteReader& source;
  uint8_t group[4];
  uint8_t groupLen = 0;
  uint8_t groupPos = 0;
  bool done = false;
};

// /Predictor 2 (TIFF, 8-bit components) and 10..15 (PNG), as used by xref and object streams.
class PredictorReader final : public ByteReader {
 public:
  // Returns nullptr (no predictor needed) for predictor < 2, or on allocation failure / bad params
  // (`*bad` set).
  static std::unique_ptr<PredictorReader> create(ByteReader& source, int predictor, int colors, int bitsPerComponent,
                                                 int columns, bool* bad);
  int get() override;
  bool failed() const override { return error; }

 private:
  PredictorReader(ByteReader& source, bool png, int bytesPerPixel, size_t rowBytes);
  bool nextRow();
  ByteReader& source;
  bool png;
  int bytesPerPixel;
  std::vector<uint8_t> prev;
  std::vector<uint8_t> row;
  size_t rowPos = 0;
  bool haveRow = false;
  bool error = false;
};

// CRC-32 (zip) of `data`, continuing from `crc` (start at 0).
uint32_t crc32Update(uint32_t crc, const void* data, size_t len);  // crc starts at 0

}  // namespace pdf
