#pragma once
#include <Epub.h>

#include <functional>
#include <memory>
#include <optional>

#include "KOReaderSyncClient.h"
#include "ProgressComparison.h"
#include "ProgressMapper.h"
#include "activities/Activity.h"

/**
 * Activity for syncing reading progress with KOReader sync server.
 *
 * Flow:
 * 1. Connect to WiFi (if not connected)
 * 2. Calculate document hash
 * 3. Fetch remote progress
 * 4. Show comparison and options (Apply/Upload)
 * 5. Apply or upload progress
 */
class KOReaderSyncActivity final : public Activity {
 public:
  // ASK shows the comparison screen (legacy behaviour for any caller that
  // doesn't pass a direction). PUSH/PULL skip the comparison and immediately
  // perform the chosen direction — used by the reader menu's explicit
  // "Push Local Progress" / "Pull Remote Progress" entries.
  enum class Direction { ASK, PUSH, PULL };

  explicit KOReaderSyncActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                const std::shared_ptr<Epub>& epub, const std::string& epubPath, int currentSpineIndex,
                                int currentPage, int totalPagesInSpine,
                                std::optional<uint16_t> currentParagraphIndex = std::nullopt,
                                Direction direction = Direction::ASK,
                                std::optional<uint32_t> currentVisibleTextOffset = std::nullopt)
      : Activity("KOReaderSync", renderer, mappedInput),
        epub(epub),
        epubPath(epubPath),
        currentSpineIndex(currentSpineIndex),
        currentPage(currentPage),
        totalPagesInSpine(totalPagesInSpine),
        currentParagraphIndex(currentParagraphIndex),
        currentVisibleTextOffset(currentVisibleTextOffset),
        direction(direction),
        remoteProgress{},
        remotePosition{},
        localProgress{} {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return state == CONNECTING || state == SYNCING; }
  bool isReaderActivity() const override { return true; }
  // Full Touch: the Apply / Upload choice hit-tests its rows (two-tap, or one
  // with Yolo Selection) instead of letting a tap anywhere run the highlighted
  // one. Every other state keeps tap-anywhere-is-Confirm.
  bool handlesDirectTouch() const override { return state == SHOWING_RESULT; }

 private:
  enum State {
    WIFI_SELECTION,
    CONNECTING,
    SYNCING,
    SHOWING_RESULT,
    UPLOADING,
    UPLOAD_COMPLETE,
    ALREADY_SYNCED,
    NO_REMOTE_PROGRESS,
    SYNC_FAILED,
    NO_CREDENTIALS
  };

  std::shared_ptr<Epub> epub;
  std::string epubPath;
  int currentSpineIndex;
  int currentPage;
  int totalPagesInSpine;
  std::optional<uint16_t> currentParagraphIndex;
  std::optional<uint32_t> currentVisibleTextOffset;
  Direction direction;

  State state = WIFI_SELECTION;
  std::string statusMessage;
  std::string documentHash;

  // Remote progress data
  bool hasRemoteProgress = false;
  KOReaderProgress remoteProgress;
  CrossPointPosition remotePosition;

  // Local progress as KOReader format (for display)
  KOReaderPosition localProgress;

  // Selection in result screen (0=Apply, 1=Upload)
  int selectedOption = 0;
  // Result-screen option rows, shared by render() and the Full Touch hit-test
  // so the two cannot drift. Row i spans OPTION_Y - 2 + i * OPTION_H.
  static constexpr int OPTION_Y = 350;
  static constexpr int OPTION_H = 30;
  static constexpr int OPTION_COUNT = 2;
  // Runs the highlighted result-screen option (Confirm, or an activating tap).
  void applySelectedOption();

  // Tracks whether this session activated WiFi. Set in onEnter past the credentials
  // check; checked in onExit to decide whether to silent-reboot. Can't rely on
  // WiFi.getMode() because performUpload() calls esp_wifi_stop() on the way out,
  // which makes WiFi.getMode() return WIFI_MODE_NULL.
  bool wifiActivated = false;
  // The clipping sync lent the framebuffer to TLS (C3), so it holds garbage; the
  // next render must clear it before drawing the status popup over it.
  bool framebufferDirty = false;
  // The clippings exchange failed; the position sync carried on and the result
  // screens say so (CrossInk 1a857ed0b7).
  bool clippingsFailed = false;

  void onWifiSelectionComplete(bool success);
  // This activity's own position, with the paragraph and content offset the
  // reader handed over. Local layout, so spine and page are both trusted.
  CrossPointPosition localPosition() const;
  // Remote record -> local position: the XPath first, the rich position's page
  // hints when the XPath cannot be placed, refined against the cached layout.
  CrossPointPosition mapRemote(const KOReaderProgress& progress);
  void performSync();
  void performUpload();
  void connectWifiWithPopup();
};
