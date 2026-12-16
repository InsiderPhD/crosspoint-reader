#include "CrossPointWebServer.h"

#include <ArduinoJson.h>
#include <BoardConfig.h>
#include <DevicePolicy.h>
#include <Epub.h>
#include <FsHelpers.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <HalStorage.h>
#include <JsonText.h>
#include <Logging.h>
#include <Memory.h>
#include <TtfEpdFont.h>
#include <WiFi.h>
#include <esp_task_wdt.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>

#include "CrossPointSettings.h"
#include "FontInstaller.h"
#include "ProtectedPaths.h"
#include "RecentBooksStore.h"
#include "SdCardFontGlobals.h"
#include "SdCardFontSystem.h"
#include "SettingsList.h"
#include "WebDAVHandler.h"
#include "activities/home/LibraryActivity.h"
#include "html/FilesPageHtml.generated.h"
#include "html/FontsPageHtml.generated.h"
#include "html/HomePageHtml.generated.h"
#include "util/BookMoveUtils.h"
#include "util/UrlUtils.h"
#if CROSSPOINT_SD_PLUGINS
#include "html/PluginsPageHtml.generated.h"
#include "html/RunnerPageHtml.generated.h"
#endif
#include "html/SettingsPageHtml.generated.h"
#include "html/js/jszip_minJs.generated.h"
#include "util/FirmwareIdentity.h"
#if CROSSPOINT_SD_PLUGINS
#include <DeviceSecret.h>
#include <wolfssl/wolfcrypt/hash.h>

#include "html/js/plugin_hostJs.generated.h"
#endif

namespace {
// Arduino's WebServer retains parsed request arguments until the next request.
// For JSON POSTs, that includes the complete "plain" body. Expose a narrowly
// scoped release operation so large request bodies do not remain resident
// between requests, and so outbound TLS can reuse that memory immediately.
class CrossPointHttpServer final : public WebServer {
 public:
  explicit CrossPointHttpServer(uint16_t port) : WebServer(port) {}

  void releaseRequestArguments() {
    if (_currentArgs) {
      delete[] _currentArgs;
      _currentArgs = nullptr;
    }
    _currentArgCount = 0;

    if (_postArgs) {
      delete[] _postArgs;
      _postArgs = nullptr;
    }
    _postArgsLen = 0;
  }
};

constexpr uint16_t UDP_PORTS[] = {54982, 48123, 39001, 44044, 59678};
constexpr uint16_t LOCAL_UDP_PORT = 8134;

// Static pointer for WebSocket callback (WebSocketsServer requires C-style callback)
CrossPointWebServer* wsInstance = nullptr;

// WebSocket upload state
FsFile wsUploadFile;
String wsUploadFileName;
String wsUploadPath;
size_t wsUploadSize = 0;
size_t wsUploadReceived = 0;
unsigned long wsUploadStartTime = 0;
bool wsUploadInProgress = false;
uint8_t wsUploadClientNum = 255;  // 255 = no active upload client
size_t wsLastProgressSent = 0;
String wsLastCompleteName;
size_t wsLastCompleteSize = 0;
unsigned long wsLastCompleteAt = 0;

// Refresh an EPUB's cache after it changes over the network (upload/replace/delete).
void clearEpubCacheIfNeeded(const String& filePath) {
  if (FsHelpers::hasEpubExtension(filePath)) {
    Epub epub(filePath.c_str(), "/.crosspoint");
    epub.clearCache();  // Drop any stale cache (matters for a replaced or deleted file).
    // If the file is still present (upload/replace, not delete), rebuild the metadata
    // cache now so the Tags/Authors browse views see the new book without waiting for a
    // manual re-cache. skipLoadingCss=true keeps this to a metadata-only parse.
    if (Storage.exists(filePath.c_str())) {
      // A metadata parse can take ~1-2s; bracket it with WDT resets so the fresh
      // watchdog window covers the whole build (the surrounding upload handler is
      // watchdog-subscribed and resets around its SD writes too).
      esp_task_wdt_reset();
      epub.load(/*buildIfMissing=*/true, /*skipLoadingCss=*/true);
      esp_task_wdt_reset();
      LOG_DBG("WEB", "Cached metadata for: %s", filePath.c_str());
    } else {
      LOG_DBG("WEB", "Cleared epub cache for: %s", filePath.c_str());
    }
  }
  // A book added/removed over the network doesn't change the SD root's FAT mtime,
  // so the library index can't detect it — invalidate it explicitly for any book
  // file so the library re-scans on its next open.
  if (FsHelpers::hasEpubExtension(filePath) || FsHelpers::hasXtcExtension(filePath)) {
    LibraryActivity::invalidateIndexCache();
  }
}

// Rename or move a file so a book keeps its progress, bookmarks, clippings,
// sync links and recents entry (see BookMoveUtils). A rename that changes the
// book format (book.epub -> book.zip) has no state worth carrying, so it falls
// back to dropping the old cache and renaming the bare file.
bool renameCarryingBookState(const String& oldPath, const String& newPath) {
  esp_task_wdt_reset();
  const auto result = BookMoveUtils::renameFile(oldPath.c_str(), newPath.c_str());
  esp_task_wdt_reset();
  if (result == BookMoveUtils::RenameResult::Ok) {
    return true;
  }
  if (result != BookMoveUtils::RenameResult::InvalidName) {
    return false;
  }
  const bool renamed = Storage.rename(oldPath.c_str(), newPath.c_str());
  if (renamed) {
    clearEpubCacheIfNeeded(oldPath);
    // The new name can be a book where the old one was not (book.zip ->
    // book.epub): build its cache and drop the Library indexes, which the call
    // above only does for a name that was a book. No-op for a folder.
    clearEpubCacheIfNeeded(newPath);
  }
  return renamed;
}

String normalizeWebPath(const String& inputPath) {
  if (inputPath.isEmpty() || inputPath == "/") {
    return "/";
  }
  std::string normalized = FsHelpers::normalisePath(inputPath.c_str());
  String result = normalized.c_str();
  if (result.isEmpty()) {
    return "/";
  }
  if (!result.startsWith("/")) {
    result = "/" + result;
  }
  if (result.length() > 1 && result.endsWith("/")) {
    result = result.substring(0, result.length() - 1);
  }
  return result;
}

bool isProtectedItemName(const String& name) {
  if (name.startsWith(".")) {
    return true;
  }
  return FsHelpers::isSystemFolderName(name);
}
}  // namespace

// File listing page template - now using generated headers:
// - HomePageHtml (from html/HomePage.html)
// - FilesPageHeaderHtml (from html/FilesPageHeader.html)
// - FilesPageFooterHtml (from html/FilesPageFooter.html)
CrossPointWebServer::CrossPointWebServer() {}

CrossPointWebServer::~CrossPointWebServer() { stop(); }

void CrossPointWebServer::begin() {
  if (running) {
    LOG_DBG("WEB", "Web server already running");
    return;
  }

  // Check if we have a valid network connection (either STA connected or AP mode)
  const wifi_mode_t wifiMode = WiFi.getMode();
  const bool isStaConnected = (wifiMode & WIFI_MODE_STA) && (WiFi.status() == WL_CONNECTED);
  const bool isInApMode = (wifiMode & WIFI_MODE_AP) && (WiFi.softAPgetStationNum() >= 0);  // AP is running

  if (!isStaConnected && !isInApMode) {
    LOG_DBG("WEB", "Cannot start webserver - no valid network (mode=%d, status=%d)", wifiMode, WiFi.status());
    return;
  }

  // Store AP mode flag for later use (e.g., in handleStatus)
  apMode = isInApMode;

  LOG_DBG("WEB", "[MEM] Free heap before begin: %d bytes", ESP.getFreeHeap());
  LOG_DBG("WEB", "Network mode: %s", apMode ? "AP" : "STA");

  LOG_DBG("WEB", "Creating web server on port %d...", port);
  server.reset(new CrossPointHttpServer(port));

  // Disable WiFi sleep to improve responsiveness and prevent 'unreachable' errors.
  // This is critical for reliable web server operation on ESP32.
  WiFi.setSleep(false);
  // Default varies by ESP32 core version. The activity's loss-recovery loop
  // relies on driver retries during transient disconnects.
  WiFi.setAutoReconnect(true);

  // Note: WebServer class doesn't have setNoDelay() in the standard ESP32 library.
  // We rely on disabling WiFi sleep for responsiveness.

  LOG_DBG("WEB", "[MEM] Free heap after WebServer allocation: %d bytes", ESP.getFreeHeap());

  if (!server) {
    LOG_ERR("WEB", "Failed to create WebServer!");
    return;
  }

#ifndef SIMULATOR
  // Hotspot captive portal: the AP's DNS answers every name with our IP, so an
  // OS connectivity check (captive.apple.com, connectivitycheck.gstatic.com,
  // ...) lands here. Redirect GET/HEAD for any foreign Host to the home page so
  // the phone opens it as a portal. Middleware runs after the headers are
  // parsed (a RequestHandler's canHandle runs before them) and before the
  // WebDAV handler, which claims every GET. Other methods are never
  // redirected. The simulator's WebServer has no middleware support.
  if (apMode) {
    server->addMiddleware([](WebServer& s, Middleware::Callback next) {
      const bool check = s.method() == HTTP_GET || s.method() == HTTP_HEAD;
      if (!check || !UrlUtils::isForeignHost(s.header("Host").c_str())) return next();
      s.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
      s.send(302, "text/plain", "");
      return true;
    });
  }
#endif

  // Setup routes
  LOG_DBG("WEB", "Setting up routes...");
  server->on("/", HTTP_GET, [this] { handleRoot(); });
  server->on("/files", HTTP_GET, [this] { handleFileList(); });
  server->on("/js/jszip.min.js", HTTP_GET, [this] { handleJszip(); });

  server->on("/api/status", HTTP_GET, [this] { handleStatus(); });
  server->on("/api/files", HTTP_GET, [this] { handleFileListData(); });
  server->on("/download", HTTP_GET, [this] { handleDownload(); });

  // Upload endpoint with special handling for multipart form data
  server->on("/upload", HTTP_POST, [this] { handleUploadPost(upload); }, [this] { handleUpload(upload); });
  // In-place optimize from the File Manager: the browser sends the optimized book back here.
  server->on("/api/book/replace", HTTP_POST, [this] { handleBookReplace(); }, [this] { handleBookReplaceData(); });
  // Cover sidecar ("<book>.jpg" beside the EPUB): the browser uploads the image through /upload,
  // then calls this to make it the only sidecar and rebuild the covers; or to remove it.
  server->on("/api/book/cover", HTTP_POST, [this] { handleBookCover(); });

  // Create folder endpoint
  server->on("/mkdir", HTTP_POST, [this] { handleCreateFolder(); });

  // Rename file endpoint
  server->on("/rename", HTTP_POST, [this] { handleRename(); });

  // Move file endpoint
  server->on("/move", HTTP_POST, [this] { handleMove(); });

  // Delete file/folder endpoint
  server->on("/delete", HTTP_POST, [this] { handleDelete(); });

  // Settings endpoints
  server->on("/settings", HTTP_GET, [this] { handleSettingsPage(); });
  server->on("/api/settings", HTTP_GET, [this] { handleGetSettings(); });
  server->on("/api/settings", HTTP_POST, [this] { handlePostSettings(); });
  server->on("/api/clear-library-data", HTTP_POST, [this] { handleClearLibraryData(); });

  // Font management endpoints
  server->on("/fonts", HTTP_GET, [this] { handleFontsPage(); });
  server->on("/api/fonts", HTTP_GET, [this] { handleFontList(); });
  server->on("/api/fonts/upload", HTTP_POST, [this] { handleFontUpload(); }, [this] { handleFontUploadData(); });
  server->on("/api/fonts/delete", HTTP_POST, [this] { handleFontDelete(); });

  // Saved OPDS catalogs and WiFi networks, upstream CrossPoint's shapes
  // (CrossPointWebServerCredentials.cpp). Secrets are never sent back.
  server->on("/api/opds", HTTP_GET, [this] { handleGetOpdsServers(); });
  server->on("/api/opds", HTTP_POST, [this] { handlePostOpdsServer(); });
  server->on("/api/opds/delete", HTTP_POST, [this] { handleDeleteOpdsServer(); });
  server->on("/api/wifi", HTTP_GET, [this] { handleGetWifiNetworks(); });
  server->on("/api/wifi", HTTP_POST, [this] { handlePostWifiNetwork(); });
  server->on("/api/wifi/delete", HTTP_POST, [this] { handleDeleteWifiNetwork(); });

  // BookFusion library (CrossPointWebServerBookFusion.cpp)
  server->on("/bookfusion", HTTP_GET, [this] { handleBookFusionPage(); });
  server->on("/api/bookfusion/status", HTTP_GET, [this] { handleBookFusionStatus(); });
  server->on("/api/bookfusion/shelves", HTTP_GET, [this] { handleBookFusionShelves(); });
  server->on("/api/bookfusion/books", HTTP_GET, [this] { handleBookFusionBooks(); });
  server->on("/api/bookfusion/download", HTTP_POST, [this] { handleBookFusionDownload(); });
  server->on("/api/bookfusion/local-books", HTTP_GET, [this] { handleBookFusionLocalBooks(); });
  server->on("/api/bookfusion/link", HTTP_POST, [this] { handleBookFusionLink(); });
  server->on("/api/bookfusion/unlink", HTTP_POST, [this] { handleBookFusionUnlink(); });

  // Sleep themes (CrossPointWebServerSleepThemes.cpp)
  server->on("/sleep-themes", HTTP_GET, [this] { handleSleepThemesPage(); });
  server->on("/api/sleep-theme/vars", HTTP_GET, [this] { handleSleepThemeVars(); });

  // SD-card plugins (docs/sd-plugins.md). The page itself is served on every
  // board so the nav tab never 404s; the boards that build no plugin support
  // get a one-line explanation instead of the host page.
  server->on("/plugins", HTTP_GET, [this] { handlePluginsPage(); });
#if CROSSPOINT_SD_PLUGINS
  // The shared browser plugin host, at CrossInk's path and upstream's.
  server->on("/plugin-host.js", HTTP_GET, [this] { handlePluginHostJs(); });
  server->on("/js/plugin-host.js", HTTP_GET, [this] { handlePluginHostJs(); });
  server->on("/api/plugins", HTTP_GET, [this] { handlePluginList(); });
  server->on("/api/plugins/installed", HTTP_GET, [this] { handlePluginInstalled(); });
  server->on("/api/plugins/remove", HTTP_POST, [this] { handlePluginRemove(); });
  server->on("/plugin", HTTP_GET, [this] { handlePluginFile(); });
  server->on("/plugins-run", HTTP_GET, [this] { handlePluginRunnerPage(); });
  server->on("/api/relay", HTTP_POST, [this] { handleRelay(); });
  server->on("/api/crypto", HTTP_POST, [this] { handleCrypto(); });
  server->on("/api/fetch", HTTP_POST, [this] { handleFetch(); });
  server->on("/api/plugin-fs", HTTP_POST, [this] { handlePluginFs(); });
  server->on("/api/plugin-jobs", HTTP_POST, [this] { handlePluginJobSubmit(); });
  server->on("/api/plugin-jobs/claim", HTTP_GET, [this] { handlePluginJobClaim(); });
  server->on("/api/plugin-jobs/complete", HTTP_POST, [this] { handlePluginJobComplete(); });
  server->on("/api/plugin-jobs/status", HTTP_GET, [this] { handlePluginJobStatus(); });
#endif

  server->onNotFound([this] { handleNotFound(); });
  LOG_DBG("WEB", "[MEM] Free heap after route setup: %d bytes", ESP.getFreeHeap());

  // Collect WebDAV headers (and Host for the AP captive-portal check, and on
  // plugin boards If-None-Match for plugin file revalidation) and register handler
  const char* davHeaders[] = {"Depth",        "Destination", "Overwrite", "If", "Lock-Token", "Timeout", "Host",
#if CROSSPOINT_SD_PLUGINS
                              "If-None-Match"
#endif
  };
  server->collectHeaders(davHeaders, sizeof(davHeaders) / sizeof(davHeaders[0]));
  server->addHandler(new WebDAVHandler());  // Note: WebDAVHandler will be deleted by WebServer when server is stopped
  LOG_DBG("WEB", "WebDAV handler initialized");

  server->begin();

  // Start WebSocket server for fast binary uploads
  LOG_DBG("WEB", "Starting WebSocket server on port %d...", wsPort);
  wsServer.reset(new WebSocketsServer(wsPort));
  wsInstance = const_cast<CrossPointWebServer*>(this);
  wsServer->begin();
  wsServer->onEvent(wsEventCallback);
  LOG_DBG("WEB", "WebSocket server started");

  udpActive = udp.begin(LOCAL_UDP_PORT);
  LOG_DBG("WEB", "Discovery UDP %s on port %d", udpActive ? "enabled" : "failed", LOCAL_UDP_PORT);

  running = true;

  LOG_DBG("WEB", "Web server started on port %d", port);
  // Show the correct IP based on network mode
  const String ipAddr = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  LOG_DBG("WEB", "Access at http://%s/", ipAddr.c_str());
  LOG_DBG("WEB", "WebSocket at ws://%s:%d/", ipAddr.c_str(), wsPort);
  LOG_DBG("WEB", "[MEM] Free heap after server.begin(): %d bytes", ESP.getFreeHeap());
}

void CrossPointWebServer::releaseRequestArguments() const {
  if (server) static_cast<CrossPointHttpServer*>(server.get())->releaseRequestArguments();
}

void CrossPointWebServer::suspendTransferServices() {
  // Leave the WebSocket server alone mid-upload; killing it would abort the
  // transfer. The fetch just stalls that upload until it completes.
  if (wsServer && !wsUploadInProgress) {
    wsServer->close();
    wsServer.reset();
  }
  if (udpActive) udp.stop();
  LOG_DBG("WEB", "Transfer services suspended, heap %u, max block %u", (unsigned)ESP.getFreeHeap(),
          (unsigned)ESP.getMaxAllocHeap());
}

void CrossPointWebServer::resumeTransferServices() {
  if (!running) return;
  if (!wsServer) {
    auto* ws = new (std::nothrow) WebSocketsServer(wsPort);
    if (ws) {
      wsServer.reset(ws);
      wsServer->begin();
      wsServer->onEvent(wsEventCallback);
    } else {
      LOG_ERR("WEB", "OOM: WebSocket server restart");
    }
  }
  if (udpActive) udpActive = udp.begin(LOCAL_UDP_PORT);
  LOG_DBG("WEB", "Transfer services resumed, heap %u, max block %u", (unsigned)ESP.getFreeHeap(),
          (unsigned)ESP.getMaxAllocHeap());
}

void CrossPointWebServer::abortWsUpload(const char* tag) {
  // Explicit close() required: file-scope global persists beyond function scope
  wsUploadFile.close();
  String filePath = wsUploadPath;
  if (!filePath.endsWith("/")) filePath += "/";
  filePath += wsUploadFileName;
  if (Storage.remove(filePath.c_str())) {
    LOG_DBG(tag, "Deleted incomplete upload: %s", filePath.c_str());
  } else {
    LOG_DBG(tag, "Failed to delete incomplete upload: %s", filePath.c_str());
  }
  wsUploadInProgress = false;
  wsUploadClientNum = 255;
  wsLastProgressSent = 0;
}

void CrossPointWebServer::stop() {
  if (!running || !server) {
    LOG_DBG("WEB", "stop() called but already stopped (running=%d, server=%p)", running, server.get());
    return;
  }

  LOG_DBG("WEB", "STOP INITIATED - setting running=false first");
  running = false;  // Set this FIRST to prevent handleClient from using server

  LOG_DBG("WEB", "[MEM] Free heap before stop: %d bytes", ESP.getFreeHeap());

  // Close any in-progress WebSocket upload and remove partial file
  if (wsUploadInProgress) {
    abortWsUpload("WEB");
  }

  // Stop WebSocket server
  if (wsServer) {
    LOG_DBG("WEB", "Stopping WebSocket server...");
    wsServer->close();
    wsServer.reset();
    wsInstance = nullptr;
    LOG_DBG("WEB", "WebSocket server stopped");
  }

  if (udpActive) {
    udp.stop();
    udpActive = false;
  }

  // Brief delay to allow any in-flight handleClient() calls to complete
  delay(20);

  server->stop();
#if CROSSPOINT_SD_PLUGINS
  pluginJobs.reset();  // the job pool lives for one web session only
#endif
  LOG_DBG("WEB", "[MEM] Free heap after server->stop(): %d bytes", ESP.getFreeHeap());

  // Brief delay before deletion
  delay(10);

  server.reset();
  LOG_DBG("WEB", "Web server stopped and deleted");
  LOG_DBG("WEB", "[MEM] Free heap after delete server: %d bytes", ESP.getFreeHeap());

  // Note: Static upload variables (uploadFileName, uploadPath, uploadError) are declared
  // later in the file and will be cleared when they go out of scope or on next upload
  LOG_DBG("WEB", "[MEM] Free heap final: %d bytes", ESP.getFreeHeap());
}

void CrossPointWebServer::handleClient() {
  static unsigned long lastDebugPrint = 0;

  // Check running flag FIRST before accessing server
  if (!running) {
    return;
  }

  // Double-check server pointer is valid
  if (!server) {
    LOG_DBG("WEB", "WARNING: handleClient called with null server!");
    return;
  }

  // Print debug every 10 seconds to confirm handleClient is being called
  if (millis() - lastDebugPrint > 10000) {
    LOG_DBG("WEB", "handleClient active, server running on port %d | wsServer=%s (port %d)", port,
            wsServer ? "UP" : "NULL", wsPort);
    lastDebugPrint = millis();
  }

  server->handleClient();
  // WebServer otherwise keeps the last request's argument strings allocated
  // until another request arrives. They are no longer observable once its
  // handler returns, so release them now instead of retaining a JSON body.
  releaseRequestArguments();

  // Handle WebSocket events
  if (wsServer) {
    wsServer->loop();
  }

  // Respond to discovery broadcasts
  if (udpActive) {
    int packetSize = udp.parsePacket();
    if (packetSize > 0) {
      char buffer[16];
      int len = udp.read(buffer, sizeof(buffer) - 1);
      if (len > 0) {
        buffer[len] = '\0';
        if (strcmp(buffer, "hello") == 0) {
          String hostname = WiFi.getHostname();
          if (hostname.isEmpty()) {
            hostname = "crosspoint";
          }
          String message = "crosspoint (on " + hostname + ");" + String(wsPort);
          udp.beginPacket(udp.remoteIP(), udp.remotePort());
          udp.write(reinterpret_cast<const uint8_t*>(message.c_str()), message.length());
          udp.endPacket();
        }
      }
    }
  }
}

CrossPointWebServer::WsUploadStatus CrossPointWebServer::getWsUploadStatus() const {
  WsUploadStatus status;
  status.inProgress = wsUploadInProgress;
  status.received = wsUploadReceived;
  status.total = wsUploadSize;
  status.filename = wsUploadFileName.c_str();
  status.lastCompleteName = wsLastCompleteName.c_str();
  status.lastCompleteSize = wsLastCompleteSize;
  status.lastCompleteAt = wsLastCompleteAt;
  return status;
}

static void sendHtmlContent(WebServer* server, const char* data, size_t len) {
  server->sendHeader("Content-Encoding", "gzip");
  server->send_P(200, "text/html", data, len);
}

void CrossPointWebServer::handleRoot() const {
  sendHtmlContent(server.get(), HomePageHtml, sizeof(HomePageHtml));
  LOG_DBG("WEB", "Served root page");
}

void CrossPointWebServer::handleJszip() const {
  server->sendHeader("Content-Encoding", "gzip");
  server->send_P(200, "application/javascript", jszip_minJs, jszip_minJsCompressedSize);
  LOG_DBG("WEB", "Served jszip.min.js");
}

#if CROSSPOINT_SD_PLUGINS
void CrossPointWebServer::handlePluginHostJs() const {
  server->sendHeader("Content-Encoding", "gzip");
  server->send_P(200, "application/javascript", plugin_hostJs, plugin_hostJsCompressedSize);
}
#endif

void CrossPointWebServer::handleNotFound() const {
  String message = "404 Not Found\n\n";
  message += "URI: " + server->uri() + "\n";
  server->send(404, "text/plain", message);
}

void CrossPointWebServer::handleStatus() const {
  // Get correct IP based on AP vs STA mode
  const String ipAddr = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();

  JsonDocument doc;
  doc["version"] = CROSSPOINT_VERSION;
  // Plugin contract (util/FirmwareIdentity.h): the same family and API as
  // upstream CrossPoint 2.0, and exactly the capabilities implemented here
  // (empty with API 0 on boards that build no plugins).
  doc["firmwareFamily"] = firmwareidentity::FAMILY;
  doc["pluginApi"] = firmwareidentity::PLUGIN_API_VERSION;
  doc["pluginCapabilities"] = firmwareidentity::PLUGIN_CAPABILITIES;
#if CROSSPOINT_SD_PLUGINS
  // ?plugin=<name> adds a stable device ID for that plugin, as upstream does:
  // sha256(device secret || lowercased name), 64 hex characters. It cannot be
  // turned back into a hardware ID and differs per plugin, so two services
  // cannot match one reader. Plugins that pair a reader with an account
  // (tesserae, leaf, sleep-dashboard) read it. Stack only: 96 + 32 + 65 bytes.
  if (SETTINGS.pluginsEnabled) {
    String plugin = server->arg("plugin");
    plugin.toLowerCase();  // FAT folder names ignore case
    uint8_t secret[32];
    if (!plugin.isEmpty() && plugin.length() <= 64 && deviceSecret(secret)) {
      uint8_t input[32 + 64];
      memcpy(input, secret, sizeof(secret));
      memcpy(input + sizeof(secret), plugin.c_str(), plugin.length());
      uint8_t hash[32];
      if (wc_Sha256Hash(input, static_cast<word32>(sizeof(secret) + plugin.length()), hash) == 0) {
        char hex[65];
        for (size_t i = 0; i < sizeof(hash); i++) snprintf(hex + 2 * i, 3, "%02x", hash[i]);
        doc["deviceId"] = hex;
      }
    }
  }
#endif
  doc["ip"] = ipAddr;
  doc["mode"] = apMode ? "AP" : "STA";
  doc["rssi"] = apMode ? 0 : WiFi.RSSI();
  doc["freeHeap"] = ESP.getFreeHeap();
  doc["uptime"] = millis() / 1000;
#if FREEINK_DEVICE_X4 || FREEINK_DEVICE_X3
  doc["device"] = gpio.deviceIsX3() ? "X3" : "X4";
#else
  // S3 boards (X4 Pro, X4C) reported "X4" here; use the board name as upstream does.
  doc["device"] = BoardConfig::ACTIVE.name ? BoardConfig::ACTIVE.name : "";
#endif

  String json;
  JsonText::write(doc, json);
  server->send(200, "application/json", json);
}

bool CrossPointWebServer::scanFiles(const char* path, uint32_t offset, uint32_t limit,
                                    const std::function<void(FileInfo)>& callback) const {
  // Absolute bound on raw entries walked per request. A corrupt FAT chain can
  // make openNextFile() loop forever, and the wdt reset below would keep that
  // alive silently — this cap turns it into a logged, terminating request.
  constexpr uint32_t MAX_RAW_ENTRIES = 10000;

  FsFile root = Storage.open(path);
  if (!root) {
    LOG_DBG("WEB", "Failed to open directory: %s", path);
    return false;
  }

  if (!root.isDirectory()) {
    LOG_DBG("WEB", "Not a directory: %s", path);
    root.close();
    return false;
  }

  LOG_DBG("WEB", "Scanning files in: %s (offset=%u limit=%u)", path, static_cast<unsigned>(offset),
          static_cast<unsigned>(limit));

  FsFile file = root.openNextFile();
  char name[500];
  uint32_t visibleIdx = 0;  // Index over non-hidden entries; offset/limit apply to this.
  uint32_t rawCount = 0;
  bool hasMore = false;
  while (file) {
    file.getName(name, sizeof(name));
    auto fileName = String(name);

    // Skip hidden items (starting with ".")
    bool shouldHide = !SETTINGS.showHiddenFiles && fileName.startsWith(".");

    // Check against explicitly hidden items list
    if (!shouldHide) shouldHide = FsHelpers::isSystemFolderName(fileName);

    if (!shouldHide) {
      if (visibleIdx >= offset + limit) {
        // One visible entry past the window is enough to know a next page exists.
        hasMore = true;
        file.close();
        break;
      }
      if (visibleIdx >= offset) {
        FileInfo info;
        info.name = fileName;
        info.isDirectory = file.isDirectory();

        if (info.isDirectory) {
          info.size = 0;
          info.isEpub = false;
        } else {
          info.size = file.size();
          info.isEpub = isEpubFile(info.name);
        }

        callback(info);
      }
      ++visibleIdx;
    }

    file.close();
    if (++rawCount >= MAX_RAW_ENTRIES) {
      LOG_ERR("WEB", "Aborting scan of %s after %u raw entries (corrupt directory?)", path,
              static_cast<unsigned>(rawCount));
      break;
    }
    // TEMP diagnostic (web scan hang triage): progress lines make a slow or
    // looping directory walk visible on serial.
    if (rawCount % 25 == 0) {
      LOG_DBG("WEB", "Scan progress: %u entries in %s, last='%s', heap=%u", static_cast<unsigned>(rawCount), path, name,
              static_cast<unsigned>(ESP.getFreeHeap()));
    }
    yield();               // Yield to allow WiFi and other tasks to process during long scans
    esp_task_wdt_reset();  // Reset watchdog to prevent timeout on large directories
    file = root.openNextFile();
  }
  root.close();
  LOG_DBG("WEB", "Scan complete: %u raw entries in %s, hasMore=%d", static_cast<unsigned>(rawCount), path,
          hasMore ? 1 : 0);
  return hasMore;
}

bool CrossPointWebServer::isEpubFile(const String& filename) const { return FsHelpers::hasEpubExtension(filename); }

void CrossPointWebServer::handleFileList() const {
  sendHtmlContent(server.get(), FilesPageHtml, sizeof(FilesPageHtml));
}

void CrossPointWebServer::handleFileListData() const {
  // Get current path from query string (default to root)
  String currentPath = "/";
  if (server->hasArg("path")) {
    currentPath = server->arg("path");
    // Ensure path starts with /
    if (!currentPath.startsWith("/")) {
      currentPath = "/" + currentPath;
    }
    // Remove trailing slash unless it's root
    if (currentPath.length() > 1 && currentPath.endsWith("/")) {
      currentPath = currentPath.substring(0, currentPath.length() - 1);
    }
  }

  // Pagination: bounds both the SD walk and the streamed response per request,
  // so one huge (or corrupt) directory can't wedge the main loop for minutes.
  constexpr uint32_t DEFAULT_PAGE_SIZE = 100;
  constexpr uint32_t MAX_PAGE_SIZE = 200;
  uint32_t offset = 0;
  uint32_t limit = DEFAULT_PAGE_SIZE;
  // Response shape. This fork's own File Manager pages through the listing and
  // reads {"items":[...],"nextOffset":N}; upstream (and therefore every plugin
  // written against upstream, e.g. the Plugin Store deciding which plugins are
  // already installed) fetches /api/files?path=... with no paging args and
  // expects the bare array that shape replaced. Keying the envelope on whether
  // the caller asked for a page serves both without a second endpoint: no
  // offset/limit means "give me the directory", which is exactly the legacy
  // contract.
  const bool paginated = server->hasArg("offset") || server->hasArg("limit");
  if (server->hasArg("offset")) {
    offset = strtoul(server->arg("offset").c_str(), nullptr, 10);
  }
  if (server->hasArg("limit")) {
    limit = strtoul(server->arg("limit").c_str(), nullptr, 10);
    if (limit == 0) limit = DEFAULT_PAGE_SIZE;
    if (limit > MAX_PAGE_SIZE) limit = MAX_PAGE_SIZE;
  }

  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  server->sendContent(paginated ? "{\"items\":[" : "[");
  char output[512];
  constexpr size_t outputSize = sizeof(output);
  bool seenFirst = false;
  JsonDocument doc;

  const bool hasMore =
      scanFiles(currentPath.c_str(), offset, limit, [this, &output, &doc, seenFirst](const FileInfo& info) mutable {
        doc.clear();
        doc["name"] = info.name;
        doc["size"] = info.size;
        doc["isDirectory"] = info.isDirectory;
        doc["isEpub"] = info.isEpub;

        const size_t written = JsonText::write(doc, output, outputSize);
        if (written >= outputSize) {
          // JSON output truncated; skip this entry to avoid sending malformed JSON
          LOG_DBG("WEB", "Skipping file entry with oversized JSON for name: %s", info.name.c_str());
          return;
        }

        // TEMP diagnostic (web scan hang triage): under heap starvation lwIP can
        // stall each chunk send for seconds, which looks like a hard hang.
        const uint32_t sendStart = millis();
        if (seenFirst) {
          server->sendContent(",");
        } else {
          seenFirst = true;
        }
        server->sendContent(output);
        const uint32_t sendMs = millis() - sendStart;
        if (sendMs > 500) {
          LOG_DBG("WEB", "Slow sendContent: %ums for '%s', heap=%u", static_cast<unsigned>(sendMs), info.name.c_str(),
                  static_cast<unsigned>(ESP.getFreeHeap()));
        }
      });
  if (!paginated) {
    // Legacy shape: the whole (first-page) listing as a bare array. A directory
    // larger than one page is still truncated to it — the caller that wants the
    // rest asks for pages.
    server->sendContent("]");
  } else if (hasMore) {
    char tail[48];
    snprintf(tail, sizeof(tail), "],\"nextOffset\":%u}", static_cast<unsigned>(offset + limit));
    server->sendContent(tail);
  } else {
    server->sendContent("]}");
  }
  // End of streamed response, empty chunk to signal client
  server->sendContent("");
  LOG_DBG("WEB", "Served file listing page for path: %s (offset=%u hasMore=%d)", currentPath.c_str(),
          static_cast<unsigned>(offset), hasMore ? 1 : 0);
}

void CrossPointWebServer::handleDownload() const {
  if (!server->hasArg("path")) {
    server->send(400, "text/plain", "Missing path");
    return;
  }

  String itemPath = server->arg("path");
  if (itemPath.isEmpty() || itemPath == "/") {
    server->send(400, "text/plain", "Invalid path");
    return;
  }
  if (!itemPath.startsWith("/")) {
    itemPath = "/" + itemPath;
  }

  const String itemName = itemPath.substring(itemPath.lastIndexOf('/') + 1);
  if (itemName.startsWith(".") || protectedpaths::isSensitivePath(itemPath.c_str())) {
    server->send(403, "text/plain", "Cannot access system files");
    return;
  }
  if (FsHelpers::isSystemFolderName(itemName)) {
    server->send(403, "text/plain", "Cannot access protected items");
    return;
  }

  if (!Storage.exists(itemPath.c_str())) {
    server->send(404, "text/plain", "Item not found");
    return;
  }

  FsFile file = Storage.open(itemPath.c_str());
  if (!file) {
    server->send(500, "text/plain", "Failed to open file");
    return;
  }
  if (file.isDirectory()) {
    file.close();
    server->send(400, "text/plain", "Path is a directory");
    return;
  }

  String contentType = "application/octet-stream";
  if (isEpubFile(itemPath)) {
    contentType = "application/epub+zip";
  }

  char nameBuf[128] = {0};
  String filename = "download";
  if (file.getName(nameBuf, sizeof(nameBuf))) {
    filename = nameBuf;
  }

  server->setContentLength(file.size());
  server->sendHeader("Content-Disposition", "attachment; filename=\"" + filename + "\"");
  server->send(200, contentType.c_str(), "");

  streamFileToClient(file);
  file.close();
}

void CrossPointWebServer::streamFileToClient(HalFile& file) const {
  NetworkClient client = server->client();
  static constexpr size_t CHUNK_SIZE = 4096;
  // Off the stack: the loop task also runs TLS and SD from this stack, and a
  // 4KB local was a quarter of it.
  auto buffer = makeUniqueNoThrow<uint8_t[]>(CHUNK_SIZE);
  if (!buffer) {
    LOG_ERR("WEB", "OOM: %u byte stream buffer", (unsigned)CHUNK_SIZE);
    return;
  }

  bool ok = true;
  while (ok && file.available()) {
    const int result = file.read(buffer.get(), CHUNK_SIZE);
    if (result <= 0) break;
    const size_t bytesRead = static_cast<size_t>(result);
    size_t totalWritten = 0;
    while (totalWritten < bytesRead) {
      esp_task_wdt_reset();
      const size_t wrote = client.write(buffer.get() + totalWritten, bytesRead - totalWritten);
      if (wrote == 0) {
        ok = false;
        break;
      }
      totalWritten += wrote;
    }
  }
  client.clear();
}

// Diagnostic counters for upload performance analysis
static unsigned long uploadStartTime = 0;
static unsigned long totalWriteTime = 0;
static size_t writeCount = 0;

static bool flushUploadBuffer(CrossPointWebServer::UploadState& state) {
  if (state.bufferPos > 0 && state.file) {
    esp_task_wdt_reset();  // Reset watchdog before potentially slow SD write
    const unsigned long writeStart = millis();
    const size_t written = state.file.write(state.buffer.data(), state.bufferPos);
    totalWriteTime += millis() - writeStart;
    writeCount++;
    esp_task_wdt_reset();  // Reset watchdog after SD write

    if (written != state.bufferPos) {
      LOG_DBG("WEB", "[UPLOAD] Buffer flush failed: expected %d, wrote %d", state.bufferPos, written);
      state.bufferPos = 0;
      return false;
    }
    state.bufferPos = 0;
  }
  return true;
}

static String uploadDestPath(const CrossPointWebServer::UploadState& state) {
  String filePath = state.path;
  if (!filePath.endsWith("/")) filePath += "/";
  filePath += state.fileName;
  return filePath;
}

// The path being written: the destination itself, or "<dest>.part" while replacing.
static String uploadWritePath(const CrossPointWebServer::UploadState& state) {
  return state.staged ? uploadDestPath(state) + ".part" : uploadDestPath(state);
}

void CrossPointWebServer::handleUpload(UploadState& state) const {
  static size_t lastLoggedSize = 0;

  // Reset watchdog at start of every upload callback - HTTP parsing can be slow
  esp_task_wdt_reset();

  // Safety check: ensure server is still valid
  if (!running || !server) {
    LOG_DBG("WEB", "[UPLOAD] ERROR: handleUpload called but server not running!");
    return;
  }

  const HTTPUpload& upload = server->upload();

  if (upload.status == UPLOAD_FILE_START) {
    // Reset watchdog - this is the critical 1% crash point
    esp_task_wdt_reset();

    state.fileName = upload.filename;
    state.size = 0;
    state.success = false;
    state.error = "";
    state.staged = false;
    uploadStartTime = millis();
    lastLoggedSize = 0;
    state.bufferPos = 0;
    totalWriteTime = 0;
    writeCount = 0;

    // Get upload path from query parameter (defaults to root if not specified)
    // Note: We use query parameter instead of form data because multipart form
    // fields aren't available until after file upload completes
    if (!state.replaceTarget.isEmpty()) {
      // /api/book/replace: the destination is the book itself, whatever the browser named the part.
      const int slash = state.replaceTarget.lastIndexOf('/');
      state.fileName = state.replaceTarget.substring(slash + 1);
      state.path = slash > 0 ? state.replaceTarget.substring(0, slash) : "/";
    } else if (server->hasArg("path")) {
      state.path = server->arg("path");
      // Ensure path starts with /
      if (!state.path.startsWith("/")) {
        state.path = "/" + state.path;
      }
      // Remove trailing slash unless it's root
      if (state.path.length() > 1 && state.path.endsWith("/")) {
        state.path = state.path.substring(0, state.path.length() - 1);
      }
    } else {
      state.path = "/";
    }

    LOG_DBG("WEB", "[UPLOAD] START: %s to path: %s", state.fileName.c_str(), state.path.c_str());
    LOG_DBG("WEB", "[UPLOAD] Free heap: %d bytes", ESP.getFreeHeap());

    const String filePath = uploadDestPath(state);
    if (protectedpaths::isSensitivePath(filePath.c_str())) {
      state.error = "Cannot write protected file: " + state.fileName;
      LOG_ERR("WEB", "[UPLOAD] Refused protected path: %s", filePath.c_str());
      return;
    }

    // An existing file is replaced (this fork always overwrote; upstream's
    // `overwrite` flag is accepted and changes nothing). The new copy is staged
    // as "<file>.part" so a failed upload leaves the old file intact.
    esp_task_wdt_reset();
    if (Storage.exists(filePath.c_str())) {
      HalFile existing = Storage.open(filePath.c_str());
      const bool isFolder = existing && existing.isDirectory();
      existing.close();
      if (isFolder) {
        state.error = "A folder with this name already exists: " + state.fileName;
        LOG_DBG("WEB", "[UPLOAD] Folder collision: %s", filePath.c_str());
        return;
      }
      LOG_DBG("WEB", "[UPLOAD] Replacing existing file: %s", filePath.c_str());
      state.staged = true;
    }

    // Open file for writing - this can be slow due to FAT cluster allocation
    esp_task_wdt_reset();
    const String writePath = uploadWritePath(state);
    if (state.staged && Storage.exists(writePath.c_str())) Storage.remove(writePath.c_str());
    if (!Storage.openFileForWrite("WEB", writePath, state.file)) {
      state.error = "Failed to create file on SD card";
      LOG_DBG("WEB", "[UPLOAD] FAILED to create file: %s", writePath.c_str());
      return;
    }
    esp_task_wdt_reset();

    LOG_DBG("WEB", "[UPLOAD] File created successfully: %s", writePath.c_str());
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (state.file && state.error.isEmpty()) {
      // Buffer incoming data and flush when buffer is full
      // This reduces SD card write operations and improves throughput
      const uint8_t* data = upload.buf;
      size_t remaining = upload.currentSize;

      while (remaining > 0) {
        const size_t space = UploadState::UPLOAD_BUFFER_SIZE - state.bufferPos;
        const size_t toCopy = (remaining < space) ? remaining : space;

        memcpy(state.buffer.data() + state.bufferPos, data, toCopy);
        state.bufferPos += toCopy;
        data += toCopy;
        remaining -= toCopy;

        // Flush buffer when full
        if (state.bufferPos >= UploadState::UPLOAD_BUFFER_SIZE) {
          if (!flushUploadBuffer(state)) {
            state.error = "Failed to write to SD card - disk may be full";
            state.file.close();
            Storage.remove(uploadWritePath(state).c_str());
            return;
          }
        }
      }

      state.size += upload.currentSize;

      // Log progress every 100KB
      if (state.size - lastLoggedSize >= 102400) {
        const unsigned long elapsed = millis() - uploadStartTime;
        const float kbps = (elapsed > 0) ? (state.size / 1024.0) / (elapsed / 1000.0) : 0;
        LOG_DBG("WEB", "[UPLOAD] %d bytes (%.1f KB), %.1f KB/s, %d writes", state.size, state.size / 1024.0, kbps,
                writeCount);
        lastLoggedSize = state.size;
      }
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (state.file) {
      // Flush any remaining buffered data
      if (!flushUploadBuffer(state)) {
        state.error = "Failed to write final data to SD card";
      }
      // close() writes the final size: a failed close must not replace the original.
      if (!state.file.close() && state.error.isEmpty()) state.error = "Failed to write final data to SD card";

      if (state.error.isEmpty() && state.staged) {
        esp_task_wdt_reset();  // removing a large original walks its cluster chain
        const String dest = uploadDestPath(state);
        bool originalAside;
        if (state.replaceTarget.isEmpty()) {
          originalAside = Storage.remove(dest.c_str());
        } else {
          // The original stays as <book>.bak. A .bak already there holds an older
          // original and is kept; this one then simply goes.
          const String backup = dest + ".bak";
          originalAside = Storage.exists(backup.c_str()) ? Storage.remove(dest.c_str())
                                                         : Storage.rename(dest.c_str(), backup.c_str());
        }
        if (!originalAside || !Storage.rename(uploadWritePath(state).c_str(), dest.c_str())) {
          LOG_ERR("WEB", "[UPLOAD] Replace failed: %s", dest.c_str());
          // If the original is already gone the staged copy is the only one left: keep it.
          if (Storage.exists(dest.c_str())) {
            state.error = "Failed to replace the existing file";
            Storage.remove(uploadWritePath(state).c_str());
          } else {
            state.error = "Replace failed; the new file is kept as " + state.fileName + ".part";
          }
        }
      } else if (!state.error.isEmpty()) {
        // Drop a partial upload so a truncated book never lands in the library.
        Storage.remove(uploadWritePath(state).c_str());
      }

      if (state.error.isEmpty()) {
        state.success = true;
        const unsigned long elapsed = millis() - uploadStartTime;
        const float avgKbps = (elapsed > 0) ? (state.size / 1024.0) / (elapsed / 1000.0) : 0;
        const float writePercent = (elapsed > 0) ? (totalWriteTime * 100.0 / elapsed) : 0;
        LOG_DBG("WEB", "[UPLOAD] Complete: %s (%d bytes in %lu ms, avg %.1f KB/s)", state.fileName.c_str(), state.size,
                elapsed, avgKbps);
        LOG_DBG("WEB", "[UPLOAD] Diagnostics: %d writes, total write time: %lu ms (%.1f%%)", writeCount, totalWriteTime,
                writePercent);

        // Clear epub cache to prevent stale metadata issues when overwriting files.
        // A replace decides in handleBookReplace() whether the reading position survives.
        if (state.replaceTarget.isEmpty()) {
          clearEpubCacheIfNeeded(uploadDestPath(state));
        }
      }
    }
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    state.bufferPos = 0;  // Discard buffered data
    if (state.file) {
      state.file.close();
      // Delete the incomplete file; a replaced original is untouched.
      Storage.remove(uploadWritePath(state).c_str());
    }
    state.error = "Upload aborted";
    LOG_DBG("WEB", "Upload aborted");
  }
}

void CrossPointWebServer::handleUploadPost(UploadState& state) const {
  if (state.success) {
    // Get full file path for post-processing
    String fullPath = state.path;
    if (!fullPath.endsWith("/")) fullPath += "/";
    fullPath += state.fileName;

    // Clear EPUB cache if needed
    clearEpubCacheIfNeeded(fullPath);

    server->send(200, "text/plain", "File uploaded successfully: " + state.fileName);
  } else {
    const String error = state.error.isEmpty() ? "Unknown error during upload" : state.error;
    server->send(400, "text/plain", error);
  }
}

namespace {

// keep=1: the optimizer left the chapter list as it was, so progress.bin still
// fits the book. Everything laid out from the old content (book.bin, sections,
// cover thumbs, extracted images, the TXT index) goes; the BookFusion cover
// sidecar is artwork, not layout, and stays. Names are collected before anything
// is deleted: removing entries while walking the folder confuses the FAT cursor.
void dropLayoutCache(const String& bookPath) {
  Epub epub(bookPath.c_str(), "/.crosspoint");
  const std::string cacheDir = epub.getCachePath();
  struct Doomed {
    std::string name;
    bool isDir;
  };
  std::vector<Doomed> doomed;
  doomed.reserve(8);
  {
    HalFile dir = Storage.open(cacheDir.c_str());
    if (dir && dir.isDirectory()) {
      for (HalFile entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
        char name[128];
        if (entry.getName(name, sizeof(name)) == 0) continue;
        // Both progress slots (EpubReaderUtils): the newer position may sit in the .bak slot.
        if (strcmp(name, "progress.bin") == 0 || strcmp(name, "progress.bin.bak") == 0 ||
            strcmp(name, ".bookfusion-cover") == 0)
          continue;
        doomed.push_back({name, entry.isDirectory()});
      }
    }
    dir.close();
  }
  for (const auto& d : doomed) {
    esp_task_wdt_reset();  // the sections folder of a long book is many files
    const std::string full = cacheDir + "/" + d.name;
    if (!(d.isDir ? Storage.removeDir(full.c_str()) : Storage.remove(full.c_str()))) {
      LOG_ERR("WEB", "Could not drop %s", full.c_str());
    }
  }
  // Metadata is rebuilt now, as clearEpubCacheIfNeeded() does after an upload. The
  // recents entry carries its own copy of title/author: refresh it, for a metadata edit.
  esp_task_wdt_reset();
  if (epub.load(/*buildIfMissing=*/true, /*skipLoadingCss=*/true)) {
    RECENT_BOOKS.updateTitleAuthor(bookPath.c_str(), epub.getTitle(), epub.getAuthor());
  }
  esp_task_wdt_reset();
  LibraryActivity::invalidateIndexCache();
}

}  // namespace

void CrossPointWebServer::handleBookReplaceData() {
  const HTTPUpload& up = server->upload();
  if (up.status == UPLOAD_FILE_START) {
    const String target = normalizeWebPath(server->arg("path"));
    const bool ok = target != "/" && FsHelpers::hasEpubExtension(target) &&
                    !protectedpaths::isSensitivePath(target.c_str()) && Storage.exists(target.c_str());
    bookReplaceRefused = !ok;
    upload.replaceTarget = ok ? target : "";
    if (!ok) {
      LOG_ERR("WEB", "Refused book replace: %s", target.c_str());
    }
  }
  if (bookReplaceRefused) return;  // the body still streams in; nothing is written
  handleUpload(upload);
}

void CrossPointWebServer::handleBookCover() {
  const String path = normalizeWebPath(server->arg("path"));
  if (path == "/" || !FsHelpers::hasEpubExtension(path) || protectedpaths::isSensitivePath(path.c_str()) ||
      !Storage.exists(path.c_str())) {
    LOG_ERR("WEB", "Refused cover change: %s", path.c_str());
    server->send(400, "application/json", "{\"error\":\"not a book on the card\"}");
    return;
  }
  const String action = server->arg("action");
  const bool remove = action == "remove";
  if (!remove && action != "set") {
    server->send(400, "application/json", "{\"error\":\"action must be set or remove\"}");
    return;
  }

  Epub epub(path.c_str(), "/.crosspoint");
  // "set": the browser has just uploaded "<book>.jpg"; any .jpeg/.png sidecar would only confuse
  // which file wins, so it goes. "remove": all of them go and the book's own cover returns.
  for (const char* ext : {".jpg", ".jpeg", ".png"}) {
    if (!remove && strcmp(ext, ".jpg") == 0) continue;
    const std::string sidecar = epub.sidecarCoverPath(ext);
    if (Storage.exists(sidecar.c_str()) && !Storage.remove(sidecar.c_str())) {
      LOG_ERR("WEB", "Could not remove cover sidecar %s", sidecar.c_str());
    }
  }
  if (!remove && !Storage.exists(epub.sidecarCoverPath(".jpg").c_str())) {
    server->send(400, "application/json", "{\"error\":\"cover image was not uploaded\"}");
    return;
  }

  // Unconditional: a re-upload can keep the same size and, with no clock set, the same FAT time,
  // which the load-time stamp check alone would miss.
  esp_task_wdt_reset();
  epub.invalidateCoverCache();
  epub.syncCoverSidecarStamp();
  LOG_DBG("WEB", "Cover %s for %s", remove ? "removed" : "set", path.c_str());
  server->send(200, "application/json", "{\"ok\":true}");
}

void CrossPointWebServer::handleBookReplace() {
  const String path = upload.replaceTarget;
  upload.replaceTarget = "";  // never leaks into a later /upload
  if (bookReplaceRefused) {
    bookReplaceRefused = false;
    server->send(400, "application/json", "{\"error\":\"not a book on the card\"}");
    return;
  }
  if (!upload.success) {
    JsonDocument doc;
    doc["error"] = upload.error.isEmpty() ? "upload failed" : upload.error.c_str();
    String json;
    JsonText::write(doc, json);
    server->send(400, "application/json", json);
    return;
  }
  const bool keep = server->arg("keep") == "1";
  if (keep) {
    dropLayoutCache(path);
  } else {
    clearEpubCacheIfNeeded(path);
  }
  LOG_DBG("WEB", "Replaced %s (%u B, reading position %s)", path.c_str(), static_cast<unsigned>(upload.size),
          keep ? "kept" : "reset");
  JsonDocument doc;
  doc["ok"] = true;
  doc["keptReadingState"] = keep;
  String json;
  JsonText::write(doc, json);
  server->send(200, "application/json", json);
}

void CrossPointWebServer::handleCreateFolder() const {
  // Get folder name from form data
  if (!server->hasArg("name")) {
    server->send(400, "text/plain", "Missing folder name");
    return;
  }

  const String folderName = server->arg("name");

  // Validate folder name
  if (folderName.isEmpty()) {
    server->send(400, "text/plain", "Folder name cannot be empty");
    return;
  }

  // Get parent path
  String parentPath = "/";
  if (server->hasArg("path")) {
    parentPath = server->arg("path");
    if (!parentPath.startsWith("/")) {
      parentPath = "/" + parentPath;
    }
    if (parentPath.length() > 1 && parentPath.endsWith("/")) {
      parentPath = parentPath.substring(0, parentPath.length() - 1);
    }
  }

  // Build full folder path
  String folderPath = parentPath;
  if (!folderPath.endsWith("/")) folderPath += "/";
  folderPath += folderName;

  LOG_DBG("WEB", "Creating folder: %s", folderPath.c_str());

  // Check if already exists
  if (Storage.exists(folderPath.c_str())) {
    server->send(400, "text/plain", "Folder already exists");
    return;
  }

  // Create the folder
  if (Storage.mkdir(folderPath.c_str())) {
    LOG_DBG("WEB", "Folder created successfully: %s", folderPath.c_str());
    server->send(200, "text/plain", "Folder created: " + folderName);
  } else {
    LOG_DBG("WEB", "Failed to create folder: %s", folderPath.c_str());
    server->send(500, "text/plain", "Failed to create folder");
  }
}

void CrossPointWebServer::handleRename() const {
  if (!server->hasArg("path") || !server->hasArg("name")) {
    server->send(400, "text/plain", "Missing path or new name");
    return;
  }

  String itemPath = normalizeWebPath(server->arg("path"));
  String newName = server->arg("name");
  newName.trim();

  if (itemPath.isEmpty() || itemPath == "/") {
    server->send(400, "text/plain", "Invalid path");
    return;
  }
  if (newName.isEmpty()) {
    server->send(400, "text/plain", "New name cannot be empty");
    return;
  }
  if (newName.indexOf('/') >= 0 || newName.indexOf('\\') >= 0) {
    server->send(400, "text/plain", "Invalid file name");
    return;
  }
  if (isProtectedItemName(newName)) {
    server->send(403, "text/plain", "Cannot rename to protected name");
    return;
  }

  const String itemName = itemPath.substring(itemPath.lastIndexOf('/') + 1);
  if (isProtectedItemName(itemName)) {
    server->send(403, "text/plain", "Cannot rename protected item");
    return;
  }
  if (newName == itemName) {
    server->send(200, "text/plain", "Name unchanged");
    return;
  }

  if (!Storage.exists(itemPath.c_str())) {
    server->send(404, "text/plain", "Item not found");
    return;
  }

  FsFile file = Storage.open(itemPath.c_str());
  if (!file) {
    server->send(500, "text/plain", "Failed to open file");
    return;
  }
  if (file.isDirectory()) {
    file.close();
    server->send(400, "text/plain", "Only files can be renamed");
    return;
  }

  String parentPath = itemPath.substring(0, itemPath.lastIndexOf('/'));
  if (parentPath.isEmpty()) {
    parentPath = "/";
  }
  String newPath = parentPath;
  if (!newPath.endsWith("/")) {
    newPath += "/";
  }
  newPath += newName;

  if (protectedpaths::isSensitivePath(itemPath.c_str()) || protectedpaths::isSensitivePath(newPath.c_str())) {
    file.close();
    server->send(403, "text/plain", "Cannot change protected item");
    return;
  }
  if (Storage.exists(newPath.c_str())) {
    file.close();
    server->send(409, "text/plain", "Target already exists");
    return;
  }

  file.close();
  const bool success = renameCarryingBookState(itemPath, newPath);

  if (success) {
    LOG_DBG("WEB", "Renamed file: %s -> %s", itemPath.c_str(), newPath.c_str());
    server->send(200, "text/plain", "Renamed successfully");
  } else {
    LOG_ERR("WEB", "Failed to rename file: %s -> %s", itemPath.c_str(), newPath.c_str());
    server->send(500, "text/plain", "Failed to rename file");
  }
}

void CrossPointWebServer::handleMove() const {
  if (!server->hasArg("path") || !server->hasArg("dest")) {
    server->send(400, "text/plain", "Missing path or destination");
    return;
  }

  String itemPath = normalizeWebPath(server->arg("path"));
  String destPath = normalizeWebPath(server->arg("dest"));

  if (itemPath.isEmpty() || itemPath == "/") {
    server->send(400, "text/plain", "Invalid path");
    return;
  }
  if (destPath.isEmpty()) {
    server->send(400, "text/plain", "Invalid destination");
    return;
  }

  const String itemName = itemPath.substring(itemPath.lastIndexOf('/') + 1);
  if (isProtectedItemName(itemName)) {
    server->send(403, "text/plain", "Cannot move protected item");
    return;
  }
  if (destPath != "/") {
    const String destName = destPath.substring(destPath.lastIndexOf('/') + 1);
    if (isProtectedItemName(destName)) {
      server->send(403, "text/plain", "Cannot move into protected folder");
      return;
    }
  }

  if (!Storage.exists(itemPath.c_str())) {
    server->send(404, "text/plain", "Item not found");
    return;
  }

  FsFile file = Storage.open(itemPath.c_str());
  if (!file) {
    server->send(500, "text/plain", "Failed to open file");
    return;
  }
  if (file.isDirectory()) {
    file.close();
    server->send(400, "text/plain", "Only files can be moved");
    return;
  }

  if (!Storage.exists(destPath.c_str())) {
    file.close();
    server->send(404, "text/plain", "Destination not found");
    return;
  }
  FsFile destDir = Storage.open(destPath.c_str());
  if (!destDir || !destDir.isDirectory()) {
    if (destDir) {
      destDir.close();
    }
    file.close();
    server->send(400, "text/plain", "Destination is not a folder");
    return;
  }
  destDir.close();

  String newPath = destPath;
  if (!newPath.endsWith("/")) {
    newPath += "/";
  }
  newPath += itemName;

  if (newPath == itemPath) {
    file.close();
    server->send(200, "text/plain", "Already in destination");
    return;
  }
  if (protectedpaths::isSensitivePath(itemPath.c_str()) || protectedpaths::isSensitivePath(newPath.c_str())) {
    file.close();
    server->send(403, "text/plain", "Cannot change protected item");
    return;
  }
  if (Storage.exists(newPath.c_str())) {
    file.close();
    server->send(409, "text/plain", "Target already exists");
    return;
  }

  file.close();
  const bool success = renameCarryingBookState(itemPath, newPath);

  if (success) {
    LOG_DBG("WEB", "Moved file: %s -> %s", itemPath.c_str(), newPath.c_str());
    server->send(200, "text/plain", "Moved successfully");
  } else {
    LOG_ERR("WEB", "Failed to move file: %s -> %s", itemPath.c_str(), newPath.c_str());
    server->send(500, "text/plain", "Failed to move file");
  }
}

void CrossPointWebServer::handleDelete() const {
  // To ensure backwards compatibility, plain `path` is mapped
  // to a single element JSON array.
  bool hasPathArg = server->hasArg("path");
  bool hasPathsArg = server->hasArg("paths");
  // Check 'paths' or `path` argument is provided
  if (!(hasPathArg || hasPathsArg)) {
    server->send(400, "text/plain", "Missing `path` or `paths` argument");
    return;
  }
  if (hasPathArg && hasPathsArg) {
    server->send(400, "text/plain", "Provide either 'path' or 'paths', not both");
    return;
  }

  // Parse paths
  String pathsArg;
  JsonDocument doc;
  DeserializationError error = DeserializationError(DeserializationError::Code::Ok);
  if (hasPathsArg) {
    pathsArg = server->arg("paths");
    error = JsonText::parse(doc, pathsArg);
  } else {
    pathsArg = server->arg("path");
    doc.add(pathsArg);
  }
  if (error) {
    server->send(400, "text/plain", "Invalid paths format");
    return;
  }

  auto paths = doc.as<JsonArray>();
  if (paths.isNull() || paths.size() == 0) {
    server->send(400, "text/plain", "No paths provided");
    return;
  }

  // Iterate over paths and delete each item
  bool allSuccess = true;
  String failedItems;

  for (const auto& p : paths) {
    auto itemPath = p.as<String>();

    // Validate path
    if (itemPath.isEmpty() || itemPath == "/") {
      failedItems += itemPath + " (cannot delete root); ";
      allSuccess = false;
      continue;
    }

    // Ensure path starts with /
    if (!itemPath.startsWith("/")) {
      itemPath = "/" + itemPath;
    }

    // Security check: prevent deletion of protected items
    const String itemName = itemPath.substring(itemPath.lastIndexOf('/') + 1);

    // Hidden/system files and credential stores are protected
    if (itemName.startsWith(".") || protectedpaths::isSensitivePath(itemPath.c_str())) {
      failedItems += itemPath + " (hidden/system file); ";
      allSuccess = false;
      continue;
    }

    // Check against explicitly protected items
    if (FsHelpers::isSystemFolderName(itemName)) {
      failedItems += itemPath + " (protected file); ";
      allSuccess = false;
      continue;
    }

    // Check if item exists
    if (!Storage.exists(itemPath.c_str())) {
      failedItems += itemPath + " (not found); ";
      allSuccess = false;
      continue;
    }

    // Decide whether it's a directory or file by opening it
    bool success = false;
    FsFile f = Storage.open(itemPath.c_str());
    if (f && f.isDirectory()) {
      f.close();
      success = Storage.removeDir(itemPath.c_str());
    } else {
      // It's a file (or couldn't open as dir) — remove file
      if (f) f.close();
      success = Storage.remove(itemPath.c_str());
      clearEpubCacheIfNeeded(itemPath);
    }

    if (!success) {
      failedItems += itemPath + " (deletion failed); ";
      allSuccess = false;
    }
  }

  if (allSuccess) {
    server->send(200, "text/plain", "All items deleted successfully");
  } else {
    server->send(500, "text/plain", "Failed to delete some items: " + failedItems);
  }
}

#if CROSSPOINT_SD_PLUGINS
void CrossPointWebServer::handlePluginRunnerPage() const {
  sendHtmlContent(server.get(), RunnerPageHtml, sizeof(RunnerPageHtml));
  LOG_DBG("WEB", "Served plugin runner page");
}
#endif

void CrossPointWebServer::handlePluginsPage() const {
#if CROSSPOINT_SD_PLUGINS
  sendHtmlContent(server.get(), PluginsPageHtml, sizeof(PluginsPageHtml));
  LOG_DBG("WEB", "Served plugins page");
#else
  // Boards without PSRAM build no plugin support (lib/DevicePolicy); say so
  // rather than 404 the nav tab every page carries.
  server->send(200, "text/html",
               "<!doctype html><meta name=viewport content=\"width=device-width\"><title>Plugins</title>"
               "<p style=\"font-family:sans-serif;margin:2em\">SD-card plugins need the extra memory of the "
               "X4 Pro or X4C. This device keeps its built-in OPDS, BookFusion and dictionary features.</p>"
               "<p style=\"font-family:sans-serif;margin:2em\"><a href=\"/\">Back</a></p>");
#endif
}

void CrossPointWebServer::handleSettingsPage() const {
  sendHtmlContent(server.get(), SettingsPageHtml, sizeof(SettingsPageHtml));
  LOG_DBG("WEB", "Served settings page");
}

void CrossPointWebServer::handleGetSettings() const {
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  server->sendContent("[");

  char output[512];
  constexpr size_t outputSize = sizeof(output);
  bool seenFirst = false;
  JsonDocument doc;

  auto sendOne = [&](const SettingInfo& s) {
    if (!s.key) return;  // Skip ACTION-only entries
    // Mirror the device UI (SettingsActivity.cpp): entries with STR_NONE_OPT category are
    // legacy/hidden/round-trip-only and must not surface as a bogus "None" group on the web.
    if (s.category == StrId::STR_NONE_OPT) return;
    if (s.visibleIf && !s.visibleIf()) return;

    doc.clear();
    doc["key"] = s.key;
    doc["name"] = I18N.get(s.nameId);
    doc["category"] = I18N.get(s.category);

    switch (s.type) {
      case SettingType::TOGGLE: {
        doc["type"] = "toggle";
        if (s.valuePtr) {
          doc["value"] = static_cast<int>(SETTINGS.*(s.valuePtr));
        }
        break;
      }
      case SettingType::ENUM: {
        doc["type"] = "enum";
        if (s.valuePtr) {
          doc["value"] = static_cast<int>(SETTINGS.*(s.valuePtr));
        } else if (s.valueGetter) {
          doc["value"] = static_cast<int>(s.valueGetter());
        }
        JsonArray options = doc["options"].to<JsonArray>();
        for (const auto& opt : s.enumValues) {
          options.add(I18N.get(opt));
        }
        break;
      }
      case SettingType::VALUE: {
        doc["type"] = "value";
        if (s.valuePtr) {
          doc["value"] = static_cast<int>(SETTINGS.*(s.valuePtr));
        }
        doc["min"] = s.valueRange.min;
        doc["max"] = s.valueRange.max;
        doc["step"] = s.valueRange.step;
        break;
      }
      case SettingType::STRING: {
        doc["type"] = "string";
        if (s.stringGetter) {
          doc["value"] = s.stringGetter();
        } else if (s.stringMaxLen > 0) {
          doc["value"] = reinterpret_cast<const char*>(&SETTINGS) + s.stringOffset;
        }
        break;
      }
      default:
        return;
    }

    const char* json = output;
    // Only an entry over the stack buffer touches the heap: fontFamily's
    // option list grows with every SD font family, and skipping it left the
    // web Settings page without a font picker. Sized exactly, freed per entry.
    std::unique_ptr<char[]> large;
    size_t len = JsonText::write(doc, output, outputSize);
    if (len >= outputSize) {
      len = JsonText::measure(doc);
      large.reset(new (std::nothrow) char[len + 1]);
      if (!large) {
        LOG_ERR("WEB", "OOM: setting JSON for %s (%zu bytes)", s.key, len);
        return;
      }
      JsonText::write(doc, large.get(), len + 1);
      json = large.get();
    }

    if (seenFirst) {
      server->sendContent(",");
    } else {
      seenFirst = true;
    }
    server->sendContent(json, len);
    yield();  // each sendContent() is a blocking network write
  };
  forEachUiSetting(sendOne);

  server->sendContent("]");
  server->sendContent("");
  LOG_DBG("WEB", "Served settings API");
}

void CrossPointWebServer::handlePostSettings() {
  if (!server->hasArg("plain")) {
    server->send(400, "text/plain", "Missing JSON body");
    return;
  }

  const String body = server->arg("plain");
  JsonDocument doc;
  const DeserializationError err = JsonText::parse(doc, body);
  if (err) {
    server->send(400, "text/plain", String("Invalid JSON: ") + err.c_str());
    return;
  }

  int applied = 0;

  auto applyOne = [&](const SettingInfo& s) {
    if (!s.key) return;
    if (!doc[s.key].is<JsonVariant>()) return;

    switch (s.type) {
      case SettingType::TOGGLE: {
        const int val = doc[s.key].as<int>() ? 1 : 0;
        if (s.valuePtr) {
          // A changed value is a permanent one, even over a Control Center change.
          if (SETTINGS.*(s.valuePtr) != val) SETTINGS.settingSetByUser(s.valuePtr);
          SETTINGS.*(s.valuePtr) = val;
        }
        applied++;
        break;
      }
      case SettingType::ENUM: {
        const int val = doc[s.key].as<int>();
        if (val >= 0 && val < static_cast<int>(s.enumValues.size())) {
          if (s.valuePtr) {
            if (SETTINGS.*(s.valuePtr) != val) SETTINGS.settingSetByUser(s.valuePtr);
            SETTINGS.*(s.valuePtr) = static_cast<uint8_t>(val);
          } else if (s.valueSetter) {
            s.valueSetter(static_cast<uint8_t>(val));
          }
          applied++;
        }
        break;
      }
      case SettingType::VALUE: {
        const int val = doc[s.key].as<int>();
        if (val >= s.valueRange.min && val <= s.valueRange.max) {
          if (s.valuePtr) {
            SETTINGS.*(s.valuePtr) = static_cast<uint8_t>(val);
          }
          applied++;
        }
        break;
      }
      case SettingType::STRING: {
        const std::string val = doc[s.key].as<std::string>();
        if (s.stringSetter) {
          s.stringSetter(val);
        } else if (s.stringMaxLen > 0) {
          char* ptr = reinterpret_cast<char*>(&SETTINGS) + s.stringOffset;
          strncpy(ptr, val.c_str(), s.stringMaxLen - 1);
          ptr[s.stringMaxLen - 1] = '\0';
        }
        applied++;
        break;
      }
      default:
        break;
    }
  };
  forEachUiSetting(applyOne);

  SETTINGS.saveToFile();

  // Reflect a web-side frontlight change on the hardware immediately.
  halFrontlight.apply(SETTINGS.frontlightBrightness, SETTINGS.frontlightWarmth);

  LOG_DBG("WEB", "Applied %d setting(s)", applied);
  server->send(200, "text/plain", String("Applied ") + String(applied) + " setting(s)");
}

void CrossPointWebServer::handleClearLibraryData() const {
  LOG_DBG("WEB", "Clearing library data (recent books + metadata caches)");

  int clearedCount = 0;
  int failedCount = 0;

  // Delete recent books list
  if (Storage.exists("/.crosspoint/recent.json")) {
    if (Storage.remove("/.crosspoint/recent.json")) {
      clearedCount++;
      LOG_DBG("WEB", "Removed recent.json");
    } else {
      LOG_ERR("WEB", "Failed to remove recent.json");
      failedCount++;
    }
  }

  // Delete all epub_* and xtc_* cache directories (contain chapter/spine/TOC metadata)
  auto root = Storage.open("/.crosspoint");
  if (root && root.isDirectory()) {
    char name[128];
    for (auto file = root.openNextFile(); file; file = root.openNextFile()) {
      file.getName(name, sizeof(name));
      String itemName(name);
      if (file.isDirectory() && (itemName.startsWith("epub_") || itemName.startsWith("xtc_"))) {
        String fullPath = String("/.crosspoint/") + itemName;
        file.close();
        if (Storage.removeDir(fullPath.c_str())) {
          clearedCount++;
          LOG_DBG("WEB", "Removed cache dir: %s", fullPath.c_str());
        } else {
          LOG_ERR("WEB", "Failed to remove cache dir: %s", fullPath.c_str());
          failedCount++;
        }
      } else {
        file.close();
      }
    }
    root.close();
  } else {
    if (root) root.close();
    LOG_ERR("WEB", "Failed to open /.crosspoint directory");
    server->send(500, "text/plain", "Failed to open library data directory");
    return;
  }

  LOG_DBG("WEB", "Library data cleared: %d removed, %d failed", clearedCount, failedCount);

  if (failedCount == 0) {
    server->send(200, "text/plain", String(clearedCount) + " item(s) cleared");
  } else {
    server->send(500, "text/plain", String(clearedCount) + " cleared, " + String(failedCount) + " failed");
  }
}

// WebSocket callback trampoline
void CrossPointWebServer::wsEventCallback(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
  if (wsInstance) {
    wsInstance->onWebSocketEvent(num, type, payload, length);
  }
}

// WebSocket event handler for fast binary uploads
// Protocol:
//   1. Client sends TEXT message: "START:<filename>:<size>:<path>"
//   2. Client sends BINARY messages with file data chunks
//   3. Server sends TEXT "PROGRESS:<received>:<total>" after each chunk
//   4. Server sends TEXT "DONE" or "ERROR:<message>" when complete
void CrossPointWebServer::onWebSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_DISCONNECTED:
      LOG_DBG("WS", "Client %u disconnected", num);
      // Only clean up if this is the client that owns the active upload.
      // A new client may have already started a fresh upload before this
      // DISCONNECTED event fires (race condition on quick cancel + retry).
      if (num == wsUploadClientNum && wsUploadInProgress) {
        abortWsUpload("WS");
      }
      break;

    case WStype_CONNECTED: {
      LOG_DBG("WS", "Client %u connected", num);
      break;
    }

    case WStype_TEXT: {
      // Parse control messages
      String msg = String((char*)payload);
      LOG_DBG("WS", "Text from client %u: %s", num, msg.c_str());

      if (msg.startsWith("START:")) {
        // Reject any START while an upload is already active to prevent
        // leaking the open wsUploadFile handle (owning client re-START included)
        if (wsUploadInProgress) {
          wsServer->sendTXT(num, "ERROR:Upload already in progress");
          break;
        }

        // Parse: START:<filename>:<size>:<path>
        int firstColon = msg.indexOf(':', 6);
        int secondColon = msg.indexOf(':', firstColon + 1);

        if (firstColon > 0 && secondColon > 0) {
          wsUploadFileName = msg.substring(6, firstColon);
          String sizeToken = msg.substring(firstColon + 1, secondColon);
          bool sizeValid = sizeToken.length() > 0;
          int digitStart = (sizeValid && sizeToken[0] == '+') ? 1 : 0;
          if (digitStart > 0 && sizeToken.length() < 2) sizeValid = false;
          for (int i = digitStart; i < (int)sizeToken.length() && sizeValid; i++) {
            if (!isdigit((unsigned char)sizeToken[i])) sizeValid = false;
          }
          if (!sizeValid) {
            LOG_DBG("WS", "START rejected: invalid size token '%s'", sizeToken.c_str());
            wsServer->sendTXT(num, "ERROR:Invalid START format");
            return;
          }
          wsUploadSize = sizeToken.toInt();
          wsUploadPath = msg.substring(secondColon + 1);
          wsUploadReceived = 0;
          wsLastProgressSent = 0;
          wsUploadStartTime = millis();

          // Ensure path is valid
          if (!wsUploadPath.startsWith("/")) wsUploadPath = "/" + wsUploadPath;
          if (wsUploadPath.length() > 1 && wsUploadPath.endsWith("/")) {
            wsUploadPath = wsUploadPath.substring(0, wsUploadPath.length() - 1);
          }

          // Build file path
          String filePath = wsUploadPath;
          if (!filePath.endsWith("/")) filePath += "/";
          filePath += wsUploadFileName;

          LOG_DBG("WS", "Starting upload: %s (%d bytes) to %s", wsUploadFileName.c_str(), wsUploadSize,
                  filePath.c_str());

          // Check if file exists and remove it
          esp_task_wdt_reset();
          if (Storage.exists(filePath.c_str())) {
            Storage.remove(filePath.c_str());
          }

          // Open file for writing
          esp_task_wdt_reset();
          if (!Storage.openFileForWrite("WS", filePath, wsUploadFile)) {
            wsServer->sendTXT(num, "ERROR:Failed to create file");
            wsUploadInProgress = false;
            wsUploadClientNum = 255;
            return;
          }
          esp_task_wdt_reset();

          // Zero-byte upload: complete immediately without waiting for BIN frames
          if (wsUploadSize == 0) {
            // Explicit close() required: file-scope global persists beyond function scope
            wsUploadFile.close();
            wsLastCompleteName = wsUploadFileName;
            wsLastCompleteSize = 0;
            wsLastCompleteAt = millis();
            LOG_DBG("WS", "Zero-byte upload complete: %s", filePath.c_str());
            clearEpubCacheIfNeeded(filePath);
            wsServer->sendTXT(num, "DONE");
            wsLastProgressSent = 0;
            break;
          }

          wsUploadClientNum = num;
          wsUploadInProgress = true;
          wsServer->sendTXT(num, "READY");
        } else {
          wsServer->sendTXT(num, "ERROR:Invalid START format");
        }
      }
      break;
    }

    case WStype_BIN: {
      if (!wsUploadInProgress || !wsUploadFile || num != wsUploadClientNum) {
        wsServer->sendTXT(num, "ERROR:No upload in progress");
        return;
      }

      // Write binary data directly to file
      size_t remaining = wsUploadSize - wsUploadReceived;
      if (length > remaining) {
        abortWsUpload("WS");
        wsServer->sendTXT(num, "ERROR:Upload overflow");
        return;
      }
      esp_task_wdt_reset();
      size_t written = wsUploadFile.write(payload, length);
      esp_task_wdt_reset();

      if (written != length) {
        abortWsUpload("WS");
        wsServer->sendTXT(num, "ERROR:Write failed - disk full?");
        return;
      }

      wsUploadReceived += written;

      // Send progress update (every 64KB or at end)
      if (wsUploadReceived - wsLastProgressSent >= 65536 || wsUploadReceived >= wsUploadSize) {
        String progress = "PROGRESS:" + String(wsUploadReceived) + ":" + String(wsUploadSize);
        wsServer->sendTXT(num, progress);
        wsLastProgressSent = wsUploadReceived;
      }

      // Check if upload complete
      if (wsUploadReceived >= wsUploadSize) {
        // Explicit close() required: file-scope global persists beyond function scope
        wsUploadFile.close();
        wsUploadInProgress = false;
        wsUploadClientNum = 255;

        wsLastCompleteName = wsUploadFileName;
        wsLastCompleteSize = wsUploadSize;
        wsLastCompleteAt = millis();

        unsigned long elapsed = millis() - wsUploadStartTime;
        float kbps = (elapsed > 0) ? (wsUploadSize / 1024.0) / (elapsed / 1000.0) : 0;

        LOG_DBG("WS", "Upload complete: %s (%d bytes in %lu ms, %.1f KB/s)", wsUploadFileName.c_str(), wsUploadSize,
                elapsed, kbps);

        // Clear epub cache to prevent stale metadata issues when overwriting files
        String filePath = wsUploadPath;
        if (!filePath.endsWith("/")) filePath += "/";
        filePath += wsUploadFileName;
        clearEpubCacheIfNeeded(filePath);

        wsServer->sendTXT(num, "DONE");
        wsLastProgressSent = 0;
      }
      break;
    }

    default:
      break;
  }
}

// --- Font management handlers ---

void CrossPointWebServer::handleFontsPage() const {
  sendHtmlContent(server.get(), FontsPageHtml, sizeof(FontsPageHtml));
  LOG_DBG("WEB", "Served fonts page");
}

void CrossPointWebServer::handleFontList() const {
  // Pick up any uploads/deletes that happened since the last reader load.
  const_cast<SdCardFontSystem&>(sdFontSystem).refreshIfDirty();
  const auto& families = sdFontSystem.registry().getFamilies();

  // Stream one family per chunk. With many families the whole document plus
  // its serialized String copy did not fit in a DRAM-only board's heap, and
  // the Fonts page (and the font picker data behind it) failed to load.
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  char head[96];
  // Whether this build renders .ttf/.otf files (PSRAM boards); the page uses it
  // to decide which files the upload form accepts.
  snprintf(head, sizeof(head), "{\"maxFamilies\":%d,\"vectorFonts\":%s,\"families\":[",
           static_cast<int>(SdCardFontRegistry::MAX_SD_FAMILIES), CROSSPOINT_VECTOR_FONTS != 0 ? "true" : "false");
  server->sendContent(head);

  JsonDocument doc;
  // One serialization buffer reused across families; regrown only for a
  // larger entry (a few hundred bytes), freed before the regrow so two are
  // never held at once.
  std::unique_ptr<char[]> buf;
  size_t bufSize = 0;
  bool first = true;
  for (const auto& family : families) {
    doc.clear();
    doc["name"] = family.name;

    // A vector family has no fixed sizes: its file entries carry pointSize 0.
    JsonArray sizes = doc["sizes"].to<JsonArray>();
    for (uint8_t s : family.availableSizes()) {
      if (s != 0) sizes.add(s);
    }

    JsonArray files = doc["files"].to<JsonArray>();
    char path[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
    for (const auto& file : family.files) {
      if (!family.filePath(file, path, sizeof(path))) continue;
      JsonObject fileObj = files.add<JsonObject>();
      const char* name = strrchr(path, '/');
      fileObj["name"] = name ? name + 1 : path;

      FsFile f;
      if (Storage.openFileForRead("WEB", path, f)) {
        fileObj["size"] = static_cast<unsigned long>(f.size());
        f.close();
      } else {
        fileObj["size"] = 0;
      }
    }

    const size_t len = 1 + JsonText::measure(doc);  // leading comma + entry
    if (!doc.overflowed() && len + 1 > bufSize) {
      buf.reset();
      buf.reset(new (std::nothrow) char[len + 1]);
      bufSize = buf ? len + 1 : 0;
    }
    if (doc.overflowed() || !buf) {
      // Leave the JSON unterminated so the page reports a failed load rather
      // than a silently short list.
      LOG_ERR("WEB", "OOM: font list entry (%zu bytes)", len);
      server->sendContent("");
      return;
    }
    buf[0] = ',';
    JsonText::write(doc, buf.get() + 1, bufSize - 1);
    const size_t skip = first ? 1 : 0;  // no comma before the first entry
    first = false;
    server->sendContent(buf.get() + skip, len - skip);
    yield();  // each sendContent() is a blocking network write
  }

  server->sendContent("]}");
  server->sendContent("");
}

void CrossPointWebServer::handleFontUploadData() {
  HTTPUpload& upload = server->upload();

  switch (upload.status) {
    case UPLOAD_FILE_START: {
      esp_task_wdt_reset();
      String family = server->arg("family");
      fontUpload.file = HalFile();
      fontUpload.familyName.clear();
      fontUpload.filePath.clear();
      fontUpload.valid = false;
      fontUpload.magicChecked = false;
      fontUpload.isVector = false;
      fontUpload.error = nullptr;
      fontUpload.bytesWritten = 0;
      fontUpload.bufferPos = 0;

      if (!FontInstaller::isValidFamilyName(family.c_str())) {
        LOG_ERR("WEB", "Invalid font family name: %s", family.c_str());
        fontUpload.error = "Invalid font family name";
        break;
      }

      // Sanitise the uploaded filename (spaces, %, etc. -> '_') rather than rejecting it,
      // so fonts like "lexend 700 12 15_12.cpfont" install as "lexend_700_12_15_12.cpfont".
      char sanitizedName[128];
      if (FontInstaller::hasVectorFontExtension(upload.filename.c_str())) {
#if CROSSPOINT_VECTOR_FONTS
        // The family name is what gets stored as the selected font (31 characters).
        if (family.length() > 31) {
          fontUpload.error = "Font family name is longer than 31 characters";
          break;
        }
        if (!FontInstaller::sanitizeVectorFontFilename(upload.filename.c_str(), sanitizedName, sizeof(sanitizedName))) {
          LOG_ERR("WEB", "Invalid font filename: %s", upload.filename.c_str());
          fontUpload.error = "Invalid font filename";
          break;
        }
        fontUpload.isVector = true;
#else
        // No PSRAM on this board: a TrueType/OpenType file has nowhere to live.
        LOG_ERR("WEB", "Vector font upload refused (no PSRAM): %s", upload.filename.c_str());
        fontUpload.error =
            "TrueType/OpenType fonts need an X4 Pro or X4C. Convert the font to .cpfont for this device.";
        break;
#endif
      } else if (!FontInstaller::sanitizeCpfontFilename(upload.filename.c_str(), sanitizedName,
                                                        sizeof(sanitizedName))) {
        LOG_ERR("WEB", "Invalid font filename: %s", upload.filename.c_str());
        fontUpload.error = "Not a .cpfont file";
        break;
      }
      if (strcmp(sanitizedName, upload.filename.c_str()) != 0) {
        LOG_DBG("WEB", "Sanitised font filename: %s -> %s", upload.filename.c_str(), sanitizedName);
      }

      fontUpload.familyName = family.c_str();

      FontInstaller installer(sdFontSystem.registry());
      if (!installer.ensureFamilyDir(family.c_str())) {
        LOG_ERR("WEB", "Failed to create font family dir");
        fontUpload.error = "Could not create the font folder on the SD card";
        break;
      }

      char path[128];
      FontInstaller::buildFontPath(family.c_str(), sanitizedName, path, sizeof(path));
      fontUpload.filePath = path;

      if (!Storage.openFileForWrite("WEB", path, fontUpload.file)) {
        LOG_ERR("WEB", "Failed to open font file for write: %s", path);
        fontUpload.error = "Could not write to the SD card";
        break;
      }

      fontUpload.valid = true;
      LOG_DBG("WEB", "Font upload started: %s -> %s", sanitizedName, path);
      break;
    }

    case UPLOAD_FILE_WRITE: {
      if (!fontUpload.valid) break;
      esp_task_wdt_reset();

      if (!fontUpload.magicChecked && upload.currentSize >= 8) {
        bool magicOk;
        if (fontUpload.isVector) {
          // sfnt versions: 0x00010000 (TrueType), "OTTO" (CFF), "true" (Apple).
          static constexpr uint8_t kTrueTypeMagic[4] = {0x00, 0x01, 0x00, 0x00};
          magicOk = memcmp(upload.buf, kTrueTypeMagic, 4) == 0 || memcmp(upload.buf, "OTTO", 4) == 0 ||
                    memcmp(upload.buf, "true", 4) == 0;
        } else {
          magicOk = memcmp(upload.buf, "CPFONT\0\0", 8) == 0;
        }
        if (!magicOk) {
          LOG_ERR("WEB", "Invalid font magic bytes");
          fontUpload.valid = false;
          fontUpload.error = fontUpload.isVector ? "Not a TrueType/OpenType font file" : "Invalid .cpfont file";
          break;
        }
        fontUpload.magicChecked = true;
      }
#if CROSSPOINT_VECTOR_FONTS
      // A vector font is held whole in PSRAM; one over the cap would upload
      // fine and then never appear in the font list.
      if (fontUpload.isVector &&
          fontUpload.bytesWritten + fontUpload.bufferPos + upload.currentSize > TtfEpdFont::MAX_FILE_BYTES) {
        LOG_ERR("WEB", "Vector font upload over %u bytes", static_cast<unsigned>(TtfEpdFont::MAX_FILE_BYTES));
        fontUpload.valid = false;
        fontUpload.error = "Font file is larger than 3 MB. Convert it to .cpfont instead.";
        break;
      }
#endif

      size_t remaining = upload.currentSize;
      const uint8_t* src = upload.buf;
      while (remaining > 0) {
        size_t space = FontUploadState::BUFFER_SIZE - fontUpload.bufferPos;
        size_t chunk = (remaining < space) ? remaining : space;
        memcpy(fontUpload.buffer.data() + fontUpload.bufferPos, src, chunk);
        fontUpload.bufferPos += chunk;
        src += chunk;
        remaining -= chunk;

        if (fontUpload.bufferPos >= FontUploadState::BUFFER_SIZE) {
          fontUpload.file.write(fontUpload.buffer.data(), fontUpload.bufferPos);
          fontUpload.bytesWritten += fontUpload.bufferPos;
          fontUpload.bufferPos = 0;
          esp_task_wdt_reset();
        }
      }
      break;
    }

    case UPLOAD_FILE_END: {
      if (fontUpload.valid && fontUpload.bufferPos > 0) {
        fontUpload.file.write(fontUpload.buffer.data(), fontUpload.bufferPos);
        fontUpload.bytesWritten += fontUpload.bufferPos;
        fontUpload.bufferPos = 0;
      }
      if (fontUpload.file.isOpen()) {
        fontUpload.file.close();
      }

      if (!fontUpload.valid && !fontUpload.filePath.empty()) {
        Storage.remove(fontUpload.filePath.c_str());
      }

      LOG_DBG("WEB", "Font upload end: valid=%d, %zu bytes", fontUpload.valid, fontUpload.bytesWritten);
      break;
    }

    case UPLOAD_FILE_ABORTED: {
      fontUpload.file.close();
      if (!fontUpload.filePath.empty()) {
        Storage.remove(fontUpload.filePath.c_str());
      }
      fontUpload.valid = false;
      LOG_DBG("WEB", "Font upload aborted");
      break;
    }
  }
}

void CrossPointWebServer::handleFontUpload() {
  if (fontUpload.valid) {
    sdFontSystem.markRegistryDirty();
    server->send(200, "application/json", "{\"ok\":true}");
    LOG_DBG("WEB", "Font upload complete: %s", fontUpload.filePath.c_str());
  } else {
    // Every message is a string literal with no characters that need JSON escaping.
    String body = "{\"error\":\"";
    body += fontUpload.error ? fontUpload.error : "Invalid font file";
    body += "\"}";
    server->send(400, "application/json", body);
  }
}

void CrossPointWebServer::handleFontDelete() {
  String body = server->arg("plain");
  JsonDocument doc;
  DeserializationError err = JsonText::parse(doc, body);

  if (err || !doc["family"].is<const char*>()) {
    server->send(400, "application/json", "{\"error\":\"Invalid request\"}");
    return;
  }

  const char* familyName = doc["family"];
  FontInstaller installer(sdFontSystem.registry());
  auto result = installer.deleteFamily(familyName);

  if (result == FontInstaller::Error::OK) {
    sdFontSystem.markRegistryDirty();
    server->send(200, "application/json", "{\"ok\":true}");
    LOG_DBG("WEB", "Deleted font family: %s", familyName);
  } else {
    server->send(500, "application/json", "{\"error\":\"Delete failed\"}");
    LOG_ERR("WEB", "Failed to delete font family: %s", familyName);
  }
}
