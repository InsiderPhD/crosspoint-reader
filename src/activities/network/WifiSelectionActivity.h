#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

struct Rect;

// Structure to hold WiFi network information
struct WifiNetworkInfo {
  std::string ssid;
  int32_t rssi;
  bool isEncrypted;
  bool hasSavedPassword;  // Whether we have saved credentials for this network
};

// WiFi selection states
enum class WifiSelectionState {
  AUTO_CONNECTING,    // Trying to connect to the last known network
  SCANNING,           // Scanning for networks
  NETWORK_LIST,       // Displaying available networks
  PASSWORD_ENTRY,     // Entering password for selected network
  CONNECTING,         // Attempting to connect
  CONNECTED,          // Successfully connected
  SAVE_PROMPT,        // Asking user if they want to save the password
  CONNECTION_FAILED,  // Connection failed
  FORGET_PROMPT       // Asking user if they want to forget the network
};

/**
 * WifiSelectionActivity is responsible for scanning WiFi APs and connecting to them.
 * It will:
 * - Enter scanning mode on entry
 * - List available WiFi networks
 * - Allow selection and launch KeyboardEntryActivity for password if needed
 * - Save the password if requested
 * - Call onComplete callback when connected or cancelled
 *
 * The onComplete callback receives true if connected successfully, false if cancelled.
 */
class WifiSelectionActivity final : public Activity {
  ButtonNavigator buttonNavigator;

  WifiSelectionState state = WifiSelectionState::SCANNING;
  size_t selectedNetworkIndex = 0;
  std::vector<WifiNetworkInfo> networks;

  // Selected network for connection
  std::string selectedSSID;
  bool selectedRequiresPassword = false;

  // Connection result
  std::string connectedIP;
  std::string connectionError;

  // Password to potentially save (from keyboard or saved credentials)
  std::string enteredPassword;

  // Cached MAC address string for display
  std::string cachedMacAddress;

  // Whether network was connected using a saved password (skip save prompt)
  bool usedSavedPassword = false;

  // Whether to attempt auto-connect on entry
  const bool allowAutoConnect;

  // Whether we are attempting to auto-connect
  bool autoConnecting = false;

  // The quick auto-connect before any scan can fail while the radio or AP is
  // still settling. On that first failure we scan once and, if the saved
  // network is visible, retry it once (bounded: a second failure is final).
  bool autoRetryUsed = false;
  bool autoRetryAfterScan = false;

  // A scan started right after a failed or timed-out connect can be refused
  // while the station is still associating; restart it a bounded number of
  // times before showing an empty list.
  static constexpr uint8_t MAX_SCAN_RESTARTS = 3;
  uint8_t scanRestarts = 0;

  // Save/forget prompt selection (0 = Yes, 1 = No)
  int savePromptSelection = 0;
  int forgetPromptSelection = 0;

  // Connection timeout
  static constexpr unsigned long CONNECTION_TIMEOUT_MS = 15000;
  unsigned long connectionStartTime = 0;

  // List body of the NETWORK_LIST state. Shared by renderNetworkList() and the
  // loop()'s tap hit-testing so the two can never disagree.
  Rect listRect() const;

  void renderNetworkList() const;
  void renderPasswordEntry() const;
  void renderConnecting() const;
  void renderConnected() const;
  void renderSavePrompt() const;
  void renderConnectionFailed() const;
  void renderForgetPrompt() const;

  void startWifiScan();
  void beginScan();
  void processWifiScanResults();
  void selectNetwork(int index);
  void attemptConnection();
  void checkConnectionStatus();
  bool scanBeforeAutoRetry();
  std::string getSignalStrengthIndicator(int32_t rssi) const;

  void onComplete(bool connected);

 public:
  explicit WifiSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, bool autoConnect = true)
      : Activity("WifiSelection", renderer, mappedInput), allowAutoConnect(autoConnect) {}
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  // Full Touch tap dispatch only covers the AP list. Every other state (empty
  // list, prompts, results) keeps the global tap-is-Confirm injection, e.g. so
  // a tap on the empty list still triggers the rescan.
  // Full Touch: the save/forget prompts answer from the action bar alone (see
  // renderSavePrompt / renderForgetPrompt), so a stray tap on the body must not
  // become a Confirm -- there Confirm is Save or Forget, not a highlighted choice.
  bool handlesDirectTouch() const override {
    return (state == WifiSelectionState::NETWORK_LIST && !networks.empty()) || touchPrompt();
  }
  // The prompts' bar Confirm is their only Save/Forget, so it must stay listed.
  bool tapActivatesConfirm() const override { return state == WifiSelectionState::NETWORK_LIST && !networks.empty(); }
  bool touchPrompt() const {
    return CrossPointSettings::FULL_TOUCH_UI &&
           (state == WifiSelectionState::SAVE_PROMPT || state == WifiSelectionState::FORGET_PROMPT);
  }
};
