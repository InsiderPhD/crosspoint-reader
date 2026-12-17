#pragma once

#include <string>

#include "ClippingStore.h"

// The highlight a sleep screen shares: one of the newest few clips of the most
// recently read book that has any (the open book first, then the recents list).
// Read straight from the clippings files on the SD card, so nothing needs the
// book or the ClippingStore singleton to be loaded.
namespace SleepHighlight {

// How many of the book's newest clips the pick rotates through, so the screen
// changes between sleeps without reaching back to clips the reader has moved on from.
inline constexpr uint8_t POOL_SIZE = 5;

struct Highlight {
  std::string text;  // up to CLIPPING_TEXT_MAX bytes
  std::string bookTitle;
  std::string bookAuthor;
  char chapterTitle[CLIPPING_CHAPTER_TITLE_MAX] = {};
};

// False when no recent book has a highlight (or the card can't be read).
bool pick(Highlight& out);

}  // namespace SleepHighlight
