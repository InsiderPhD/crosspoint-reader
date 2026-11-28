#pragma once

#include <Epub.h>

#include <cstdint>
#include <string>

// Progress reads and writes that are needed outside EpubReaderActivity itself.
//
// Screens that move the reader somewhere else while the reader is off-screen
// (nearby position sync, which silent-reboots back into the book) cannot hand a
// SyncResult back: the activity manager runs onExit() -- and therefore the
// reboot -- before the popped activity's result handler. They have to land the
// new position on the SD card themselves.
//
// progress.bin and progress.bin.bak are two slots overwritten in place in turn
// (ProgressRecord.h, CrossInk 2c0d70567e): the newest valid one is read, the
// older one written. Legacy 4/6-byte files from older firmware read as before.
namespace EpubReaderUtils {

struct Progress {
  int spineIndex = 0;
  int pageNumber = 0;
  // pageCount is the chapter's page count under the layout the position was saved with, 0 (or
  // hasPageCount false) when not known; the reader rescales the page when its count differs.
  int pageCount = 0;
  bool hasPageCount = false;
  // Visible-text offset of the saved page (ChapterHtmlSlimParser's codepoint counter), when
  // the writer recorded one. This firmware does not write it yet; a record that carries one
  // (CrossInk) is read correctly.
  uint32_t visibleTextOffset = 0;
  bool hasVisibleTextOffset = false;
};

// The newest valid position in `path` / `path.bak`. False when neither slot holds one.
bool loadProgressPath(const std::string& path, Progress& out, const char* moduleName = "ERS");
bool loadProgress(const Epub& epub, Progress& out, const char* moduleName = "ERS");

// Writes the position into the older slot (a no-op when the newest slot already holds it).
// pageCount 0 = not known yet (a position set from outside the reader). Record only: Recent
// Books is not touched.
bool writeProgress(const Epub& epub, int spineIndex, int pageNumber, int pageCount, const char* moduleName = "ERS");

// writeProgress for this book, then refreshes its Recent Books percentage.
// Returns false if the record could not be written.
bool saveProgress(Epub& epub, int spineIndex, int currentPage, int pageCount);

}  // namespace EpubReaderUtils
