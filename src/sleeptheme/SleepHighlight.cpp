#include "SleepHighlight.h"

#include <FsHelpers.h>
#include <Logging.h>
#include <esp_random.h>

#include <cstring>

#include "CrossPointState.h"
#include "RecentBooksStore.h"

namespace SleepHighlight {

namespace {

// Recents looked at past the open book: each costs an exists() and, when the
// book has clips, one header read.
constexpr size_t MAX_RECENTS_SCANNED = 10;

bool pickFromBook(const std::string& path, const RecentBook* recent, const uint32_t seed, Highlight& out) {
  // Clippings are only ever made in EPUBs (ClippingStore::loadForBook).
  if (path.empty() || !FsHelpers::hasEpubExtension(path)) return false;
  Clipping clip;
  std::string title;
  std::string author;
  if (!ClippingStore::pickRecentForFilePath(path, "epub", POOL_SIZE, seed, clip, title, author)) return false;
  // One flowing paragraph: the wrapper breaks on spaces only, and a newline or
  // tab between the clip's paragraphs would otherwise draw as a missing glyph.
  out.text.clear();
  out.text.reserve(clip.text.size());
  for (const char c : clip.text) {
    const bool space = c == ' ' || c == '\n' || c == '\r' || c == '\t';
    if (space && (out.text.empty() || out.text.back() == ' ')) continue;
    out.text.push_back(space ? ' ' : c);
  }
  while (!out.text.empty() && out.text.back() == ' ') out.text.pop_back();
  if (out.text.empty()) return false;
  // The store header holds what the reader knew when the clip was saved; an
  // upstream-imported file may have left it empty.
  out.bookTitle = !title.empty() ? std::move(title) : (recent ? recent->title : std::string());
  out.bookAuthor = !author.empty() ? std::move(author) : (recent ? recent->author : std::string());
  memcpy(out.chapterTitle, clip.chapterTitle, sizeof(out.chapterTitle));
  out.chapterTitle[sizeof(out.chapterTitle) - 1] = '\0';
  return true;
}

}  // namespace

bool pick(Highlight& out) {
  const uint32_t seed = esp_random();
  const std::string& openPath = APP_STATE.openEpubPath;
  const auto& books = RECENT_BOOKS.getBooks();

  const RecentBook* openRecent = nullptr;
  for (const auto& b : books) {
    if (b.path == openPath) {
      openRecent = &b;
      break;
    }
  }
  if (pickFromBook(openPath, openRecent, seed, out)) return true;

  for (size_t i = 0; i < books.size() && i < MAX_RECENTS_SCANNED; i++) {
    if (books[i].path == openPath || RecentBooksStore::isMissing(books[i])) continue;
    if (pickFromBook(books[i].path, &books[i], seed, out)) return true;
  }
  LOG_INF("STH", "No recent book has a highlight");
  return false;
}

}  // namespace SleepHighlight
