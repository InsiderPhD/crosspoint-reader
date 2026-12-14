#include "PdfToEpub.h"

#include <Memory.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "PdfText.h"
#include "PdfZipWriter.h"

namespace pdf {

namespace {

constexpr uint32_t MAX_OUTLINE_ITEMS = 2000;
constexpr int MAX_OUTLINE_DEPTH = 6;
constexpr uint32_t MAX_INDEXED_PAGES = 8192;  // page-number lookup for outlines (8 B per page)
constexpr uint32_t MAX_HEADINGS = 1000;
constexpr uint32_t CHAPTER_BYTES = 60000;  // start a new chapter file past this much XHTML
constexpr size_t MAX_TITLE = 200;
constexpr size_t MAX_BLOCK_BYTES = 6144;
constexpr const char* TOC_FILE = "toc.bin";
constexpr const char* HEADS_FILE = "heads.bin";

void appendXmlEscaped(std::string& out, const std::string& s) {
  for (const char c : s) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '"':
        out += "&quot;";
        break;
      default:
        if (static_cast<uint8_t>(c) >= 0x20 || c == '\t') out.push_back(c);
    }
  }
}

// Trims, collapses whitespace and caps the length (at a UTF-8 boundary).
std::string cleanTitle(const std::string& s) {
  std::string out;
  out.reserve(std::min(s.size(), MAX_TITLE));
  bool space = false;
  for (const char c : s) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0) {
      space = !out.empty();
      continue;
    }
    if (space) out.push_back(' ');
    space = false;
    out.push_back(c);
    if (out.size() >= MAX_TITLE) break;
  }
  while (!out.empty() && (static_cast<uint8_t>(out.back()) & 0xC0) == 0x80) out.pop_back();
  if (!out.empty() && static_cast<uint8_t>(out.back()) >= 0xC0) out.pop_back();
  return out;
}

void put16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}
void put32(uint8_t* p, uint32_t v) {
  for (int k = 0; k < 4; k++) p[k] = static_cast<uint8_t>(v >> (8 * k));
}
uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

bool isTerminal(uint32_t cp) {
  return cp == '.' || cp == '!' || cp == '?' || cp == ':' || cp == '"' || cp == 0x201D || cp == 0x2019 || cp == 0xBB ||
         cp == 0x2026 || cp == ')';
}
bool isBullet(uint32_t cp) { return cp == 0x2022 || cp == 0x25CF || cp == 0x25AA || cp == 0x25E6 || cp == 0x2023; }
bool isLower(uint32_t cp) {
  return (cp >= 'a' && cp <= 'z') || (cp >= 0xDF && cp <= 0xFF && cp != 0xF7) ||
         (cp >= 0x100 && cp <= 0x17F && (cp & 1)) || (cp >= 0x3B1 && cp <= 0x3C9) || (cp >= 0x430 && cp <= 0x44F);
}

// Visible text of an XHTML fragment (tags removed; entities kept escaped).
std::string stripTags(const std::string& html) {
  std::string out;
  out.reserve(html.size());
  bool inTag = false;
  for (const char c : html) {
    if (c == '<') {
      inTag = true;
    } else if (c == '>') {
      inTag = false;
    } else if (!inTag) {
      out.push_back(c);
    }
  }
  return out;
}

// A page-number line without its decoration: "12", "- 12 -", "— 12 —", "[12]", "Page 12",
// "12 of 300", "xiv" all give the number (lowercased). Empty when the line is anything else.
std::string pageNumberCore(const std::string& plain) {
  std::string s;
  for (size_t i = 0; i < plain.size(); i++) {
    const char c = plain[i];
    const auto u = static_cast<uint8_t>(c);
    // Dashes, bullets and no-break / thin spaces (U+00A0, U+2002-2015, U+2022, U+2027, U+00B7).
    if (u == 0xC2 && i + 1 < plain.size() &&
        (static_cast<uint8_t>(plain[i + 1]) == 0xA0 || static_cast<uint8_t>(plain[i + 1]) == 0xB7)) {
      i++;
      continue;
    }
    if (u == 0xE2 && i + 2 < plain.size() && static_cast<uint8_t>(plain[i + 1]) == 0x80) {
      const auto v = static_cast<uint8_t>(plain[i + 2]);
      if ((v >= 0x82 && v <= 0x95) || v == 0xA2 || v == 0xA7 || v == 0xAF) {
        i += 2;
        continue;
      }
    }
    if (strchr(" -|/.()[]*~", c)) continue;
    s.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
  }
  if (s.compare(0, 4, "page") == 0) s.erase(0, 4);
  const size_t of = s.find("of");
  if (of != std::string::npos) s.erase(of, 2);
  if (s.empty() || s.size() > 10) return {};
  bool digits = true, roman = true;
  for (const char c : s) {
    if (c < '0' || c > '9') digits = false;
    if (!strchr("ivxlcdm", c)) roman = false;
  }
  return digits || (roman && s.size() <= 6) ? s : std::string();
}

bool isPageNumberText(const std::string& plain) { return !pageNumberCore(plain).empty(); }

// The arabic value of a page-number line, or -1 (roman numerals, not a number).
long pageNumberValue(const std::string& core) {
  if (core.empty() || core.size() > 9 || core[0] < '0' || core[0] > '9') return -1;
  long v = 0;
  for (const char c : core) {
    if (c < '0' || c > '9') return -1;
    v = v * 10 + (c - '0');
  }
  return v;
}

// A header's page number may be roman in the front matter ("xii PREFACE"). Lowercase only: an
// upper-case "I" at the start of a line is a word.
bool isRomanLower(const char c) { return c != '\0' && strchr("ivxlcdm", c) != nullptr; }

// The number at one end of a header line, as the half-open range [from, to) of `plain`: a word
// of its own, all digits or all lowercase roman numerals, with other text beside it. Returns
// false when that end has none.
bool folioToken(const std::string& plain, const bool atEnd, size_t& from, size_t& to) {
  size_t b = 0, e = plain.size();
  while (b < e && plain[b] == ' ') b++;
  while (e > b && plain[e - 1] == ' ') e--;
  if (atEnd) {
    from = to = e;
    while (from > b && plain[from - 1] != ' ') from--;
    if (from == b) return false;  // the line's only word
  } else {
    from = to = b;
    while (to < e && plain[to] != ' ') to++;
    if (to == e) return false;
  }
  if (to - from > 7) return false;
  bool digits = true, roman = true;
  for (size_t i = from; i < to; i++) {
    if (plain[i] < '0' || plain[i] > '9') digits = false;
    if (!isRomanLower(plain[i])) roman = false;
  }
  return digits || roman;
}

// Running-header key: lowercased text without digits, spaces, or the page number a header
// carries at either end ("x PREFACE" and "PREFACE xi" both give "preface"). Empty for a line
// without letters.
std::string headerKey(const std::string& plain) {
  size_t skip[2][2] = {{0, 0}, {0, 0}};
  for (int f = 0; f < 2; f++) {
    size_t from, to;
    if (folioToken(plain, f == 1, from, to)) {
      skip[f][0] = from;
      skip[f][1] = to;
    }
  }
  std::string k;
  size_t letters = 0;
  for (size_t i = 0; i < plain.size(); i++) {
    const char c = plain[i];
    if ((c >= '0' && c <= '9') || c == ' ') continue;
    if ((i >= skip[0][0] && i < skip[0][1]) || (i >= skip[1][0] && i < skip[1][1])) continue;
    // ASCII letters, and the lead byte of anything beyond Latin-1 punctuation (U+0080-00BF) and
    // the dashes, quotes and symbols of U+2000-2FFF.
    const auto u = static_cast<uint8_t>(c);
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (u >= 0xC3 && u != 0xE2)) letters++;
    k.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
  }
  // What is left of "(2004): 1622-24." is punctuation, which every such line shares.
  return letters >= 2 ? k : std::string();
}

// The page number a running header carries next to its text: "6 WRITING SCIENCE" gives 6 as
// folio[0], "Writing in Science 7" gives 7 as folio[1], "PREFACE xi" gives 11; -1 where that
// end is not a number of its own. A line that is only a number gives none (see pageNumberCore
// for those).
void headerFolios(const std::string& plain, long folio[2]) {
  for (int f = 0; f < 2; f++) {
    folio[f] = -1;
    size_t from, to;
    if (!folioToken(plain, f == 1, from, to)) continue;
    long v = 0;
    if (isRomanLower(plain[from])) {
      long prev = 0;
      for (size_t i = to; i > from; i--) {
        static constexpr char LETTERS[] = "ivxlcdm";
        static constexpr int VALUES[] = {1, 5, 10, 50, 100, 500, 1000};
        const long d = VALUES[strchr(LETTERS, plain[i - 1]) - LETTERS];
        v += d < prev ? -d : d;
        prev = std::max(prev, d);
      }
    } else {
      for (size_t i = from; i < to; i++) v = v * 10 + (plain[i] - '0');
    }
    folio[f] = v;
  }
}

// One outline entry with a known page, placed during the reflow: the block it lands on gets
// id="o<anchor>" (on the block itself: the reader records no ids on inline <span>s, and an
// empty <div> before a block with its own id loses its anchor to that id).
struct OutlineTarget {
  uint32_t page;     // 0-based
  float top;         // destination's top in user space (NAN: unknown)
  uint32_t keyHash;  // FNV-1a of the title's first keyLen key characters
  uint16_t entry;    // ordinal in toc.bin
  uint16_t chapter;  // chapter file it landed in (0: not placed)
  uint16_t anchor;   // entry whose id the block carries (several entries can share a block)
  uint8_t keyLen;
  uint8_t level;
};
constexpr size_t TITLE_KEY_CHARS = 16;
constexpr uint16_t NO_ANCHOR = 0xFFFF;

// Matching key: lowercase ASCII letters and digits plus non-ASCII bytes, at most `maxLen` of
// them; XML entities (&amp;) and everything else are skipped, so an outline title and the
// escaped line text it heads give the same key. Returns the key length.
size_t titleKey(const std::string& s, size_t maxLen, uint32_t& hash) {
  hash = 2166136261u;
  size_t n = 0;
  for (size_t i = 0; i < s.size() && n < maxLen; i++) {
    char c = s[i];
    if (c == '&') {
      size_t j = i + 1;
      while (j < s.size() && j < i + 10 && (isalnum(static_cast<unsigned char>(s[j])) || s[j] == '#')) j++;
      if (j < s.size() && s[j] == ';' && j > i + 1) i = j;
      continue;
    }
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || static_cast<uint8_t>(c) >= 0x80) {
      hash = (hash ^ static_cast<uint8_t>(c)) * 16777619u;
      n++;
    }
  }
  return n;
}

// ---------------------------------------------------------------- outlines

class OutlineReader {
 public:
  explicit OutlineReader(Document& doc) : doc(doc) {}

  // Writes toc.bin records (level u8, page u32, length u16, UTF-8 title) and collects the pages of
  // top-level entries (chapter breaks). Returns the number of entries written.
  uint32_t read(const Obj& catalog, WritableFile& out, std::vector<OutlineTarget>& targets) {
    if (doc.pageCount() > MAX_INDEXED_PAGES) return 0;
    Obj oh;
    const Obj* o = catalog.get("Outlines");
    const Obj& outlines = o ? doc.deref(*o, oh) : Obj::null();
    const Obj* first = outlines.get("First");
    if (!first || !first->isRef()) return 0;
    if (!buildPageIndex()) return 0;
    this->catalog = &catalog;

    struct Saved {
      uint32_t next;
      int level;
    };
    std::vector<Saved> stack;
    stack.reserve(MAX_OUTLINE_DEPTH);
    uint32_t cur = static_cast<uint32_t>(first->i);
    int level = 0;
    uint32_t count = 0, visited = 0;
    while (visited < MAX_OUTLINE_ITEMS * 2) {
      if (cur == 0) {
        if (stack.empty()) break;
        cur = stack.back().next;
        level = stack.back().level;
        stack.pop_back();
        continue;
      }
      visited++;
      Obj item;
      if (!doc.load(cur, item) || !item.isDict()) {
        cur = 0;
        continue;
      }
      const Obj* titleObj = item.get("Title");
      Obj th;
      const std::string title = cleanTitle(titleObj ? textStringToUtf8(doc.deref(*titleObj, th).text()) : "");
      float top = NAN;
      const int32_t page = pageOfItem(item, top);
      if (!title.empty() && count < MAX_OUTLINE_ITEMS) {
        uint8_t rec[7];
        rec[0] = static_cast<uint8_t>(level);
        put32(rec + 1, page >= 0 ? static_cast<uint32_t>(page) : 0xFFFFFFFFu);
        put16(rec + 5, static_cast<uint16_t>(title.size()));
        if (!out.write(rec, sizeof(rec)) || !out.write(title.data(), title.size())) break;
        if (page >= 0) {
          OutlineTarget t{};
          t.page = static_cast<uint32_t>(page);
          t.top = top;
          t.keyLen = static_cast<uint8_t>(titleKey(title, TITLE_KEY_CHARS, t.keyHash));
          t.entry = static_cast<uint16_t>(count);
          t.anchor = NO_ANCHOR;
          t.level = static_cast<uint8_t>(level);
          targets.push_back(t);
        }
        count++;
      }
      const Obj* next = item.get("Next");
      const uint32_t nextNum = next && next->isRef() ? static_cast<uint32_t>(next->i) : 0;
      const Obj* kid = item.get("First");
      if (kid && kid->isRef() && level + 1 < MAX_OUTLINE_DEPTH) {
        stack.push_back({nextNum, level});
        cur = static_cast<uint32_t>(kid->i);
        level++;
      } else {
        cur = nextNum;
      }
    }
    return count;
  }

 private:
  bool buildPageIndex() {
    const uint32_t n = doc.pageCount();
    index.reserve(n);
    for (uint32_t k = 0; k < n; k++) {
      uint32_t obj, res;
      if (!doc.page(k, obj, res)) return false;
      index.push_back((static_cast<uint64_t>(obj) << 32) | k);
    }
    std::sort(index.begin(), index.end());
    return true;
  }

  int32_t pageOfRef(uint32_t obj) const {
    auto it = std::lower_bound(index.begin(), index.end(), static_cast<uint64_t>(obj) << 32);
    if (it != index.end() && (*it >> 32) == obj) return static_cast<int32_t>(*it & 0xFFFFFFFFu);
    return -1;
  }

  int32_t pageOfItem(const Obj& item, float& top) {
    if (const Obj* d = item.get("Dest")) return pageOfDest(*d, 0, top);
    Obj ah;
    const Obj* a = item.get("A");
    const Obj& action = a ? doc.deref(*a, ah) : Obj::null();
    const Obj* s = action.get("S");
    if (s && s->isName("GoTo")) {
      if (const Obj* d = action.get("D")) return pageOfDest(*d, 0, top);
    }
    return -1;
  }

  // Top edge a destination array names, in user space: [page /XYZ left top zoom],
  // [page /FitH top], [page /FitBH top], [page /FitR left bottom right top]. copyResolved()
  // reduces a named destination to [page top].
  static float destTop(const Obj& dest) {
    const Obj& kind = dest.at(1);
    size_t k = 0;
    if (kind.isNumber()) {
      k = 1;
    } else if (kind.isName("XYZ")) {
      k = 3;
    } else if (kind.isName("FitH") || kind.isName("FitBH")) {
      k = 2;
    } else if (kind.isName("FitR")) {
      k = 5;
    }
    return k && k < dest.size() && dest.at(k).isNumber() ? dest.at(k).number() : NAN;
  }

  int32_t pageOfDest(const Obj& destIn, int depth, float& top) {
    if (depth > 3) return -1;
    Obj h;
    const Obj& dest = doc.deref(destIn, h);
    if (dest.isArray()) {
      top = dest.size() > 1 ? destTop(dest) : NAN;
      const Obj& p = dest.at(0);
      if (p.isRef()) return pageOfRef(static_cast<uint32_t>(p.i));
      if (p.type == ObjType::Int && p.i >= 0 && static_cast<uint32_t>(p.i) < doc.pageCount()) return p.i;
      return -1;
    }
    if (dest.isDict()) {
      if (const Obj* d = dest.get("D")) return pageOfDest(*d, depth + 1, top);
      return -1;
    }
    if (dest.isName() || dest.isString()) {
      Obj found;
      if (lookupNamed(dest.text(), dest.isName(), found)) return pageOfDest(found, depth + 1, top);
    }
    return -1;
  }

  bool lookupNamed(const std::string& key, bool isName, Obj& found) {
    if (!catalog) return false;
    if (isName) {
      // The PDF 1.1 form: one dictionary of every destination in the book. Only this key's value
      // is built; the rest is skipped as it is read.
      Obj dh;
      const Obj* dests = catalog->get("Dests");
      if (dests && dests->isRef()) {
        const ParseFilter onlyThis{key.c_str(), nullptr, true};
        dests = doc.load(static_cast<uint32_t>(dests->i), dh, nullptr, &onlyThis) ? &dh : nullptr;
      }
      if (const Obj* v = dests ? dests->get(key.c_str()) : nullptr) return copyResolved(*v, found);
    }
    Obj nh;
    const Obj* n = catalog->get("Names");
    const Obj& names = n ? doc.deref(*n, nh) : Obj::null();
    const Obj* t = names.get("Dests");
    if (!t) return false;
    // Outline entries follow each other through the book and so, mostly, do their names: the
    // leaf that held the last one usually holds this one too, which saves the walk down.
    if (lastLeaf && nameTreeProbe(Obj::makeRef(static_cast<int32_t>(lastLeaf), 0), key, found, 12) == Probe::Found) {
      return true;
    }
    return nameTreeProbe(*t, key, found, 0) == Probe::Found;
  }

  // Picks one key's value out of a name tree's /Names array (key, value, key, value ...) as the
  // array is read, so a leaf with thousands of destinations is never built. The value is kept as
  // copyResolved() needs it: a reference, or the first elements of the destination array.
  class NameFinder final : public ArraySink {
   public:
    NameFinder(const std::string& key, Obj& value) : key(key), value(value) {}
    bool found = false;

    void item(const Obj& v, bool nested) override {
      if (found) return;
      if (nested) {
        if (taking) append(v);
        return;
      }
      if (!atValue) {
        taking = v.text() == key;
        atValue = true;
        return;
      }
      atValue = false;
      if (!taking) return;
      keep(v);
      found = true;
    }

    void endNested() override {
      if (found || !atValue) return;
      atValue = false;  // the value was an array, now complete
      found = taking;
    }

    // The same, for a /Names array that was built as a tree.
    void feed(const Obj& names) {
      for (size_t k = 0; k + 1 < names.size() && !found; k += 2) {
        if (names.at(k).text() != key) continue;
        keep(names.at(k + 1));
        found = true;
      }
    }

   private:
    static Obj scalar(const Obj& v) {
      if (v.isRef()) return Obj::makeRef(v.i, v.gen);
      if (v.type == ObjType::Int) return Obj::makeInt(v.i);
      if (v.type == ObjType::Real) return Obj::makeReal(v.r);
      if (v.isName()) return Obj::makeText(ObjType::Name, v.text());
      return Obj();
    }
    // A destination is [page /XYZ left top zoom] at its longest: 6 elements with /FitR.
    void append(const Obj& v) {
      if (!value.isArray()) value = Obj::makeContainer(ObjType::Array);
      if (value.payload && value.payload->items.size() < 6) value.payload->items.push_back(scalar(v));
    }
    void keep(const Obj& v) {
      const Obj* dest = v.isDict() ? v.get("D") : &v;
      if (!dest) return;
      if (!dest->isArray()) {
        value = scalar(*dest);
        return;
      }
      for (size_t k = 0; k < dest->size(); k++) append(dest->at(k));
    }

    const std::string& key;
    Obj& value;
    bool atValue = false;  // the next element is a value (the one before was a key)
    bool taking = false;   // ... of the key looked for
  };

  enum class Probe : uint8_t { Before, After, Missing, Found };

  // Looks `key` up in one node of a name tree: Found, or where the key lies relative to the
  // node's /Limits (Missing: inside them, or the node has none, and the key is not there).
  Probe nameTreeProbe(const Obj& nodeIn, const std::string& key, Obj& found, int depth) {
    if (depth > 12) return Probe::Missing;
    Obj value;
    NameFinder finder(key, value);
    Obj holder;
    const Obj* node = &nodeIn;
    if (nodeIn.isRef()) {
      const ParseFilter namesOf{"Names", &finder, false};
      if (!doc.load(static_cast<uint32_t>(nodeIn.i), holder, nullptr, &namesOf)) return Probe::Missing;
      node = &holder;
    }
    if (!node->isDict()) return Probe::Missing;
    if (const Obj* lim = node->get("Limits")) {
      if (lim->size() == 2 && key < lim->at(0).text()) return Probe::Before;
      if (lim->size() == 2 && key > lim->at(1).text()) return Probe::After;
    }
    if (const Obj* names = node->get("Names")) {
      if (names->isRef()) {
        // The array as an object of its own.
        Obj unused;
        const ParseFilter whole{nullptr, &finder, false};
        doc.load(static_cast<uint32_t>(names->i), unused, nullptr, &whole);
      } else {
        finder.feed(*names);  // a direct node, built with its parent; empty when streamed
      }
    }
    if (finder.found) {
      if (nodeIn.isRef()) lastLeaf = static_cast<uint32_t>(nodeIn.i);
      return copyResolved(value, found) ? Probe::Found : Probe::Missing;
    }

    Obj kh;
    const Obj* kidsRef = node->get("Kids");
    const Obj& kids = kidsRef ? doc.deref(*kidsRef, kh) : Obj::null();
    // Kids are in key order: halve towards the one whose /Limits hold the key, which takes
    // log2(n) node loads where trying them in turn takes n/2.
    size_t lo = 0, hi = kids.size();
    while (lo < hi) {
      const size_t mid = lo + (hi - lo) / 2;
      const Probe p = nameTreeProbe(kids.at(mid), key, found, depth + 1);
      if (p == Probe::Found) return p;
      if (p == Probe::Missing) break;
      if (p == Probe::Before) {
        hi = mid;
      } else {
        lo = mid + 1;
      }
    }
    // Not where the order says it should be: a tree written out of order still has it somewhere.
    for (size_t k = 0; k < kids.size(); k++) {
      if (nameTreeProbe(kids.at(k), key, found, depth + 1) == Probe::Found) return Probe::Found;
    }
    return Probe::Missing;
  }

  // Destinations are arrays (or dicts with /D); copy what pageOfDest needs: [page top].
  bool copyResolved(const Obj& v, Obj& found) {
    Obj h;
    const Obj& r = doc.deref(v, h);
    const Obj* arr = r.isArray() ? &r : (r.isDict() ? r.get("D") : nullptr);
    Obj ah;
    if (arr && arr->isRef()) arr = &doc.deref(*arr, ah);
    if (!arr || !arr->isArray() || arr->size() == 0) return false;
    found = Obj::makeContainer(ObjType::Array);
    if (!found.payload) return false;
    const Obj& p = arr->at(0);
    found.payload->items.push_back(p.isRef() ? Obj::makeRef(p.i, p.gen) : Obj::makeInt(p.integer(-1)));
    const float top = arr->size() > 1 ? destTop(*arr) : NAN;
    if (!std::isnan(top)) found.payload->items.push_back(Obj::makeReal(top));
    return true;
  }

  Document& doc;
  const Obj* catalog = nullptr;
  uint32_t lastLeaf = 0;  // name tree node the last named destination was found in
  std::vector<uint64_t> index;
};

// ---------------------------------------------------------------- reflow and chapters

// Estimated width of a line's first word (average character width times its length).
float firstWordWidth(const TextLine& l) {
  const std::string plain = stripTags(l.html);
  uint32_t total = 0, first = 0;
  bool inFirst = true;
  for (const char c : plain) {
    if ((static_cast<uint8_t>(c) & 0xC0) == 0x80) continue;  // UTF-8 continuation byte
    total++;
    if (c == ' ') inFirst = false;
    if (inFirst) first++;
  }
  return total ? (l.x1 - l.x0) * static_cast<float>(first) / static_cast<float>(total) : 0.0f;
}

struct PageStats {
  float body = 0, left = 0, right = 0, spacing = 0;
};

// Dominant font size, margins and line spacing of a page's body text.
PageStats statsOf(const std::vector<TextLine>& lines) {
  PageStats st;
  float bestSize = 0;
  uint32_t bestChars = 0;
  for (size_t i = 0; i < lines.size() && i < 64; i++) {
    uint32_t chars = 0;
    for (const auto& l : lines) {
      if (std::fabs(l.size - lines[i].size) < 0.05f * lines[i].size) chars += l.chars;
    }
    if (chars > bestChars) {
      bestChars = chars;
      bestSize = lines[i].size;
    }
  }
  st.body = bestSize > 0 ? bestSize : lines[0].size;
  st.left = 1e9f;
  st.right = -1e9f;
  for (const auto& l : lines) {
    if (std::fabs(l.size - st.body) < 0.1f * st.body) {
      st.left = std::min(st.left, l.x0);
      st.right = std::max(st.right, l.x1);
    }
  }
  if (st.left > st.right) {
    st.left = lines[0].x0;
    st.right = lines[0].x1;
  }
  std::vector<float> gaps;
  gaps.reserve(lines.size());
  for (size_t i = 1; i < lines.size(); i++) {
    const float g = lines[i - 1].y - lines[i].y;
    if (g > 0.5f * st.body && g < 3.0f * st.body && std::fabs(lines[i].size - st.body) < 0.1f * st.body) {
      gaps.push_back(g);
    }
  }
  st.spacing = 1.2f * st.body;
  if (!gaps.empty()) {
    std::nth_element(gaps.begin(), gaps.begin() + gaps.size() / 2, gaps.end());
    st.spacing = gaps[gaps.size() / 2];
  }
  return st;
}

// How far from the text, in line spacings, a page's top or bottom line has to stand to be
// taken for something other than text: FAR_APART on its own account (a bare number is then a
// page number), NEAR_APART given a second sign (a repeating text, a number that continues the
// page numbering).
constexpr float FAR_APART = 1.6f;
constexpr float NEAR_APART = 1.15f;

// Set smaller than the body text, as running headers and footers are and titles are not.
bool isSmall(const TextLine& l, const PageStats& st) { return l.size < 0.92f * st.body; }

// The top-most (edge[0]) and bottom-most (edge[1]) lines, -1 on a page with a single line;
// apart[] is their distance from the next line, in line spacings.
void edgeLines(const std::vector<TextLine>& lines, const PageStats& st, int edge[2], float apart[2]) {
  edge[0] = edge[1] = -1;
  apart[0] = apart[1] = 0;
  if (lines.size() < 2 || st.spacing <= 0) return;
  size_t top = 0, bottom = 0;
  for (size_t i = 1; i < lines.size(); i++) {
    if (lines[i].y > lines[top].y) top = i;
    if (lines[i].y < lines[bottom].y) bottom = i;
  }
  float belowTop = -1e9f, aboveBottom = 1e9f;
  for (size_t i = 0; i < lines.size(); i++) {
    if (i != top) belowTop = std::max(belowTop, lines[i].y);
    if (i != bottom) aboveBottom = std::min(aboveBottom, lines[i].y);
  }
  const float gap[2] = {lines[top].y - belowTop, aboveBottom - lines[bottom].y};
  const size_t index[2] = {top, bottom};
  for (int e = 0; e < 2; e++) {
    if (e == 1 && bottom == top) break;
    apart[e] = gap[e] / st.spacing;
    edge[e] = static_cast<int>(index[e]);
  }
}

class Reflow {
 public:
  // targets: the outline entries with a page, sorted by (page, entry); empty without an
  // outline. splitAtTop: start a chapter file at each top-level entry.
  Reflow(ZipWriter& zip, WritableFile* heads, const std::string& bookTitle, std::vector<OutlineTarget>& targets,
         bool splitAtTop)
      : zip(zip), heads(heads), bookTitle(bookTitle), targets(targets), splitAtTop(splitAtTop) {
    pending.reserve(8);
    block.reserve(1024);
    waiting.reserve(8);
    placed.reserve(8);
  }

  void beginPage(uint32_t pageNumber) {
    pageIndex = pageNumber - 1;
    if (!chapterOpen) {
      openChapter();
    } else if (chapterBytes > CHAPTER_BYTES) {
      flushBlock();
      closeChapter();
      openChapter();
    }
    if (pending.size() >= 256) {
      // A long run of pages without text: place their anchors now.
      flushBlock();
      std::string divs;
      emitAnchors(divs, true);
      zip.write(divs);
    }
    pending.push_back(pageNumber);
  }

  // Running headers/footers seen on sampled pages (see convertPdfToEpub). The pages come in
  // pairs of neighbours, numbered by `pair`: a text counts once for each pair it shows up in,
  // so that it takes two places in the book, not two facing pages, to make it a header.
  void learnEdges(const std::vector<TextLine>& lines, const uint8_t pair) {
    if (lines.size() < 3) return;
    const PageStats st = statsOf(lines);
    int edge[2];
    float apart[2];
    edgeLines(lines, st, edge, apart);
    for (int e = 0; e < 2; e++) {
      if (edge[e] < 0 || apart[e] <= NEAR_APART) continue;
      const TextLine& l = lines[edge[e]];
      // Where the headers sit: a small line clear of the text, at the same height on several
      // of the sampled pages. Not learnt for the bottom of the page: a footnote's last line is
      // small too and ends where the text does.
      if (e == 0 && isSmall(l, st)) {
        HeadSlot* slot = nullptr;
        for (auto& h : headSlots) {
          if (!slot && h.count > 0 && std::fabs(h.y - l.y) < HEAD_SLOT_TOLERANCE) slot = &h;
        }
        for (auto& h : headSlots) {
          if (!slot && h.count == 0) {
            slot = &h;
            h.y = l.y;
          }
        }
        if (slot && slot->count < UINT8_MAX) slot->count++;
      }
      const std::string key = headerKey(stripTags(l.html));
      if (key.empty()) continue;
      bool seen = false;
      for (auto& k : sampled) {
        if (k.key == key && sameSize(k.size, l.size)) {
          if (k.pair != pair) k.count++;
          k.pair = pair;
          seen = true;
        }
      }
      if (!seen && sampled.size() < 16) sampled.push_back({key, 1, l.size, pair});
    }
  }

  void addLines(std::vector<TextLine>& lines) {
    // Outline entries for this page (and any earlier page that was skipped) wait for a line.
    while (nextTarget < targets.size() && targets[nextTarget].page <= pageIndex) waiting.push_back(nextTarget++);
    if (lines.empty()) return;  // they move on to the next page with text
    const PageStats st = statsOf(lines);
    const float body = st.body, left = st.left, right = st.right, spacing = st.spacing;
    // Drop page numbers and running headers/footers: the top- and bottom-most lines, when they
    // stand apart from the body text.
    std::vector<uint8_t> keep(lines.size(), 1);
    int edge[2];
    float apart[2];
    edgeLines(lines, st, edge, apart);
    folioThisPage = false;
    for (int e = 0; e < 2; e++) {
      std::string key;
      const TextLine* const l = edge[e] >= 0 ? &lines[edge[e]] : nullptr;
      if (l && apart[e] > NEAR_APART) {
        const std::string plain = stripTags(l->html);
        key = headerKey(plain);
        // The same text, set no larger: a book's title page and a chapter's opening show the
        // running header's words too, set large, and keep them; the header under a chapter
        // heading of the same words goes. Text seen only on the pages just before counts when
        // both lines stand well clear of the body, or when this one is small and on the very
        // same baseline: letters dated "March 3" and "March 15" at the top of two pages are
        // not a header.
        bool known = false;
        for (const auto& k : sampled) known = known || (k.count >= 2 && k.key == key && notLarger(l->size, k.size));
        bool recent = false;
        for (const auto& last : lastEdges[e]) {
          recent = recent || (key == last.key && notLarger(l->size, last.size) &&
                              ((apart[e] > FAR_APART && last.far) ||
                               (isSmall(*l, st) && std::fabs(l->y - last.y) < HEAD_SLOT_TOLERANCE)));
        }
        const bool repeats = !key.empty() && (known || recent);
        // A header that carries the page number ("Chapter title   7"): the number continues a
        // numbering that at least two pages have agreed on, and the line is set small or spread
        // across the page, which a heading that happens to start with the right number
        // ("2 Methods" on page 2) is not.
        long folio[2];
        headerFolios(plain, folio);
        const bool headerLike = isSmall(*l, st) || l->x1 - l->x0 > 1.2f * static_cast<float>(l->chars) * l->size;
        int continued = -1;
        for (int f = 0; f < 2 && continued < 0; f++) {
          if (folio[f] >= 0 && continuesNumbering(folio[f], 1)) continued = f;
        }
        if ((apart[e] > FAR_APART && isPageNumberText(plain) && l->size < body * 1.3f) || repeats ||
            (continued >= 0 && headerLike && l->size < body * 1.3f)) {
          keep[edge[e]] = 0;
        }
        noteFolio(folio, continued, !keep[edge[e]], headerLike);
      }
      // A small line where the sampled pages had their headers, however close to the text: a
      // header whose text is new (the first page of a chapter's own header) or never repeats.
      if (e == 0 && l && keep[edge[e]] && isSmall(*l, st)) {
        bool headPlace = false;
        for (const auto& h : headSlots) {
          headPlace = headPlace || (h.count >= 3 && std::fabs(h.y - l->y) < HEAD_SLOT_TOLERANCE);
        }
        if (headPlace) {
          keep[edge[e]] = 0;
          long folio[2];
          headerFolios(stripTags(l->html), folio);
          noteFolio(folio, -1, true, true);
        }
      }
      lastEdges[e][1] = std::move(lastEdges[e][0]);
      lastEdges[e][0] = {std::move(key), l ? l->size : 0, l ? l->y : 0, apart[e] > FAR_APART};
    }

    dropPageNumbers(lines, st, keep);
    placeTargets(lines, keep);

    const TextLine* prev = nullptr;
    size_t nextPlaced = 0;
    for (size_t i = 0; i < lines.size(); i++) {
      if (!keep[i]) continue;
      TextLine& line = lines[i];
      // An outline entry heads this line: it opens a block of its own (and maybe a chapter).
      const size_t placedFrom = nextPlaced;
      while (nextPlaced < placed.size() && placed[nextPlaced].line == i) nextPlaced++;
      if (nextPlaced > placedFrom) {
        startTargetBlock(placedFrom, nextPlaced);
        prev = nullptr;
      }
      Kind kind = Kind::Para;
      if (line.size >= body * 1.2f && line.chars <= 160) kind = line.size >= body * 1.6f ? Kind::H1 : Kind::H2;
      bool brk;
      if (blockKind == Kind::None || kind != blockKind) {
        brk = true;
      } else if (kind != Kind::Para) {
        brk = std::fabs(line.size - blockSize) > 0.1f * blockSize || (prev && prev->y - line.y > 2.2f * line.size);
      } else if (!prev) {
        // First line of the page, continuing the previous page's paragraph?
        brk = isTerminal(blockLastCp) || line.x0 > left + 0.8f * body || isBullet(line.firstCp);
      } else {
        const float gap = prev->y - line.y;
        // The previous line stopped short although this line's first word would have fitted
        // after it: the paragraph ended there (rather than wrapping a long word).
        const bool endedShort = firstWordWidth(line) * 1.1f + 0.3f * body < right - prev->x1;
        brk = gap > 1.45f * spacing || gap < -0.5f * body ||
              (line.x0 > prev->x0 + 0.8f * body && line.x0 > left + 0.8f * body) || endedShort ||
              std::fabs(line.size - blockSize) > 0.15f * body || isBullet(line.firstCp) ||
              (line.firstCp == '-' && prev->lastCp != '-');
      }
      // A paragraph past MAX_BLOCK_BYTES (usually a flattened table) is split, so the block
      // buffer never grows beyond ~8 KB.
      if (!brk && kind == Kind::Para && block.size() + line.html.size() > MAX_BLOCK_BYTES) brk = true;
      if (nextPlaced > placedFrom) brk = true;
      if (brk) {
        flushBlock();
        if (nextPlaced > placedFrom) blockAnchor = targets[placed[placedFrom].target].entry;
        blockKind = kind;
        emitAnchors(block);
        block += line.html;
      } else {
        const bool hyphen = blockLastCp == '-' || blockLastCp == 0xAD;
        if (hyphen && isLower(line.firstCp)) {
          removeTrailingHyphen();  // "conver-" + "sion"; a "--" or "x-" stays, unspaced
        } else {
          block.push_back(' ');
        }
        emitAnchors(block);
        block += line.html;
      }
      blockSize = line.size;
      blockLastCp = line.lastCp;
      prev = &line;
      anyText = true;
    }
  }

  void finish() {
    flushBlock();
    if (!pending.empty()) {
      std::string divs;
      emitAnchors(divs, true);
      zip.write(divs);
    }
    if (chapterOpen) closeChapter();
  }

  uint32_t chapters() const { return chapterCount; }
  // Outline entries never placed (their page and every later one had no text) stay at 0.
  uint32_t zipBytes() const { return zip.bytesWritten(); }
  bool hasText() const { return anyText; }

 private:
  enum class Kind : uint8_t { None, Para, H1, H2 };
  struct Placed {
    size_t line;    // index into the page's lines
    size_t target;  // index into targets
  };

  // Page numbers set closer to the text than FAR_APART. A line that is
  // only a page number (pageNumberCore) and one of the two top-most or bottom-most lines goes
  // when it is centred or at the right (a paragraph's last line starts at the left margin), or
  // when its value continues the numbering seen on an earlier page. Lines dropped already are
  // still read, to keep that numbering current.
  void dropPageNumbers(const std::vector<TextLine>& lines, const PageStats& st, std::vector<uint8_t>& keep) {
    if (lines.size() < 2) return;
    int top[2] = {-1, -1}, bottom[2] = {-1, -1};
    for (size_t i = 0; i < lines.size(); i++) {
      const int k = static_cast<int>(i);
      const float y = lines[i].y;
      if (top[0] < 0 || y > lines[top[0]].y) {
        top[1] = top[0];
        top[0] = k;
      } else if (top[1] < 0 || y > lines[top[1]].y) {
        top[1] = k;
      }
      if (bottom[0] < 0 || y < lines[bottom[0]].y) {
        bottom[1] = bottom[0];
        bottom[0] = k;
      } else if (bottom[1] < 0 || y < lines[bottom[1]].y) {
        bottom[1] = k;
      }
    }
    const int candidates[4] = {top[0], bottom[0], top[1], bottom[1]};
    for (int c = 0; c < 4; c++) {
      const int idx = candidates[c];
      if (idx < 0 || std::find(candidates, candidates + c, idx) != candidates + c) {
        continue;  // a page with few lines lists a line twice
      }
      const TextLine& l = lines[idx];
      if (l.chars > 12 || l.size >= st.body * 1.3f) continue;
      const std::string core = pageNumberCore(stripTags(l.html));
      if (core.empty()) continue;
      const long value = pageNumberValue(core);
      const bool extreme = c < 2;
      const bool inSequence = value >= 0 && continuesNumbering(value, 0);
      const bool offLeft = l.x0 > st.left + 2.0f * st.body;
      if (!keep[idx] || inSequence || (extreme && offLeft)) {
        keep[idx] = 0;
      } else if (!extreme) {
        continue;  // an inner line that is a number: text, unless numbering vouches for it
      }
      // Dropped, or the page's outermost number: either starts or continues the numbering. A
      // number that was kept does not speak over the one this page's header gave.
      if (value >= 0 && (!keep[idx] || !folioThisPage)) noteNumber(value);
    }
  }

  // What a header's number tells the page numbering. A dropped header gives this page's number:
  // the one that continues the numbering, else the only one it has. A header-like line that was
  // kept may still be the first header of a run, so its number is noted too: the next page's
  // header then continues it and goes.
  void noteFolio(const long folio[2], int continued, const bool dropped, const bool headerLike) {
    if (continued < 0 && (folio[0] < 0) != (folio[1] < 0)) continued = folio[0] >= 0 ? 0 : 1;
    if (continued < 0 || !(dropped || headerLike)) return;
    noteNumber(folio[continued]);
    if (dropped) folioThisPage = true;
  }

  // Whether `value` is the page number this page should carry, going by a number seen on an
  // earlier page that itself continued at least `minRun` numbers before it. Two runs are
  // followed: a chapter-opening page often shows the chapter's number where the page number
  // would be, and that must not lose the run it interrupts.
  bool continuesNumbering(long value, uint16_t minRun) const {
    for (const auto& n : numbering) {
      if (n.value >= 0 && n.run >= minRun && value > n.value &&
          static_cast<uint32_t>(value - n.value) == pageIndex - n.page) {
        return true;
      }
    }
    return false;
  }

  // Record this page's number: it carries on the run it continues, else starts one in place of
  // the run that has gone longest without a page (the shorter one, when both had one here).
  void noteNumber(long value) {
    Numbering* slot = nullptr;
    for (auto& n : numbering) {
      if (n.value >= 0 && value > n.value && static_cast<uint32_t>(value - n.value) == pageIndex - n.page) slot = &n;
    }
    if (slot) {
      if (slot->run < UINT16_MAX) slot->run++;
    } else {
      Numbering& a = numbering[0];
      Numbering& b = numbering[1];
      if (a.value < 0) {
        slot = &a;
      } else if (b.value < 0) {
        slot = &b;
      } else if (a.page != b.page) {
        slot = a.page < b.page ? &a : &b;
      } else {
        slot = a.run <= b.run ? &a : &b;
      }
      slot->run = 0;
    }
    slot->value = value;
    slot->page = pageIndex;
  }

  // Pick the line each waiting outline entry heads: the first line at or below the
  // destination's top whose text starts with the entry's title; failing that the first line at
  // or below the top; failing that the page's first line. Entries carried over from a page
  // without text take the first line. Lines are in reading order, so placements never go back.
  void placeTargets(const std::vector<TextLine>& lines, const std::vector<uint8_t>& keep) {
    placed.clear();
    if (waiting.empty()) return;
    size_t first = lines.size();
    for (size_t i = 0; i < lines.size(); i++) {
      if (keep[i]) {
        first = i;
        break;
      }
    }
    if (first == lines.size()) return;  // nothing kept: wait for the next page
    size_t minLine = first;
    for (const size_t w : waiting) {
      const OutlineTarget& t = targets[w];
      size_t found = lines.size();
      if (t.page == pageIndex) {
        const auto below = [&](const TextLine& l) { return std::isnan(t.top) || l.y <= t.top + 1.0f; };
        for (size_t i = minLine; t.keyLen && i < lines.size() && found == lines.size(); i++) {
          if (!keep[i] || !below(lines[i])) continue;
          uint32_t h;
          if (titleKey(stripTags(lines[i].html), t.keyLen, h) == t.keyLen && h == t.keyHash) found = i;
        }
        for (size_t i = minLine; !std::isnan(t.top) && i < lines.size() && found == lines.size(); i++) {
          if (keep[i] && below(lines[i])) found = i;
        }
      }
      if (found == lines.size()) found = minLine;
      placed.push_back({found, w});
      minLine = found;
    }
    waiting.clear();
  }

  // Close the current block for placed[from, to), which all head the same line; a top-level
  // entry starts a new chapter file when the outline drives the chapters.
  void startTargetBlock(size_t from, size_t to) {
    flushBlock();
    bool topLevel = false;
    for (size_t k = from; k < to; k++) topLevel = topLevel || targets[placed[k].target].level == 0;
    if (splitAtTop && topLevel && chapterBytes > 0) {
      closeChapter();
      openChapter();
    }
    const uint16_t anchor = targets[placed[from].target].entry;
    for (size_t k = from; k < to; k++) {
      targets[placed[k].target].chapter = static_cast<uint16_t>(chapterCount);
      targets[placed[k].target].anchor = anchor;
    }
  }

  void openChapter() {
    chapterCount++;
    char name[32];
    snprintf(name, sizeof(name), "OEBPS/c%04lu.xhtml", static_cast<unsigned long>(chapterCount));
    zip.begin(name);
    std::string head =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE html>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>";
    appendXmlEscaped(head, bookTitle);
    head += "</title></head><body>\n";
    zip.write(head);
    chapterOpen = true;
    chapterBytes = 0;
  }

  void closeChapter() {
    zip.write("</body></html>\n");
    zip.end();
    chapterOpen = false;
  }

  // Page anchors go inline (<span>) in a block, or as empty <div>s between blocks.
  void emitAnchors(std::string& dst, bool asDiv = false) {
    for (const uint32_t p : pending) {
      char a[40];
      snprintf(a, sizeof(a), asDiv ? "<div id=\"p%lu\"></div>" : "<span id=\"p%lu\"></span>",
               static_cast<unsigned long>(p));
      dst += a;
    }
    pending.clear();
  }

  void removeTrailingHyphen() {
    // The hyphen is the last visible character; tags may follow it.
    size_t k = block.size();
    while (k > 0 && block[k - 1] == '>') {
      const size_t lt = block.rfind('<', k - 1);
      if (lt == std::string::npos) return;
      k = lt;
    }
    if (k >= 1 && block[k - 1] == '-') {
      // Only a hyphen after a letter is a line-break hyphen.
      const auto before = k >= 2 ? static_cast<uint8_t>(block[k - 2]) : 0;
      const bool letter = (before >= 'a' && before <= 'z') || (before >= 'A' && before <= 'Z') || before >= 0x80;
      if (letter) block.erase(k - 1, 1);
    } else if (k >= 2 && static_cast<uint8_t>(block[k - 2]) == 0xC2 && static_cast<uint8_t>(block[k - 1]) == 0xAD) {
      block.erase(k - 2, 2);
    }
  }

  void flushBlock() {
    if (blockKind == Kind::None || block.empty()) {
      blockKind = Kind::None;
      block.clear();
      return;
    }
    // Written in pieces: copying a long paragraph into one string would double its footprint.
    const uint32_t before = zipBytes();
    char idAttr[24] = "";
    if (blockAnchor != NO_ANCHOR) snprintf(idAttr, sizeof(idAttr), " id=\"o%u\"", static_cast<unsigned>(blockAnchor));
    blockAnchor = NO_ANCHOR;
    if (blockKind == Kind::Para) {
      zip.write("<p");
      zip.write(idAttr);
      zip.write(">");
      zip.write(block);
      zip.write("</p>\n");
    } else {
      const char* tag = blockKind == Kind::H1 ? "h1" : "h2";
      headingCount++;
      char open[48];
      if (idAttr[0]) {
        snprintf(open, sizeof(open), "<%s%s>", tag, idAttr);
      } else {
        snprintf(open, sizeof(open), "<%s id=\"h%lu\">", tag, static_cast<unsigned long>(headingCount));
      }
      zip.write(open);
      zip.write(block);
      snprintf(open, sizeof(open), "</%s>\n", tag);
      zip.write(open);
      if (heads && headingCount <= MAX_HEADINGS) {
        const std::string title = cleanTitle(stripTags(block));
        if (!title.empty()) {
          uint8_t rec[9];
          rec[0] = blockKind == Kind::H1 ? 0 : 1;
          put16(rec + 1, static_cast<uint16_t>(chapterCount));
          put32(rec + 3, headingCount);
          put16(rec + 7, static_cast<uint16_t>(title.size()));
          heads->write(rec, sizeof(rec));
          heads->write(title.data(), title.size());
        }
      }
    }
    chapterBytes += zipBytes() - before;
    block.clear();
    blockKind = Kind::None;
  }

  ZipWriter& zip;
  WritableFile* heads;
  const std::string& bookTitle;
  std::vector<uint32_t> pending;
  std::vector<OutlineTarget>& targets;
  const bool splitAtTop;
  size_t nextTarget = 0;
  uint32_t pageIndex = 0;
  std::vector<size_t> waiting;  // targets not yet placed on a line
  std::vector<Placed> placed;   // this page's placements, in line order
  uint16_t blockAnchor = NO_ANCHOR;
  struct Numbering {
    long value = -1;  // a page number seen, and on which page (dropPageNumbers)
    uint32_t page = 0;
    uint16_t run = 0;  // pages in a row that continued it
  };
  Numbering numbering[2];
  bool folioThisPage = false;  // this page's header gave its number
  std::string block;
  Kind blockKind = Kind::None;
  float blockSize = 0;
  uint32_t blockLastCp = 0;
  bool chapterOpen = false;
  bool anyText = false;
  uint32_t chapterCount = 0;
  uint32_t chapterBytes = 0;
  uint32_t headingCount = 0;
  struct LastEdge {
    std::string key;
    float size = 0;    // the font size the line was set in
    float y = 0;       // its baseline
    bool far = false;  // it stood well clear of the body
  };
  LastEdge lastEdges[2][2];  // [top/bottom line][this page / the page before]
  struct SampledKey {
    std::string key;
    uint32_t count;
    float size;
    uint8_t pair;  // the sample it was last seen in
  };
  static bool sameSize(float a, float b) { return std::fabs(a - b) < 0.25f * std::min(a, b); }
  static bool notLarger(float size, float than) { return size < 1.25f * than; }
  struct HeadSlot {
    float y = 0;        // baseline of a small top line on the sampled pages
    uint8_t count = 0;  // how many of them had one there
  };
  static constexpr float HEAD_SLOT_TOLERANCE = 1.5f;  // points
  HeadSlot headSlots[4];
  std::vector<SampledKey> sampled;
};

// ---------------------------------------------------------------- NCX / OPF

class NcxWriter {
 public:
  explicit NcxWriter(ZipWriter& zip) : zip(zip) {}
  void entry(int level, const std::string& escapedLabel, const std::string& src) {
    if (level > depth) level = depth;  // no skipped levels
    while (depth > level) {
      zip.write("</navPoint>\n");
      depth--;
    }
    order++;
    char head[96];
    snprintf(head, sizeof(head), "<navPoint id=\"n%lu\" playOrder=\"%lu\"><navLabel><text>",
             static_cast<unsigned long>(order), static_cast<unsigned long>(order));
    std::string s = head;
    s += escapedLabel;
    s += "</text></navLabel><content src=\"";
    s += src;
    s += "\"/>\n";
    zip.write(s);
    depth++;
  }
  void close() {
    while (depth > 0) {
      zip.write("</navPoint>\n");
      depth--;
    }
  }
  uint32_t count() const { return order; }

 private:
  ZipWriter& zip;
  int depth = 0;
  uint32_t order = 0;
};

std::string chapterHref(uint32_t chapter) {
  char name[24];
  snprintf(name, sizeof(name), "c%04lu.xhtml", static_cast<unsigned long>(chapter));
  return name;
}

void writeNcx(ZipWriter& zip, ScratchDir& scratch, const std::string& title, uint32_t chapters, const char* uid,
              const std::vector<OutlineTarget>& targets) {
  zip.begin("OEBPS/toc.ncx");
  std::string head =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\"><head><meta name=\"dtb:uid\" content=\"";
  head += uid;
  head += "\"/></head><docTitle><text>";
  appendXmlEscaped(head, title);
  head += "</text></docTitle><navMap>\n";
  zip.write(head);

  NcxWriter ncx(zip);
  // 1. The PDF's own outline. targets is sorted by entry here; each placed entry points at the
  // block that carries its id. Entries without a page, or never placed, are left out.
  if (auto toc = scratch.open(TOC_FILE)) {
    const uint32_t size = toc->size();
    uint32_t pos = 0;
    uint16_t entry = 0;
    size_t t = 0;
    uint8_t rec[7];
    std::string text;
    while (pos + sizeof(rec) <= size && toc->readAt(pos, rec, sizeof(rec)) == sizeof(rec)) {
      const uint16_t len = get16(rec + 5);
      text.resize(len);
      if (toc->readAt(pos + sizeof(rec), &text[0], len) != len) break;
      pos += sizeof(rec) + len;
      const uint16_t thisEntry = entry++;
      while (t < targets.size() && targets[t].entry < thisEntry) t++;
      if (t == targets.size() || targets[t].entry != thisEntry || targets[t].chapter == 0) continue;
      std::string label;
      appendXmlEscaped(label, text);
      char frag[24];
      snprintf(frag, sizeof(frag), "#o%u", static_cast<unsigned>(targets[t].anchor));
      ncx.entry(rec[0], label, chapterHref(targets[t].chapter) + frag);
    }
  }
  // 2. Headings found in the text (already escaped).
  if (ncx.count() == 0) {
    if (auto heads = scratch.open(HEADS_FILE)) {
      const uint32_t size = heads->size();
      uint32_t pos = 0;
      uint8_t rec[9];
      std::string text;
      while (pos + sizeof(rec) <= size && heads->readAt(pos, rec, sizeof(rec)) == sizeof(rec)) {
        const uint16_t len = get16(rec + 7);
        text.resize(len);
        if (heads->readAt(pos + sizeof(rec), &text[0], len) != len) break;
        pos += sizeof(rec) + len;
        char frag[24];
        snprintf(frag, sizeof(frag), "#h%lu", static_cast<unsigned long>(get32(rec + 3)));
        ncx.entry(rec[0], text, chapterHref(get16(rec + 1)) + frag);
      }
    }
  }
  // 3. Neither: one entry per chapter file.
  if (ncx.count() == 0) {
    for (uint32_t c = 1; c <= chapters; c++) {
      char label[24];
      snprintf(label, sizeof(label), "%lu", static_cast<unsigned long>(c));
      ncx.entry(0, label, chapterHref(c));
    }
  }
  ncx.close();
  zip.write("</navMap></ncx>\n");
  zip.end();
}

void writeOpf(ZipWriter& zip, const std::string& title, const std::string& author, const std::string& lang,
              uint32_t chapters, const char* uid) {
  zip.begin("OEBPS/content.opf");
  std::string s =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\" unique-identifier=\"bookid\">\n"
      "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:opf=\"http://www.idpf.org/2007/opf\">\n<dc:title>";
  appendXmlEscaped(s, title);
  s += "</dc:title>\n";
  if (!author.empty()) {
    s += "<dc:creator opf:role=\"aut\">";
    appendXmlEscaped(s, author);
    s += "</dc:creator>\n";
  }
  s += "<dc:language>";
  s += lang;
  s += "</dc:language>\n<dc:identifier id=\"bookid\">";
  s += uid;
  s += "</dc:identifier>\n<meta name=\"generator\" content=\"KatiePoint PDF converter\"/>\n</metadata>\n<manifest>\n"
       "<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>\n";
  zip.write(s);
  for (uint32_t c = 1; c <= chapters; c++) {
    char item[96];
    snprintf(item, sizeof(item), "<item id=\"c%lu\" href=\"c%04lu.xhtml\" media-type=\"application/xhtml+xml\"/>\n",
             static_cast<unsigned long>(c), static_cast<unsigned long>(c));
    zip.write(item);
  }
  zip.write("</manifest>\n<spine toc=\"ncx\">\n");
  for (uint32_t c = 1; c <= chapters; c++) {
    char item[40];
    snprintf(item, sizeof(item), "<itemref idref=\"c%lu\"/>\n", static_cast<unsigned long>(c));
    zip.write(item);
  }
  zip.write("</spine>\n</package>\n");
  zip.end();
}

std::string sanitizeLang(const std::string& raw) {
  std::string out;
  for (const char c : raw) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-') out.push_back(c);
    if (out.size() >= 35) break;
  }
  return out.empty() ? "und" : out;
}

}  // namespace

ConvertResult convertPdfToEpub(RandomAccessFile& pdf, WritableFile& epub, ScratchDir& scratch, InflateWindow& window,
                               const ConvertOptions& options) {
  ConvertResult result;
  auto doc = makeUniqueNoThrow<Document>(pdf, scratch, window);
  if (!doc) {
    result.status = Status::OutOfMemory;
    return result;
  }
  result.status = doc->open();
  if (result.status != Status::Ok) return result;
  result.pages = doc->pageCount();

  // Metadata.
  std::string title, author, lang = "und";
  {
    Obj ih;
    const Obj* i = doc->trailer().get("Info");
    const Obj& info = i ? doc->deref(*i, ih) : Obj::null();
    Obj h;
    if (const Obj* t = info.get("Title")) title = cleanTitle(textStringToUtf8(doc->deref(*t, h).text()));
    if (const Obj* a = info.get("Author")) author = cleanTitle(textStringToUtf8(doc->deref(*a, h).text()));
  }
  if (title.empty() && options.fallbackTitle) title = cleanTitle(options.fallbackTitle);
  if (title.empty()) title = "Untitled";

  // Outline entries with a page (20 B each, at most MAX_OUTLINE_ITEMS; a typical book has a
  // few dozen). Held for the whole conversion: the reflow places them, the NCX reads them.
  std::vector<OutlineTarget> targets;
  uint32_t outlineEntries = 0;
  {
    Obj catalog;
    const Obj* r = doc->trailer().get("Root");
    if (r && r->isRef() && doc->load(static_cast<uint32_t>(r->i), catalog)) {
      Obj lh;
      if (const Obj* l = catalog.get("Lang")) lang = sanitizeLang(textStringToUtf8(doc->deref(*l, lh).text()));
      auto toc = scratch.create(TOC_FILE);
      if (toc) {
        OutlineReader outline(*doc);
        targets.reserve(64);
        outlineEntries = outline.read(catalog, *toc, targets);
        toc->close();
        targets.shrink_to_fit();  // kept to the end: give back what the growth left over
      }
    }
  }
  // Reflow order: by page, then outline order.
  std::stable_sort(targets.begin(), targets.end(),
                   [](const OutlineTarget& a, const OutlineTarget& b) { return a.page < b.page; });
  // Chapters break at top-level outline entries only when there are a few of them.
  uint32_t topCount = 0;  // distinct pages (> 0) with a top-level entry
  uint32_t lastTopPage = 0;
  for (const auto& t : targets) {
    if (t.level != 0 || t.page == 0 || t.page == lastTopPage) continue;
    topCount++;
    lastTopPage = t.page;
  }
  const bool splitAtTop = topCount >= 2 && topCount <= result.pages / 2 + 1;

  // Identifier: CRC of the file's size and first 4 KB.
  char uid[32];
  {
    uint8_t buf[64];
    uint32_t crc = 0;
    const uint32_t size = pdf.size();
    crc = crc32Update(crc, &size, sizeof(size));
    for (uint32_t pos = 0; pos < 4096 && pos < size; pos += sizeof(buf)) {
      const size_t n = pdf.readAt(pos, buf, sizeof(buf));
      if (n == 0) break;
      crc = crc32Update(crc, buf, n);
    }
    snprintf(uid, sizeof(uid), "urn:pdf:%08lx", static_cast<unsigned long>(crc));
  }

  // Heap, not stack: the 512-byte zip buffer and the reflow state would sit under every frame of
  // the page extraction.
  auto zipHolder = makeUniqueNoThrow<ZipWriter>(epub);
  if (!zipHolder) {
    result.status = Status::OutOfMemory;
    return result;
  }
  ZipWriter& zip = *zipHolder;
  zip.begin("mimetype");
  zip.write("application/epub+zip");
  zip.end();
  zip.begin("META-INF/container.xml");
  zip.write(
      "<?xml version=\"1.0\"?>\n<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
      "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>"
      "</rootfiles></container>\n");
  zip.end();

  std::unique_ptr<WritableFile> heads;
  if (outlineEntries == 0) heads = scratch.create(HEADS_FILE);
  auto extractor = makeUniqueNoThrow<TextExtractor>(*doc);
  if (!extractor) {
    result.status = Status::OutOfMemory;
    return result;
  }
  {
    auto reflowHolder = makeUniqueNoThrow<Reflow>(zip, heads.get(), title, targets, splitAtTop);
    if (!reflowHolder) {
      result.status = Status::OutOfMemory;
      return result;
    }
    Reflow& reflow = *reflowHolder;
    std::vector<TextLine> lines;
    // Learn running headers/footers from a few pages spread through the book, so they are
    // recognised from the first page on. Facing pages often carry different headers (book
    // title / chapter title), so each sample is a pair of pages: four single pages can all
    // land on the side whose text changes.
    if (result.pages >= 3) {
      for (uint32_t k = 1; k <= 4; k++) {
        const uint32_t page = result.pages * k / 5;
        for (uint32_t side = 0; side < 2 && page + side < result.pages; side++) {
          if (side == 1 && result.pages < 10) break;  // short document: its pages are the sample
          extractor->extractPage(page + side, lines);
          reflow.learnEdges(lines, static_cast<uint8_t>(k));
        }
      }
    }
    for (uint32_t p = 0; p < result.pages; p++) {
      if (options.progress && !options.progress->onProgress(p, result.pages)) {
        result.status = Status::Cancelled;
        return result;
      }
      reflow.beginPage(p + 1);
      extractor->extractPage(p, lines);
      if (!lines.empty()) result.textPages++;
      reflow.addLines(lines);
      if (!zip.ok()) {
        result.status = Status::Io;
        return result;
      }
    }
    reflow.finish();
    result.chapters = reflow.chapters();
    if (!reflow.hasText()) {
      result.status = Status::NoText;
      return result;
    }
  }
  extractor.reset();
  if (heads && !heads->close()) {
    result.status = Status::Io;
    return result;
  }
  heads.reset();
  std::sort(targets.begin(), targets.end(),
            [](const OutlineTarget& a, const OutlineTarget& b) { return a.entry < b.entry; });
  writeNcx(zip, scratch, title, result.chapters, uid, targets);
  writeOpf(zip, title, author, lang, result.chapters, uid);
  if (!zip.finish() || !zip.ok()) {
    result.status = Status::Io;
    return result;
  }
  if (options.progress) options.progress->onProgress(result.pages, result.pages);
  result.status = Status::Ok;
  return result;
}

}  // namespace pdf
