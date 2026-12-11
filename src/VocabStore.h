#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The vocabulary list: every word the user saved from the dictionary, one per
// line in /.crosspoint/vocab.tsv as "word<TAB>book title\n", oldest first.
// Plain text on purpose: it can be copied off the card into a flashcard app.
//
// Adding never loads the list: it streams the file once to skip a word that is
// already there, then appends. Only the Vocabulary tab holds the whole list
// (VocabList, one buffer of at most MAX_FILE_BYTES).
namespace VocabStore {

constexpr char kPath[] = "/.crosspoint/vocab.tsv";
constexpr char kTempPath[] = "/.crosspoint/vocab.tsv.tmp";
// Bounds keep the list screen's single buffer small: 500 lines of a word and a
// title, each capped at FIELD_MAX bytes, stay under 32KB in practice and are
// refused beyond it.
constexpr size_t MAX_ENTRIES = 500;
constexpr size_t MAX_FILE_BYTES = 32 * 1024;
constexpr size_t FIELD_MAX = 64;

enum class AddResult : uint8_t { Added, AlreadySaved, Full, Failed };

// Save `word` (from `book`, which may be empty). Tabs and newlines are
// flattened to spaces, each field is cut to FIELD_MAX bytes (on a UTF-8
// boundary) and the word is matched ASCII-case-insensitively against the list.
AddResult add(const char* word, const char* book);

// True when `word` is already saved (same matching as add()).
bool contains(const char* word);

// The whole list, for the Vocabulary tab. Entry i is the i-th line of the
// file; the tab shows them newest first.
struct VocabList {
  std::string text;              // the file, verbatim
  std::vector<uint32_t> starts;  // byte offset of each line in text
  size_t size() const { return starts.size(); }
  // Word / book of entry i as NUL-free copies (both are short).
  std::string wordAt(size_t i) const;
  std::string bookAt(size_t i) const;
};

// Load the list. A missing file is an empty list (true).
bool load(VocabList& list);

// Drop entry i and rewrite the file (temp file, then rename). Updates `list`.
bool remove(VocabList& list, size_t index);

}  // namespace VocabStore
