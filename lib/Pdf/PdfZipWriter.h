#pragma once

// Minimal streaming zip writer (STORE only) for the converted EPUB. Each entry's local header is
// written first and patched with its CRC and size when the entry ends, so nothing is buffered
// beyond a 512-byte write buffer.

#include <cstdint>
#include <string>
#include <vector>

#include "PdfIo.h"

namespace pdf {

class ZipWriter {
 public:
  explicit ZipWriter(WritableFile& out) : out(out) {}
  bool begin(const char* name);
  bool write(const void* data, size_t len);
  bool write(const std::string& s) { return write(s.data(), s.size()); }
  bool write(const char* s);
  bool end();
  // Writes the central directory. The caller closes the file.
  bool finish();
  bool ok() const { return good; }
  // Bytes passed to write() for the open entry.
  uint32_t bytesWritten() const { return size; }

 private:
  struct Entry {
    std::string name;
    uint32_t crc;
    uint32_t size;
    uint32_t offset;
  };
  bool flush();
  bool raw(const void* data, size_t len);

  WritableFile& out;
  std::vector<Entry> entries;
  bool open = false;
  bool good = true;
  uint32_t crc = 0;
  uint32_t size = 0;
  uint16_t fill = 0;
  uint8_t buf[512];
};

}  // namespace pdf
