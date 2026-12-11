#pragma once

// I/O seams for the PDF converter. Everything in lib/Pdf goes through these, so the library has
// no Arduino or SdFat dependency and runs unchanged in the host tests (test/pdf_to_epub/).
// The device implementations (HalStorage-backed) live in src/pdf/.

#include <cstddef>
#include <cstdint>
#include <memory>

namespace pdf {

// Random-access read-only file (the PDF itself, or a scratch file being read back).
class RandomAccessFile {
 public:
  virtual ~RandomAccessFile() = default;
  virtual uint32_t size() const = 0;
  // Reads up to `len` bytes at `offset`; returns the count read (0 at or past the end, or on error).
  virtual size_t readAt(uint32_t offset, void* buf, size_t len) = 0;
};

// Output file (scratch files, the EPUB). write() appends; writeAt() overwrites bytes already
// written (zip header patches, xref.bin entries) and leaves the append position where it was.
class WritableFile {
 public:
  virtual ~WritableFile() = default;
  virtual bool write(const void* buf, size_t len) = 0;
  virtual bool writeAt(uint32_t offset, const void* buf, size_t len) = 0;
  virtual uint32_t position() const = 0;
  virtual bool close() = 0;
};

// A directory of scratch files private to one conversion.
class ScratchDir {
 public:
  virtual ~ScratchDir() = default;
  virtual std::unique_ptr<WritableFile> create(const char* name) = 0;
  virtual std::unique_ptr<RandomAccessFile> open(const char* name) = 0;
  virtual bool exists(const char* name) = 0;
  virtual void remove(const char* name) = 0;
};

}  // namespace pdf
