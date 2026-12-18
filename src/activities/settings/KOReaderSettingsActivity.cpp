#include "KOReaderSettingsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include <cstring>

#include "KOReaderAuthActivity.h"
#include "KOReaderCredentialStore.h"
#include "MappedInputManager.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/TouchListNav.h"

namespace {
// Row order on screen.
enum Row : int {
  ROW_USERNAME = 0,
  ROW_PASSWORD,
  ROW_SERVER_URL,
  ROW_SERVER_TYPE,
  ROW_CUSTOM_HEADER_1,
  ROW_CUSTOM_HEADER_2,
  ROW_DOCUMENT_MATCHING,
  ROW_SEND_METADATA,
  ROW_SYNC_CLIPPINGS,
  ROW_SYNC_STATS,
  ROW_SYNC_ON_SLEEP,
  ROW_SYNC_ON_WAKE,
  ROW_SYNC_BEHAVIOR,
  ROW_SIGN_UP,
  ROW_AUTHENTICATE,
  MENU_ITEMS
};
constexpr StrId menuNames[MENU_ITEMS] = {StrId::STR_USERNAME,          StrId::STR_PASSWORD,
                                         StrId::STR_SYNC_SERVER_URL,   StrId::STR_KOSYNC_SERVER_TYPE,
                                         StrId::STR_CUSTOM_HEADER_1,   StrId::STR_CUSTOM_HEADER_2,
                                         StrId::STR_DOCUMENT_MATCHING, StrId::STR_KOSYNC_SEND_METADATA,
                                         StrId::STR_SYNC_CLIPPINGS,    StrId::STR_SYNC_READING_STATS,
                                         StrId::STR_SYNC_ON_SLEEP,     StrId::STR_SYNC_ON_OPEN,
                                         StrId::STR_SYNC_BEHAVIOR,     StrId::STR_REGISTER,
                                         StrId::STR_AUTHENTICATE};

const char* serverTypeLabel(const KOReaderServerType type) {
  switch (type) {
    case KOReaderServerType::CROSSPOINT:
      return tr(STR_KOSYNC_TYPE_CROSSPOINT);
    case KOReaderServerType::KOSYNC:
      return tr(STR_KOSYNC_TYPE_STANDARD);
    case KOReaderServerType::OTHER:
      return tr(STR_KOSYNC_TYPE_EXTENDED);
  }
  return tr(STR_KOSYNC_TYPE_STANDARD);
}
}  // namespace

void KOReaderSettingsActivity::onEnter() {
  Activity::onEnter();

  selectedIndex = 0;
  requestUpdate();
}

void KOReaderSettingsActivity::onExit() { Activity::onExit(); }

void KOReaderSettingsActivity::loop() {
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    finish();
    return;
  }

  int tappedIndex;
  switch (TouchListNav::tapRow(mappedInput, listRect(), MENU_ITEMS, static_cast<int>(selectedIndex),
                               /*hasSubtitle=*/false, tappedIndex)) {
    case TouchListNav::TapResult::SelectionMoved:
      selectedIndex = static_cast<size_t>(tappedIndex);
      requestUpdate();
      return;
    case TouchListNav::TapResult::Activated:
      selectedIndex = static_cast<size_t>(tappedIndex);
      handleSelection();
      return;
    case TouchListNav::TapResult::None:
      break;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    handleSelection();
    return;
  }

  // A press moves one row, a hold turns a page, as in every other list.
  const int itemCount = static_cast<int>(MENU_ITEMS);
  const int pageItems = GUI.listGeometry(listRect(), static_cast<int>(selectedIndex), /*hasSubtitle=*/false).pageItems;
  buttonNavigator.onNextPress([this, itemCount] {
    selectedIndex = static_cast<size_t>(ButtonNavigator::nextIndex(static_cast<int>(selectedIndex), itemCount));
    requestUpdate();
  });

  buttonNavigator.onPreviousPress([this, itemCount] {
    selectedIndex = static_cast<size_t>(ButtonNavigator::previousIndex(static_cast<int>(selectedIndex), itemCount));
    requestUpdate();
  });

  buttonNavigator.onNextContinuous([this, itemCount, pageItems] {
    selectedIndex =
        static_cast<size_t>(ButtonNavigator::nextPageIndex(static_cast<int>(selectedIndex), itemCount, pageItems));
    requestUpdate();
  });

  buttonNavigator.onPreviousContinuous([this, itemCount, pageItems] {
    selectedIndex =
        static_cast<size_t>(ButtonNavigator::previousPageIndex(static_cast<int>(selectedIndex), itemCount, pageItems));
    requestUpdate();
  });
}

void KOReaderSettingsActivity::handleSelection() {
  if (selectedIndex == ROW_USERNAME) {
    // Username
    startActivityForResult(std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_KOREADER_USERNAME),
                                                                   KOREADER_STORE.getUsername(), 64, InputType::Text),
                           [this](const ActivityResult& result) {
                             if (!result.isCancelled) {
                               const auto& kb = std::get<KeyboardResult>(result.data);
                               KOREADER_STORE.setCredentials(kb.text, KOREADER_STORE.getPassword());
                               KOREADER_STORE.saveToFile();
                             }
                           });
  } else if (selectedIndex == ROW_PASSWORD) {
    // Password
    startActivityForResult(
        std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_KOREADER_PASSWORD),
                                                KOREADER_STORE.getPassword(), 64, InputType::Password),
        [this](const ActivityResult& result) {
          if (!result.isCancelled) {
            const auto& kb = std::get<KeyboardResult>(result.data);
            KOREADER_STORE.setCredentials(KOREADER_STORE.getUsername(), kb.text);
            KOREADER_STORE.saveToFile();
          }
        });
  } else if (selectedIndex == ROW_SERVER_URL) {
    // Sync Server URL - prefill with https:// if empty to save typing
    const std::string currentUrl = KOREADER_STORE.getServerUrl();
    const std::string prefillUrl = currentUrl.empty() ? "https://" : currentUrl;
    startActivityForResult(std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_SYNC_SERVER_URL),
                                                                   prefillUrl, 128, InputType::Url),
                           [this](const ActivityResult& result) {
                             if (!result.isCancelled) {
                               const auto& kb = std::get<KeyboardResult>(result.data);
                               const std::string urlToSave =
                                   (kb.text == "https://" || kb.text == "http://") ? "" : kb.text;
                               KOREADER_STORE.setServerUrl(urlToSave);
                               KOREADER_STORE.saveToFile();
                             }
                           });
  } else if (selectedIndex == ROW_SERVER_TYPE) {
    // Server Type - what the server accepts beyond standard KOSync: CrossPoint -> Standard -> Extended
    const auto next = static_cast<uint8_t>((static_cast<uint8_t>(KOREADER_STORE.getServerType()) + 1) %
                                           (static_cast<uint8_t>(KOReaderServerType::OTHER) + 1));
    KOREADER_STORE.setServerType(static_cast<KOReaderServerType>(next));
    KOREADER_STORE.saveToFile();
    requestUpdate();
  } else if (selectedIndex == ROW_CUSTOM_HEADER_1 || selectedIndex == ROW_CUSTOM_HEADER_2) {
    // Typed as "Name: Value"; an empty entry clears the slot.
    const size_t slot = selectedIndex == ROW_CUSTOM_HEADER_1 ? 0 : 1;
    const StrId label = selectedIndex == ROW_CUSTOM_HEADER_1 ? StrId::STR_CUSTOM_HEADER_1 : StrId::STR_CUSTOM_HEADER_2;
    startActivityForResult(std::make_unique<KeyboardEntryActivity>(
                               renderer, mappedInput, I18N.get(label),
                               formatHttpHeaderLine(KOREADER_STORE.getCustomHeaders()[slot]), 256, InputType::Text),
                           [slot](const ActivityResult& result) {
                             if (result.isCancelled) return;
                             HttpHeader header;
                             parseHttpHeaderLine(std::get<KeyboardResult>(result.data).text, header);
                             const HttpHeader& current = KOREADER_STORE.getCustomHeaders()[slot];
                             if (header.name == current.name && header.value == current.value) return;
                             KOREADER_STORE.setCustomHeader(slot, header.name, header.value);
                             KOREADER_STORE.saveToFile();
                           });
  } else if (selectedIndex == ROW_SYNC_BEHAVIOR) {
    KOREADER_STORE.setSyncBehavior(KOREADER_STORE.getSyncBehavior() == KOReaderSyncBehavior::SMART
                                       ? KOReaderSyncBehavior::ASK_EVERY_TIME
                                       : KOReaderSyncBehavior::SMART);
    KOREADER_STORE.saveToFile();
    requestUpdate();
  } else if (selectedIndex == ROW_SEND_METADATA) {
    KOREADER_STORE.setSendMetadata(!KOREADER_STORE.getSendMetadata());
    KOREADER_STORE.saveToFile();
    requestUpdate();
  } else if (selectedIndex == ROW_SYNC_CLIPPINGS) {
    KOREADER_STORE.setSyncClippings(!KOREADER_STORE.getSyncClippings());
    KOREADER_STORE.saveToFile();
    requestUpdate();
  } else if (selectedIndex == ROW_SYNC_STATS) {
    KOREADER_STORE.setSyncStats(!KOREADER_STORE.getSyncStats());
    KOREADER_STORE.saveToFile();
    requestUpdate();
  } else if (selectedIndex == ROW_SYNC_ON_SLEEP) {
    KOREADER_STORE.setSyncOnSleep(!KOREADER_STORE.getSyncOnSleep());
    KOREADER_STORE.saveToFile();
    requestUpdate();
  } else if (selectedIndex == ROW_SYNC_ON_WAKE) {
    KOREADER_STORE.setSyncOnOpen(!KOREADER_STORE.getSyncOnOpen());
    KOREADER_STORE.saveToFile();
    requestUpdate();
  } else if (selectedIndex == ROW_DOCUMENT_MATCHING) {
    // Document Matching - toggle between Filename and Binary
    const auto current = KOREADER_STORE.getMatchMethod();
    const auto newMethod =
        (current == DocumentMatchMethod::FILENAME) ? DocumentMatchMethod::BINARY : DocumentMatchMethod::FILENAME;
    KOREADER_STORE.setMatchMethod(newMethod);
    KOREADER_STORE.saveToFile();
    requestUpdate();
  } else if (selectedIndex == ROW_SIGN_UP) {
    if (!KOREADER_STORE.hasCredentials()) return;
    startActivityForResult(
        std::make_unique<KOReaderAuthActivity>(renderer, mappedInput, KOReaderAuthActivity::Mode::SIGN_UP),
        [](const ActivityResult&) {});
  } else if (selectedIndex == ROW_AUTHENTICATE) {
    // Authenticate
    if (!KOREADER_STORE.hasCredentials()) {
      // Can't authenticate without credentials - just show message briefly
      return;
    }
    startActivityForResult(std::make_unique<KOReaderAuthActivity>(renderer, mappedInput), [](const ActivityResult&) {});
  }
}

// List body between the header and the button hints. Shared by render() and
// the loop()'s tap hit-testing so the two can never disagree.
Rect KOReaderSettingsActivity::listRect() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentHeight =
      renderer.getScreenHeight() - contentTop - metrics.buttonHintsHeight - metrics.verticalSpacing * 2;
  return Rect{0, contentTop, renderer.getScreenWidth(), contentHeight};
}

void KOReaderSettingsActivity::render(RenderLock&&) {
  renderer.clearScreen();

  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_KOREADER_SYNC));

  GUI.drawList(
      renderer, listRect(), static_cast<int>(MENU_ITEMS), static_cast<int>(selectedIndex),
      [](int index) { return std::string(I18N.get(menuNames[index])); }, nullptr, nullptr,
      [this](int index) {
        // Draw status for each setting
        switch (index) {
          case ROW_USERNAME: {
            auto username = KOREADER_STORE.getUsername();
            return username.empty() ? std::string(tr(STR_NOT_SET)) : username;
          }
          case ROW_PASSWORD:
            return KOREADER_STORE.getPassword().empty() ? std::string(tr(STR_NOT_SET)) : std::string("******");
          case ROW_SERVER_URL: {
            auto serverUrl = KOREADER_STORE.getServerUrl();
            return serverUrl.empty() ? std::string(tr(STR_DEFAULT_VALUE)) : serverUrl;
          }
          case ROW_SERVER_TYPE:
            return std::string(serverTypeLabel(KOREADER_STORE.getServerType()));
          case ROW_CUSTOM_HEADER_1:
          case ROW_CUSTOM_HEADER_2: {
            const auto line = formatHttpHeaderLine(
                KOREADER_STORE.getCustomHeaders()[index == ROW_CUSTOM_HEADER_1 ? 0 : 1], /*maskValue=*/true);
            return line.empty() ? std::string(tr(STR_NOT_SET)) : line;
          }
          case ROW_SYNC_BEHAVIOR:
            return std::string(KOREADER_STORE.getSyncBehavior() == KOReaderSyncBehavior::SMART
                                   ? tr(STR_SMART_SYNC)
                                   : tr(STR_ASK_EVERY_TIME));
          case ROW_SEND_METADATA:
            return std::string(KOREADER_STORE.getSendMetadata() ? tr(STR_STATE_ON) : tr(STR_STATE_OFF));
          case ROW_DOCUMENT_MATCHING:
            return KOREADER_STORE.getMatchMethod() == DocumentMatchMethod::FILENAME ? std::string(tr(STR_FILENAME))
                                                                                    : std::string(tr(STR_BINARY));
          case ROW_SYNC_CLIPPINGS:
            return std::string(KOREADER_STORE.getSyncClippings() ? tr(STR_STATE_ON) : tr(STR_STATE_OFF));
          case ROW_SYNC_STATS:
            return std::string(KOREADER_STORE.getSyncStats() ? tr(STR_STATE_ON) : tr(STR_STATE_OFF));
          case ROW_SYNC_ON_SLEEP:
            return std::string(KOREADER_STORE.getSyncOnSleep() ? tr(STR_STATE_ON) : tr(STR_STATE_OFF));
          case ROW_SYNC_ON_WAKE:
            return std::string(KOREADER_STORE.getSyncOnOpen() ? tr(STR_STATE_ON) : tr(STR_STATE_OFF));
          case ROW_SIGN_UP:
          case ROW_AUTHENTICATE:
            return KOREADER_STORE.hasCredentials() ? "" : std::string("[") + tr(STR_SET_CREDENTIALS_FIRST) + "]";
          default:
            return std::string(tr(STR_NOT_SET));
        }
        return std::string(tr(STR_NOT_SET));
      },
      true);

  // Draw help text at bottom
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}
