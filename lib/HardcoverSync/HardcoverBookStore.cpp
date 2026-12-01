#include "HardcoverBookStore.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <JsonText.h>
#include <Logging.h>
#include <MD5Builder.h>

#include <cstdio>
#include <cstring>

void HardcoverBookStore::buildSidecarPath(const char* epubPath, char* outPath, const size_t maxLen) {
  MD5Builder md5;
  md5.begin();
  md5.add(epubPath);
  md5.calculate();
  snprintf(outPath, maxLen, "/.crosspoint/hardcover_%s.json", md5.toString().c_str());
}

bool HardcoverBookStore::load(const char* epubPath, HardcoverBookLink& out) {
  out = HardcoverBookLink{};

  char sidecarPath[72];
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
    LOG_ERR("HCB", "Sidecar JSON parse error: %s", sidecarPath);
    return false;
  }

  out.bookId = doc["book_id"] | 0;
  out.editionId = doc["edition_id"] | 0;
  out.pages = doc["pages"] | 0;
  out.userBookId = doc["user_book_id"] | 0;
  out.readId = doc["read_id"] | 0;
  strlcpy(out.startedAt, doc["started_at"] | "", sizeof(out.startedAt));
  out.syncedPages = doc["synced_pages"] | -1;
  out.syncedPercent = doc["synced_percent"] | 0.0f;
  out.syncedThroughDay = doc["synced_day"] | 0u;
  out.finished = doc["finished"] | false;
  out.lastMissEpoch = doc["miss_at"] | 0u;
  out.verified = doc["link_ok"] | false;
  out.rating = doc["rating"] | 0;
  out.ratingPending = doc["rating_pending"] | false;
  out.ratingAsked = doc["rating_asked"] | false;
  return true;
}

bool HardcoverBookStore::save(const char* epubPath, const HardcoverBookLink& link) {
  char sidecarPath[72];
  buildSidecarPath(epubPath, sidecarPath, sizeof(sidecarPath));
  Storage.mkdir("/.crosspoint");

  JsonDocument doc;
  doc["book_id"] = link.bookId;
  doc["edition_id"] = link.editionId;
  doc["pages"] = link.pages;
  doc["user_book_id"] = link.userBookId;
  doc["read_id"] = link.readId;
  doc["started_at"] = link.startedAt;
  doc["synced_pages"] = link.syncedPages;
  doc["synced_percent"] = link.syncedPercent;
  doc["synced_day"] = link.syncedThroughDay;
  doc["finished"] = link.finished;
  doc["miss_at"] = link.lastMissEpoch;
  doc["link_ok"] = link.verified;
  doc["rating"] = link.rating;
  doc["rating_pending"] = link.ratingPending;
  doc["rating_asked"] = link.ratingAsked;

  String json;
  JsonText::write(doc, json);
  const bool ok = Storage.writeFile(sidecarPath, json);
  if (!ok) {
    LOG_ERR("HCB", "Failed to save sidecar: %s", sidecarPath);
  }
  return ok;
}

bool HardcoverBookStore::movePath(const char* oldEpubPath, const char* newEpubPath) {
  char oldSidecar[72];
  char newSidecar[72];
  buildSidecarPath(oldEpubPath, oldSidecar, sizeof(oldSidecar));
  buildSidecarPath(newEpubPath, newSidecar, sizeof(newSidecar));
  if (!Storage.exists(oldSidecar)) return true;
  // Anything already at the new key belongs to a book that is gone (the caller
  // checked the new file name was free), so it is replaced.
  if (Storage.exists(newSidecar)) Storage.remove(newSidecar);
  if (!Storage.rename(oldSidecar, newSidecar)) {
    LOG_ERR("HCB", "Failed to move sidecar %s -> %s", oldSidecar, newSidecar);
    return false;
  }
  return true;
}
