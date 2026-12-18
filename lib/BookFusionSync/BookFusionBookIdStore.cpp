#include "BookFusionBookIdStore.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <JsonText.h>
#include <Logging.h>
#include <MD5Builder.h>

#include <cstdio>
#include <cstring>

namespace {
constexpr char MOVED_BOOKS_PATH[] = "/.crosspoint/bookfusion_moved.json";
}

void BookFusionBookIdStore::buildSidecarPath(const char* epubPath, char* outPath, size_t maxLen) {
  MD5Builder md5;
  md5.begin();
  md5.add(epubPath);
  md5.calculate();

  // Result: /.crosspoint/bookfusion_<32hexchars>.json  (55 chars total)
  snprintf(outPath, maxLen, "/.crosspoint/bookfusion_%s.json", md5.toString().c_str());
}

uint32_t BookFusionBookIdStore::loadBookId(const char* epubPath) {
  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));

  if (!Storage.exists(sidecarPath)) {
    return 0;
  }

  String json = Storage.readFile(sidecarPath);
  if (json.isEmpty()) {
    return 0;
  }

  JsonDocument doc;
  if (JsonText::parse(doc, json) != DeserializationError::Ok) {
    LOG_ERR("BFS", "Sidecar JSON parse error: %s", sidecarPath);
    return 0;
  }

  const uint32_t bookId = doc["book_id"] | (uint32_t)0;
  LOG_DBG("BFS", "Loaded book_id=%lu for %s", (unsigned long)bookId, epubPath);
  return bookId;
}

bool BookFusionBookIdStore::loadLastSyncAt(const char* epubPath, char* out, size_t maxLen, bool* pushedByThisDevice) {
  if (out == nullptr || maxLen == 0) {
    return false;
  }
  out[0] = '\0';

  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));

  if (!Storage.exists(sidecarPath)) {
    return false;
  }

  String json = Storage.readFile(sidecarPath);
  if (json.isEmpty()) {
    return false;
  }

  JsonDocument doc;
  if (JsonText::parse(doc, json) != DeserializationError::Ok) {
    LOG_ERR("BFS", "Sidecar JSON parse error: %s", sidecarPath);
    return false;
  }

  const char* lastSyncAt = doc["last_sync_at"] | "";
  if (lastSyncAt[0] == '\0') {
    return false;
  }

  strlcpy(out, lastSyncAt, maxLen);
  if (pushedByThisDevice != nullptr) {
    *pushedByThisDevice = doc["last_sync_pushed"] | false;
  }
  return true;
}

bool BookFusionBookIdStore::loadLastSyncedPosition(const char* epubPath, BookFusionStoredPosition& out) {
  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));

  if (!Storage.exists(sidecarPath)) {
    return false;
  }

  String json = Storage.readFile(sidecarPath);
  if (json.isEmpty()) {
    return false;
  }

  JsonDocument doc;
  if (JsonText::parse(doc, json) != DeserializationError::Ok) {
    LOG_ERR("BFS", "Sidecar JSON parse error: %s", sidecarPath);
    return false;
  }

  if (doc["last_sync_chapter_index"].isNull() || doc["last_sync_page_position_in_book"].isNull()) {
    return false;
  }

  out.percentage = doc["last_sync_percentage"] | 0.0f;
  out.chapterIndex = doc["last_sync_chapter_index"] | 0;
  out.pagePositionInBook = doc["last_sync_page_position_in_book"] | 0.0f;
  out.pageNumber = doc["last_sync_page_number"] | -1;
  out.totalPages = doc["last_sync_total_pages"] | 0;
  return true;
}

bool BookFusionBookIdStore::hasBookId(const char* epubPath) {
  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));
  return Storage.exists(sidecarPath);
}

bool BookFusionBookIdStore::saveBookId(const char* epubPath, uint32_t bookId) {
  if (bookId == 0) {
    LOG_ERR("BFS", "Refusing to save book_id=0 for %s", epubPath);
    return false;
  }

  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));

  Storage.mkdir("/.crosspoint");

  JsonDocument doc;
  if (Storage.exists(sidecarPath)) {
    String existing = Storage.readFile(sidecarPath);
    if (!existing.isEmpty()) {
      JsonText::parse(doc, existing);
    }
  }
  doc["book_id"] = bookId;

  String json;
  JsonText::write(doc, json);

  const bool ok = Storage.writeFile(sidecarPath, json);
  if (ok) {
    LOG_DBG("BFS", "Saved book_id=%lu for %s", (unsigned long)bookId, epubPath);
  } else {
    LOG_ERR("BFS", "Failed to save sidecar: %s", sidecarPath);
  }
  return ok;
}

bool BookFusionBookIdStore::link(const char* epubPath, const uint32_t bookId, const char* coverUrl) {
  if (bookId == 0) {
    LOG_ERR("BFS", "Refusing to link book_id=0 to %s", epubPath);
    return false;
  }

  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));
  Storage.mkdir("/.crosspoint");

  JsonDocument doc;  // fresh: nothing carried over from a previous link
  doc["book_id"] = bookId;
  if (coverUrl != nullptr && coverUrl[0] != '\0') doc["cover_url"] = coverUrl;
  String json;
  JsonText::write(doc, json);
  if (!Storage.writeFile(sidecarPath, json)) {
    LOG_ERR("BFS", "Failed to write link sidecar: %s", sidecarPath);
    return false;
  }
  if (!saveMovedPath(bookId, epubPath)) {
    LOG_ERR("BFS", "Failed to record linked book_id=%lu", static_cast<unsigned long>(bookId));
  }
  LOG_INF("BFS", "Linked %s to book_id=%lu", epubPath, static_cast<unsigned long>(bookId));
  return true;
}

bool BookFusionBookIdStore::unlink(const char* epubPath) {
  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));
  if (!Storage.exists(sidecarPath)) return true;
  if (!Storage.remove(sidecarPath)) {
    LOG_ERR("BFS", "Failed to remove link sidecar: %s", sidecarPath);
    return false;
  }
  LOG_INF("BFS", "Unlinked %s", epubPath);
  return true;
}

bool BookFusionBookIdStore::loadCoverUrl(const char* epubPath, char* out, const size_t maxLen) {
  if (out == nullptr || maxLen == 0) return false;
  out[0] = '\0';

  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));
  if (!Storage.exists(sidecarPath)) return false;

  String json = Storage.readFile(sidecarPath);
  if (json.isEmpty()) return false;

  JsonDocument doc;
  if (JsonText::parse(doc, json) != DeserializationError::Ok) {
    LOG_ERR("BFS", "Sidecar JSON parse error: %s", sidecarPath);
    return false;
  }
  const char* url = doc["cover_url"] | "";
  if (url[0] == '\0') return false;
  strlcpy(out, url, maxLen);
  return true;
}

bool BookFusionBookIdStore::saveCoverUrl(const char* epubPath, const char* coverUrl) {
  if (coverUrl == nullptr || coverUrl[0] == '\0') return false;

  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));

  Storage.mkdir("/.crosspoint");

  JsonDocument doc;
  if (Storage.exists(sidecarPath)) {
    String existing = Storage.readFile(sidecarPath);
    if (!existing.isEmpty()) {
      JsonText::parse(doc, existing);
    }
  }
  const char* current = doc["cover_url"] | "";
  if (strcmp(current, coverUrl) == 0) return true;  // unchanged: no SD write
  doc["cover_url"] = coverUrl;

  String json;
  JsonText::write(doc, json);

  const bool ok = Storage.writeFile(sidecarPath, json);
  if (!ok) LOG_ERR("BFS", "Failed to save cover_url: %s", sidecarPath);
  return ok;
}

bool BookFusionBookIdStore::loadOpenDeclinedAt(const char* epubPath, char* out, const size_t maxLen) {
  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));
  if (!Storage.exists(sidecarPath)) return false;
  String json = Storage.readFile(sidecarPath);
  if (json.isEmpty()) return false;
  JsonDocument doc;
  if (JsonText::parse(doc, json) != DeserializationError::Ok) {
    LOG_ERR("BFS", "Sidecar JSON parse error: %s", sidecarPath);
    return false;
  }
  const char* declinedAt = doc["open_declined_at"] | "";
  if (declinedAt[0] == '\0') return false;
  strlcpy(out, declinedAt, maxLen);
  return true;
}

bool BookFusionBookIdStore::saveOpenDeclinedAt(const char* epubPath, const char* updatedAt) {
  if (updatedAt == nullptr || updatedAt[0] == '\0') return false;
  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));
  Storage.mkdir("/.crosspoint");
  JsonDocument doc;
  if (Storage.exists(sidecarPath)) {
    String existing = Storage.readFile(sidecarPath);
    if (!existing.isEmpty()) JsonText::parse(doc, existing);
  }
  doc["open_declined_at"] = updatedAt;
  String json;
  JsonText::write(doc, json);
  const bool ok = Storage.writeFile(sidecarPath, json);
  if (!ok) LOG_ERR("BFS", "Failed to save open_declined_at sidecar: %s", sidecarPath);
  return ok;
}

bool BookFusionBookIdStore::saveLastSyncAt(const char* epubPath, const char* updatedAt, const bool pushedByThisDevice) {
  if (updatedAt == nullptr || updatedAt[0] == '\0') {
    return false;
  }

  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));

  Storage.mkdir("/.crosspoint");

  JsonDocument doc;
  if (Storage.exists(sidecarPath)) {
    String existing = Storage.readFile(sidecarPath);
    if (!existing.isEmpty()) {
      JsonText::parse(doc, existing);
    }
  }
  doc["last_sync_at"] = updatedAt;
  doc["last_sync_pushed"] = pushedByThisDevice;

  String json;
  JsonText::write(doc, json);

  const bool ok = Storage.writeFile(sidecarPath, json);
  if (ok) {
    LOG_DBG("BFS", "Saved last_sync_at=%s for %s", updatedAt, epubPath);
  } else {
    LOG_ERR("BFS", "Failed to save last_sync_at sidecar: %s", sidecarPath);
  }
  return ok;
}

uint64_t BookFusionBookIdStore::loadLastSyncedReadingMs(const char* epubPath) {
  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));
  if (!Storage.exists(sidecarPath)) return 0;
  String json = Storage.readFile(sidecarPath);
  if (json.isEmpty()) return 0;
  JsonDocument doc;
  if (JsonText::parse(doc, json) != DeserializationError::Ok) return 0;
  const uint32_t syncedSeconds = doc["synced_reading_s"] | (uint32_t)0;
  return static_cast<uint64_t>(syncedSeconds) * 1000u;
}

bool BookFusionBookIdStore::saveLastSyncedReadingMs(const char* epubPath, const uint64_t totalReadingMs) {
  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));
  Storage.mkdir("/.crosspoint");
  JsonDocument doc;
  if (Storage.exists(sidecarPath)) {
    String existing = Storage.readFile(sidecarPath);
    if (!existing.isEmpty()) JsonText::parse(doc, existing);
  }
  doc["synced_reading_s"] = static_cast<uint32_t>(totalReadingMs / 1000u);
  String json;
  JsonText::write(doc, json);
  const bool ok = Storage.writeFile(sidecarPath, json);
  if (ok) {
    LOG_DBG("BFS", "Saved synced_reading_s=%lu for %s", static_cast<unsigned long>(totalReadingMs / 1000u), epubPath);
  } else {
    LOG_ERR("BFS", "Failed to save synced_reading_s sidecar: %s", sidecarPath);
  }
  return ok;
}

bool BookFusionBookIdStore::saveLastSyncedPosition(const char* epubPath, const BookFusionStoredPosition& position) {
  char sidecarPath[64];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));

  Storage.mkdir("/.crosspoint");

  JsonDocument doc;
  if (Storage.exists(sidecarPath)) {
    String existing = Storage.readFile(sidecarPath);
    if (!existing.isEmpty()) {
      JsonText::parse(doc, existing);
    }
  }
  doc["last_sync_percentage"] = position.percentage;
  doc["last_sync_chapter_index"] = position.chapterIndex;
  doc["last_sync_page_position_in_book"] = position.pagePositionInBook;
  doc["last_sync_page_number"] = position.pageNumber;
  doc["last_sync_total_pages"] = position.totalPages;

  String json;
  JsonText::write(doc, json);

  const bool ok = Storage.writeFile(sidecarPath, json);
  if (ok) {
    LOG_DBG("BFS", "Saved last synced position: %.2f%%, chapter %d", position.percentage, position.chapterIndex);
  } else {
    LOG_ERR("BFS", "Failed to save last synced position sidecar: %s", sidecarPath);
  }
  return ok;
}

bool BookFusionBookIdStore::movePath(const char* oldEpubPath, const char* newEpubPath) {
  char oldSidecar[64];
  char newSidecar[64];
  buildSidecarPath(oldEpubPath, oldSidecar, sizeof(oldSidecar));
  buildSidecarPath(newEpubPath, newSidecar, sizeof(newSidecar));
  if (!Storage.exists(oldSidecar)) return true;
  // Anything already at the new key belongs to a book that is gone (the caller
  // checked the new file name was free), so it is replaced.
  if (Storage.exists(newSidecar)) Storage.remove(newSidecar);
  if (!Storage.rename(oldSidecar, newSidecar)) {
    LOG_ERR("BFS", "Failed to move sidecar %s -> %s", oldSidecar, newSidecar);
    return false;
  }
  // The BookFusion browser looks a book up by the file name it would download
  // it under. Record where this one went so it is still found by its id.
  const uint32_t bookId = loadBookId(newEpubPath);
  if (bookId != 0 && !saveMovedPath(bookId, newEpubPath)) {
    LOG_ERR("BFS", "Failed to record moved book_id=%lu", static_cast<unsigned long>(bookId));
  }
  return true;
}

bool BookFusionBookIdStore::saveMovedPath(const uint32_t bookId, const char* epubPath) {
  JsonDocument doc;
  if (Storage.exists(MOVED_BOOKS_PATH)) {
    String existing = Storage.readFile(MOVED_BOOKS_PATH);
    // A corrupt list is started again rather than kept: it is only a hint.
    if (!existing.isEmpty() && JsonText::parse(doc, existing) != DeserializationError::Ok) doc.clear();
  }
  char key[12];
  snprintf(key, sizeof(key), "%lu", static_cast<unsigned long>(bookId));
  doc[key] = epubPath;

  String json;
  JsonText::write(doc, json);
  return Storage.writeFile(MOVED_BOOKS_PATH, json);
}

bool BookFusionBookIdStore::loadMovedPath(const uint32_t bookId, std::string& outPath) {
  outPath.clear();
  if (bookId == 0 || !Storage.exists(MOVED_BOOKS_PATH)) return false;
  String json = Storage.readFile(MOVED_BOOKS_PATH);
  if (json.isEmpty()) return false;

  JsonDocument doc;
  if (JsonText::parse(doc, json) != DeserializationError::Ok) {
    LOG_ERR("BFS", "Moved-book list parse error");
    return false;
  }
  char key[12];
  snprintf(key, sizeof(key), "%lu", static_cast<unsigned long>(bookId));
  const char* path = doc[key] | "";
  if (path[0] == '\0') return false;
  outPath = path;
  return true;
}
