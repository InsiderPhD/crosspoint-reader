#pragma once

#include <I18nKeys.h>

#include <cstddef>
#include <cstdint>

// Feature Guide: a short tour of what sets KatiePoint apart (BookFusion and
// Hardcover sync, reader button remapping, picture zoom, statistics, sleep
// themes, the Bluetooth page turner) and how to use each. Compiled into flash (the table
// is const data; the text is ordinary tr() strings).
//
// Bump RELEASE_NOTES_REVISION whenever the guide changes. Anyone whose
// APP_STATE.kpReleaseNotesSeen (state.json "kpReleaseNotesSeen", name kept so
// the stored value carries over) is lower sees the screen once; Settings >
// System > Feature Guide reopens it any time.
namespace ReleaseNotes {

constexpr uint16_t RELEASE_NOTES_REVISION = 5;

struct Item {
  StrId title;
  StrId body;
};

extern const Item ITEMS[];
extern const size_t ITEM_COUNT;

// True once per revision: the notes have not been shown on this card yet.
bool shouldShow();
// Record the current revision as seen (one state.json write, only if it changes).
void markSeen();

}  // namespace ReleaseNotes
