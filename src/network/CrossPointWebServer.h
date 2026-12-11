#pragma once

#include <DevicePolicy.h>
#include <HalStorage.h>
#if CROSSPOINT_SD_PLUGINS
#include <ArduinoJson.h>
#endif
#include <NetworkUdp.h>
#include <WebServer.h>
#include <WebSocketsServer.h>

#include <memory>
#include <string>
#include <vector>

// Structure to hold file information
struct FileInfo {
  String name;
  size_t size;
  bool isEpub;
  bool isDirectory;
};

class CrossPointWebServer {
 public:
  struct WsUploadStatus {
    bool inProgress = false;
    size_t received = 0;
    size_t total = 0;
    std::string filename;
    std::string lastCompleteName;
    size_t lastCompleteSize = 0;
    unsigned long lastCompleteAt = 0;
  };

  // Used by POST upload handler
  struct UploadState {
    FsFile file;
    String fileName;
    String path = "/";
    size_t size = 0;
    bool success = false;
    String error = "";
    // Replacing an existing file: data goes to "<file>.part", which replaces
    // the file only after the whole upload is written.
    bool staged = false;
    // /api/book/replace: the exact book being replaced. Empty for /upload, whose
    // destination is the "path" folder plus the uploaded file's own name. Set, the
    // original steps aside as "<file>.bak" instead of being removed, and the cache
    // is left for handleBookReplace() to decide about.
    String replaceTarget;

    // Upload write buffer - batches small writes into larger SD card operations
    // 4KB is a good balance: large enough to reduce syscall overhead, small enough
    // to keep individual write times short and avoid watchdog issues
    static constexpr size_t UPLOAD_BUFFER_SIZE = 4096;  // 4KB buffer
    std::vector<uint8_t> buffer;
    size_t bufferPos = 0;

    UploadState() { buffer.resize(UPLOAD_BUFFER_SIZE); }
  } upload;

  CrossPointWebServer();
  ~CrossPointWebServer();

  // Start the web server (call after WiFi is connected)
  void begin();

  // Stop the web server
  void stop();

  // Call this periodically to handle client requests
  void handleClient();

  // Check if server is running
  bool isRunning() const { return running; }

  WsUploadStatus getWsUploadStatus() const;

  // Get the port number
  uint16_t getPort() const { return port; }

 private:
  std::unique_ptr<WebServer> server = nullptr;
  std::unique_ptr<WebSocketsServer> wsServer = nullptr;
  bool running = false;
  bool apMode = false;  // true when running in AP mode, false for STA mode
  uint16_t port = 80;
  uint16_t wsPort = 81;  // WebSocket port
  NetworkUDP udp;
  bool udpActive = false;

  // WebSocket upload state
  void onWebSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length);
  static void wsEventCallback(uint8_t num, WStype_t type, uint8_t* payload, size_t length);
  void abortWsUpload(const char* tag);

  // File scanning. Walks `path` and invokes the callback for visible (non-hidden)
  // entries with index in [offset, offset+limit). Returns true if at least one
  // more visible entry exists past that window (i.e. the client should request
  // another page). Bounds the raw directory walk so a corrupt FAT chain can't
  // spin the main loop forever.
  bool scanFiles(const char* path, uint32_t offset, uint32_t limit,
                 const std::function<void(FileInfo)>& callback) const;
  String formatFileSize(size_t bytes) const;
  bool isEpubFile(const String& filename) const;

  // Request handlers
  void handleRoot() const;
  void handleJszip() const;
  void handleNotFound() const;
  void handleStatus() const;
  void handleFileList() const;
  void handleFileListData() const;
  void handleDownload() const;
  // Streams an already-open file to the client in 4KB chunks, feeding the
  // watchdog per write and aborting cleanly (rather than looping past a dead
  // connection) if a write stalls. Caller sets headers/content-length and
  // closes the file.
  void streamFileToClient(HalFile& file) const;
  // Frees the WebServer's retained copy of the last request's arguments (the
  // whole POST body for a JSON request). Called after every handleClient() and
  // by handlers that want that memory back before an outbound TLS call.
  void releaseRequestArguments() const;
  // An outbound transfer blocks the serving task for its whole duration, so
  // the WebSocket server and discovery UDP cannot answer anyone until it
  // finishes; their buffers are worth more as TLS headroom. Used by plugin
  // fetches and the BookFusion download.
  void suspendTransferServices();
  void resumeTransferServices();
  void handleUpload(UploadState& state) const;
  void handleUploadPost(UploadState& state) const;
  // POST /api/book/replace?path=<book.epub>&keep=0|1 (multipart: the new book). The
  // File Manager's in-place optimize: swaps the optimized copy in over the book,
  // keeping the original as .bak. keep=1 keeps the reading position (the chapter
  // list did not change); otherwise the book starts afresh, as after a re-upload.
  void handleBookReplace();
  void handleBookCover();
  void handleBookReplaceData();
  // /api/book/replace was asked for something that is not a book on the card; the
  // body is read and dropped, and the POST completion answers 400.
  bool bookReplaceRefused = false;
  void handleCreateFolder() const;
  void handleRename() const;
  void handleMove() const;
  void handleDelete() const;

  // Settings handlers
  void handleSettingsPage() const;
  void handleGetSettings() const;
  void handlePostSettings();
  void handleClearLibraryData() const;

  // Saved OPDS catalogs / WiFi networks (CrossPointWebServerCredentials.cpp)
  void handleGetOpdsServers() const;   // GET  /api/opds
  void handlePostOpdsServer();         // POST /api/opds        -> add, or update by index
  void handleDeleteOpdsServer();       // POST /api/opds/delete -> {index}
  void handleGetWifiNetworks() const;  // GET  /api/wifi
  void handlePostWifiNetwork();        // POST /api/wifi        -> add, or update by index
  void handleDeleteWifiNetwork();      // POST /api/wifi/delete -> {index}

  // Font management handlers
  void handleFontsPage() const;
  void handleFontList() const;
  void handleFontUpload();
  void handleFontUploadData();
  void handleFontDelete();

  // BookFusion library (CrossPointWebServerBookFusion.cpp). Uses the account
  // already linked on the device; the web UI has no login of its own.
  void handleBookFusionPage() const;        // GET  /bookfusion
  void handleBookFusionStatus() const;      // GET  /api/bookfusion/status
  void handleBookFusionShelves();           // GET  /api/bookfusion/shelves
  void handleBookFusionBooks();             // GET  /api/bookfusion/books?page&list&shelf&q
  void handleBookFusionDownload();          // POST /api/bookfusion/download (form: the book's fields)
  void handleBookFusionLocalBooks() const;  // GET  /api/bookfusion/local-books -> EPUBs on the card
  void handleBookFusionLink() const;        // POST /api/bookfusion/link   (form: path, id, cover)
  void handleBookFusionUnlink() const;      // POST /api/bookfusion/unlink (form: path)

  // Sleep themes (CrossPointWebServerSleepThemes.cpp)
  void handleSleepThemesPage() const;  // GET /sleep-themes
  void handleSleepThemeVars() const;   // GET /api/sleep-theme/vars

  // SD-card plugins page. Serves the browser plugin host on the boards that
  // build plugin support (CROSSPOINT_SD_PLUGINS) and a short explanation on
  // the others, so the nav tab every page carries never 404s.
  void handlePluginsPage() const;  // GET /plugins

#if CROSSPOINT_SD_PLUGINS
  // Browser-side plugins: JS bundles on the SD card (/.crosspoint/plugins/<name>/
  // or /plugins/<name>/) that the /plugins page discovers, loads and runs. The
  // device gives them what a static page cannot have: an outbound HTTPS relay
  // (the browser can't call other origins), a download-to-SD fetch, and small
  // SD writes. Implemented in CrossPointWebServerPlugins.cpp.
  //
  // Reads the POST body as JSON into `out`, sending the matching 400 itself
  // on a missing/malformed body. Returns false when it already responded.
  bool readJsonBody(JsonDocument& out) const;
  // 403 "plugin system disabled" (true) while the Plugins setting is off.
  bool rejectIfPluginsDisabled() const;
  void handlePluginHostJs() const;     // GET /plugin-host.js, /js/plugin-host.js -> shared browser host
  void handlePluginList() const;       // GET  /api/plugins   -> discovered plugins
  void handlePluginInstalled() const;  // GET  /api/plugins/installed -> every plugin folder, for the list
  void handlePluginRemove() const;     // POST /api/plugins/remove    name=<folder> -> delete it
  void handlePluginFile() const;       // GET  /plugin?name&file -> serve SD file
  // GET /plugins-run: the headless job runner — every plugin loaded with its
  // UI hidden, so registered actions execute jobs while the page stays open.
  void handlePluginRunnerPage() const;
  void handleRelay();     // POST /api/relay     -> device makes an HTTP(S) call
  void handleCrypto();    // POST /api/crypto    -> generic wolfCrypt primitive (CrossPointWebServerCrypto.cpp)
  void handleFetch();     // POST /api/fetch     -> device downloads a URL to SD
  void handlePluginFs();  // POST /api/plugin-fs -> plugin writes a small file to SD

  // Plugin job queue: an external caller (or one plugin, via the device) hands
  // a plugin work to do; any open /plugins page hosting that plugin claims and
  // runs it. The firmware stores small opaque {plugin, action, args} blobs and
  // never interprets them. Fixed pool of MAX_PLUGIN_JOBS slots, allocated the
  // first time a job is submitted and freed with stop(): ordinary File
  // Transfer sessions never hold it. No allocation per job, oldest finished
  // slot recycled.
  struct PluginJob {
    uint32_t id = 0;         // 0 = empty slot
    uint32_t updatedAt = 0;  // millis() of last state change
    uint8_t state = 0;
    char plugin[24] = {0};
    char action[24] = {0};
    char args[192] = {0};    // JSON object, stored verbatim
    char result[192] = {0};  // JSON object from the executor
  };
  static constexpr uint8_t JOB_EMPTY = 0;
  static constexpr uint8_t JOB_PENDING = 1;
  static constexpr uint8_t JOB_RUNNING = 2;
  static constexpr uint8_t JOB_DONE = 3;
  static constexpr uint8_t JOB_ERROR = 4;
  static constexpr size_t MAX_PLUGIN_JOBS = 6;
  static constexpr uint32_t PLUGIN_JOB_LEASE_MS = 10UL * 60 * 1000;
  std::unique_ptr<PluginJob[]> pluginJobs;  // null until the first job
  uint32_t nextPluginJobId = 1;
  PluginJob* allocPluginJob();
  void handlePluginJobSubmit();    // POST /api/plugin-jobs          -> {id}
  void handlePluginJobClaim();     // GET  /api/plugin-jobs/claim    -> next pending job
  void handlePluginJobComplete();  // POST /api/plugin-jobs/complete -> executor posts the outcome
  void handlePluginJobStatus();    // GET  /api/plugin-jobs/status   -> caller polls

#endif

  // Font upload state
  struct FontUploadState {
    FsFile file;
    std::string familyName;
    std::string filePath;
    bool valid = false;
    bool magicChecked = false;
    bool isVector = false;  // .ttf/.otf upload (builds with CROSSPOINT_VECTOR_FONTS) vs .cpfont
    // Why the upload was refused, for the browser. Points at a string literal.
    const char* error = nullptr;
    size_t bytesWritten = 0;
    static constexpr size_t BUFFER_SIZE = 4096;
    std::vector<uint8_t> buffer;
    size_t bufferPos = 0;

    FontUploadState() { buffer.resize(BUFFER_SIZE); }
  } fontUpload;
};
