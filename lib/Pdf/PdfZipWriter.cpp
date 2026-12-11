#include "PdfZipWriter.h"

#include <cstring>

#include "PdfStream.h"

namespace pdf {

namespace {
constexpr uint16_t DOS_TIME = 0;
constexpr uint16_t DOS_DATE = ((2026 - 1980) << 9) | (1 << 5) | 1;

void le16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}
void le32(uint8_t* p, uint32_t v) {
  for (int k = 0; k < 4; k++) p[k] = static_cast<uint8_t>(v >> (8 * k));
}
}  // namespace

bool ZipWriter::raw(const void* data, size_t len) {
  if (!good) return false;
  if (!out.write(data, len)) good = false;
  return good;
}

bool ZipWriter::flush() {
  if (fill == 0) return good;
  const bool r = raw(buf, fill);
  fill = 0;
  return r;
}

bool ZipWriter::begin(const char* name) {
  if (open) end();
  Entry e;
  e.name = name;
  e.crc = 0;
  e.size = 0;
  e.offset = out.position();
  uint8_t h[30] = {};
  le32(h, 0x04034b50);
  le16(h + 4, 10);
  le16(h + 6, 0x0800);  // UTF-8 names
  le16(h + 8, 0);       // stored
  le16(h + 10, DOS_TIME);
  le16(h + 12, DOS_DATE);
  le16(h + 26, static_cast<uint16_t>(e.name.size()));
  if (!raw(h, sizeof(h)) || !raw(e.name.data(), e.name.size())) return false;
  entries.push_back(std::move(e));
  open = true;
  crc = 0;
  size = 0;
  return true;
}

bool ZipWriter::write(const void* data, size_t len) {
  if (!open || !good) return false;
  crc = crc32Update(crc, data, len);
  size += static_cast<uint32_t>(len);
  const auto* p = static_cast<const uint8_t*>(data);
  while (len > 0) {
    size_t n = sizeof(buf) - fill;
    if (n > len) n = len;
    memcpy(buf + fill, p, n);
    fill = static_cast<uint16_t>(fill + n);
    p += n;
    len -= n;
    if (fill == sizeof(buf) && !flush()) return false;
  }
  return true;
}

bool ZipWriter::write(const char* s) { return write(s, strlen(s)); }

bool ZipWriter::end() {
  if (!open) return good;
  open = false;
  if (!flush()) return false;
  Entry& e = entries.back();
  e.crc = crc;
  e.size = size;
  uint8_t p[12];
  le32(p, crc);
  le32(p + 4, size);
  le32(p + 8, size);
  if (!out.writeAt(e.offset + 14, p, sizeof(p))) good = false;
  return good;
}

bool ZipWriter::finish() {
  if (open) end();
  const uint32_t cdStart = out.position();
  for (const Entry& e : entries) {
    uint8_t h[46] = {};
    le32(h, 0x02014b50);
    le16(h + 4, 20);
    le16(h + 6, 10);
    le16(h + 8, 0x0800);
    le16(h + 10, 0);
    le16(h + 12, DOS_TIME);
    le16(h + 14, DOS_DATE);
    le32(h + 16, e.crc);
    le32(h + 20, e.size);
    le32(h + 24, e.size);
    le16(h + 28, static_cast<uint16_t>(e.name.size()));
    le32(h + 42, e.offset);
    if (!raw(h, sizeof(h)) || !raw(e.name.data(), e.name.size())) return false;
  }
  const uint32_t cdSize = out.position() - cdStart;
  uint8_t eocd[22] = {};
  le32(eocd, 0x06054b50);
  le16(eocd + 8, static_cast<uint16_t>(entries.size()));
  le16(eocd + 10, static_cast<uint16_t>(entries.size()));
  le32(eocd + 12, cdSize);
  le32(eocd + 16, cdStart);
  return raw(eocd, sizeof(eocd));
}

}  // namespace pdf
