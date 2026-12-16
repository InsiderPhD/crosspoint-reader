#pragma once

#include <cstdint>

#include "GestureMapActivity.h"

/**
 * Base for the Reader Controls layer maps (Taps, Swipes, Buttons): a gesture
 * map whose chips are reader action slots. Shares the pick-and-guard step
 * every layer needs: a pick that would leave no way out of a book is refused
 * and the next render says why. Settings are saved once, on exit, and only if
 * something changed.
 */
class ReaderMapActivity : public GestureMapActivity {
 public:
  using GestureMapActivity::GestureMapActivity;

  void onEnter() override;

  // Stores action in *field unless that leaves no control that opens the book
  // menu or leaves the book (CrossPointSettings::hasReaderEscape), in which
  // case *field is left as it was and false comes back.
  static bool applyPick(uint8_t* field, uint8_t action);

 protected:
  void onBack() override;
  void drawOverlay() override;

  // Opens the reader action picker for one slot and stores the pick.
  void pickAction(uint8_t* field, const char* title, bool switchableOnly = false);

  bool isDirty = false;
  // Set when a pick was refused; the next render shows why, once.
  bool escapeRefused = false;
};
