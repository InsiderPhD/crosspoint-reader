#pragma once
#include <OpdsParser.h>

#include <functional>
#include <string>
#include <vector>

#include "../Activity.h"
#include "OpdsServerStore.h"
#include "network/HttpDownloader.h"
#include "util/ButtonNavigator.h"

struct Rect;

/**
 * Activity for browsing and downloading books from an OPDS server.
 * Supports navigation through catalog hierarchy and downloading EPUBs.
 */
class OpdsBookBrowserActivity final : public Activity {
 public:
  enum class BrowserState {
    SERVER_SELECT,
    CHECK_WIFI,
    WIFI_SELECTION,
    LOADING,
    BROWSING,
    DESCRIPTION,
    DOWNLOADING,
    ERROR,
    SEARCH_INPUT
  };

  explicit OpdsBookBrowserActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("OpdsBookBrowser", renderer, mappedInput), buttonNavigator() {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  // Only the BROWSING entry list has hit-testable rows; every other state (and
  // the empty feed) keeps the injected-Confirm tap behaviour.
  bool handlesDirectTouch() const override {
    return state == BrowserState::SERVER_SELECT || (state == BrowserState::BROWSING && !entries.empty());
  }

 private:
  ButtonNavigator buttonNavigator;
  BrowserState state = BrowserState::LOADING;
  std::vector<OpdsEntry> entries;
  std::vector<std::string> navigationHistory;
  std::string currentPath;
  std::string searchTemplate;
  bool consumeConfirm = false;
  bool consumeBack = false;  // Added missing member
  int selectorIndex = 0;
  std::string errorMessage;
  std::string statusMessage;
  // The catalog being browsed, copied when it is picked so an edit made from
  // the web UI meanwhile cannot change it under an open feed.
  OpdsServer server;
  // That catalog's headers and, once negotiated, its login, sent only to its
  // own origin (a redirect to a CDN or another host does not receive them).
  // The login starts out withheld: the first request goes without it and it
  // is attached only after the site answers 401 with a Basic challenge, so a
  // public catalog, or one behind token headers, never sees the password.
  HttpDownloader::ScopedAuth auth;
  // fetchUrl() with that negotiation: one retry with the login after a challenge.
  bool fetchCatalog(const std::string& url, Stream& stream, HttpDownloader::FetchResult* result);
  // Attaches the configured login to `auth`; false when there is none to attach.
  bool attachCredentials();
  // The search template behind a feed's OpenSearch description link, resolved
  // against the document that declared it; empty when unavailable.
  std::string fetchSearchDescription(const std::string& feedUrl, const std::string& descriptionHref);
  // Cursor on the catalog picker (shown only when more than one is saved).
  int serverIndex = 0;
  // DESCRIPTION state: the selected book's excerpt and the first line shown.
  // Held only while the preview is open (freed by closeDescription()).
  static constexpr size_t DESCRIPTION_MAX_BYTES = 1536;
  std::string descriptionText;
  // Absolute EPUB URL the preview's Download fetches (an indirect OPDS 2 row
  // resolved through its publication document); empty if none was found.
  std::string previewDownloadUrl;
  int descriptionTop = 0;
  // Description lines per screen, written by render() for loop()'s scrolling.
  int descriptionPageLines = 1;

  // Top edge of the first BROWSING row band; row i spans
  // [listTopY() + i*ROW_H, + ROW_H). Shared by render() and the Full Touch tap
  // hit-testing in loop().
  static constexpr int ROW_H = 30;
  int listTopY() const;
  // The BROWSING Confirm action for the selected entry, also fired by a Full
  // Touch tap on the already-selected row.
  void activateSelectedEntry();

  // Catalog picker: shown first when several catalogs are saved, and again on
  // Back from a catalog's root feed.
  void showServerSelect();
  void openServer(size_t index);
  Rect serverListRect() const;

  void checkAndConnectWifi();
  void launchWifiSelection();
  void onWifiSelectionComplete(bool connected);
  void fetchFeed(const std::string& path);
  void navigateToEntry(const OpdsEntry& entry);
  void navigateBack();
  void downloadBook(const OpdsEntry& book, const std::string& downloadUrl);
  // Book preview before a download: re-reads the current feed for just that
  // book's description (bounded, see DESCRIPTION_MAX_BYTES), then shows it.
  void showDescription(const OpdsEntry& book);
  void closeDescription();
  void launchSearch();
  void performSearch(const std::string& query);
  // Holds the device awake only while something is in flight. An idle catalog
  // list or an error screen sleeps on the normal timeout like any other screen.
  bool preventAutoSleep() override;
};
