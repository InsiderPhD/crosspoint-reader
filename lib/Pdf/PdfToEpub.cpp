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
constexpr const char* PAGEMAP_FILE = "pagemap.bin";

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

// "12", "- 12 -", "Page 12", "12 of 300", "xiv"
bool isPageNumberText(const std::string& plain) {
  std::string s;
  for (const char c : plain) {
    if (c == ' ' || c == '-' || c == '|' || c == '/' || c == '.' || c == '(' || c == ')') continue;
    s.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
  }
  if (s.compare(0, 4, "page") == 0) s.erase(0, 4);
  const size_t of = s.find("of");
  if (of != std::string::npos) s.erase(of, 2);
  if (s.empty() || s.size() > 10) return false;
  bool digits = true, roman = true;
  for (const char c : s) {
    if (c < '0' || c > '9') digits = false;
    if (!strchr("ivxlcdm", c)) roman = false;
  }
  return digits || (roman && s.size() <= 6);
}

// Running-header key: lowercased text without digits.
std::string headerKey(const std::string& plain) {
  std::string k;
  for (const char c : plain) {
    if ((c >= '0' && c <= '9') || c == ' ') continue;
    k.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
  }
  return k;
}

// ---------------------------------------------------------------- outlines

class OutlineReader {
 public:
  explicit OutlineReader(Document& doc) : doc(doc) {}

  // Writes toc.bin records (level u8, page u32, length u16, UTF-8 title) and collects the pages of
  // top-level entries (chapter breaks). Returns the number of entries written.
  uint32_t read(const Obj& catalog, WritableFile& out, std::vector<uint32_t>& topPages) {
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
      const int32_t page = pageOfItem(item);
      if (!title.empty() && count < MAX_OUTLINE_ITEMS) {
        uint8_t rec[7];
        rec[0] = static_cast<uint8_t>(level);
        put32(rec + 1, page >= 0 ? static_cast<uint32_t>(page) : 0xFFFFFFFFu);
        put16(rec + 5, static_cast<uint16_t>(title.size()));
        if (!out.write(rec, sizeof(rec)) || !out.write(title.data(), title.size())) break;
        count++;
        if (level == 0 && page > 0 && topPages.size() < 512) topPages.push_back(static_cast<uint32_t>(page));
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
    std::sort(topPages.begin(), topPages.end());
    topPages.erase(std::unique(topPages.begin(), topPages.end()), topPages.end());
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

  int32_t pageOfItem(const Obj& item) {
    if (const Obj* d = item.get("Dest")) return pageOfDest(*d, 0);
    Obj ah;
    const Obj* a = item.get("A");
    const Obj& action = a ? doc.deref(*a, ah) : Obj::null();
    const Obj* s = action.get("S");
    if (s && s->isName("GoTo")) {
      if (const Obj* d = action.get("D")) return pageOfDest(*d, 0);
    }
    return -1;
  }

  int32_t pageOfDest(const Obj& destIn, int depth) {
    if (depth > 3) return -1;
    Obj h;
    const Obj& dest = doc.deref(destIn, h);
    if (dest.isArray()) {
      const Obj& p = dest.at(0);
      if (p.isRef()) return pageOfRef(static_cast<uint32_t>(p.i));
      if (p.type == ObjType::Int && p.i >= 0 && static_cast<uint32_t>(p.i) < doc.pageCount()) return p.i;
      return -1;
    }
    if (dest.isDict()) {
      if (const Obj* d = dest.get("D")) return pageOfDest(*d, depth + 1);
      return -1;
    }
    if (dest.isName() || dest.isString()) {
      Obj found;
      if (lookupNamed(dest.text(), dest.isName(), found)) return pageOfDest(found, depth + 1);
    }
    return -1;
  }

  bool lookupNamed(const std::string& key, bool isName, Obj& found) {
    if (!catalog) return false;
    if (isName) {
      Obj dh;
      const Obj* d = catalog->get("Dests");
      const Obj& dests = d ? doc.deref(*d, dh) : Obj::null();
      if (const Obj* v = dests.get(key.c_str())) return copyResolved(*v, found);
    }
    Obj nh, th;
    const Obj* n = catalog->get("Names");
    const Obj& names = n ? doc.deref(*n, nh) : Obj::null();
    const Obj* t = names.get("Dests");
    if (!t) return false;
    return nameTreeFind(doc.deref(*t, th), key, found, 0);
  }

  bool nameTreeFind(const Obj& node, const std::string& key, Obj& found, int depth) {
    if (depth > 12 || !node.isDict()) return false;
    Obj nh;
    const Obj* n = node.get("Names");
    const Obj& names = n ? doc.deref(*n, nh) : Obj::null();
    for (size_t k = 0; k + 1 < names.size(); k += 2) {
      if (names.at(k).text() == key) return copyResolved(names.at(k + 1), found);
    }
    Obj kh;
    const Obj* kids = node.get("Kids");
    const Obj& arr = kids ? doc.deref(*kids, kh) : Obj::null();
    for (size_t k = 0; k < arr.size(); k++) {
      Obj kid;
      const Obj& kd = doc.deref(arr.at(k), kid);
      const Obj* lim = kd.get("Limits");
      if (lim && lim->size() == 2 && (key < lim->at(0).text() || key > lim->at(1).text())) continue;
      if (nameTreeFind(kd, key, found, depth + 1)) return true;
    }
    return false;
  }

  // Destinations are arrays (or dicts with /D); copy what pageOfDest needs: the first element.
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
    return true;
  }

  Document& doc;
  const Obj* catalog = nullptr;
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

// The top-most (edge[0]) and bottom-most (edge[1]) lines when set apart from the rest by more
// than the usual line spacing; -1 otherwise.
void edgeLines(const std::vector<TextLine>& lines, const PageStats& st, int edge[2]) {
  edge[0] = edge[1] = -1;
  if (lines.size() < 2) return;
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
  const float apart = 1.6f * st.spacing;
  if (lines[top].y - belowTop > apart) edge[0] = static_cast<int>(top);
  if (aboveBottom - lines[bottom].y > apart && bottom != top) edge[1] = static_cast<int>(bottom);
}

class Reflow {
 public:
  Reflow(ZipWriter& zip, WritableFile& pageMap, WritableFile* heads, const std::string& bookTitle)
      : zip(zip), pageMap(pageMap), heads(heads), bookTitle(bookTitle) {
    pending.reserve(8);
    block.reserve(1024);
  }

  void beginPage(uint32_t pageNumber, bool chapterBreak) {
    if (!chapterOpen) {
      openChapter();
    } else if ((chapterBreak && chapterBytes > 0) || chapterBytes > CHAPTER_BYTES) {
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

  // Running headers/footers seen on sampled pages (see convertPdfToEpub).
  void learnEdges(const std::vector<TextLine>& lines) {
    if (lines.size() < 3) return;
    const PageStats st = statsOf(lines);
    int edge[2];
    edgeLines(lines, st, edge);
    for (int e = 0; e < 2; e++) {
      if (edge[e] < 0) continue;
      const std::string key = headerKey(stripTags(lines[edge[e]].html));
      if (key.empty()) continue;
      bool seen = false;
      for (auto& k : sampled) {
        if (k.key == key) {
          k.count++;
          seen = true;
        }
      }
      if (!seen && sampled.size() < 16) sampled.push_back({key, 1});
    }
  }

  void addLines(std::vector<TextLine>& lines) {
    if (lines.empty()) return;
    const PageStats st = statsOf(lines);
    const float body = st.body, left = st.left, right = st.right, spacing = st.spacing;
    // Drop page numbers and running headers/footers: the top- and bottom-most lines, when they
    // stand apart from the body text.
    std::vector<uint8_t> keep(lines.size(), 1);
    int edge[2];
    edgeLines(lines, st, edge);
    for (int e = 0; e < 2; e++) {
      std::string key;
      if (edge[e] >= 0) {
        const TextLine& l = lines[edge[e]];
        const std::string plain = stripTags(l.html);
        key = headerKey(plain);
        bool known = false;
        for (const auto& k : sampled) known = known || (k.count >= 2 && k.key == key);
        if ((isPageNumberText(plain) && l.size < body * 1.3f) ||
            (!key.empty() && (known || key == lastKeys[e][0] || key == lastKeys[e][1]))) {
          keep[edge[e]] = 0;
        }
      }
      lastKeys[e][1] = std::move(lastKeys[e][0]);
      lastKeys[e][0] = std::move(key);
    }

    const TextLine* prev = nullptr;
    for (size_t i = 0; i < lines.size(); i++) {
      if (!keep[i]) continue;
      TextLine& line = lines[i];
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
      if (brk) {
        flushBlock();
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
  uint32_t zipBytes() const { return zip.bytesWritten(); }
  bool hasText() const { return anyText; }

 private:
  enum class Kind : uint8_t { None, Para, H1, H2 };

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
      uint8_t rec[2];
      put16(rec, static_cast<uint16_t>(chapterCount));
      pageMap.write(rec, 2);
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
    if (blockKind == Kind::Para) {
      zip.write("<p>");
      zip.write(block);
      zip.write("</p>\n");
    } else {
      const char* tag = blockKind == Kind::H1 ? "h1" : "h2";
      headingCount++;
      char open[40];
      snprintf(open, sizeof(open), "<%s id=\"h%lu\">", tag, static_cast<unsigned long>(headingCount));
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
  WritableFile& pageMap;
  WritableFile* heads;
  const std::string& bookTitle;
  std::vector<uint32_t> pending;
  std::string block;
  Kind blockKind = Kind::None;
  float blockSize = 0;
  uint32_t blockLastCp = 0;
  bool chapterOpen = false;
  bool anyText = false;
  uint32_t chapterCount = 0;
  uint32_t chapterBytes = 0;
  uint32_t headingCount = 0;
  std::string lastKeys[2][2];  // [top/bottom line][this page / the page before]
  struct SampledKey {
    std::string key;
    uint32_t count;
  };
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

void writeNcx(ZipWriter& zip, ScratchDir& scratch, const std::string& title, uint32_t chapters, const char* uid) {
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
  auto pageMap = scratch.open(PAGEMAP_FILE);
  // 1. The PDF's own outline.
  if (auto toc = scratch.open(TOC_FILE)) {
    const uint32_t size = toc->size();
    uint32_t pos = 0;
    uint8_t rec[7];
    std::string text;
    while (pos + sizeof(rec) <= size && toc->readAt(pos, rec, sizeof(rec)) == sizeof(rec)) {
      const uint16_t len = get16(rec + 5);
      text.resize(len);
      if (toc->readAt(pos + sizeof(rec), &text[0], len) != len) break;
      pos += sizeof(rec) + len;
      const uint32_t page = get32(rec + 1);
      uint8_t ch[2];
      if (page == 0xFFFFFFFFu || !pageMap || pageMap->readAt(page * 2, ch, 2) != 2) continue;
      std::string label;
      appendXmlEscaped(label, text);
      char frag[24];
      snprintf(frag, sizeof(frag), "#p%lu", static_cast<unsigned long>(page + 1));
      ncx.entry(rec[0], label, chapterHref(get16(ch)) + frag);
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

  std::vector<uint32_t> topPages;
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
        outlineEntries = outline.read(catalog, *toc, topPages);
        toc->close();
      }
    }
  }
  // Chapters break at top-level outline entries only when there are a few of them.
  if (topPages.size() < 2 || topPages.size() > result.pages / 2 + 1) topPages.clear();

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

  auto pageMap = scratch.create(PAGEMAP_FILE);
  std::unique_ptr<WritableFile> heads;
  if (outlineEntries == 0) heads = scratch.create(HEADS_FILE);
  auto extractor = makeUniqueNoThrow<TextExtractor>(*doc);
  if (!pageMap || !extractor) {
    result.status = !extractor ? Status::OutOfMemory : Status::Io;
    return result;
  }
  {
    auto reflowHolder = makeUniqueNoThrow<Reflow>(zip, *pageMap, heads.get(), title);
    if (!reflowHolder) {
      result.status = Status::OutOfMemory;
      return result;
    }
    Reflow& reflow = *reflowHolder;
    std::vector<TextLine> lines;
    // Learn running headers/footers from a few pages spread through the book, so they are
    // recognised from the first page on.
    if (result.pages >= 3) {
      for (uint32_t k = 1; k <= 4; k++) {
        extractor->extractPage(result.pages * k / 5, lines);
        reflow.learnEdges(lines);
      }
    }
    for (uint32_t p = 0; p < result.pages; p++) {
      if (options.progress && !options.progress->onProgress(p, result.pages)) {
        result.status = Status::Cancelled;
        return result;
      }
      reflow.beginPage(p + 1, std::binary_search(topPages.begin(), topPages.end(), p));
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
  if (!pageMap->close() || (heads && !heads->close())) {
    result.status = Status::Io;
    return result;
  }
  pageMap.reset();
  heads.reset();
  writeNcx(zip, scratch, title, result.chapters, uid);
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
