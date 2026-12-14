#pragma once

#include <DevicePolicy.h>

#if CROSSPOINT_SD_PLUGINS  // SD-card plugins: PSRAM boards only, see lib/DevicePolicy
#include <I18n.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "PluginCatalogPaging.h"
#include "activities/Activity.h"
#include "components/themes/BaseTheme.h"
#include "util/ButtonNavigator.h"
#include "util/PluginHttp.h"

class HalFile;
namespace freeink {
class SecureHttpClient;
}

// One installed SD plugin, as surfaced in the plugin picker. Web-only plugins
// (plugin.js without a device.json) are listed too: opening one shows its
// description and README (PluginInfoActivity), since their UI lives in the
// web interface.
struct PluginRef {
  std::string name;          // folder name
  std::string dir;           // "<root>/<name>", where discovery found it
  std::string title;         // from device.json or manifest.json (falls back to name)
  std::string description;   // one-line summary, if provided
  std::string manifestPath;  // device.json path, "" for a web-only plugin
  std::string readmePath;    // README.md path, "" when absent
  // device.json has browse.url: an openable catalog. An events-only
  // device.json (background plugin) opens its info screen instead.
  bool hasCatalog = false;
  // Not a plugin on the card: the picker's "Plugin Hub" row, shown while the
  // Hub is not installed. Opening it installs the Hub; a hold hides the row.
  bool hubInstaller = false;
};

// Scans every plugin folder across the SD plugin roots. Called on demand
// (when the picker opens), so nothing stays resident while it is closed.
std::vector<PluginRef> discoverPlugins();

// Cheap check for the home screen: true if any plugin folder exists (a folder
// under a plugin root holding plugin.js or device.json). Reads no manifests.
bool anyPluginInstalled();

/**
 * The single on-device Plugins screen: a picker over the installed
 * device.json plugins, morphing into the generic catalog browser the picked
 * plugin's manifest drives. The manifest is pure data (URL/header/body
 * templates plus JSON field paths), so a new service is an SD card file, not
 * firmware. Anything the vocabulary cannot express stays in the plugin's
 * browser-side plugin.js.
 *
 * Drawn with the firmware's own UITheme lists (GUI.drawList / drawHeader /
 * drawButtonHints), the same surface Settings and the BookFusion browser use,
 * so the plugin screens follow the active theme and the Full Touch tap model
 * (TouchListNav) like every other list in the firmware.
 */
class PluginCatalogActivity final : public Activity {
 public:
  enum class State {
    PLUGIN_PICKER,
    CHECK_WIFI,
    WIFI_SELECTION,
    LIST_PICKER,
    LOADING,
    BROWSING,
    DOWNLOADING,
    DONE,
    ERROR,
    NO_TOKEN,
    AUTH
  };

  // Both out of line: ctor and dtor instantiate ~unique_ptr<SecureHttpClient>,
  // which needs the complete type. Always pushed by a caller (Settings, the
  // File Transfer picker), so Back from the plugin picker is a plain finish().
  explicit PluginCatalogActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);
  ~PluginCatalogActivity() override;

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return true; }
  // Full Touch tap dispatch covers the three list states, which hit-test taps
  // against listRect(). The status screens (error / sign-in / done) are single
  // prompts, so they keep the global tap-is-Confirm injection.
  bool handlesDirectTouch() const override { return isListState() && !infoOpen; }

 private:
  struct Manifest {
    // {token} comes from tokenFile at tokenPath (dotted JSON path). {cfg.KEY}
    // comes from a flat JSON config file (configFile), letting a plugin store
    // user-entered values (e.g. a server URL and credentials) outside the
    // manifest instead of hardcoding them.
    std::string tokenFile, tokenPath;
    std::string configFile;
    // "json" (default) parses a paged JSON list. "xml" walks a repeating XML
    // element (a WebDAV multistatus, an OPDS/Atom feed, ...) with optional
    // folder navigation — the format is data, so the firmware knows no protocol.
    std::string browseFormat;
    // Browse request: templates may use {token}, {cfg.KEY}, {page}, {offset},
    // {limit}, and the firmware identity ({firmware_family}, ...).
    std::string browseUrl, browseMethod, browseBody;
    std::vector<std::pair<std::string, std::string>> browseHeaders;
    std::string itemsPath;  // JSON: dotted path to the item array; "" = response root
    // JSON field paths (dotted); XML field selectors ("elem", "elem@attr", "@attr").
    std::string titlePath, authorPath, idPath, urlPath;
    // Optional catalog-of-plugins support: a version field on each item. When
    // set, each row is badged Installed / Update by comparing the catalog
    // version to the installed plugin's manifest (located by folder id across
    // the plugin roots). Generic: the plugin store is just a catalog whose
    // items are installable plugin bundles keyed by folder name.
    std::string versionPath;
    bool tracksInstalls() const { return !versionPath.empty(); }
    // Optional item details (catalog.item_details, JSON only): read for the
    // selected row only, from the kept browse response, when its Details
    // screen opens, so long descriptions are never held for a whole page.
    // details_url (text or html) is fetched only then too.
    std::string descriptionPath, detailAuthorPath, repositoryPath;
    std::string detailsUrlPath, detailsFormatPath;
    bool hasItemDetails() const {
      return tracksInstalls() || !descriptionPath.empty() || !repositoryPath.empty() || !detailsUrlPath.empty();
    }
    // Optional catalog-entry compatibility fields (browse.compatibility, JSON
    // only): an entry whose family / minimum plugin API / required
    // capabilities do not match this firmware is not shown. Empty paths mean
    // no restriction; entries that omit the values stay visible.
    std::string compatFamilyPath, compatApiMinPath, compatRequiresPath;
    bool filtersCompatibility() const {
      return !compatFamilyPath.empty() || !compatApiMinPath.empty() || !compatRequiresPath.empty();
    }
    int pageSize = 8;
    // Optional named sub-catalogs ("lists"): each entry may override the
    // browse url/body, so one service exposes several server-side views
    // (categories, shelves, sort orders). When present (JSON lists only), a
    // picker screen precedes browsing and Back returns to it.
    struct BrowseList {
      std::string title, url, body;
      std::string id;  // fills {list_id}, so lists can share one browse url
      // Optional confirmation shown before the list opens.
      std::string noticeTitle, noticeMessage, noticeConfirm, noticeCancel;
      bool hasNotice() const { return !noticeMessage.empty(); }
    };
    std::vector<BrowseList> browseLists;
    // Optional remote list index (browse.lists_url): fetched once per catalog
    // visit with its own headers; its lists follow the manifest's own.
    std::string browseListsUrl;
    std::vector<std::pair<std::string, std::string>> listsHeaders;
    std::string listsItemsPath, listsTitlePath, listsUrlPath, listsIdPath, listsRequiresPath;
    size_t fixedListCount = 0;  // leading browseLists entries from the manifest
    // Optional server-side search. When a search url or body is set, the
    // browsing screen gains a search action; the entered text substitutes
    // {query} (URL-encoded, for a GET url) or {query_raw} (verbatim, for a JSON
    // body) into these templates. Either may be empty to reuse the browse
    // url/body (e.g. an endpoint that searches via a body field only). Results
    // share the browse item shape. JSON lists only.
    std::string searchUrl, searchBody;
    bool hasSearch() const { return (!searchUrl.empty() || !searchBody.empty()) && browseFormat != "xml"; }
    // XML list options:
    std::string xmlItem;                     // local-name of the repeating element (required)
    std::string xmlContainer;                // local-name whose presence marks a navigable folder
    bool xmlSkipSelf = false;                // drop the entry whose url equals the request url
    bool xmlResolveUrls = false;             // resolve url field against the request origin
    std::vector<std::string> xmlExtensions;  // allowed file extensions ("" = all)

    bool isXmlList() const { return browseFormat == "xml"; }
    // Download: templates may additionally use {id}, {title}, {author}, {url}
    // and their percent-encoded forms {id_enc}, {title_enc}, {author_enc}, {url_enc}.
    // When dlUrlPath is empty, the substituted dlUrl IS the file URL;
    // otherwise a request is made and the file URL read from dlUrlPath.
    std::string dlUrl, dlMethod, dlBody, dlUrlPath;
    std::vector<std::pair<std::string, std::string>> dlHeaders;
    // Optional HTTP Basic credentials for the file GET; templates.
    std::string dlUser, dlPass;
    std::string destDir, filenameTpl;
    // Optional multi-file "bundle" download: instead of one file, the selected
    // item carries a base URL and a JSON array of relative paths, and every file
    // is fetched into destDir/<subdir>/. Generic (a plugin installer, a theme
    // pack, ...); when bundleFilesPath is set it replaces the single-file path.
    // bundleBasePath/bundleFilesPath are dotted field paths within the item;
    // bundleSubdir is a template (default {id}).
    std::string bundleBasePath, bundleFilesPath, bundleSubdir;
    bool isBundle() const { return !bundleFilesPath.empty(); }
    // Optional sidecar written after a successful download; templates may use
    // {id}, {title}, {md5} (MD5 of the destination path).
    std::string sidecarPath, sidecarBody;
    // Optional on-device sign-in. "device_code": interactive OAuth device-code
    // (shows a code + QR, polls). "password": a silent credential grant that
    // mints a token from stored config credentials before browsing. Both write
    // the token to tokenFile at tokenPath.
    std::string authType;  // "device_code" (default) or "password"
    pluginhttp::RequestSpec authReq, pollReq;
    std::string authCodePath, authVerifyPath, authDeviceCodePath;
    std::string authIntervalPath, authExpiresPath, authTokenPath, authErrorPath;

    bool hasDeviceCode() const { return authType == "device_code" && !authReq.url.empty() && !pollReq.url.empty(); }
    bool hasPasswordGrant() const { return authType == "password" && !authReq.url.empty(); }
  };

  struct Item {
    std::string title, author, id, url;
    std::string version;   // catalog version (tracksInstalls only)
    std::string status;    // computed install/update badge shown in the row value
    bool isDir = false;    // a container/folder (navigable), not a downloadable file
    int sourceIndex = -1;  // row in the browse response (JSON), for the details lookup
    // Bundle download only: base URL + relative file paths for this item.
    std::string base;
    std::vector<std::string> files;
  };

  std::string manifestPath;  // empty while the picker is showing
  std::string catalogTitle;
  Manifest manifest;
  State state = State::PLUGIN_PICKER;
  ButtonNavigator buttonNavigator;
  // Picker state: the installed device.json plugins.
  std::vector<PluginRef> installedPlugins;
  int pickerReturnRow = 0;  // picker row to reselect after leaving a catalog
  // A Confirm press that began on the picker. The picker activates on release
  // (a hold uninstalls), so a press that opened this screen is not one of ours.
  bool pickerConfirmDown = false;
  // A PluginInfoActivity (web-only plugin info, a list notice, item details)
  // is pushed on top; this screen's input is parked until it returns.
  bool infoOpen = false;
  // The Plugin Hub is being installed from the picker's row: the catalog
  // states (Wi-Fi check, downloading, done / error) run without a device.json,
  // and every way out of them returns to the picker.
  bool hubInstall = false;
  std::vector<Item> items;
  // Highlighted row of whichever list state is showing (picker rows, browse
  // lists, or pager rows + items while browsing).
  int selectedIndex = 0;
  std::string token;
  std::vector<std::pair<std::string, std::string>> config;  // {cfg.KEY} values
  int page = 1;
  bool hasMore = false;
  int currentList = -1;  // index into manifest.browseLists; -1 = none/default
  // browse.lists_url was fetched (or failed while manifest lists remain), so
  // Back to the list picker does not refetch it.
  bool listIndexLoaded = false;
  // Active server-side search: the raw query text and a flag that swaps the
  // browse url/body for the search templates. Cleared on Back out of results.
  std::string searchQuery;
  bool searchActive = false;
  // One TLS session reused across browse requests (setReuse): repeated
  // handshakes permanently fragment the heap. Freed on exit; a request falls
  // back to a stack client when the allocation failed.
  std::unique_ptr<freeink::SecureHttpClient> session;
  // XML-list folder navigation: current container URL and the trail back out.
  std::string browseCurrentUrl;
  std::vector<std::string> browseHistory;
  std::string errorMessage;
  std::string statusMessage;
  size_t downloadProgress = 0;
  size_t downloadTotal = 0;  // 0 while the server sends no Content-Length
  bool cancelDownload = false;
  // Repaint throttle state for onDownloadProgress (reset before each download).
  int dlLastRenderedPercent = -1;
  unsigned long dlLastProgressUpdateMs = 0;
  // Set when the download callback consumes the home gesture; once the
  // transfer abort unwinds, leave the catalog instead of returning to it.
  bool goHomeAfterCancel = false;
  // Device-code sign-in state
  std::string authUserCode, authVerifyUrl, authDeviceCode;
  unsigned long authIntervalMs = 5000;
  unsigned long authNextPollMs = 0;
  unsigned long authDeadlineMs = 0;

  // Picker <-> catalog transitions. The picker discovers the installed
  // plugins; opening one sets manifestPath/catalogTitle and enters the
  // catalog flow; leaving a catalog resets its state and returns here.
  void enterPluginPicker();
  void enterCatalog();
  void exitCatalog();
  bool loadManifest();
  bool loadToken();
  void loadConfig();
  // False (after entering State::ERROR) when the manifest names a config file
  // that is missing or leaves a {cfg.KEY} in the browse URL: the plugin needs
  // its web-page setup first, which beats a cryptic transport failure.
  bool configReady();
  bool saveToken(const std::string& value);
  // Enters State::ERROR with a translated message and requests a redraw.
  void fail(StrId msg);
  // Enters State::LOADING with the standard "Loading..." status and requests
  // an immediate redraw, ahead of a fetch that is about to start.
  void beginLoading();
  void checkAndConnectWifi();
  void launchWifiSelection();
  // Wi-Fi is up (or a token just arrived): open the list picker when the
  // manifest defines browse lists, else fetch the first page directly.
  void startBrowse();
  // Retry from the error / sign-in screens: sign in, reload the lists, or
  // refetch the current page, whichever the catalog is missing.
  void retryBrowse();
  // JSON catalog with named lists and none picked yet.
  bool wantsListPicker() const;
  // Opens a browse list, after its notice when it has one.
  void openList(int index);
  // Fetches browse.lists_url into browseLists. `status` is the HTTP status
  // (200 when there is no index). False when the fetch or parse failed.
  bool loadBrowseListIndex(int& status);
  // Server-side search (manifest.hasSearch()): prompt for a query on the
  // keyboard, then run it via the search templates.
  void launchSearch();
  void performSearch(const std::string& query);
  void pumpDownloadInput();
  void onDownloadProgress(size_t downloaded, size_t total);
  void finishCancelledDownload();
  // Header label for the browsing screen (list title / search / page suffix).
  std::string browsingHeaderLabel() const;
  // Synthetic pager rows, mirroring the OPDS browser: "Previous page" ahead
  // of the items past page 1, "Next page" after them while more pages exist.
  bool prevRowVisible() const;
  bool nextRowVisible() const;
  bool isListState() const {
    return state == State::PLUGIN_PICKER || state == State::LIST_PICKER || state == State::BROWSING;
  }
  // Rows on the current screen: pager rows + items (BROWSING), the browse
  // lists (LIST_PICKER) or the installed plugins (PLUGIN_PICKER).
  int rowCount() const;
  // Whether the current list state's rows carry a subtitle line. Shared by
  // render() and the loop()'s tap hit-test so the two agree on row height.
  bool rowsHaveSubtitle() const;
  // List body between the header and the button hints; shared by render()
  // and the loop()'s tap hit-testing so they can never disagree.
  Rect listRect() const;
  // Input for the three list states: taps, Confirm, Back, and the
  // ButtonNavigator step/page bindings.
  void handleListInput();
  void onBackButton();
  // Picker input: Confirm activates on release, a 1s hold (or a touch
  // long-press on the row) offers to uninstall the plugin.
  bool handlePickerHold();
  // Asks, then deletes the picker row's plugin folder (upstream CrossPoint #4100).
  void confirmUninstallPlugin(int index);
  // The picker's Plugin Hub row (upstream CrossPoint #3877): asks, joins Wi-Fi
  // and installs the Hub's four files as a bundle; a hold on the row asks to
  // hide it instead (pluginHubPromptHidden).
  void confirmInstallPluginHub();
  void confirmHidePluginHubRow();
  void installPluginHub();
  // Row dispatch: pager rows page, picker rows pick, item rows open/download.
  void activateIndex(int index);
  void activateItem(int itemIndex);  // XML list: navigate into a folder, else details/download
  // Details screen for a JSON item: its metadata from the kept browse
  // response plus the optional details_url page. Confirm downloads.
  void showItemDetails(int itemIndex);
  std::string itemDetailsText(const Item& item);
  // Screen painters, one per state family; each leaves the button hints to
  // render(), which finishes the frame.
  void drawListScreen();
  void drawAuthScreen();
  void drawDownloadScreen();
  void drawCenteredLines(const char* heading, const char* body, const char* hint);
  void drawFooter();
  // Browse url/body with the selected browse list's overrides applied.
  const std::string& activeBrowseUrl() const;
  const std::string& activeBrowseBody() const;
  // How the active browse request pages, from the variables its templates use.
  plugincatalogpaging::Paging browsePaging() const;
  // Copies `headers` with `substituted()` applied to each value.
  std::vector<std::pair<std::string, std::string>> substitutedHeaders(
      const std::vector<std::pair<std::string, std::string>>& headers, const Item* item) const;
  void fetchPage(int newPage);
  // Fills each item's install/update badge from its installed manifest, once
  // per page load (SD reads stay off the render path). No-op unless the
  // manifest tracksInstalls().
  void computeInstallStatus();
  void fetchXmlList();
  void downloadItem(const Item& item);
  void beginAuth();
  void pollAuth();
  bool refreshCredentialToken();  // password grant: mint a token from config creds
  // Substitutes + runs the browse request, streaming the response body to
  // `destPath` on the SD card (a page of catalog JSON can exceed what DRAM
  // holds), retrying once after a fresh password grant on 401/403. Returns
  // HTTP status (or -1 on transport failure).
  int browseRequestToFile(const std::string& urlTemplate, const std::string& bodyTemplate, const char* destPath);
  // Returns the HTTP status, or -1 on transport failure / truncation / cap.
  // `out` holds the body for any real status (error bodies carry OAuth codes).
  int apiRequest(const std::string& url, const std::string& method, const std::string& body,
                 const std::vector<std::pair<std::string, std::string>>& headers, std::string& out);
  // Same request, but the body goes to a file instead of DRAM.
  int apiRequestToFile(const std::string& url, const std::string& method, const std::string& body,
                       const std::vector<std::pair<std::string, std::string>>& headers, const char* destPath);
  std::string substituted(std::string tpl, const Item* item) const;
};

#endif  // CROSSPOINT_SD_PLUGINS
