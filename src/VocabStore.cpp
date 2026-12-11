#include "VocabStore.h"

#include <HalStorage.h>
#include <Logging.h>

#include <cstring>

namespace VocabStore {
namespace {

char lowerAscii(const char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool sameWord(const char* a, const size_t aLen, const char* b, const size_t bLen) {
  if (aLen != bLen) return false;
  for (size_t i = 0; i < aLen; i++) {
    if (lowerAscii(a[i]) != lowerAscii(b[i])) return false;
  }
  return true;
}

// Copy `in` into `out` (capacity FIELD_MAX + 1) as one field: tabs and line
// breaks become spaces, ends are trimmed, and a cut never splits a UTF-8
// sequence. Returns the length written.
size_t cleanField(const char* in, char* out) {
  size_t n = 0;
  if (in) {
    while (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n') in++;
    for (; *in && n < FIELD_MAX; in++) {
      const char c = *in;
      out[n++] = (c == '\t' || c == '\r' || c == '\n') ? ' ' : c;
    }
    // Cut short: back off a partial multi-byte sequence.
    if (*in && n > 0) {
      size_t lead = n;
      while (lead > 0 && (static_cast<unsigned char>(out[lead - 1]) & 0xC0) == 0x80) lead--;
      if (lead > 0 && (static_cast<unsigned char>(out[lead - 1]) & 0x80)) {
        const auto c = static_cast<unsigned char>(out[lead - 1]);
        const size_t need = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
        if (n - (lead - 1) < need) n = lead - 1;
      }
    }
    while (n > 0 && out[n - 1] == ' ') n--;
  }
  out[n] = '\0';
  return n;
}

// Stream the file once: whether `word` is in it, and how many lines it has.
// Stack: a 128-byte read chunk and the current line's word (FIELD_MAX + 1),
// so a long list never costs heap.
bool scan(const char* word, const size_t wordLen, bool& found, size_t& lines, size_t& bytes) {
  found = false;
  lines = 0;
  bytes = 0;
  if (!Storage.exists(kPath)) return true;
  FsFile file;
  if (!Storage.openFileForRead("VOCAB", kPath, file)) return false;
  bytes = file.size();
  char chunk[128];
  char current[FIELD_MAX + 1];
  size_t currentLen = 0;
  bool inWord = true;
  int got;
  while ((got = file.read(chunk, sizeof(chunk))) > 0) {
    for (int i = 0; i < got; i++) {
      const char c = chunk[i];
      if (c == '\n') {
        if (!found && sameWord(current, currentLen, word, wordLen)) found = true;
        lines++;
        currentLen = 0;
        inWord = true;
      } else if (c == '\t') {
        inWord = false;
      } else if (inWord && currentLen < FIELD_MAX) {
        current[currentLen++] = c;
      }
    }
  }
  file.close();
  return true;
}

}  // namespace

AddResult add(const char* word, const char* book) {
  char cleanWord[FIELD_MAX + 1];
  const size_t wordLen = cleanField(word, cleanWord);
  if (wordLen == 0) return AddResult::Failed;

  bool found = false;
  size_t lines = 0;
  size_t bytes = 0;
  if (!scan(cleanWord, wordLen, found, lines, bytes)) return AddResult::Failed;
  if (found) return AddResult::AlreadySaved;

  char cleanBook[FIELD_MAX + 1];
  const size_t bookLen = cleanField(book, cleanBook);
  if (lines >= MAX_ENTRIES || bytes + wordLen + bookLen + 2 > MAX_FILE_BYTES) {
    LOG_INF("VOCAB", "List full (%u words, %u bytes)", static_cast<unsigned>(lines), static_cast<unsigned>(bytes));
    return AddResult::Full;
  }

  Storage.ensureDirectoryExists("/.crosspoint");
  FsFile file = Storage.open(kPath, O_WRONLY | O_CREAT | O_APPEND);
  if (!file) {
    LOG_ERR("VOCAB", "Cannot open %s for append", kPath);
    return AddResult::Failed;
  }
  const size_t start = file.size();
  bool ok = file.write(cleanWord, wordLen) == wordLen;
  ok = ok && file.write(static_cast<uint8_t>('\t')) == 1;
  ok = ok && (bookLen == 0 || file.write(cleanBook, bookLen) == bookLen);
  ok = ok && file.write(static_cast<uint8_t>('\n')) == 1;
  if (!ok) {
    // Never leave half a line: the next append would glue onto it.
    if (!file.truncate(start)) LOG_ERR("VOCAB", "Failed to roll back a torn entry");
    file.close();
    LOG_ERR("VOCAB", "Write failed for '%s'", cleanWord);
    return AddResult::Failed;
  }
  file.flush();
  file.close();
  LOG_INF("VOCAB", "Saved '%s'", cleanWord);
  return AddResult::Added;
}

bool contains(const char* word) {
  char cleanWord[FIELD_MAX + 1];
  const size_t wordLen = cleanField(word, cleanWord);
  if (wordLen == 0) return false;
  bool found = false;
  size_t lines = 0;
  size_t bytes = 0;
  return scan(cleanWord, wordLen, found, lines, bytes) && found;
}

std::string VocabList::wordAt(const size_t i) const {
  if (i >= starts.size()) return {};
  const size_t from = starts[i];
  size_t to = from;
  while (to < text.size() && text[to] != '\t' && text[to] != '\n') to++;
  return text.substr(from, to - from);
}

std::string VocabList::bookAt(const size_t i) const {
  if (i >= starts.size()) return {};
  size_t from = starts[i];
  while (from < text.size() && text[from] != '\t' && text[from] != '\n') from++;
  if (from >= text.size() || text[from] != '\t') return {};
  from++;
  size_t to = from;
  while (to < text.size() && text[to] != '\n') to++;
  return text.substr(from, to - from);
}

bool load(VocabList& list) {
  list.text.clear();
  list.starts.clear();
  if (!Storage.exists(kPath)) return true;
  // One allocation for the whole list (capped at MAX_FILE_BYTES by add()):
  // cheaper and less fragmenting than a string per entry. readFileToString
  // refuses an empty or oversized file without allocating.
  FsFile probe;
  if (!Storage.openFileForRead("VOCAB", kPath, probe)) return false;
  const size_t size = probe.size();
  probe.close();
  if (size == 0) return true;
  if (!Storage.readFileToString("VOCAB", kPath, MAX_FILE_BYTES + 1024, list.text)) return false;

  size_t lines = 0;
  for (const char c : list.text) lines += c == '\n';
  list.starts.reserve(lines + 1);
  size_t lineStart = 0;
  for (size_t i = 0; i < list.text.size(); i++) {
    if (list.text[i] != '\n') continue;
    if (i > lineStart) list.starts.push_back(static_cast<uint32_t>(lineStart));
    lineStart = i + 1;
  }
  // A last line without its newline (a torn write add() could not roll back).
  if (lineStart < list.text.size()) list.starts.push_back(static_cast<uint32_t>(lineStart));
  return true;
}

bool remove(VocabList& list, const size_t index) {
  if (index >= list.starts.size()) return false;
  const size_t from = list.starts[index];
  size_t to = from;
  while (to < list.text.size() && list.text[to] != '\n') to++;
  if (to < list.text.size()) to++;  // the newline goes with the line

  FsFile out;
  if (!Storage.openFileForWrite("VOCAB", kTempPath, out)) return false;
  bool ok = from == 0 || out.write(list.text.data(), from) == from;
  const size_t tail = list.text.size() - to;
  ok = ok && (tail == 0 || out.write(list.text.data() + to, tail) == tail);
  out.flush();
  out.close();
  if (!ok) {
    Storage.remove(kTempPath);
    LOG_ERR("VOCAB", "Rewrite failed");
    return false;
  }
  Storage.remove(kPath);
  if (!Storage.rename(kTempPath, kPath)) {
    LOG_ERR("VOCAB", "Rename of %s failed", kTempPath);
    return false;
  }

  const auto removed = static_cast<uint32_t>(to - from);
  list.text.erase(from, to - from);
  list.starts.erase(list.starts.begin() + static_cast<long>(index));
  for (size_t i = index; i < list.starts.size(); i++) list.starts[i] -= removed;
  return true;
}

}  // namespace VocabStore
