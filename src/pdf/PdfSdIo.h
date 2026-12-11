#pragma once

// HalStorage-backed implementations of lib/Pdf's I/O interfaces (PdfIo.h). All SD access goes
// through HalStorage, so it is serialised with the rest of the firmware.

#include <HalStorage.h>
#include <PdfIo.h>

#include <string>

class SdPdfReadFile final : public pdf::RandomAccessFile {
 public:
  explicit SdPdfReadFile(HalFile&& f);
  uint32_t size() const override { return length; }
  size_t readAt(uint32_t offset, void* buf, size_t len) override;

 private:
  HalFile file;
  uint32_t length = 0;
  uint32_t cursor = 0;  // where the file pointer is, so sequential reads skip the seek
};

class SdPdfWriteFile final : public pdf::WritableFile {
 public:
  explicit SdPdfWriteFile(HalFile&& f) : file(std::move(f)) {}
  ~SdPdfWriteFile() override { close(); }
  bool write(const void* buf, size_t len) override;
  bool writeAt(uint32_t offset, const void* buf, size_t len) override;
  uint32_t position() const override { return length; }
  bool close() override;

 private:
  HalFile file;
  uint32_t length = 0;
  uint32_t cursor = 0;
};

// Opens `path` for writing from scratch, allowing writeAt() (read-write, truncated).
std::unique_ptr<SdPdfWriteFile> openPdfOutput(const char* path);

// Scratch files under one directory, removed by clear().
class SdPdfScratchDir final : public pdf::ScratchDir {
 public:
  explicit SdPdfScratchDir(std::string dir) : dir(std::move(dir)) {}
  bool prepare();  // (re)creates the directory, empty
  void clear();
  std::unique_ptr<pdf::WritableFile> create(const char* name) override;
  std::unique_ptr<pdf::RandomAccessFile> open(const char* name) override;
  bool exists(const char* name) override;
  void remove(const char* name) override;

 private:
  std::string path(const char* name) const { return dir + "/" + name; }
  std::string dir;
};
