#include "HttpDownloader.h"

#include <DevicePolicy.h>
#include <Logging.h>
#include <Memory.h>
#include <SecureHttpClient.h>
#include <StreamString.h>
#include <WiFi.h>
#include <esp_task_wdt.h>
#include <strings.h>

#include <cstring>

#include "WifiPowerSaveGuard.h"
#include "activities/reader/TlsFramebufferBorrow.h"
#include "util/UrlUtils.h"

// wolfSSL's Arduino port leaves its logging hook to the application
// (wolfcrypt/src/logging.c calls it whenever logging is enabled; the reference
// is unconditional, so the symbol must exist even in release builds). Route it
// through the project logger. Same approach as upstream's HttpDownloader.
extern "C" int wolfSSL_Arduino_Serial_Print(const char* const msg) {
  LOG_DBG("WOLFSSL", "%s", msg);
  return 0;
}

namespace {

// Shared request setup: trust model, redirects and UA. Transport is
// freeink::SecureHttpClient (wolfSSL TLS 1.3) — it dispatches https/http
// internally, decodes chunked framing itself, and streams the body through a
// 2KB stack buffer, so no 16KB mbedTLS record pair and no 4KB
// HTTPClient::writeToStream malloc ever hits this heap. setInsecure() is the
// project's historical trust model (encrypted, server not authenticated).
// Credentials are never attached here: each caller passes its own (an OPDS
// catalog's, a plugin's), so no request gets someone else's by default.
void configureRequest(freeink::SecureHttpClient& http, const std::string& url) {
  http.setInsecure();
  http.setFollowRedirects(5);  // BookFusion pre-signed URLs redirect to a CDN

  const bool isBookFusion = url.find("bookfusion.com") != std::string::npos;
  if (isBookFusion) {
    // Standard browser user agent for BookFusion compatibility
    http.setUserAgent("Mozilla/5.0 (Linux; Android 10) AppleWebKit/537.36");
    http.addHeader("Accept", "*/*");
    http.addHeader("Referer", "https://www.bookfusion.com/");
  } else {
    http.setUserAgent("CrossPoint-ESP32-" CROSSPOINT_VERSION);
  }
}

constexpr int MAX_REDIRECT_HOPS = 5;

// Whether a 401 answer invites HTTP Basic: some WWW-Authenticate value names
// the scheme (RFC 7235 challenges are case-insensitive, one per header or
// comma-joined). Walks the (lowercased-name, value) header list only on a
// 401, so no other answer pays for the copy.
bool offersBasicAuth(const freeink::SecureHttpClient& http) {
  if (http.getStatus() != 401) return false;
  for (const auto& header : http.getHeaders()) {
    if (header.first != "www-authenticate") continue;
    const std::string& value = header.second;
    for (size_t i = 0; i + 5 <= value.size(); ++i) {
      if (strncasecmp(value.c_str() + i, "basic", 5) != 0) continue;
      // A scheme token starts the value or follows list/space separators and
      // ends at a space or the end ("Basic realm=..." but not "NotBasic").
      const bool starts = i == 0 || value[i - 1] == ' ' || value[i - 1] == ',' || value[i - 1] == '\t';
      const bool ends = i + 5 == value.size() || value[i + 5] == ' ' || value[i + 5] == ',' || value[i + 5] == '\t';
      if (starts && ends) return true;
    }
  }
  return false;
}

bool isRedirectStatus(const int status) {
  return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

// Attaches `auth` when `url` is on its site. Returns whether it did. `attached`
// is what the previous hop left on the client: SecureHttpClient keeps Basic
// auth across begin(), so a hop off the site has to clear it explicitly.
bool applyScopedAuth(freeink::SecureHttpClient& http, const std::string& url, const HttpDownloader::ScopedAuth& auth,
                     const bool attached) {
  const bool onSite = !auth.origin.empty() && UrlUtils::origin(url) == auth.origin;
  if (!onSite) {
    if (attached) http.setBasicAuth("", "");
    return false;
  }
  if (!auth.username.empty()) http.setBasicAuth(auth.username, auth.password);
  for (const auto& header : auth.headers) http.addHeader(header.first, header.second);
  return true;
}

// The next hop of a redirect answer, resolved against the current URL. False
// when there is none to follow: not a redirect, out of hops, no Location, or
// a step down from https to http (refused, as the transport does).
bool nextRedirectHop(const freeink::SecureHttpClient& http, const int status, const int hop, std::string& url) {
  if (!isRedirectStatus(status) || hop >= MAX_REDIRECT_HOPS) return false;
  const std::string location = http.getHeader("location");
  if (location.empty()) return false;
  std::string next = UrlUtils::resolveReference(url, location);
  if (UrlUtils::isHttpsUrl(url) && !UrlUtils::isHttpsUrl(next)) {
    LOG_ERR("HTTP", "Refusing redirect from https to http");
    return false;
  }
  url = std::move(next);
  return true;
}

}  // namespace

bool HttpDownloader::fetchUrl(const std::string& url, Stream& outContent) {
  return fetchUrl(url, outContent, ScopedAuth{}, nullptr);
}

bool HttpDownloader::fetchUrl(const std::string& url, Stream& outContent, const ScopedAuth& auth, FetchResult* result) {
  // Modem sleep off for the request; declared first so it outlives `http`.
  WifiPowerSaveGuard wifiPowerSaveGuard;
  freeink::SecureHttpClient http;
  if (result) *result = FetchResult{};

  LOG_DBG("HTTP", "Fetching: %s", url.c_str());

  // getStatus() is valid inside the sink (headers parse before the body);
  // error and redirect bodies are drained without reaching the caller's stream.
  bool sinkError = false;
  const auto sink = [&](const uint8_t* data, size_t len) {
    esp_task_wdt_reset();  // download length is network-bound; feed the loop WDT per chunk
    if (http.getStatus() != 200) return true;
    if (outContent.write(data, len) != len) {
      sinkError = true;
      return false;
    }
    return true;
  };

  // Without scoped credentials the transport follows redirects itself, as
  // before. With them, each hop is a fresh request here so the credentials
  // can be dropped when a hop leaves their site.
  const bool scoped = !auth.origin.empty();
  std::string currentUrl = url;
  bool authAttached = false;
  int httpCode = -1;
  for (int hop = 0;; ++hop) {
    // begin() resets the per-request header list, so it must run BEFORE
    // configureRequest adds the BookFusion Accept/Referer headers.
    if (!http.begin(currentUrl)) {
      LOG_ERR("HTTP", "Fetch failed: bad URL");
      return false;
    }
    configureRequest(http, currentUrl);
    if (scoped) {
      http.setFollowRedirects(0);
      authAttached = applyScopedAuth(http, currentUrl, auth, authAttached);
    }
    httpCode = http.GET(sink);
    if (!scoped || sinkError || !nextRedirectHop(http, httpCode, hop, currentUrl)) break;
    LOG_DBG("HTTP", "Redirected to %s", currentUrl.c_str());
  }
  if (result) {
    result->status = httpCode > 0 ? httpCode : 0;
    result->offOrigin = scoped && !authAttached;
    result->basicChallenge = !result->offOrigin && offersBasicAuth(http);
  }

  if (httpCode != 200 || sinkError) {
    // -1 = transport (TCP connect / write / status line). Log where THIS
    // device sits on the network — a saved-credentials auto-join onto the
    // wrong SSID/subnet makes LAN servers unreachable and is otherwise
    // invisible in the logs.
    LOG_ERR("HTTP", "Fetch failed: %d%s (ip=%s, rssi=%d)", httpCode, sinkError ? " (sink error)" : "",
            WiFi.localIP().toString().c_str(), WiFi.RSSI());
    return false;
  }

  LOG_DBG("HTTP", "Fetch success");
  return true;
}

bool HttpDownloader::fetchUrl(const std::string& url, std::string& outContent) {
  StreamString stream;
  if (!fetchUrl(url, stream)) {
    return false;
  }
  outContent = stream.c_str();
  return true;
}

namespace {
// Status of the last downloadToFile() response; see HttpDownloader::lastHttpStatus().
int gLastHttpStatus = 0;
bool gLastBasicChallenge = false;

// Batches a download's body into larger SD writes. The transport hands the
// body over in 2KB pieces, and each file.write() carries the HalStorage mutex,
// SdFat's bookkeeping and a separate card write command (on SDMMC boards also
// a DMA-bounce malloc + memcpy). Batching turns a run of short transactions
// into one multi-sector write.
//
// The buffer comes from one of two places, neither of them the C3's heap:
//  - Roomy boards: a heap block the caller allocates up front
//    (CROSSPOINT_DOWNLOAD_WRITE_BUFFER; PSRAM on a PSRAM board) and hands to
//    useBuffer().
//  - The C3: a block of the framebuffer arena the transfer's TLS session
//    already lives in (CROSSPOINT_DOWNLOAD_ARENA_WRITE_BUFFER), taken by
//    tryArenaBuffer() once the body has started. The session can ask for it
//    back at any time (reclaim), after which chunks go straight to the card.
// With no buffer every chunk is written straight through, as it always was.
class WriteCoalescer {
 public:
  explicit WriteCoalescer(FsFile& file) : file(file) {}
  ~WriteCoalescer() { releaseArenaBuffer(); }
  WriteCoalescer(const WriteCoalescer&) = delete;
  WriteCoalescer& operator=(const WriteCoalescer&) = delete;

  // A caller-owned buffer that outlives this object. Null is fine (no buffer).
  void useBuffer(uint8_t* buffer, const size_t size) {
    data = buffer;
    capacity = buffer ? size : 0;
  }

  // Borrows a write buffer from the active TLS framebuffer arena, if there is
  // one and it has room. Call only once the file is open and the first body
  // bytes have arrived: the reclaim flushes into the file, and the handshake
  // must be over before a block is parked in the arena.
  void tryArenaBuffer() {
#if CROSSPOINT_DOWNLOAD_ARENA_WRITE_BUFFER > 0
    if (data != nullptr) return;
    size_t granted = 0;
    uint8_t* block = TlsFramebufferBorrow::acquireScratch(
        MIN_ARENA_WRITE_BUFFER, CROSSPOINT_DOWNLOAD_ARENA_WRITE_BUFFER, granted, &reclaim, this);
    if (block == nullptr) return;
    data = block;
    capacity = granted;
    fromArena = true;
    peakCapacity = granted;
#endif
  }

  // Accepts one body chunk. False on a short SD write, now or in an earlier
  // flush the transport could not be told about (a reclaim's).
  bool write(const uint8_t* src, const size_t len) {
    if (writeFailed) return false;
    if (data == nullptr) return writeThrough(src, len);
    // A chunk larger than the buffer never happens with a 2KB transport chunk,
    // but the sink contract does not promise a size: the loop handles it.
    size_t offset = 0;
    while (offset < len) {
      const size_t space = capacity - buffered;
      const size_t take = (len - offset) < space ? (len - offset) : space;
      memcpy(data + buffered, src + offset, take);
      buffered += take;
      offset += take;
      if (buffered == capacity && !flush()) return false;
    }
    return true;
  }

  // Writes out whatever is buffered. Resets the fill either way so a failure
  // cannot be re-flushed against a half-written file.
  bool flush() {
    if (buffered == 0) return !writeFailed;
    const size_t pending = buffered;
    buffered = 0;
    return writeThrough(data, pending);
  }

  // Hands an arena buffer back. Flush first; anything still buffered is lost.
  void releaseArenaBuffer() {
    if (!fromArena) return;
    TlsFramebufferBorrow::releaseScratch(data);
    data = nullptr;
    capacity = 0;
    buffered = 0;
    fromArena = false;
  }

  bool failed() const { return writeFailed; }
  unsigned long sdWriteMillis() const { return sdWriteMs; }
  // Largest buffer this transfer wrote through (0: none), for the timing log.
  size_t bufferBytes() const { return peakCapacity > capacity ? peakCapacity : capacity; }

 private:
  // The TLS session needs the arena block back (see acquireScratch). Runs
  // inside a wolfSSL allocation on this transfer's own task, between two sink
  // calls, so the buffer holds only whole chunks the sink has accepted. A
  // failed flush is latched for the sink's next call and the end-of-transfer
  // check.
  static void reclaim(void* ctx) {
    auto* self = static_cast<WriteCoalescer*>(ctx);
    LOG_DBG("HTTP", "TLS reclaimed the write buffer (%u bytes pending)", (unsigned)self->buffered);
    self->flush();
    self->releaseArenaBuffer();
  }

  // Below this an arena buffer is not worth taking: the transport already
  // delivers 2KB chunks.
  static constexpr size_t MIN_ARENA_WRITE_BUFFER = 4096;

  bool writeThrough(const uint8_t* src, const size_t len) {
    const unsigned long startedAt = millis();
    const bool ok = file.write(src, len) == len;
    sdWriteMs += millis() - startedAt;
    if (!ok) writeFailed = true;
    return ok;
  }

  FsFile& file;
  uint8_t* data = nullptr;  // null: chunks are written straight through
  size_t capacity = 0;
  size_t buffered = 0;
  size_t peakCapacity = 0;
  unsigned long sdWriteMs = 0;  // time inside file.write(): the card's share of the transfer
  bool fromArena = false;
  bool writeFailed = false;
};
}  // namespace

int HttpDownloader::lastHttpStatus() { return gLastHttpStatus; }
bool HttpDownloader::lastBasicChallenge() { return gLastBasicChallenge; }

HttpDownloader::DownloadError HttpDownloader::downloadToFile(const std::string& url, const std::string& destPath,
                                                             ProgressCallback progress, bool /*legacyConfiguredAuth*/,
                                                             size_t expectedSize, const volatile bool* cancelFlag,
                                                             const std::string& username, const std::string& password,
                                                             const std::vector<Header>& headers, bool resumePartial,
                                                             std::string* outContentDisposition,
                                                             const ScopedAuth* scopedAuth) {
  gLastHttpStatus = 0;
  gLastBasicChallenge = false;
  if (outContentDisposition) outContentDisposition->clear();
  // Modem sleep off for the whole transfer (BookFusion, OPDS, plugins, fonts,
  // dictionaries, firmware); declared first so it outlives `http`.
  WifiPowerSaveGuard wifiPowerSaveGuard;
  freeink::SecureHttpClient http;

  LOG_DBG("HTTP", "Downloading: %s", url.c_str());
  LOG_DBG("HTTP", "Destination: %s", destPath.c_str());

  // begin() resets the per-request header list, so it must run BEFORE anything
  // below adds headers (previously the BookFusion Accept/Referer pair and a
  // plugin's own headers were added first and silently discarded here).
  if (!http.begin(url)) {
    LOG_ERR("HTTP", "Download failed: bad URL");
    return HTTP_ERROR;
  }
  configureRequest(http, url);

  // Per-request credentials/headers (SD plugins). Set after configureRequest so
  // a plugin's own auth wins over anything the shared setup attached.
  if (!username.empty()) {
    http.setBasicAuth(username, password);
  }
  for (const auto& header : headers) {
    http.addHeader(header.first, header.second);
  }
  // Site-scoped credentials (OPDS): redirects are then followed below, hop by
  // hop, so they never reach another host (a CDN the catalog redirects to).
  bool scopedAuthAttached = false;
  if (scopedAuth) {
    http.setFollowRedirects(0);
    scopedAuthAttached = applyScopedAuth(http, url, *scopedAuth, false);
  }

  // Resume: bytes already on disk from an earlier interrupted transfer. A
  // partial that is already as large as the expected file cannot be a valid
  // prefix (the server would answer 416 anyway), so it is discarded instead.
  // `resumeBase` is what the progress/size maths add to this session's bytes;
  // it drops to 0 inside the sink if the server ignores the Range and sends a
  // full 200 body, which restarts the file from scratch.
  size_t resumeBase = 0;
  if (resumePartial && Storage.exists(destPath.c_str())) {
    {
      FsFile partial = Storage.open(destPath.c_str(), O_RDONLY);
      if (partial) {
        resumeBase = partial.fileSize();
        partial.close();
      }
    }
    if (expectedSize > 0 && resumeBase >= expectedSize) {
      LOG_ERR("HTTP", "Partial file (%u bytes) is not smaller than the expected %u; starting over",
              (unsigned)resumeBase, (unsigned)expectedSize);
      resumeBase = 0;
    }
    if (resumeBase > 0) {
      char range[40];
      snprintf(range, sizeof(range), "bytes=%u-", (unsigned)resumeBase);
      http.addHeader("Range", range);
      LOG_INF("HTTP", "Resuming transfer from byte %u", (unsigned)resumeBase);
    } else {
      Storage.remove(destPath.c_str());
    }
  }
  if (progress) {
    // SecureHttpClient reports (downloaded, total-from-Content-Length-or-0)
    // after each delivered chunk — the same shape our callers expect, offset
    // by the resumed prefix so the bar never jumps backwards.
    http.setProgressCallback([&progress, &resumeBase](size_t downloaded, size_t total) {
      progress(resumeBase + downloaded, total > 0 ? resumeBase + total : 0);
      return true;
    });
  }

  // The file is created lazily on the first 200-status body chunk, so an HTTP
  // error (or a redirect chain that never resolves) leaves any existing file
  // at destPath untouched.
  FsFile file;
  bool fileOpen = false;
  bool fileError = false;
  size_t downloaded = 0;
  bool cancelled = false;

  // Write coalescing (see WriteCoalescer). Declared after `file` and `http`, so
  // an arena buffer goes back before the file closes and before the client's
  // TLS session is freed.
  WriteCoalescer writer(file);
#if CROSSPOINT_DOWNLOAD_WRITE_BUFFER > 0
  // Roomy boards: one heap allocation for the whole transfer, freed on return;
  // on a PSRAM board it lands in PSRAM (>=4KB), so it costs no internal DRAM.
  // A failed allocation is not an error — the per-chunk path still runs. This
  // block is compiled out on the C3, whose heap has nothing to spare for it;
  // there the buffer comes from the framebuffer arena, in the sink below.
  std::unique_ptr<uint8_t[]> writeBuffer = makeUniqueNoThrow<uint8_t[]>(CROSSPOINT_DOWNLOAD_WRITE_BUFFER);
  if (!writeBuffer) {
    LOG_DBG("HTTP", "No %u-byte write buffer; writing chunks straight through",
            (unsigned)CROSSPOINT_DOWNLOAD_WRITE_BUFFER);
  }
  writer.useBuffer(writeBuffer.get(), CROSSPOINT_DOWNLOAD_WRITE_BUFFER);
#endif

  const unsigned long startMs = millis();
  unsigned long bodyStartMs = startMs;  // when the first body chunk arrived

  const auto sink = [&](const uint8_t* data, size_t len) {
    esp_task_wdt_reset();  // download length is network-bound; feed the loop WDT per chunk
    const int status = http.getStatus();
    if (status != 200 && status != 206) return true;  // drain error body
    // Polled here rather than in the progress callback: the callback only fires
    // once a chunk has been delivered, and returning false from the sink is the
    // one path the transport already treats as "stop reading the body".
    if (cancelFlag && *cancelFlag) {
      cancelled = true;
      return false;
    }
    if (!fileOpen) {
      if (status == 206 && resumeBase > 0) {
        // Server honoured the Range: continue the existing file.
        file = Storage.open(destPath.c_str(), O_WRONLY | O_APPEND);
        if (!file) {
          LOG_ERR("HTTP", "Failed to reopen partial file for append");
          fileError = true;
          return false;
        }
      } else {
        if (resumeBase > 0) {
          LOG_INF("HTTP", "Server ignored the Range request (status %d); restarting from byte 0", status);
          resumeBase = 0;
        }
        if (Storage.exists(destPath.c_str())) {
          Storage.remove(destPath.c_str());
        }
        if (!Storage.openFileForWrite("HTTP", destPath.c_str(), file)) {
          LOG_ERR("HTTP", "Failed to open file for writing");
          fileError = true;
          return false;
        }
      }
      fileOpen = true;
      bodyStartMs = millis();
      // The handshake is done and the file is open: the two things an arena
      // write buffer has to wait for. No-op off the C3 and outside a borrow.
      writer.tryArenaBuffer();
    }
    if (!writer.write(data, len)) {
      fileError = true;
      return false;
    }
    downloaded += len;
    delay(0);  // yield to other tasks / feed the watchdog
    return true;
  };

  int httpCode = http.GET(sink);
  if (scopedAuth) {
    // Redirect bodies were drained by the sink (status not 200/206), so no
    // file exists yet; each hop repeats the request setup on the new URL.
    std::string currentUrl = url;
    for (int hop = 0; !fileOpen && !cancelled && nextRedirectHop(http, httpCode, hop, currentUrl); ++hop) {
      LOG_DBG("HTTP", "Redirected to %s", currentUrl.c_str());
      if (!http.begin(currentUrl)) break;
      configureRequest(http, currentUrl);
      http.setFollowRedirects(0);
      scopedAuthAttached = applyScopedAuth(http, currentUrl, *scopedAuth, scopedAuthAttached);
      if (resumeBase > 0) {
        char range[40];
        snprintf(range, sizeof(range), "bytes=%u-", (unsigned)resumeBase);
        http.addHeader("Range", range);
      }
      httpCode = http.GET(sink);
    }
  }

  // Tail flush before the file closes and before any of the size checks below,
  // which compare against `downloaded` (bytes accepted, not yet all on disk).
  // failed() also catches a flush that failed inside a reclaim after the last
  // chunk, which no sink call was left to report.
  if (!fileError && (!writer.flush() || writer.failed())) {
    LOG_ERR("HTTP", "Final write flush failed");
    fileError = true;
  }
  const size_t writeBufferBytes = writer.bufferBytes();
  writer.releaseArenaBuffer();

  if (fileOpen) {
    file.close();
  }

  // Where the time went: the body's rate from its first chunk (connect, TLS
  // handshake and redirects are reported apart), and how much of the body time
  // the card took. A high SD share means the card is the limit; a low one
  // means the link is.
  const unsigned long bodyMs = millis() - bodyStartMs;
  if (bodyMs > 0 && downloaded > 0) {
    LOG_INF("HTTP",
            "Transfer: %u KB in %lu ms (%lu KB/s), %lu ms in SD writes, %u-byte write buffer, %lu ms to first byte",
            (unsigned)(downloaded >> 10), bodyMs, (unsigned long)((downloaded >> 10) * 1000UL / bodyMs),
            writer.sdWriteMillis(), (unsigned)writeBufferBytes, bodyStartMs - startMs);
  }

  gLastHttpStatus = httpCode > 0 ? httpCode : 0;
  // Only an on-site answer may ask for the site's credentials (scopedAuthAttached
  // is false after a hop off the origin).
  gLastBasicChallenge = (!scopedAuth || scopedAuthAttached) && offersBasicAuth(http);
  if (outContentDisposition && (httpCode == 200 || httpCode == 206)) {
    // Bounded: a hostile server must not be able to hand the caller a huge string.
    std::string value = http.getHeader("content-disposition");
    if (value.size() <= 1024) *outContentDisposition = std::move(value);
  }

  // What is on disk after a resumable failure. With resumePartial the bytes
  // written so far are a valid prefix of the file (appended after a 206, or a
  // fresh start), so they are kept for the next attempt; otherwise the usual
  // delete-on-failure applies.
  const auto discardUnlessResumable = [&]() {
    if (resumePartial) {
      LOG_INF("HTTP", "Keeping %u-byte partial file for resume", (unsigned)(resumeBase + downloaded));
      return;
    }
    if (fileOpen || Storage.exists(destPath.c_str())) {
      Storage.remove(destPath.c_str());
    }
  };

  const size_t contentLength = http.hasContentLength() ? http.getContentLength() : 0;
  const size_t totalOnDisk = resumeBase + downloaded;
  // How the body's end was signalled. `framed` means the transport can tell a
  // complete body from a truncated one on its own (responseComplete() above).
  const bool chunked = http.getHeader("transfer-encoding").find("chunked") != std::string::npos;
  const bool framed = chunked || http.hasContentLength();

  DownloadError result = OK;
  if (cancelled) {
    LOG_INF("HTTP", "Download cancelled after %zu bytes", downloaded);
    discardUnlessResumable();
    result = ABORTED;
  } else if (fileError) {
    // A write failure is usually a full or removed card: a partial is of no
    // use, and deleting it is the one thing that might free space.
    LOG_ERR("HTTP", "Write failed during download");
    if (fileOpen || Storage.exists(destPath.c_str())) {
      Storage.remove(destPath.c_str());
    }
    result = FILE_ERROR;
  } else if (httpCode < 0) {
    // -1 = transport (DNS / TCP / TLS / no status line). Nothing was written
    // this call, so any resumable partial is untouched. Log where THIS device
    // sits on the network — a saved-credentials auto-join onto the wrong SSID
    // is otherwise invisible.
    const auto& diag = http.lastFailure();
    LOG_ERR("HTTP", "Download failed: no response (stage=%s, %lums, ip=%s, rssi=%d)", diag.stage, diag.elapsedMs,
            WiFi.localIP().toString().c_str(), WiFi.RSSI());
    result = CONNECT_ERROR;
  } else if (httpCode == 416 && resumeBase > 0) {
    // Range not satisfiable: the partial does not match what the server has
    // now (re-uploaded book, or it was already complete). Start clean next time.
    LOG_ERR("HTTP", "Server rejected the resume range (416); discarding partial file");
    Storage.remove(destPath.c_str());
    result = HTTP_STATUS_ERROR;
  } else if (httpCode != 200 && httpCode != 206) {
    LOG_ERR("HTTP", "Download failed: HTTP %d", httpCode);
    result = HTTP_STATUS_ERROR;
  } else if (contentLength == 0 && downloaded == 0) {
    LOG_ERR("HTTP", "Download failed: no data received");
    discardUnlessResumable();
    result = NO_DATA_ERROR;
  } else if (!http.responseComplete()) {
    // A body that stopped short of its framing (chunked terminator or
    // Content-Length) is a truncation. Reject it loudly rather than handing a
    // partial file downstream (the corrupt-cover bug).
    LOG_ERR("HTTP", "Transfer truncated: got %zu bytes without a clean end-of-body", downloaded);
    discardUnlessResumable();
    result = TRUNCATED_ERROR;
  } else if (contentLength > 0 && downloaded != contentLength) {
    LOG_ERR("HTTP", "Size mismatch: got %zu, expected %zu", downloaded, contentLength);
    discardUnlessResumable();
    result = TRUNCATED_ERROR;
  } else if (expectedSize > 0 && !framed && totalOnDisk < expectedSize - expectedSize / 8) {
    // Cross-check against the size the caller knows independently (e.g. BookFusion's
    // API download_size) — but ONLY for a body with no framing at all (neither
    // Content-Length nor chunked), which ends on connection close and so cannot
    // tell a drop from the end of the file. A chunked body that reached its
    // terminator is complete whatever the API claimed: BookFusion's reader
    // endpoint serves a chunked EPUB that is ~55% of the book's advertised
    // download_size, and this check used to reject that complete file three
    // times in a row. The 87.5% band absorbs small advertised-vs-served drift.
    LOG_ERR("HTTP", "Incomplete download: got %zu bytes, expected ~%zu", totalOnDisk, expectedSize);
    discardUnlessResumable();
    result = TRUNCATED_ERROR;
  }

  if (result == OK) {
    LOG_DBG("HTTP", "Downloaded %zu bytes this session, %zu on disk (Content-Length %zu)", downloaded, totalOnDisk,
            contentLength);
    // A framed body that disagrees with the caller's expected size is worth a
    // note (it is what the above used to fail on), not a failure.
    if (expectedSize > 0 &&
        (totalOnDisk < expectedSize - expectedSize / 8 || totalOnDisk > expectedSize + expectedSize / 8)) {
      LOG_INF("HTTP", "Size differs from expected: got %zu, caller expected ~%zu (accepted: body was %s)", totalOnDisk,
              expectedSize, chunked ? "chunked and terminated" : "Content-Length complete");
    }
    return OK;
  }
  return result;
}
