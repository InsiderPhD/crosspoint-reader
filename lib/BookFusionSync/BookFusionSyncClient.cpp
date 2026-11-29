#include "BookFusionSyncClient.h"

#include <ArduinoJson.h>
#include <JsonText.h>
#include <Logging.h>
#include <Memory.h>
#include <SecureHttpClient.h>
#include <Stream.h>
#include <Utf8.h>
#include <esp_task_wdt.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "BookFusionTokenStore.h"
#include "StreamingJsonParser.h"

namespace {
// Growable response-body collector for JSON endpoints.
struct ResponseBuffer {
  char* data = nullptr;
  int len = 0;
  int capacity = 0;

  ~ResponseBuffer() { free(data); }

  bool ensure(int size) {
    if (size <= capacity) return true;
    char* newData = (char*)realloc(data, size);
    if (!newData) return false;
    data = newData;
    capacity = size;
    return true;
  }

  // Append a body chunk, growing geometrically (realloc-per-chunk would
  // fragment the heap). Keeps data null-terminated for the JSON parsers.
  bool append(const uint8_t* src, size_t n) {
    if (n == 0) return true;
    const int needed = len + static_cast<int>(n) + 1;
    if (needed > capacity) {
      int newCap = capacity > 0 ? capacity * 2 : 512;
      while (newCap < needed) newCap *= 2;
      if (!ensure(newCap)) return false;
    }
    memcpy(data + len, src, n);
    len += static_cast<int>(n);
    data[len] = '\0';
    return true;
  }
};

// One shared connection for the whole session: BookFusion flows issue several
// requests to the same host back-to-back (get/set progress, paged search), and
// each fresh TLS handshake is both slow and the most memory-hungry moment in
// the flow. setReuse keeps the socket alive between requests until
// closeConnection().
//
// Transport is freeink::SecureHttpClient (wolfSSL, TLS 1.3) with setInsecure()
// — the project's historical trust model (encrypted, server not
// authenticated). This replaced Arduino HTTPClient/WiFiClientSecure, whose
// precompiled mbedTLS fixes the record buffers at 16KB in + 16KB out (two
// large CONTIGUOUS blocks) and spikes further on X509/RSA bignum work — the
// documented X3 sync OOM. SecureClient pins the TLS 1.3 key_share to X25519
// (fixed 32-byte field math, no bignum temporaries), so the handshake fits a
// fragmented heap without borrowing the framebuffer.
freeink::SecureHttpClient* g_client = nullptr;

bool acquireClient() {
  if (g_client) return true;
  g_client = new freeink::SecureHttpClient();
  if (!g_client) return false;
  g_client->setInsecure();
  g_client->setReuse(true);
  g_client->setTimeout(15000);  // ms: connect + response read
  return true;
}

void dropConnection() {
  // ~SecureHttpClient ends the kept-alive connection.
  delete g_client;
  g_client = nullptr;
}

// Perform one request on the shared connection.
// Returns the HTTP status code, or a negative value on transport/sink failure.
int performRequest(const char* url, const char* method, const char* contentType, const String* body,
                   ResponseBuffer* respBuf, Stream* respStream, int* totalCountOut, bool authenticated) {
  if (!acquireClient()) {
    LOG_ERR("BFS", "HTTP client init failed");
    return -1;
  }

  LOG_DBG("BFS", "HTTPS %s %s (heap: %u, max alloc: %u)", method, url, (unsigned)ESP.getFreeHeap(),
          (unsigned)ESP.getMaxAllocHeap());

  if (!g_client->begin(url)) {
    LOG_ERR("BFS", "HTTP begin failed (bad URL)");
    dropConnection();
    return -1;
  }
  g_client->addHeader("Accept", BookFusionSyncClient::API_ACCEPT);
  if (authenticated) {
    const std::string bearer = "Bearer " + BF_TOKEN_STORE.getToken();
    g_client->addHeader("Authorization", bearer);
  }
  if (contentType) {
    g_client->addHeader("Content-Type", contentType);
  }

  // The body streams through this sink as it arrives; getStatus() is already
  // valid when it runs (headers are parsed before the body is read).
  // - respStream: only a 200 body reaches the caller's stream; error bodies
  //   are drained so the connection stays reusable.
  // - respBuf: buffered regardless of status — pollForToken parses the JSON
  //   error body of a 400 (OAuth authorization_pending).
  bool sinkError = false;
  const freeink::SecureHttpClient::DataCallback onData = [&](const uint8_t* data, size_t len) {
    esp_task_wdt_reset();  // book downloads are network-bound; feed the loop WDT per chunk
    if (respStream != nullptr) {
      if (g_client->getStatus() != 200) return true;  // drain error body
      if (respStream->write(data, len) != len) {
        sinkError = true;
        return false;
      }
      return true;
    }
    if (respBuf != nullptr) {
      if (!respBuf->append(data, len)) {
        LOG_ERR("BFS", "Response buffer allocation failed (%d + %u bytes)", respBuf->len, (unsigned)len);
        sinkError = true;
        return false;
      }
      return true;
    }
    return true;  // no sink: drain
  };

  const int httpCode = g_client->sendRequest(method, body ? reinterpret_cast<const uint8_t*>(body->c_str()) : nullptr,
                                             body ? body->length() : 0, onData);

  if (httpCode < 0) {
    // wolfSSL has no lastError() equivalent; heap + max-alloc distinguish a
    // memory failure (contiguous ceiling exhausted) from a network one.
    LOG_ERR("BFS", "HTTP request failed: %d (heap: %u, maxalloc: %u)", httpCode, (unsigned)ESP.getFreeHeap(),
            (unsigned)ESP.getMaxAllocHeap());
    dropConnection();
    return -1;
  }

  if (totalCountOut) {
    const std::string totalHeader = g_client->getHeader("Total-Count");
    *totalCountOut = totalHeader.empty() ? 0 : atoi(totalHeader.c_str());
  }

  // SecureHttpClient keeps the socket open for reuse when the response was
  // cleanly framed; an aborted/truncated body already closed it.
  if (sinkError) {
    return -2;
  }
  return httpCode;
}

bool keyEquals(const char* key, size_t len, const char* expected) {
  return strlen(expected) == len && memcmp(key, expected, len) == 0;
}

void safeCopyToken(char* dst, size_t dstSize, const char* src, size_t srcLen) {
  if (dstSize == 0) return;
  const size_t n = (srcLen < dstSize - 1) ? srcLen : dstSize - 1;
  memcpy(dst, src, n);
  dst[n] = '\0';
}

void safeAppendToken(char* dst, size_t dstSize, const char* src, size_t srcLen) {
  if (dstSize == 0 || srcLen == 0) return;
  const size_t used = strlen(dst);
  if (used >= dstSize - 1) return;
  const size_t available = dstSize - 1 - used;
  const size_t n = (srcLen < available) ? srcLen : available;
  memcpy(dst + used, src, n);
  dst[used + n] = '\0';
}

void appendAuthor(BookFusionBook& book, const char* name, size_t len) {
  if (len == 0) return;
  if (book.authors[0] != '\0') {
    safeAppendToken(book.authors, sizeof(book.authors), ", ", 2);
  }
  safeAppendToken(book.authors, sizeof(book.authors), name, len);
}

// Append one value to a ", "-joined fixed buffer (used for categories / bookshelves
// / lists). Overflow is truncated by safeAppendToken.
void appendJoined(char* buf, size_t size, const char* value, size_t len) {
  if (len == 0) return;
  if (buf[0] != '\0') {
    safeAppendToken(buf, size, ", ", 2);
  }
  safeAppendToken(buf, size, value, len);
}

void readBookFusionPosition(JsonDocument& doc, BookFusionPosition& out) {
  out.percentage = doc["percentage"] | 0.0f;
  out.chapterIndex = doc["chapter_index"] | 0;
  out.pagePositionInBook = doc["page_position_in_book"] | 0.0f;
  strlcpy(out.updatedAt, doc["updated_at"] | "", sizeof(out.updatedAt));
}

// Counts the entries of a JSON list response as it streams past, buffering
// nothing: a book's highlights echo their whole quote text and HTML, so the
// body can run to tens of KB. The list is either the root array or the first
// array inside a wrapper object; an entry is an object opened directly in it.
class JsonListCounterStream final : public Stream {
 public:
  int count() const { return count_; }

  size_t write(uint8_t byte) override { return write(&byte, 1); }

  size_t write(const uint8_t* buffer, size_t size) override {
    for (size_t i = 0; i < size; ++i) feed(static_cast<char>(buffer[i]));
    return size;
  }

  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}

 private:
  void feed(const char c) {
    if (inString_) {
      if (escaped_) {
        escaped_ = false;
      } else if (c == '\\') {
        escaped_ = true;
      } else if (c == '"') {
        inString_ = false;
      }
      return;
    }
    switch (c) {
      case '"':
        inString_ = true;
        break;
      case '[':
        ++depth_;
        if (listDepth_ == 0) listDepth_ = depth_;  // the first array is the list
        break;
      case '{':
        ++depth_;
        if (listDepth_ != 0 && depth_ == listDepth_ + 1) ++count_;
        break;
      case ']':
      case '}':
        // Leaving the list closes it for good: later arrays are not entries.
        if (c == ']' && depth_ == listDepth_) listDepth_ = -1;
        --depth_;
        break;
      default:
        break;
    }
  }

  int depth_ = 0;
  int listDepth_ = 0;  // 0 = list not seen yet, -1 = list finished
  int count_ = 0;
  bool inString_ = false;
  bool escaped_ = false;
};

// Copy a string token into a fixed buffer, cutting on a UTF-8 boundary.
void safeCopyUtf8Token(char* dst, size_t dstSize, const char* src, size_t srcLen) {
  safeCopyToken(dst, dstSize, src, srcLen);
  const int len = static_cast<int>(strlen(dst));
  dst[utf8SafeTruncateBuffer(dst, len)] = '\0';
}

// Streams a highlight list entry by entry: a book's highlights echo their whole
// quote text and HTML, so the body can run to tens of KB and never lives in the
// heap at once. The list is the root array or the first array inside a wrapper
// object; an entry is an object opened directly in it. Inside an entry only the
// keys the device keeps are read; nested objects (privacy) are skipped and the
// first chapter_path string is the chapter title. One record (~600 bytes) plus
// the parser's token buffer live in this object, so it is heap-allocated.
class BookFusionHighlightListStream final : public Stream {
 public:
  using Callback = void (*)(void* ctx, const BookFusionRemoteHighlight& h);

  BookFusionHighlightListStream(Callback callback, void* ctx)
      : callback_(callback),
        ctx_(ctx),
        parser_(JsonCallbacks{this, sOnKey, sOnString, sOnNumber, sOnBool, sOnNull, sOnObjectStart, sOnObjectEnd,
                              sOnArrayStart, sOnArrayEnd, sOnString}) {}

  size_t write(uint8_t byte) override { return write(&byte, 1); }

  size_t write(const uint8_t* buffer, size_t size) override {
    bytesRead_ += size;
    parser_.feed(reinterpret_cast<const char*>(buffer), size);
    return size;
  }

  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}

  int count() const { return count_; }
  size_t bytesRead() const { return bytesRead_; }
  bool ok() const { return bytesRead_ > 0 && listClosed_ && depth_ == 0 && !parser_.hasError(); }

 private:
  enum class LastKey : uint8_t {
    NONE,
    ID,
    CHAPTER_INDEX,
    START_OFFSET,
    END_OFFSET,
    POSITION,
    ADDED_AT,
    QUOTE,
    CHAPTER_PATH
  };

  static void sOnKey(void* ctx, const char* key, size_t len) {
    static_cast<BookFusionHighlightListStream*>(ctx)->onKey(key, len);
  }
  static void sOnString(void* ctx, const char* value, size_t len) {
    static_cast<BookFusionHighlightListStream*>(ctx)->onString(value, len);
  }
  static void sOnNumber(void* ctx, const char* value, size_t len) {
    static_cast<BookFusionHighlightListStream*>(ctx)->onNumber(value, len);
  }
  static void sOnBool(void* ctx, bool /*value*/) {
    static_cast<BookFusionHighlightListStream*>(ctx)->lastKey_ = LastKey::NONE;
  }
  static void sOnNull(void* ctx) { static_cast<BookFusionHighlightListStream*>(ctx)->lastKey_ = LastKey::NONE; }
  static void sOnObjectStart(void* ctx) { static_cast<BookFusionHighlightListStream*>(ctx)->onObjectStart(); }
  static void sOnObjectEnd(void* ctx) { static_cast<BookFusionHighlightListStream*>(ctx)->onObjectEnd(); }
  static void sOnArrayStart(void* ctx) { static_cast<BookFusionHighlightListStream*>(ctx)->onArrayStart(); }
  static void sOnArrayEnd(void* ctx) { static_cast<BookFusionHighlightListStream*>(ctx)->onArrayEnd(); }

  bool atEntryKeys() const { return inEntry_ && depth_ == entryDepth_; }

  void onKey(const char* key, size_t len) {
    lastKey_ = LastKey::NONE;
    if (!atEntryKeys()) return;
    if (keyEquals(key, len, "id")) {
      lastKey_ = LastKey::ID;
    } else if (keyEquals(key, len, "chapter_index")) {
      lastKey_ = LastKey::CHAPTER_INDEX;
    } else if (keyEquals(key, len, "start_offset")) {
      lastKey_ = LastKey::START_OFFSET;
    } else if (keyEquals(key, len, "end_offset")) {
      lastKey_ = LastKey::END_OFFSET;
    } else if (keyEquals(key, len, "position_percentage")) {
      lastKey_ = LastKey::POSITION;
    } else if (keyEquals(key, len, "added_at")) {
      lastKey_ = LastKey::ADDED_AT;
    } else if (keyEquals(key, len, "quote_text")) {
      lastKey_ = LastKey::QUOTE;
    } else if (keyEquals(key, len, "chapter_path")) {
      lastKey_ = LastKey::CHAPTER_PATH;
    }
  }

  void onString(const char* value, size_t len) {
    switch (lastKey_) {
      case LastKey::ADDED_AT:
        safeCopyToken(current_.addedAt, sizeof(current_.addedAt), value, len);
        break;
      case LastKey::QUOTE:
        safeCopyUtf8Token(current_.quoteText, sizeof(current_.quoteText), value, len);
        break;
      case LastKey::ID:
        current_.id = static_cast<uint32_t>(strtoul(value, nullptr, 10));
        break;
      default:
        if (inChapterPath_ && depth_ == chapterPathDepth_ && current_.chapterTitle[0] == '\0') {
          safeCopyUtf8Token(current_.chapterTitle, sizeof(current_.chapterTitle), value, len);
        }
        break;
    }
    lastKey_ = LastKey::NONE;
  }

  void onNumber(const char* value, size_t /*len*/) {
    switch (lastKey_) {
      case LastKey::ID:
        current_.id = static_cast<uint32_t>(strtoul(value, nullptr, 10));
        break;
      case LastKey::CHAPTER_INDEX:
        current_.chapterIndex = atoi(value);
        break;
      case LastKey::START_OFFSET:
        current_.startOffset = static_cast<uint32_t>(strtoul(value, nullptr, 10));
        startSeen_ = true;
        break;
      case LastKey::END_OFFSET:
        current_.endOffset = static_cast<uint32_t>(strtoul(value, nullptr, 10));
        endSeen_ = true;
        break;
      case LastKey::POSITION:
        current_.positionPercentage = static_cast<float>(atof(value));
        break;
      default:
        break;
    }
    lastKey_ = LastKey::NONE;
  }

  void onObjectStart() {
    if (listDepth_ > 0 && !listClosed_ && depth_ == listDepth_ && !inEntry_) {
      inEntry_ = true;
      entryDepth_ = depth_ + 1;
      current_ = BookFusionRemoteHighlight{};
      startSeen_ = false;
      endSeen_ = false;
    }
    ++depth_;
    lastKey_ = LastKey::NONE;
  }

  void onObjectEnd() {
    if (inEntry_ && depth_ == entryDepth_) {
      inEntry_ = false;
      entryDepth_ = 0;
      if (current_.id != 0) {
        current_.hasOffsets = startSeen_ && endSeen_ && current_.endOffset > current_.startOffset;
        callback_(ctx_, current_);
        ++count_;
      }
    }
    if (depth_ > 0) --depth_;
    lastKey_ = LastKey::NONE;
  }

  void onArrayStart() {
    if (listDepth_ == 0 && !listClosed_) {
      listDepth_ = depth_ + 1;  // the first array is the list
    } else if (atEntryKeys() && lastKey_ == LastKey::CHAPTER_PATH) {
      inChapterPath_ = true;
      chapterPathDepth_ = depth_ + 1;
    }
    ++depth_;
    lastKey_ = LastKey::NONE;
  }

  void onArrayEnd() {
    if (inChapterPath_ && depth_ == chapterPathDepth_) {
      inChapterPath_ = false;
      chapterPathDepth_ = 0;
    } else if (listDepth_ > 0 && depth_ == listDepth_) {
      listClosed_ = true;  // later arrays in a wrapper object are not entries
    }
    if (depth_ > 0) --depth_;
    lastKey_ = LastKey::NONE;
  }

  Callback callback_;
  void* ctx_;
  StreamingJsonParser parser_;
  BookFusionRemoteHighlight current_{};
  LastKey lastKey_ = LastKey::NONE;
  int depth_ = 0;
  int listDepth_ = 0;
  int entryDepth_ = 0;
  int chapterPathDepth_ = 0;
  bool listClosed_ = false;
  bool inEntry_ = false;
  bool inChapterPath_ = false;
  bool startSeen_ = false;
  bool endSeen_ = false;
  int count_ = 0;
  size_t bytesRead_ = 0;
};

class BookFusionSearchJsonStream final : public Stream {
 public:
  BookFusionSearchJsonStream(BookFusionSearchResult& out, int page)
      : out_(out),
        parser_(JsonCallbacks{this, sOnKey, sOnString, sOnNumber, sOnBool, sOnNull, sOnObjectStart, sOnObjectEnd,
                              sOnArrayStart, sOnArrayEnd}) {
    out_.count = 0;
    out_.currentPage = page;
    out_.hasMore = false;
  }

  size_t write(uint8_t byte) override { return write(&byte, 1); }

  size_t write(const uint8_t* buffer, size_t size) override {
    bytesRead_ += size;
    parser_.feed(reinterpret_cast<const char*>(buffer), size);
    return size;
  }

  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }

  size_t bytesRead() const { return bytesRead_; }
  bool empty() const { return bytesRead_ == 0; }
  bool ok() const { return bytesRead_ > 0 && rootArraySeen_ && rootArrayClosed_ && depth_ == 0 && !parser_.hasError(); }

 private:
  enum class LastKey : uint8_t {
    NONE,
    ID,
    TITLE,
    FORMAT,
    DOWNLOAD_SIZE,
    COVER,
    COVER_URL,
    AUTHORS,
    AUTHOR_NAME,
    CATEGORIES,
    BOOKSHELVES,
    LISTS,
    LIST_ITEM_NAME,
  };

  // Which of the three organisational arrays we're currently inside.
  enum class ListField : uint8_t { NONE, CATEGORIES, BOOKSHELVES, LISTS };

  static void sOnKey(void* ctx, const char* key, size_t len) {
    static_cast<BookFusionSearchJsonStream*>(ctx)->onKey(key, len);
  }

  static void sOnString(void* ctx, const char* value, size_t len) {
    static_cast<BookFusionSearchJsonStream*>(ctx)->onString(value, len);
  }

  static void sOnNumber(void* ctx, const char* value, size_t len) {
    static_cast<BookFusionSearchJsonStream*>(ctx)->onNumber(value, len);
  }

  static void sOnBool(void* ctx, bool /*value*/) {
    static_cast<BookFusionSearchJsonStream*>(ctx)->lastKey_ = LastKey::NONE;
  }

  static void sOnNull(void* ctx) { static_cast<BookFusionSearchJsonStream*>(ctx)->lastKey_ = LastKey::NONE; }

  static void sOnObjectStart(void* ctx) { static_cast<BookFusionSearchJsonStream*>(ctx)->onObjectStart(); }

  static void sOnObjectEnd(void* ctx) { static_cast<BookFusionSearchJsonStream*>(ctx)->onObjectEnd(); }

  static void sOnArrayStart(void* ctx) { static_cast<BookFusionSearchJsonStream*>(ctx)->onArrayStart(); }

  static void sOnArrayEnd(void* ctx) { static_cast<BookFusionSearchJsonStream*>(ctx)->onArrayEnd(); }

  void onKey(const char* key, size_t len) {
    lastKey_ = LastKey::NONE;

    if (inBook_ && depth_ == bookDepth_) {
      if (keyEquals(key, len, "id")) {
        lastKey_ = LastKey::ID;
      } else if (keyEquals(key, len, "title")) {
        lastKey_ = LastKey::TITLE;
      } else if (keyEquals(key, len, "format")) {
        lastKey_ = LastKey::FORMAT;
      } else if (keyEquals(key, len, "download_size")) {
        lastKey_ = LastKey::DOWNLOAD_SIZE;
      } else if (keyEquals(key, len, "cover")) {
        lastKey_ = LastKey::COVER;
      } else if (keyEquals(key, len, "authors")) {
        lastKey_ = LastKey::AUTHORS;
      } else if (keyEquals(key, len, "categories")) {
        lastKey_ = LastKey::CATEGORIES;
      } else if (keyEquals(key, len, "bookshelves")) {
        lastKey_ = LastKey::BOOKSHELVES;
      } else if (keyEquals(key, len, "lists")) {
        lastKey_ = LastKey::LISTS;
      }
    } else if (inCover_ && depth_ == coverDepth_ && keyEquals(key, len, "url")) {
      lastKey_ = LastKey::COVER_URL;
    } else if (inAuthor_ && depth_ == authorDepth_ && keyEquals(key, len, "name")) {
      lastKey_ = LastKey::AUTHOR_NAME;
    } else if (inListItem_ && depth_ == listItemDepth_ &&
               (keyEquals(key, len, "name") || keyEquals(key, len, "title"))) {
      lastKey_ = LastKey::LIST_ITEM_NAME;
    }
  }

  void onString(const char* value, size_t len) {
    switch (lastKey_) {
      case LastKey::ID:
        currentBook_.id = static_cast<uint32_t>(strtoul(value, nullptr, 10));
        break;
      case LastKey::TITLE:
        safeCopyToken(currentBook_.title, sizeof(currentBook_.title), value, len);
        break;
      case LastKey::FORMAT:
        safeCopyToken(currentBook_.format, sizeof(currentBook_.format), value, len);
        break;
      case LastKey::COVER_URL:
        safeCopyToken(currentBook_.coverUrl, sizeof(currentBook_.coverUrl), value, len);
        break;
      case LastKey::AUTHOR_NAME:
        appendAuthor(currentBook_, value, len);
        break;
      case LastKey::LIST_ITEM_NAME:
        appendToCurrentList(value, len);
        break;
      default:
        // Direct string element inside one of the organisational arrays
        // (i.e. ["a","b"] rather than [{"name":"a"}]).
        if (inList_ && !inListItem_ && depth_ == listDepth_) {
          appendToCurrentList(value, len);
        }
        break;
    }
    lastKey_ = LastKey::NONE;
  }

  void onNumber(const char* value, size_t /*len*/) {
    if (lastKey_ == LastKey::ID) {
      currentBook_.id = static_cast<uint32_t>(strtoul(value, nullptr, 10));
    } else if (lastKey_ == LastKey::DOWNLOAD_SIZE) {
      // Top-level book download_size only — the onKey guard (inBook_ && bookDepth_)
      // never matches the nested formats[].download_size, so this is the primary
      // format's size, consistent with the singular `format` field used elsewhere.
      currentBook_.downloadSize = static_cast<uint32_t>(strtoul(value, nullptr, 10));
    }
    lastKey_ = LastKey::NONE;
  }

  void onObjectStart() {
    if (rootArraySeen_ && !inBook_ && depth_ == 1) {
      beginBook(depth_ + 1);
    } else if (inBook_ && lastKey_ == LastKey::COVER && depth_ == bookDepth_) {
      inCover_ = true;
      coverDepth_ = depth_ + 1;
    } else if (inAuthors_ && depth_ == authorsDepth_) {
      inAuthor_ = true;
      authorDepth_ = depth_ + 1;
    } else if (inList_ && !inListItem_ && depth_ == listDepth_) {
      inListItem_ = true;
      listItemDepth_ = depth_ + 1;
    }
    ++depth_;
    lastKey_ = LastKey::NONE;
  }

  void onObjectEnd() {
    if (inAuthor_ && depth_ == authorDepth_) {
      inAuthor_ = false;
      authorDepth_ = 0;
    } else if (inCover_ && depth_ == coverDepth_) {
      inCover_ = false;
      coverDepth_ = 0;
    } else if (inListItem_ && depth_ == listItemDepth_) {
      inListItem_ = false;
      listItemDepth_ = 0;
    } else if (inBook_ && depth_ == bookDepth_) {
      commitBook();
      inBook_ = false;
      bookDepth_ = 0;
    }
    if (depth_ > 0) --depth_;
    lastKey_ = LastKey::NONE;
  }

  void onArrayStart() {
    if (depth_ == 0) {
      rootArraySeen_ = true;
    } else if (inBook_ && lastKey_ == LastKey::AUTHORS && depth_ == bookDepth_) {
      inAuthors_ = true;
      authorsDepth_ = depth_ + 1;
    } else if (inBook_ && depth_ == bookDepth_ &&
               (lastKey_ == LastKey::CATEGORIES || lastKey_ == LastKey::BOOKSHELVES || lastKey_ == LastKey::LISTS)) {
      inList_ = true;
      listDepth_ = depth_ + 1;
      currentList_ = (lastKey_ == LastKey::CATEGORIES)    ? ListField::CATEGORIES
                     : (lastKey_ == LastKey::BOOKSHELVES) ? ListField::BOOKSHELVES
                                                          : ListField::LISTS;
    }
    ++depth_;
    lastKey_ = LastKey::NONE;
  }

  void onArrayEnd() {
    if (inAuthors_ && depth_ == authorsDepth_) {
      inAuthors_ = false;
      authorsDepth_ = 0;
    } else if (inList_ && depth_ == listDepth_) {
      inList_ = false;
      listDepth_ = 0;
      currentList_ = ListField::NONE;
    }
    if (rootArraySeen_ && depth_ == 1) {
      rootArrayClosed_ = true;
    }
    if (depth_ > 0) --depth_;
    lastKey_ = LastKey::NONE;
  }

  void appendToCurrentList(const char* value, size_t len) {
    switch (currentList_) {
      case ListField::CATEGORIES:
        appendJoined(currentBook_.categories, sizeof(currentBook_.categories), value, len);
        break;
      case ListField::BOOKSHELVES:
        appendJoined(currentBook_.bookshelves, sizeof(currentBook_.bookshelves), value, len);
        break;
      case ListField::LISTS:
        appendJoined(currentBook_.lists, sizeof(currentBook_.lists), value, len);
        break;
      default:
        break;
    }
  }

  void beginBook(uint8_t bookDepth) {
    currentBook_ = BookFusionBook{};
    safeCopyToken(currentBook_.title, sizeof(currentBook_.title), "Untitled", 8);
    safeCopyToken(currentBook_.format, sizeof(currentBook_.format), "epub", 4);
    bookDepth_ = bookDepth;
    inBook_ = true;
  }

  void commitBook() {
    if (currentBook_.id == 0) return;
    if (out_.count >= BookFusionSearchResult::MAX_BOOKS) {
      out_.hasMore = true;
      return;
    }
    out_.books[out_.count++] = currentBook_;
  }

  BookFusionSearchResult& out_;
  StreamingJsonParser parser_;
  BookFusionBook currentBook_;
  LastKey lastKey_ = LastKey::NONE;
  size_t bytesRead_ = 0;
  uint8_t depth_ = 0;
  uint8_t bookDepth_ = 0;
  uint8_t coverDepth_ = 0;
  uint8_t authorsDepth_ = 0;
  uint8_t authorDepth_ = 0;
  uint8_t listDepth_ = 0;
  uint8_t listItemDepth_ = 0;
  bool rootArraySeen_ = false;
  bool rootArrayClosed_ = false;
  bool inBook_ = false;
  bool inCover_ = false;
  bool inAuthors_ = false;
  bool inAuthor_ = false;
  bool inList_ = false;
  bool inListItem_ = false;
  ListField currentList_ = ListField::NONE;
};

class BookFusionBookshelfJsonStream final : public Stream {
 public:
  // Doesn't reset out.count — callers manage it so we can accumulate across
  // pages when searchBookshelves iterates the paginated endpoint.
  explicit BookFusionBookshelfJsonStream(BookFusionBookshelfList& out)
      : out_(out),
        parser_(JsonCallbacks{this, sOnKey, sOnString, sOnNumber, sOnBool, sOnNull, sOnObjectStart, sOnObjectEnd,
                              sOnArrayStart, sOnArrayEnd}) {}

  size_t write(uint8_t byte) override { return write(&byte, 1); }

  size_t write(const uint8_t* buffer, size_t size) override {
    bytesRead_ += size;
    parser_.feed(reinterpret_cast<const char*>(buffer), size);
    return size;
  }

  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }

  size_t bytesRead() const { return bytesRead_; }
  bool capped() const { return capped_; }
  bool empty() const { return bytesRead_ == 0; }
  bool ok() const { return bytesRead_ > 0 && rootArraySeen_ && rootArrayClosed_ && depth_ == 0 && !parser_.hasError(); }

 private:
  enum class LastKey : uint8_t {
    NONE,
    ID,
    NAME,
  };

  static void sOnKey(void* ctx, const char* key, size_t len) {
    static_cast<BookFusionBookshelfJsonStream*>(ctx)->onKey(key, len);
  }

  static void sOnString(void* ctx, const char* value, size_t len) {
    static_cast<BookFusionBookshelfJsonStream*>(ctx)->onString(value, len);
  }

  static void sOnNumber(void* ctx, const char* value, size_t len) {
    static_cast<BookFusionBookshelfJsonStream*>(ctx)->onNumber(value, len);
  }

  static void sOnBool(void* ctx, bool /*value*/) {
    static_cast<BookFusionBookshelfJsonStream*>(ctx)->lastKey_ = LastKey::NONE;
  }

  static void sOnNull(void* ctx) { static_cast<BookFusionBookshelfJsonStream*>(ctx)->lastKey_ = LastKey::NONE; }

  static void sOnObjectStart(void* ctx) { static_cast<BookFusionBookshelfJsonStream*>(ctx)->onObjectStart(); }

  static void sOnObjectEnd(void* ctx) { static_cast<BookFusionBookshelfJsonStream*>(ctx)->onObjectEnd(); }

  static void sOnArrayStart(void* ctx) { static_cast<BookFusionBookshelfJsonStream*>(ctx)->onArrayStart(); }

  static void sOnArrayEnd(void* ctx) { static_cast<BookFusionBookshelfJsonStream*>(ctx)->onArrayEnd(); }

  void onKey(const char* key, size_t len) {
    lastKey_ = LastKey::NONE;

    if (inShelf_ && depth_ == shelfDepth_) {
      if (keyEquals(key, len, "id")) {
        lastKey_ = LastKey::ID;
      } else if (keyEquals(key, len, "name")) {
        lastKey_ = LastKey::NAME;
      }
    }
  }

  void onString(const char* value, size_t len) {
    if (lastKey_ == LastKey::ID) {
      currentShelf_.id = static_cast<uint32_t>(strtoul(value, nullptr, 10));
    } else if (lastKey_ == LastKey::NAME) {
      safeCopyToken(currentShelf_.name, sizeof(currentShelf_.name), value, len);
    }
    lastKey_ = LastKey::NONE;
  }

  void onNumber(const char* value, size_t /*len*/) {
    if (lastKey_ == LastKey::ID) {
      currentShelf_.id = static_cast<uint32_t>(strtoul(value, nullptr, 10));
    }
    lastKey_ = LastKey::NONE;
  }

  void onObjectStart() {
    if (rootArraySeen_ && !inShelf_ && depth_ == 1) {
      currentShelf_ = BookFusionBookshelf{};
      safeCopyToken(currentShelf_.name, sizeof(currentShelf_.name), "Unnamed", 7);
      shelfDepth_ = depth_ + 1;
      inShelf_ = true;
    }
    ++depth_;
    lastKey_ = LastKey::NONE;
  }

  void onObjectEnd() {
    if (inShelf_ && depth_ == shelfDepth_) {
      commitShelf();
      inShelf_ = false;
      shelfDepth_ = 0;
    }
    if (depth_ > 0) --depth_;
    lastKey_ = LastKey::NONE;
  }

  void onArrayStart() {
    if (depth_ == 0) {
      rootArraySeen_ = true;
    }
    ++depth_;
    lastKey_ = LastKey::NONE;
  }

  void onArrayEnd() {
    if (rootArraySeen_ && depth_ == 1) {
      rootArrayClosed_ = true;
    }
    if (depth_ > 0) --depth_;
    lastKey_ = LastKey::NONE;
  }

  void commitShelf() {
    if (currentShelf_.id == 0) return;
    if (out_.count >= BookFusionBookshelfList::MAX_SHELVES) {
      capped_ = true;
      return;
    }
    out_.shelves[out_.count++] = currentShelf_;
  }

  BookFusionBookshelfList& out_;
  StreamingJsonParser parser_;
  BookFusionBookshelf currentShelf_;
  LastKey lastKey_ = LastKey::NONE;
  size_t bytesRead_ = 0;
  uint8_t depth_ = 0;
  uint8_t shelfDepth_ = 0;
  bool rootArraySeen_ = false;
  bool rootArrayClosed_ = false;
  bool inShelf_ = false;
  bool capped_ = false;
};
}  // namespace

// --- Device Code Auth ---

BookFusionSyncClient::Error BookFusionSyncClient::requestDeviceCode(BookFusionDeviceCodeResponse& out) {
  char url[128];
  snprintf(url, sizeof(url), "%s/api/user/auth/device", BASE_URL);
  LOG_DBG("BFS", "Requesting device code: %s", url);

  JsonDocument body;
  body["client_id"] = CLIENT_ID;
  String bodyStr;
  JsonText::write(body, bodyStr);

  ResponseBuffer resp;
  const int httpCode = performRequest(url, "POST", "application/json", &bodyStr, &resp, nullptr, nullptr, false);

  LOG_DBG("BFS", "requestDeviceCode response: %d", httpCode);

  if (httpCode < 0) {
    return NETWORK_ERROR;
  }
  if (httpCode != 200) {
    return SERVER_ERROR;
  }

  JsonDocument doc;
  if (!resp.data || JsonText::parseInPlace(doc, resp.data) != DeserializationError::Ok) {
    LOG_ERR("BFS", "requestDeviceCode JSON parse error");
    return JSON_ERROR;
  }

  strlcpy(out.deviceCode, doc["device_code"] | "", sizeof(out.deviceCode));
  strlcpy(out.userCode, doc["user_code"] | "", sizeof(out.userCode));
  strlcpy(out.verificationUri, doc["verification_uri"] | "", sizeof(out.verificationUri));
  out.interval = doc["interval"] | 5;
  out.expiresIn = doc["expires_in"] | 600;

  LOG_DBG("BFS", "Device code received: user_code=%s, interval=%ds, expires_in=%ds", out.userCode, out.interval,
          out.expiresIn);
  return OK;
}

BookFusionSyncClient::Error BookFusionSyncClient::pollForToken(const char* deviceCode, char* outToken,
                                                               size_t tokenMaxLen) {
  char url[128];
  snprintf(url, sizeof(url), "%s/api/user/auth/token", BASE_URL);

  JsonDocument body;
  body["grant_type"] = DEVICE_CODE_GRANT_TYPE;
  body["client_id"] = CLIENT_ID;
  body["device_code"] = deviceCode;
  String bodyStr;
  JsonText::write(body, bodyStr);

  ResponseBuffer resp;
  const int httpCode = performRequest(url, "POST", "application/json", &bodyStr, &resp, nullptr, nullptr, false);

  LOG_DBG("BFS", "pollForToken response: %d", httpCode);

  if (httpCode < 0) {
    return NETWORK_ERROR;
  }

  JsonDocument doc;
  if (!resp.data || JsonText::parseInPlace(doc, resp.data) != DeserializationError::Ok) {
    LOG_ERR("BFS", "pollForToken JSON parse error");
    return JSON_ERROR;
  }

  if (httpCode == 200) {
    const char* token = doc["access_token"] | "";
    if (token[0] == '\0') {
      return JSON_ERROR;
    }
    strlcpy(outToken, token, tokenMaxLen);
    LOG_DBG("BFS", "Token received");
    return OK;
  }

  // Map OAuth error codes
  const char* errCode = doc["error"] | "";
  LOG_DBG("BFS", "pollForToken error: %s", errCode);

  if (strcmp(errCode, "authorization_pending") == 0) return PENDING;
  if (strcmp(errCode, "slow_down") == 0) return SLOW_DOWN;
  if (strcmp(errCode, "expired_token") == 0) return EXPIRED;
  if (strcmp(errCode, "access_denied") == 0) return DENIED;
  // BookFusion returns "invalid_grant" (HTTP 400) while authorization is still
  // pending — non-standard, but the official Lua plugin keeps polling on any
  // unrecognised error, so we do the same.
  if (strcmp(errCode, "invalid_grant") == 0) return PENDING;

  return SERVER_ERROR;
}

// --- Progress ---

BookFusionSyncClient::Error BookFusionSyncClient::getProgress(uint32_t bookId, BookFusionPosition& out) {
  if (!BF_TOKEN_STORE.hasToken()) {
    return NO_TOKEN;
  }

  char url[128];
  snprintf(url, sizeof(url), "%s/api/user/books/%lu/reading_position", BASE_URL, (unsigned long)bookId);
  LOG_DBG("BFS", "getProgress: %s", url);

  ResponseBuffer resp;
  const int httpCode = performRequest(url, "GET", nullptr, nullptr, &resp, nullptr, nullptr, true);

  if (httpCode == 200) {
    JsonDocument doc;
    if (!resp.data || JsonText::parseInPlace(doc, resp.data) != DeserializationError::Ok) {
      LOG_ERR("BFS", "getProgress JSON parse error");
      return JSON_ERROR;
    }

    readBookFusionPosition(doc, out);

    LOG_DBG("BFS", "Remote progress: %.2f%%, chapter %d, updated_at=%s", out.percentage, out.chapterIndex,
            out.updatedAt);
    return OK;
  }

  LOG_DBG("BFS", "getProgress response: %d", httpCode);

  if (httpCode == 404) return NOT_FOUND;
  if (httpCode == 401) return AUTH_FAILED;
  if (httpCode < 0) return NETWORK_ERROR;
  return SERVER_ERROR;
}

BookFusionSyncClient::Error BookFusionSyncClient::setProgress(uint32_t bookId, const BookFusionPosition& pos,
                                                              BookFusionPosition* out) {
  if (!BF_TOKEN_STORE.hasToken()) {
    return NO_TOKEN;
  }

  char url[128];
  snprintf(url, sizeof(url), "%s/api/user/books/%lu/reading_position", BASE_URL, (unsigned long)bookId);
  LOG_DBG("BFS", "setProgress: %s (%.2f%%)", url, pos.percentage);

  JsonDocument body;
  body["percentage"] = pos.percentage;
  body["chapter_index"] = pos.chapterIndex;
  body["page_position_in_book"] = pos.pagePositionInBook;
  String bodyStr;
  JsonText::write(body, bodyStr);

  ResponseBuffer resp;
  const int httpCode = performRequest(url, "POST", "application/json", &bodyStr, &resp, nullptr, nullptr, true);

  LOG_DBG("BFS", "setProgress response: %d", httpCode);

  if (httpCode == 200 || httpCode == 201) {
    if (out != nullptr && resp.data != nullptr) {
      JsonDocument doc;
      if (JsonText::parseInPlace(doc, resp.data) == DeserializationError::Ok) {
        readBookFusionPosition(doc, *out);
      } else {
        LOG_DBG("BFS", "setProgress response JSON parse skipped");
      }
    }
    return OK;
  }
  if (httpCode == 401) return AUTH_FAILED;
  if (httpCode < 0) return NETWORK_ERROR;
  return SERVER_ERROR;
}

// --- Library Browse & Download ---

BookFusionSyncClient::Error BookFusionSyncClient::searchBooks(int page, BookFusionSearchResult& out, const char* list,
                                                              const char* sort, uint32_t bookshelfId,
                                                              const char* query) {
  if (!BF_TOKEN_STORE.hasToken()) return NO_TOKEN;

  char url[128];
  snprintf(url, sizeof(url), "%s/api/user/books/search", BASE_URL);

  // Keep one visible page in memory. The response body itself is streamed
  // through BookFusionSearchJsonStream, so we never allocate the raw JSON.
  static constexpr int BOOKS_PER_PAGE = BookFusionSearchResult::MAX_BOOKS;

  JsonDocument reqBody;
  reqBody["page"] = page;
  // Ask the server for exactly BOOKS_PER_PAGE. The previous `+1` trick (request
  // one extra book to detect hasMore from overflow) meant the server then
  // paginated in groups of `per_page+1`, so every page boundary lost one book
  // and totals that landed badly on the modulo produced an empty final page.
  // Now that we have the Total-Count response header we derive hasMore from
  // totalCount instead, and pages align cleanly with the server.
  reqBody["per_page"] = BOOKS_PER_PAGE;
  reqBody["sort"] = (sort != nullptr) ? sort : "added_at-desc";
  if (list != nullptr) {
    reqBody["list"] = list;
  }
  if (bookshelfId != 0) {
    reqBody["bookshelf_id"] = bookshelfId;
  }
  // Free-text search, sent alongside (not instead of) any list/shelf filter.
  // Omitted when empty rather than sent as `query: ""` — the KOReader plugin
  // guards it the same way (bf_browser.lua loadNextBookPage), and an empty
  // filter has no defined meaning in the API we can rely on.
  if (query != nullptr && query[0] != '\0') {
    reqBody["query"] = query;
  }
  String bodyStr;
  JsonText::write(reqBody, bodyStr);

  // The response body streams through BookFusionSearchJsonStream during the
  // request; BookFusion's `Total-Count` header (total books across all pages)
  // is captured by the shared event handler.
  BookFusionSearchJsonStream responseStream(out, page);
  int totalCount = 0;
  const int httpCode =
      performRequest(url, "POST", "application/json", &bodyStr, nullptr, &responseStream, &totalCount, true);
  LOG_DBG("BFS", "searchBooks page=%d response: %d", page, httpCode);

  out.totalCount = totalCount;

  if (httpCode == 401) {
    return AUTH_FAILED;
  }
  if (httpCode == -2) {
    LOG_ERR("BFS", "searchBooks body stream error");
    return NETWORK_ERROR;
  }
  if (httpCode < 0) {
    return NETWORK_ERROR;
  }
  if (httpCode != 200) {
    return SERVER_ERROR;
  }
  if (responseStream.empty()) {
    LOG_ERR("BFS", "searchBooks response body empty");
    return JSON_ERROR;
  }
  if (!responseStream.ok()) {
    LOG_ERR("BFS", "searchBooks streaming JSON parse error after %zu bytes", responseStream.bytesRead());
    return JSON_ERROR;
  }

  // Authoritative hasMore: derived from Total-Count when present (the common
  // case — confirmed via empirical header dump). Falls back to "we got a full
  // page" only if the header is missing, since with per_page=BOOKS_PER_PAGE
  // the server no longer hands us a sentinel overflow book to detect.
  if (out.totalCount > 0) {
    out.hasMore = page * BOOKS_PER_PAGE < out.totalCount;
  } else {
    out.hasMore = out.count == BOOKS_PER_PAGE;
  }

  LOG_DBG("BFS", "searchBooks: %d books on page %d (total=%d, hasMore=%d), streamed=%zu bytes", out.count, page,
          out.totalCount, out.hasMore, responseStream.bytesRead());
  return OK;
}

BookFusionSyncClient::Error BookFusionSyncClient::getDownloadUrl(uint32_t bookId, char* outUrl, size_t maxLen) {
  if (!BF_TOKEN_STORE.hasToken()) return NO_TOKEN;

  char url[128];
  snprintf(url, sizeof(url), "%s/api/user/books/%lu/download", BASE_URL, static_cast<unsigned long>(bookId));

  const String emptyBody = "{}";
  ResponseBuffer resp;
  const int httpCode = performRequest(url, "POST", "application/json", &emptyBody, &resp, nullptr, nullptr, true);

  LOG_DBG("BFS", "getDownloadUrl book=%lu response: %d", static_cast<unsigned long>(bookId), httpCode);

  if (httpCode < 0) return NETWORK_ERROR;
  if (httpCode == 401) return AUTH_FAILED;
  if (httpCode == 403 || httpCode == 404) return NOT_FOUND;
  if (httpCode != 200) return SERVER_ERROR;

  JsonDocument doc;
  if (!resp.data || JsonText::parseInPlace(doc, resp.data) != DeserializationError::Ok) {
    LOG_ERR("BFS", "getDownloadUrl JSON parse error");
    return JSON_ERROR;
  }

  const char* dlUrl = doc["url"] | "";
  if (dlUrl[0] == '\0') {
    LOG_ERR("BFS", "getDownloadUrl: missing url field");
    return JSON_ERROR;
  }

  strlcpy(outUrl, dlUrl, maxLen);
  LOG_DBG("BFS", "getDownloadUrl: ok");
  return OK;
}

BookFusionSyncClient::Error BookFusionSyncClient::searchBookshelves(BookFusionBookshelfList& out) {
  if (!BF_TOKEN_STORE.hasToken()) return NO_TOKEN;
  out.count = 0;

  // Server-side pagination — walk pages until we've fetched everything or
  // filled the local cap. Total-Count is read from the first response and
  // used as a hard bound; the per-page fall-through (short page = last page)
  // handles servers that ever omit the header. Pagination matches the books
  // endpoint pattern (Rails Kaminari/pagy convention).
  static constexpr int SHELVES_PER_PAGE = 32;
  static constexpr int MAX_PAGES = 8;  // safety: ≤8 requests ≈ 256 shelves of API hit
  int totalCount = 0;

  for (int page = 1; page <= MAX_PAGES; ++page) {
    if (out.count >= BookFusionBookshelfList::MAX_SHELVES) {
      LOG_DBG("BFS", "searchBookshelves: local cap (%d) reached after page %d", out.count, page - 1);
      break;
    }

    char url[128];
    snprintf(url, sizeof(url), "%s/api/user/bookshelves/search", BASE_URL);

    JsonDocument reqBody;
    reqBody["page"] = page;
    reqBody["per_page"] = SHELVES_PER_PAGE;
    String bodyStr;
    JsonText::write(reqBody, bodyStr);

    const int countBeforePage = out.count;
    BookFusionBookshelfJsonStream responseStream(out);
    int pageTotalCount = 0;
    const int httpCode =
        performRequest(url, "POST", "application/json", &bodyStr, nullptr, &responseStream, &pageTotalCount, true);
    LOG_DBG("BFS", "searchBookshelves page=%d response: %d", page, httpCode);

    if (httpCode == 401) {
      return AUTH_FAILED;
    }
    if (httpCode == -2) {
      LOG_ERR("BFS", "searchBookshelves body stream error");
      return NETWORK_ERROR;
    }
    if (httpCode < 0) {
      return NETWORK_ERROR;
    }
    if (httpCode != 200) {
      return SERVER_ERROR;
    }

    if (page == 1) {
      totalCount = pageTotalCount;
    }
    if (responseStream.empty()) {
      LOG_ERR("BFS", "searchBookshelves response body empty");
      return JSON_ERROR;
    }
    if (!responseStream.ok()) {
      LOG_ERR("BFS", "searchBookshelves streaming JSON parse error after %zu bytes", responseStream.bytesRead());
      return JSON_ERROR;
    }

    const int pageCount = out.count - countBeforePage;
    LOG_DBG("BFS", "searchBookshelves: page %d added %d shelves (total now %d, server total=%d)", page, pageCount,
            out.count, totalCount);

    if (pageCount == 0) break;                                           // empty response — defensive
    if (pageCount < SHELVES_PER_PAGE) break;                             // short page = last page
    if (totalCount > 0 && page * SHELVES_PER_PAGE >= totalCount) break;  // header says we're done
    if (responseStream.capped()) break;                                  // stream hit MAX_SHELVES mid-page
  }

  if (totalCount > 0 && out.count < totalCount) {
    LOG_DBG("BFS", "searchBookshelves: capped at %d / %d shelves; extras dropped", out.count, totalCount);
  }
  LOG_DBG("BFS", "searchBookshelves: loaded %d shelves", out.count);
  return OK;
}

BookFusionSyncClient::Error BookFusionSyncClient::trackReadingTime(const uint32_t bookId,
                                                                   const uint32_t durationSeconds,
                                                                   const char* loggedAtUtcIso) {
  if (!BF_TOKEN_STORE.hasToken()) return NO_TOKEN;

  char url[128];
  snprintf(url, sizeof(url), "%s/api/user/reading/track", BASE_URL);
  LOG_DBG("BFS", "trackReadingTime: book=%lu duration=%lus logged_at=%s", (unsigned long)bookId,
          (unsigned long)durationSeconds, loggedAtUtcIso);

  JsonDocument body;
  JsonArray records = body["records"].to<JsonArray>();
  JsonObject record = records.add<JsonObject>();
  record["book_id"] = bookId;
  record["duration"] = durationSeconds;
  record["logged_at"] = loggedAtUtcIso;
  record["online"] = true;
  record["foreground"] = true;

  String bodyStr;
  JsonText::write(body, bodyStr);

  const int httpCode = performRequest(url, "POST", "application/json", &bodyStr, nullptr, nullptr, nullptr, true);

  LOG_DBG("BFS", "trackReadingTime response: %d", httpCode);

  if (httpCode == 200 || httpCode == 201) return OK;
  if (httpCode == 401) return AUTH_FAILED;
  if (httpCode < 0) return NETWORK_ERROR;
  return SERVER_ERROR;
}

BookFusionSyncClient::Error BookFusionSyncClient::createBookmark(const uint32_t bookId,
                                                                 const BookFusionBookmark& bookmark, uint32_t* outId) {
  if (!BF_TOKEN_STORE.hasToken()) return NO_TOKEN;
  if (outId) *outId = 0;

  char url[128];
  snprintf(url, sizeof(url), "%s/api/v2/library/books/%lu/bookmarks", BASE_URL, (unsigned long)bookId);

  // Same JSON shape the web reader posts.
  JsonDocument body;
  body["title"] = (bookmark.title != nullptr) ? bookmark.title : "";
  body["chapter_index"] = bookmark.chapterIndex;
  body["page_position_in_chapter"] = bookmark.pagePositionInChapter;
  body["page_position_in_book"] = bookmark.pagePositionInBook;
  String bodyStr;
  JsonText::write(body, bodyStr);

  ResponseBuffer resp;
  const int httpCode = performRequest(url, "POST", "application/json", &bodyStr, &resp, nullptr, nullptr, true);
  LOG_INF("BFS", "createBookmark book=%lu chapter=%d response: %d", (unsigned long)bookId, bookmark.chapterIndex,
          httpCode);

  if (httpCode < 0) return NETWORK_ERROR;
  if (httpCode == 401) return AUTH_FAILED;
  if (httpCode != 200 && httpCode != 201) return SERVER_ERROR;

  // Only the id matters; a response without one still counts as created.
  if (outId && resp.data) {
    JsonDocument filter;
    filter["id"] = true;
    JsonDocument doc;
    if (JsonText::parseInPlace(doc, resp.data, DeserializationOption::Filter(filter)) == DeserializationError::Ok) {
      *outId = doc["id"] | 0u;
    }
  }
  return OK;
}

BookFusionSyncClient::Error BookFusionSyncClient::countBookmarks(const uint32_t bookId, int* outCount) {
  if (!BF_TOKEN_STORE.hasToken()) return NO_TOKEN;
  if (outCount == nullptr) return JSON_ERROR;

  char url[128];
  snprintf(url, sizeof(url), "%s/api/v2/library/books/%lu/bookmarks", BASE_URL, (unsigned long)bookId);

  JsonListCounterStream counter;
  int totalHeader = 0;
  const int httpCode = performRequest(url, "GET", nullptr, nullptr, nullptr, &counter, &totalHeader, true);
  LOG_INF("BFS", "countBookmarks book=%lu response: %d (%d listed)", (unsigned long)bookId, httpCode, counter.count());

  if (httpCode < 0) return NETWORK_ERROR;
  if (httpCode == 401) return AUTH_FAILED;
  if (httpCode == 404) return NOT_FOUND;
  if (httpCode != 200) return SERVER_ERROR;
  // A paged list reports the full size in Total-Count; trust the larger.
  *outCount = totalHeader > counter.count() ? totalHeader : counter.count();
  return OK;
}

BookFusionSyncClient::Error BookFusionSyncClient::countHighlights(const uint32_t bookId, int* outCount) {
  if (!BF_TOKEN_STORE.hasToken()) return NO_TOKEN;
  if (outCount == nullptr) return JSON_ERROR;

  char url[128];
  snprintf(url, sizeof(url), "%s/api/user/highlights/search", BASE_URL);

  JsonDocument body;
  body["book_id"] = bookId;
  String bodyStr;
  JsonText::write(body, bodyStr);

  JsonListCounterStream counter;
  int totalHeader = 0;
  const int httpCode = performRequest(url, "POST", "application/json", &bodyStr, nullptr, &counter, &totalHeader, true);
  LOG_INF("BFS", "countHighlights book=%lu response: %d (%d listed)", (unsigned long)bookId, httpCode, counter.count());

  if (httpCode < 0) return NETWORK_ERROR;
  if (httpCode == 401) return AUTH_FAILED;
  if (httpCode != 200) return SERVER_ERROR;
  *outCount = totalHeader > counter.count() ? totalHeader : counter.count();
  return OK;
}

BookFusionSyncClient::Error BookFusionSyncClient::createHighlight(const BookFusionHighlight& highlight,
                                                                  uint32_t* outId) {
  if (!BF_TOKEN_STORE.hasToken()) return NO_TOKEN;
  if (highlight.quoteText == nullptr || highlight.quoteText[0] == '\0') return JSON_ERROR;

  char url[128];
  snprintf(url, sizeof(url), "%s/api/user/highlights", BASE_URL);

  // Same JSON shape the KOReader plugin posts (bf_sync.lua annotationToHighlight)
  // plus chapter_path / position_percentage from the web reader. The server
  // accepts a highlight without offsets, but then can't place it in the book.
  JsonDocument body;
  body["book_id"] = highlight.bookId;
  body["chapter_index"] = highlight.chapterIndex;
  body["quote_text"] = highlight.quoteText;
  body["position_percentage"] = highlight.positionPercentage;
  body["color"] = highlight.color;
  if (highlight.hasOffsets) {
    body["start_offset"] = highlight.startOffset;
    body["end_offset"] = highlight.endOffset;
  }
  if (highlight.chapterTitle != nullptr && highlight.chapterTitle[0] != '\0') {
    body["chapter_title"] = highlight.chapterTitle;
    body["chapter_path"].to<JsonArray>().add(highlight.chapterTitle);
  }
  String bodyStr;
  JsonText::write(body, bodyStr);

  ResponseBuffer resp;
  const int httpCode = performRequest(url, "POST", "application/json", &bodyStr, &resp, nullptr, nullptr, true);
  LOG_DBG("BFS", "createHighlight book=%lu response: %d", (unsigned long)highlight.bookId, httpCode);

  if (httpCode < 0) return NETWORK_ERROR;
  if (httpCode == 401) return AUTH_FAILED;
  if (httpCode != 200 && httpCode != 201) return SERVER_ERROR;

  // The response echoes the whole highlight (quote text, html, urls); only the
  // id matters, so filter everything else out of the parse.
  JsonDocument filter;
  filter["id"] = true;
  JsonDocument doc;
  if (!resp.data ||
      JsonText::parseInPlace(doc, resp.data, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
    LOG_ERR("BFS", "createHighlight JSON parse error");
    return JSON_ERROR;
  }
  const uint32_t id = doc["id"] | 0u;
  if (id == 0) {
    LOG_ERR("BFS", "createHighlight: missing id");
    return JSON_ERROR;
  }
  LOG_INF("BFS", "createHighlight: created id=%lu (chapter %d, %.1f%%, offsets %s %lu-%lu)", (unsigned long)id,
          highlight.chapterIndex, highlight.positionPercentage, highlight.hasOffsets ? "yes" : "no",
          (unsigned long)highlight.startOffset, (unsigned long)highlight.endOffset);
  if (outId) *outId = id;
  return OK;
}

BookFusionSyncClient::Error BookFusionSyncClient::deleteHighlight(const uint32_t highlightId) {
  if (!BF_TOKEN_STORE.hasToken()) return NO_TOKEN;

  char url[128];
  snprintf(url, sizeof(url), "%s/api/user/highlights/%lu", BASE_URL, (unsigned long)highlightId);
  const int httpCode = performRequest(url, "DELETE", nullptr, nullptr, nullptr, nullptr, nullptr, true);
  LOG_DBG("BFS", "deleteHighlight id=%lu response: %d", (unsigned long)highlightId, httpCode);

  if (httpCode == 200 || httpCode == 204 || httpCode == 404) return OK;
  if (httpCode == 401) return AUTH_FAILED;
  if (httpCode < 0) return NETWORK_ERROR;
  return SERVER_ERROR;
}

BookFusionSyncClient::Error BookFusionSyncClient::listHighlights(
    const uint32_t bookId, void (*onHighlight)(void* ctx, const BookFusionRemoteHighlight& h), void* ctx,
    bool* outComplete, int* outCount) {
  if (outComplete) *outComplete = false;
  if (outCount) *outCount = 0;
  if (!BF_TOKEN_STORE.hasToken()) return NO_TOKEN;
  if (onHighlight == nullptr) return JSON_ERROR;

  char url[128];
  snprintf(url, sizeof(url), "%s/api/user/highlights/search", BASE_URL);

  JsonDocument body;
  body["book_id"] = bookId;
  String bodyStr;
  JsonText::write(body, bodyStr);

  // ~1.2KB (one record + the token buffer): far past the stack budget. Freed on return.
  auto stream = makeUniqueNoThrow<BookFusionHighlightListStream>(onHighlight, ctx);
  if (!stream) {
    LOG_ERR("BFS", "listHighlights: stream alloc failed");
    return NETWORK_ERROR;
  }
  int totalHeader = 0;
  const int httpCode =
      performRequest(url, "POST", "application/json", &bodyStr, nullptr, stream.get(), &totalHeader, true);
  LOG_INF("BFS", "listHighlights book=%lu response: %d (%d listed, Total-Count %d, %u bytes)",
          static_cast<unsigned long>(bookId), httpCode, stream->count(), totalHeader,
          static_cast<unsigned>(stream->bytesRead()));

  if (httpCode == 401) return AUTH_FAILED;
  if (httpCode < 0) return NETWORK_ERROR;
  if (httpCode != 200) return SERVER_ERROR;
  if (!stream->ok()) {
    LOG_ERR("BFS", "listHighlights streaming JSON parse error after %u bytes",
            static_cast<unsigned>(stream->bytesRead()));
    return JSON_ERROR;
  }
  if (outCount) *outCount = totalHeader > stream->count() ? totalHeader : stream->count();
  if (outComplete) *outComplete = totalHeader <= stream->count();
  return OK;
}

void BookFusionSyncClient::closeConnection() { dropConnection(); }

const char* BookFusionSyncClient::errorString(Error error) {
  switch (error) {
    case OK:
      return "Success";
    case NO_TOKEN:
      return "Not logged in to BookFusion";
    case NETWORK_ERROR:
      return "Network error";
    case AUTH_FAILED:
      return "Authentication failed";
    case SERVER_ERROR:
      return "Server error (try again later)";
    case JSON_ERROR:
      return "JSON parse error";
    case NOT_FOUND:
      return "No progress found";
    case PENDING:
      return "Authorization pending";
    case SLOW_DOWN:
      return "Slow down polling";
    case EXPIRED:
      return "Device code expired";
    case DENIED:
      return "Authorization denied";
    default:
      return "Unknown error";
  }
}
