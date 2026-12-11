#include "PdfStream.h"

#include <Memory.h>
#include <uzlib.h>

#include <cstring>

namespace pdf {

namespace {
void (*idleHook)() = nullptr;
uint8_t idleCounter = 0;

constexpr uint32_t crcEntry(uint32_t n) {
  uint32_t c = n;
  for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
  return c;
}
struct CrcTable {
  uint32_t v[256];
  constexpr CrcTable() : v() {
    for (uint32_t i = 0; i < 256; i++) v[i] = crcEntry(i);
  }
};
constexpr CrcTable CRC_TABLE;

}  // namespace

void setIdleHook(void (*hook)()) { idleHook = hook; }

uint32_t crc32Update(uint32_t crc, const void* data, size_t len) {
  const auto* p = static_cast<const uint8_t*>(data);
  crc = ~crc;
  while (len--) crc = CRC_TABLE.v[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

// ---------------------------------------------------------------- FileRangeReader

FileRangeReader::FileRangeReader(RandomAccessFile& file, uint32_t start, uint32_t end, uint8_t* buffer,
                                 uint16_t bufferSize)
    : file(file),
      window(buffer),
      windowSize(bufferSize),
      rangeEnd(end < file.size() ? end : file.size()),
      windowStart(start) {}

bool FileRangeReader::fill() {
  windowStart += windowLen;
  windowPos = 0;
  windowLen = 0;
  if (windowStart >= rangeEnd) return false;
  uint32_t want = rangeEnd - windowStart;
  if (want > windowSize) want = windowSize;
  windowLen = static_cast<uint16_t>(file.readAt(windowStart, window, want));
  if (idleHook && ++idleCounter == 255) {
    idleCounter = 0;
    idleHook();
  }
  return windowLen > 0;
}

int FileRangeReader::get() {
  if (windowPos >= windowLen && !fill()) return -1;
  return window[windowPos++];
}

void FileRangeReader::seek(uint32_t offset) {
  if (offset >= windowStart && offset < windowStart + windowLen) {
    windowPos = static_cast<uint16_t>(offset - windowStart);
    return;
  }
  windowStart = offset;
  windowLen = 0;
  windowPos = 0;
}

// ---------------------------------------------------------------- FlateReader

struct FlateReader::Ctx {
  uzlib_uncomp d;  // must stay first: the read callback casts the uzlib_uncomp* back to Ctx*
  ByteReader* source;
  uint8_t in[128];
};

int FlateReader::pullSource(uzlib_uncomp* u) {
  auto* c = reinterpret_cast<Ctx*>(u);
  size_t n = 0;
  while (n < sizeof(c->in)) {
    const int b = c->source->get();
    if (b < 0) break;
    c->in[n++] = static_cast<uint8_t>(b);
  }
  if (n == 0) return -1;
  u->source = c->in + 1;
  u->source_limit = c->in + n;
  return c->in[0];
}

FlateReader::FlateReader(ByteReader& source, InflateWindow& window) : window(window) {
  if (window.inUse || !window.buffer || window.size < INFLATE_WINDOW_BYTES) {
    error = true;
    done = true;
    return;
  }
  ctx = makeUniqueNoThrow<Ctx>();
  if (!ctx) {
    error = true;
    done = true;
    return;
  }
  window.inUse = true;
  memset(&ctx->d, 0, sizeof(ctx->d));
  ctx->source = &source;
  uzlib_uncompress_init(&ctx->d, window.buffer, INFLATE_WINDOW_BYTES);
  ctx->d.source_read_cb = pullSource;
  // Most PDF Flate streams carry a zlib header; some writers emit raw deflate. Look at the first
  // two bytes and either skip a valid header or hand them back to the inflater.
  size_t n = 0;
  while (n < 2) {
    const int b = source.get();
    if (b < 0) break;
    ctx->in[n++] = static_cast<uint8_t>(b);
  }
  const bool zlibHeader = n == 2 && (ctx->in[0] & 0x0F) == 8 && ((ctx->in[0] << 8) | ctx->in[1]) % 31 == 0;
  ctx->d.source = ctx->in + (zlibHeader ? 2 : 0);
  ctx->d.source_limit = ctx->in + n;
}

FlateReader::~FlateReader() {
  if (ctx) window.inUse = false;
}

bool FlateReader::refill() {
  if (done) return false;
  ctx->d.dest_start = out;
  ctx->d.dest = out;
  ctx->d.dest_limit = out + sizeof(out);
  int res = TINF_OK;
  while (ctx->d.dest < ctx->d.dest_limit) {
    res = uzlib_uncompress(&ctx->d);
    if (res != TINF_OK) break;
  }
  outLen = static_cast<uint16_t>(ctx->d.dest - out);
  outPos = 0;
  if (res != TINF_OK) {
    done = true;
    // Truncated or damaged streams are common; keep what decoded, but say it failed.
    if (res != TINF_DONE) error = true;
  }
  return outLen > 0;
}

int FlateReader::get() {
  if (outPos >= outLen && !refill()) return -1;
  return out[outPos++];
}

// ---------------------------------------------------------------- ASCIIHex / ASCII85

int AsciiHexReader::get() {
  int hi = -1;
  while (!done) {
    const int c = source.get();
    int v;
    if (c < 0 || c == '>') {
      done = true;
      return hi >= 0 ? (hi << 4) : -1;
    }
    if (c >= '0' && c <= '9') {
      v = c - '0';
    } else if (c >= 'a' && c <= 'f') {
      v = c - 'a' + 10;
    } else if (c >= 'A' && c <= 'F') {
      v = c - 'A' + 10;
    } else {
      continue;
    }
    if (hi < 0) {
      hi = v;
    } else {
      return (hi << 4) | v;
    }
  }
  return -1;
}

int Ascii85Reader::get() {
  if (groupPos < groupLen) return group[groupPos++];
  if (done) return -1;
  uint32_t value = 0;
  int count = 0;
  while (count < 5) {
    const int c = source.get();
    if (c < 0 || c == '~') {
      done = true;
      break;
    }
    if (c == 'z' && count == 0) {
      memset(group, 0, 4);
      groupLen = 4;
      groupPos = 1;
      return 0;
    }
    if (c < '!' || c > 'u') continue;  // whitespace and junk
    value = value * 85 + static_cast<uint32_t>(c - '!');
    count++;
  }
  if (count == 0) return -1;
  const int bytes = count == 5 ? 4 : count - 1;
  for (int i = count; i < 5; i++) value = value * 85 + 84;  // pad with 'u'
  for (int i = 0; i < 4; i++) group[i] = static_cast<uint8_t>(value >> (24 - 8 * i));
  if (bytes <= 0) return -1;
  groupLen = static_cast<uint8_t>(bytes);
  groupPos = 1;
  return group[0];
}

// ---------------------------------------------------------------- Predictor

std::unique_ptr<PredictorReader> PredictorReader::create(ByteReader& source, int predictor, int colors,
                                                         int bitsPerComponent, int columns, bool* bad) {
  *bad = false;
  if (predictor < 2) return nullptr;
  if (colors < 1 || colors > 32 || columns < 1 || columns > 65536 ||
      (bitsPerComponent != 1 && bitsPerComponent != 2 && bitsPerComponent != 4 && bitsPerComponent != 8 &&
       bitsPerComponent != 16) ||
      (predictor == 2 && bitsPerComponent != 8) || (predictor > 2 && predictor < 10) || predictor > 15) {
    *bad = true;
    return nullptr;
  }
  const int bpp = (colors * bitsPerComponent + 7) / 8;
  const size_t rowBytes = (static_cast<size_t>(colors) * bitsPerComponent * columns + 7) / 8;
  auto reader =
      std::unique_ptr<PredictorReader>(new (std::nothrow) PredictorReader(source, predictor >= 10, bpp, rowBytes));
  if (!reader || reader->row.size() != rowBytes || reader->prev.size() != rowBytes) {
    *bad = true;
    return nullptr;
  }
  return reader;
}

PredictorReader::PredictorReader(ByteReader& source, bool png, int bytesPerPixel, size_t rowBytes)
    : source(source), png(png), bytesPerPixel(bytesPerPixel) {
  // rowBytes is small for xref/object streams (a few bytes to a few hundred); image streams never
  // come through here.
  prev.assign(rowBytes, 0);
  row.assign(rowBytes, 0);
}

bool PredictorReader::nextRow() {
  int filter = 0;
  if (png) {
    filter = source.get();
    if (filter < 0) return false;
  }
  const size_t n = row.size();
  for (size_t i = 0; i < n; i++) {
    const int c = source.get();
    if (c < 0) {
      if (i == 0) return false;
      error = true;
      row.resize(i);
      break;
    }
    row[i] = static_cast<uint8_t>(c);
  }
  const size_t len = row.size();
  const size_t bpp = static_cast<size_t>(bytesPerPixel);
  if (!png) {
    for (size_t i = bpp; i < len; i++) row[i] = static_cast<uint8_t>(row[i] + row[i - bpp]);
  } else {
    for (size_t i = 0; i < len; i++) {
      const int a = i >= bpp ? row[i - bpp] : 0;
      const int b = prev[i];
      const int c = i >= bpp ? prev[i - bpp] : 0;
      int add = 0;
      switch (filter) {
        case 0:
          break;
        case 1:
          add = a;
          break;
        case 2:
          add = b;
          break;
        case 3:
          add = (a + b) / 2;
          break;
        case 4: {
          const int p = a + b - c;
          const int pa = p > a ? p - a : a - p;
          const int pb = p > b ? p - b : b - p;
          const int pc = p > c ? p - c : c - p;
          add = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
          break;
        }
        default:
          error = true;
          return false;
      }
      row[i] = static_cast<uint8_t>(row[i] + add);
    }
  }
  for (size_t i = 0; i < len; i++) prev[i] = row[i];
  rowPos = 0;
  haveRow = true;
  return true;
}

int PredictorReader::get() {
  if (!haveRow || rowPos >= row.size()) {
    if (error || !nextRow()) return -1;
  }
  return row[rowPos++];
}

}  // namespace pdf
