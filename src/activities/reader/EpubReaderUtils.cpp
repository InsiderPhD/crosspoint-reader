#include "EpubReaderUtils.h"

#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>

#include "ProgressRecord.h"
#include "RecentBooksStore.h"
#include "util/InPlaceFileWrite.h"

namespace EpubReaderUtils {
namespace {

// One slot file decoded: the first 20 bytes on the stack, nothing allocated.
progress_record::Slot readSlot(const char* moduleName, const std::string& path) {
  // openFileForRead logs a missing file as an error; a missing slot is the normal case.
  if (!Storage.exists(path.c_str())) return {};
  FsFile file;
  if (!Storage.openFileForRead(moduleName, path, file)) return {};
  uint8_t data[progress_record::RECORD_BYTES] = {};
  const size_t size = file.fileSize();
  const size_t wanted = std::min(size, sizeof(data));
  const int n = file.read(data, wanted);
  file.close();
  if (n < 0 || static_cast<size_t>(n) != wanted) {
    LOG_ERR(moduleName, "Short read of %s", path.c_str());
    return {};
  }
  return progress_record::decode(data, size);
}

bool copyProgress(const progress_record::Slot& slot, Progress& out) {
  if (slot.kind == progress_record::SlotKind::Invalid) return false;
  const auto& f = slot.fields;
  out.spineIndex = f.spineIndex;
  // UINT16_MAX is the reader's in-memory "open the previous chapter on its last page" sentinel
  // and never valid resume state.
  out.pageNumber = f.pageNumber == UINT16_MAX ? 0 : f.pageNumber;
  out.pageCount = f.pageCount;
  out.hasPageCount = f.hasPageCount;
  out.visibleTextOffset = f.visibleTextOffset;
  out.hasVisibleTextOffset = f.hasVisibleTextOffset;
  return true;
}

}  // namespace

bool loadProgressPath(const std::string& path, Progress& out, const char* moduleName) {
  const auto primary = readSlot(moduleName, path);
  const auto backup = readSlot(moduleName, path + ".bak");
  const auto newest = progress_record::newest(primary, backup);
  return newest != progress_record::NONE && copyProgress(newest == progress_record::PRIMARY ? primary : backup, out);
}

bool loadProgress(const Epub& epub, Progress& out, const char* moduleName) {
  return loadProgressPath(epub.getCachePath() + "/progress.bin", out, moduleName);
}

bool writeProgress(const Epub& epub, const int spineIndex, const int pageNumber, const int pageCount,
                   const char* moduleName) {
  if (spineIndex < 0 || spineIndex > 0xFFFF || pageNumber < 0 || pageNumber > 0xFFFF || pageCount < 0 ||
      pageCount > 0xFFFF) {
    LOG_ERR(moduleName, "Progress values out of range: spine=%d page=%d count=%d", spineIndex, pageNumber, pageCount);
    return false;
  }
  const std::string path = epub.getCachePath() + "/progress.bin";
  const std::string backupPath = path + ".bak";
  const auto primary = readSlot(moduleName, path);
  const auto backup = readSlot(moduleName, backupPath);
  progress_record::Fields fields;
  fields.spineIndex = static_cast<uint16_t>(spineIndex);
  fields.pageNumber = static_cast<uint16_t>(pageNumber);
  fields.pageCount = static_cast<uint16_t>(pageCount);
  fields.hasPageCount = true;
  // The newest slot already says this: no card write (the reader debounces, but a resumed
  // page re-reported after a reopen lands here).
  const auto newest = progress_record::newest(primary, backup);
  if (newest != progress_record::NONE &&
      progress_record::sameFields(newest == progress_record::PRIMARY ? primary.fields : backup.fields, fields)) {
    return true;
  }
  uint8_t record[progress_record::RECORD_BYTES];
  progress_record::encode(fields, progress_record::nextSeq(primary, backup), record);
  const std::string& target = progress_record::target(primary, backup) == progress_record::PRIMARY ? path : backupPath;
  if (!writeFileInPlace(moduleName, target.c_str(), record, sizeof(record))) {
    LOG_ERR(moduleName, "Could not save progress!");
    return false;
  }
  LOG_DBG(moduleName, "Progress saved: Chapter %d, Page %d (%s)", spineIndex, pageNumber,
          target == path ? "primary" : "backup");
  return true;
}

bool saveProgress(Epub& epub, const int spineIndex, const int currentPage, const int pageCount) {
  const bool written = writeProgress(epub, spineIndex, currentPage, pageCount);

  const float chapterProgress =
      (pageCount > 0) ? static_cast<float>(currentPage) / static_cast<float>(pageCount) : 0.0f;
  // Updated and let go again: the reader never shows the list, and its ~4.5 KB are worth
  // more to the chapter layout than a re-read costs on the next Home.
  RECENT_BOOKS.updateProgress(epub.getPath(),
                              static_cast<int8_t>(epub.calculateProgress(spineIndex, chapterProgress) * 100.0f));
  RECENT_BOOKS.release();
  return written;
}

}  // namespace EpubReaderUtils
