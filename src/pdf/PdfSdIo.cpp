#include "PdfSdIo.h"

#include <Logging.h>
#include <Memory.h>

SdPdfReadFile::SdPdfReadFile(HalFile&& f) : file(std::move(f)) { length = static_cast<uint32_t>(file.fileSize()); }

size_t SdPdfReadFile::readAt(uint32_t offset, void* buf, size_t len) {
  if (offset >= length) return 0;
  if (offset != cursor && !file.seekSet(offset)) return 0;
  const int got = file.read(buf, len);
  if (got <= 0) {
    cursor = 0xFFFFFFFF;  // unknown: seek next time
    return 0;
  }
  cursor = offset + static_cast<uint32_t>(got);
  return static_cast<size_t>(got);
}

bool SdPdfWriteFile::write(const void* buf, size_t len) {
  if (!file) return false;
  if (cursor != length && !file.seekSet(length)) return false;
  if (file.write(buf, len) != len) return false;
  length += static_cast<uint32_t>(len);
  cursor = length;
  return true;
}

bool SdPdfWriteFile::writeAt(uint32_t offset, const void* buf, size_t len) {
  if (!file || offset + len > length) return false;
  if (!file.seekSet(offset)) return false;
  if (file.write(buf, len) != len) return false;
  cursor = offset + static_cast<uint32_t>(len);
  return true;
}

bool SdPdfWriteFile::close() {
  if (!file) return true;
  file.flush();
  return file.close();
}

std::unique_ptr<SdPdfWriteFile> openPdfOutput(const char* path) {
  HalFile f = Storage.open(path, O_RDWR | O_CREAT | O_TRUNC);
  if (!f) {
    LOG_ERR("PDF", "Cannot create %s", path);
    return nullptr;
  }
  return makeUniqueNoThrow<SdPdfWriteFile>(std::move(f));
}

bool SdPdfScratchDir::prepare() {
  if (Storage.exists(dir.c_str())) Storage.removeDir(dir.c_str());
  return Storage.mkdir(dir.c_str());
}

void SdPdfScratchDir::clear() {
  if (Storage.exists(dir.c_str())) Storage.removeDir(dir.c_str());
}

std::unique_ptr<pdf::WritableFile> SdPdfScratchDir::create(const char* name) {
  return openPdfOutput(path(name).c_str());
}

std::unique_ptr<pdf::RandomAccessFile> SdPdfScratchDir::open(const char* name) {
  HalFile f;
  if (!Storage.openFileForRead("PDF", path(name), f)) return nullptr;
  return makeUniqueNoThrow<SdPdfReadFile>(std::move(f));
}

bool SdPdfScratchDir::exists(const char* name) { return Storage.exists(path(name).c_str()); }

void SdPdfScratchDir::remove(const char* name) { Storage.remove(path(name).c_str()); }
