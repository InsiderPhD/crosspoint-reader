#include "ReaderMapActivity.h"

#include <I18n.h>

#include <memory>

#include "CrossPointSettings.h"
#include "ReaderActionSelectActivity.h"

void ReaderMapActivity::onEnter() {
  isDirty = false;
  escapeRefused = false;
  GestureMapActivity::onEnter();
}

bool ReaderMapActivity::applyPick(uint8_t* field, const uint8_t action) {
  const uint8_t previous = *field;
  *field = action;
  if (SETTINGS.hasReaderEscape()) {
    // A pick here is permanent, even over a Control Center change.
    SETTINGS.settingSetByUser(field);
    return true;
  }
  // That was the last control out of a book: keep it.
  *field = previous;
  return false;
}

void ReaderMapActivity::pickAction(uint8_t* field, const char* title, const bool switchableOnly) {
  if (!field) return;
  startActivityForResult(
      std::make_unique<ReaderActionSelectActivity>(renderer, mappedInput, title, *field, switchableOnly),
      [this, field](const ActivityResult& result) {
        const auto* picked = std::get_if<ReaderActionResult>(&result.data);
        if (!picked || picked->action == *field) return;
        if (applyPick(field, picked->action)) {
          isDirty = true;
        } else {
          escapeRefused = true;
        }
        requestUpdate();
      });
}

void ReaderMapActivity::onBack() {
  // Backstop for anything the per-pick guard cannot see.
  if (SETTINGS.ensureReaderEscape()) isDirty = true;
  if (isDirty) SETTINGS.saveToFile();
  finish();
}

void ReaderMapActivity::drawOverlay() {
  if (!escapeRefused) return;
  // Stays up until the next repaint (the next input).
  GUI.drawPopup(renderer, tr(STR_READER_ESCAPE_REQUIRED));
  escapeRefused = false;
}
