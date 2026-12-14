#include "PdfDocument.h"

#include <Memory.h>

#include <cstdio>
#include <cstring>
#include <vector>

namespace pdf {

namespace {
constexpr uint32_t MAX_OBJECTS = 4000000;  // xref.bin would be 32 MB: refuse anything larger
constexpr int MAX_XREF_SECTIONS = 64;
constexpr uint32_t MAX_PAGES = 50000;
constexpr int MAX_LOAD_DEPTH = 8;  // /Length -> object stream -> /Length …
// Whitespace allowed in front of a token of an object in the file: real files have a few bytes.
constexpr uint32_t MAX_OBJECT_GAP = 4096;
constexpr const char* XREF_FILE = "xref.bin";
constexpr const char* PAGES_FILE = "pages.bin";
constexpr const char* RECON_FILE = "recon.bin";

// One window onto a long array of references or integers, read without building the array: a
// flat page tree lists every page of the book in one /Kids array, and the xref stream of a file
// saved many times lists a subsection per changed object in /Index. Built, either is 12 B an item.
struct ArrayWindow final : ArraySink {
  static constexpr uint32_t SIZE = 256;
  explicit ArrayWindow(bool refs) : refs(refs) {}
  const bool refs;     // collect references (their object numbers); otherwise numbers
  uint32_t owner = 0;  // the object this was read from
  uint32_t first = 0;  // index of values[0] among the array's items of that kind
  uint32_t count = 0;  // entries of values in use
  uint32_t total = 0;  // items of that kind the array has
  uint32_t values[SIZE];

  void begin(uint32_t from, uint32_t firstIndex) {
    owner = from;
    first = firstIndex;
    count = total = 0;
  }
  bool holds(uint32_t index) const { return index >= first && index - first < count; }

  void item(const Obj& value, bool nested) override {
    if (nested || (refs ? !value.isRef() : !value.isNumber())) return;
    if (total >= first && count < SIZE) values[count++] = static_cast<uint32_t>(refs ? value.i : value.integer(0));
    total++;
  }
};

void put32(uint8_t* p, uint32_t v) {
  for (int k = 0; k < 4; k++) p[k] = static_cast<uint8_t>(v >> (8 * k));
}
uint32_t get32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

// Finds `needle` in [buf, buf+len) searching backwards; returns its index or -1.
int findLast(const char* buf, int len, const char* needle) {
  const int n = static_cast<int>(strlen(needle));
  for (int k = len - n; k >= 0; k--) {
    if (memcmp(buf + k, needle, n) == 0) return k;
  }
  return -1;
}

bool writeZeros(WritableFile& out, uint32_t len) {
  auto zeros = makeUniqueNoThrow<uint8_t[]>(512);
  if (!zeros) return false;
  for (uint32_t done = 0; done < len;) {
    const uint32_t chunk = len - done > 512 ? 512 : len - done;
    if (!out.write(zeros.get(), chunk)) return false;
    done += chunk;
  }
  return true;
}

void objStmName(char* out, size_t len, uint32_t num) {
  snprintf(out, len, "o%lu.bin", static_cast<unsigned long>(num));
}

bool isKeyword(const Token& t, const char* kw) { return t.type == TokType::Keyword && t.text == kw; }
}  // namespace

const char* statusName(Status s) {
  switch (s) {
    case Status::Ok:
      return "ok";
    case Status::NotPdf:
      return "not a PDF";
    case Status::Encrypted:
      return "encrypted";
    case Status::Damaged:
      return "damaged";
    case Status::NoPages:
      return "no pages";
    case Status::NoText:
      return "no text";
    case Status::Io:
      return "I/O error";
    case Status::Cancelled:
      return "cancelled";
    case Status::OutOfMemory:
      return "out of memory";
  }
  return "?";
}

bool DecodedStream::failed() const {
  for (const auto& l : layers) {
    if (l && l->failed()) return true;
  }
  return false;
}

// Writes xref.bin entries, batching contiguous runs into one writeAt.
class Document::XrefWriter {
 public:
  XrefWriter(WritableFile& f, uint32_t size) : file(f), size(size) {}
  ~XrefWriter() { flush(); }
  void set(uint32_t num, uint8_t type, uint16_t genOrIndex, uint32_t offsetOrStream) {
    if (num >= size || type == 0) return;  // free entries never overwrite (hybrid files list them)
    if (count > 0 && (num != first + count || count == BATCH)) flush();
    if (count == 0) first = num;
    uint8_t* p = buf + count * 8;
    p[0] = type;
    p[1] = 0;
    p[2] = static_cast<uint8_t>(genOrIndex);
    p[3] = static_cast<uint8_t>(genOrIndex >> 8);
    put32(p + 4, offsetOrStream);
    count++;
  }
  void flush() {
    if (count == 0) return;
    if (!file.writeAt(first * 8, buf, count * 8)) ok = false;
    count = 0;
  }
  bool ok = true;

 private:
  static constexpr uint32_t BATCH = 32;
  WritableFile& file;
  uint32_t size;
  uint32_t first = 0;
  uint32_t count = 0;
  uint8_t buf[BATCH * 8];
};

Document::Document(RandomAccessFile& file, ScratchDir& scratch, InflateWindow& window)
    : pdfFile(file), scratch(scratch), window(window) {}

Document::~Document() = default;

// ---------------------------------------------------------------- open / xref

Status Document::open() {
  char head[1024];
  const size_t n = pdfFile.readAt(0, head, sizeof(head));
  bool header = false;
  for (size_t k = 0; k + 5 <= n; k++) {
    if (memcmp(head + k, "%PDF-", 5) == 0) {
      header = true;
      break;
    }
  }
  if (!header) return Status::NotPdf;

  Status st = buildXref();
  Obj root;
  if (st == Status::Ok) {
    const Obj* r = trailerDict.get("Root");
    if (!r || !r->isRef() || !load(r->i, root) || !root.isDict()) st = Status::Damaged;
  }
  if (st == Status::Damaged) st = reconstruct();
  if (st != Status::Ok) return st;
  if (trailerDict.get("Encrypt") && !trailerDict.get("Encrypt")->isNull()) return Status::Encrypted;
  return collectPages();
}

Status Document::buildXref() {
  // startxref lives in the last kilobyte (read into the heap: this is the bottom of a deep stack).
  auto tailBuf = makeUniqueNoThrow<char[]>(1024 + 1);
  if (!tailBuf) return Status::OutOfMemory;
  char* tail = tailBuf.get();
  const uint32_t fsize = pdfFile.size();
  const uint32_t tailStart = fsize > 1024 ? fsize - 1024 : 0;
  const size_t n = pdfFile.readAt(tailStart, tail, fsize - tailStart);
  tail[n] = 0;
  const int at = findLast(tail, static_cast<int>(n), "startxref");
  if (at < 0) return Status::Damaged;
  const char* p = tail + at + 9;
  while (*p && (*p < '0' || *p > '9')) p++;
  uint32_t startxref = 0;
  while (*p >= '0' && *p <= '9') startxref = startxref * 10 + (*p++ - '0');
  if (startxref == 0 || startxref >= fsize) return Status::Damaged;
  return readXrefChain(startxref) ? Status::Ok : Status::Damaged;
}

bool Document::readXrefChain(uint32_t startxref) {
  // Pass 1, newest to oldest: find every section and the largest /Size.
  struct Section {
    uint32_t offset;
    uint32_t xrefStm;
    bool isStream;
  };
  std::vector<Section> sections;
  sections.reserve(4);
  uint32_t offset = startxref;
  uint32_t size = 0;
  bool first = true;
  while (offset != 0 && sections.size() < MAX_XREF_SECTIONS) {
    for (const auto& s : sections) {
      if (s.offset == offset) return false;  // loop
    }
    SmallFileReader r(pdfFile, offset, pdfFile.size());
    Lexer lex(r, offset);
    const Token& t0 = lex.peek(0);
    const bool classic = isKeyword(t0, "xref");
    Obj trailer;
    if (classic ? !applyClassicSection(offset, nullptr, &trailer) : !applyXrefStream(offset, nullptr, &trailer)) {
      if (first) return false;
      break;  // a broken older section: keep what the newer ones give
    }
    const Obj* stm = trailer.get("XRefStm");
    sections.push_back({offset, stm ? static_cast<uint32_t>(stm->integer(0)) : 0u, !classic});
    const int32_t sz = trailer.get("Size") ? trailer.get("Size")->integer(0) : 0;
    if (sz > 0 && static_cast<uint32_t>(sz) > size) size = static_cast<uint32_t>(sz);
    const Obj* prev = trailer.get("Prev");
    offset = prev ? static_cast<uint32_t>(prev->integer(0)) : 0;
    if (offset >= pdfFile.size()) offset = 0;
    if (first) trailerDict = std::move(trailer);
    first = false;
  }
  if (size == 0 || size > MAX_OBJECTS) return false;

  // Pass 2, oldest to newest, so newer entries overwrite older ones.
  auto out = scratch.create(XREF_FILE);
  if (!out || !writeZeros(*out, size * 8)) return false;
  {
    XrefWriter w(*out, size);
    for (size_t k = sections.size(); k-- > 0;) {
      const Section& s = sections[k];
      if (s.isStream) {
        applyXrefStream(s.offset, &w, nullptr);
      } else {
        if (s.xrefStm) applyXrefStream(s.xrefStm, &w, nullptr);
        applyClassicSection(s.offset, &w, nullptr);
      }
    }
    w.flush();
    if (!w.ok) return false;
  }
  if (!out->close()) return false;
  xref = scratch.open(XREF_FILE);
  xrefSize = size;
  xrefCacheFirst = 0xFFFFFFFF;
  return xref != nullptr;
}

bool Document::applyClassicSection(uint32_t offset, XrefWriter* writer, Obj* trailerOut) {
  BufferedFileReader<128> r(pdfFile, offset, pdfFile.size());
  Lexer lex(r, offset);
  lex.allowRefs = false;
  Token t;
  if (!lex.next(t) || !isKeyword(t, "xref")) return false;
  for (;;) {
    if (!lex.next(t)) return false;
    if (isKeyword(t, "trailer")) {
      if (!trailerOut) return true;
      lex.allowRefs = true;
      return parseObject(lex, *trailerOut) && trailerOut->isDict();
    }
    if (t.type != TokType::Int) return false;
    int32_t start = t.ival;
    Token c;
    if (!lex.next(c) || c.type != TokType::Int || start < 0 || c.ival < 0) return false;
    for (int32_t k = 0; k < c.ival; k++) {
      Token off, gen, kind;
      if (!lex.next(off) || !lex.next(gen) || !lex.next(kind)) return false;
      if (off.type != TokType::Int || gen.type != TokType::Int || kind.type != TokType::Keyword) return false;
      // A common writer bug numbers the first subsection from 1 although it starts with object 0.
      if (k == 0 && start == 1 && kind.text == "f" && gen.ival == 65535) start = 0;
      if (writer && kind.text == "n" && off.ival > 0) {
        writer->set(static_cast<uint32_t>(start + k), 1, static_cast<uint16_t>(gen.ival),
                    static_cast<uint32_t>(off.ival));
      }
    }
  }
}

bool Document::applyXrefStream(uint32_t offset, XrefWriter* writer, Obj* trailerOut) {
  Obj dict;
  StreamRef where;
  // /Index (first, count, first, count ...) is read through a window (1 KB, too large for the stack).
  auto index = makeUniqueNoThrow<ArrayWindow>(false);
  if (!index) return false;
  const ParseFilter indexOf{"Index", index.get(), false};
  index->begin(0, 0);
  if (!loadAt(offset, 0xFFFFFFFF, dict, &where, &indexOf) || !dict.isDict() || !where.valid) return false;
  if (!dict.isDict() || (dict.get("Type") && !dict.get("Type")->isName("XRef"))) return false;
  if (writer) {
    const Obj* wArr = dict.get("W");
    if (!wArr || wArr->size() != 3) return false;
    int w[3];
    for (int k = 0; k < 3; k++) {
      w[k] = wArr->at(k).integer(-1);
      if (w[k] < 0 || w[k] > 8) return false;
    }
    auto s = openStream(dict, where);
    if (!s) return false;
    const Obj* indexObj = dict.get("Index");
    const bool indexed = indexObj && indexObj->isArray();
    const int32_t size = dict.get("Size") ? dict.get("Size")->integer(0) : 0;
    const uint32_t ranges = indexed ? index->total / 2 : 1;
    // Number `k` of /Index; past the window the dictionary is read again from there (the stream
    // being decoded has its own reader).
    auto indexAt = [&](uint32_t k) -> int32_t {
      if (!index->holds(k)) {
        Obj again;
        index->begin(0, k & ~1u);
        loadAt(offset, 0xFFFFFFFF, again, nullptr, &indexOf);
      }
      return index->holds(k) ? static_cast<int32_t>(index->values[k - index->first]) : 0;
    };
    for (uint32_t rg = 0; rg < ranges; rg++) {
      const int32_t first = indexed ? indexAt(rg * 2) : 0;
      const int32_t count = indexed ? indexAt(rg * 2 + 1) : size;
      for (int32_t k = 0; k < count; k++) {
        uint64_t f[3];
        for (int j = 0; j < 3; j++) {
          f[j] = 0;
          for (int b = 0; b < w[j]; b++) {
            const int c = s->get();
            if (c < 0) return true;  // short stream: keep what was read
            f[j] = (f[j] << 8) | static_cast<uint8_t>(c);
          }
        }
        const uint64_t type = w[0] == 0 ? 1 : f[0];
        if (type == 1) {
          writer->set(static_cast<uint32_t>(first + k), 1, static_cast<uint16_t>(f[2]), static_cast<uint32_t>(f[1]));
        } else if (type == 2) {
          writer->set(static_cast<uint32_t>(first + k), 2, static_cast<uint16_t>(f[2]), static_cast<uint32_t>(f[1]));
        }
      }
    }
  }
  if (trailerOut) *trailerOut = std::move(dict);
  return true;
}

// Rebuilds the cross-reference data by scanning the whole file for `N G obj`.
Status Document::reconstruct() {
  xref.reset();
  objStm.reset();
  auto rec = scratch.create(RECON_FILE);
  if (!rec) return Status::Io;
  uint32_t maxNum = 0;
  Obj bestTrailer;
  std::vector<uint32_t> xrefStreams;
  {
    auto r = makeUniqueNoThrow<BufferedFileReader<256>>(pdfFile, 0, pdfFile.size());
    if (!r) return Status::OutOfMemory;
    Lexer lex(*r, 0);
    lex.allowRefs = false;
    Token prev2, prev1, t;
    while (lex.next(t)) {
      if (isKeyword(t, "obj") && prev1.type == TokType::Int && prev2.type == TokType::Int && prev2.ival > 0 &&
          static_cast<uint32_t>(prev2.ival) < MAX_OBJECTS) {
        uint8_t entry[8];
        put32(entry, static_cast<uint32_t>(prev2.ival));
        put32(entry + 4, prev2.offset);
        if (!rec->write(entry, 8)) return Status::Io;
        if (static_cast<uint32_t>(prev2.ival) > maxNum) maxNum = static_cast<uint32_t>(prev2.ival);
        const Token& nt = lex.peek(0);
        if (nt.type == TokType::DictOpen) {
          Obj d;
          lex.allowRefs = true;
          const uint32_t objOffset = prev2.offset;
          if (parseObject(lex, d) && d.isDict()) {
            if (d.get("Type") && d.get("Type")->isName("XRef")) {
              xrefStreams.push_back(objOffset);
              if (d.get("Root")) bestTrailer = std::move(d);
            }
          }
          lex.allowRefs = false;
        }
      } else if (isKeyword(t, "stream")) {
        // Skip binary data up to `endstream` so it is not tokenised.
        const char* kw = "endstream";
        int matched = 0;
        int c;
        while ((c = lex.rawGet()) >= 0) {
          matched = (c == kw[matched]) ? matched + 1 : (c == kw[0] ? 1 : 0);
          if (kw[matched] == 0) break;
        }
      } else if (isKeyword(t, "trailer")) {
        Obj d;
        lex.allowRefs = true;
        if (parseObject(lex, d) && d.isDict() && d.get("Root")) bestTrailer = std::move(d);
        lex.allowRefs = false;
      }
      std::swap(prev2, prev1);
      std::swap(prev1, t);
    }
  }
  if (!rec->close()) return Status::Io;
  if (maxNum == 0) return Status::Damaged;
  uint32_t size = maxNum + 1;
  const Obj* sz = bestTrailer.get("Size");
  if (sz && sz->integer(0) > 0 && static_cast<uint32_t>(sz->integer(0)) > size &&
      static_cast<uint32_t>(sz->integer(0)) < MAX_OBJECTS) {
    size = static_cast<uint32_t>(sz->integer(0));
  }

  auto out = scratch.create(XREF_FILE);
  if (!out || !writeZeros(*out, size * 8)) return Status::Io;
  auto bufHolder = makeUniqueNoThrow<uint8_t[]>(256);
  if (!bufHolder) return Status::OutOfMemory;
  uint8_t* buf = bufHolder.get();
  constexpr size_t BUF_LEN = 256;
  {
    XrefWriter w(*out, size);
    for (uint32_t off : xrefStreams) applyXrefStream(off, &w, nullptr);
    w.flush();
    auto in = scratch.open(RECON_FILE);
    if (!in) return Status::Io;
    const uint32_t total = in->size();
    for (uint32_t pos = 0; pos < total; pos += BUF_LEN) {
      const size_t got = in->readAt(pos, buf, BUF_LEN);
      for (size_t k = 0; k + 8 <= got; k += 8) w.set(get32(buf + k), 1, 0, get32(buf + k + 4));
    }
    w.flush();
    if (!w.ok) return Status::Io;
  }
  if (!out->close()) return Status::Io;
  scratch.remove(RECON_FILE);
  xref = scratch.open(XREF_FILE);
  if (!xref) return Status::Io;
  xrefSize = size;
  xrefCacheFirst = 0xFFFFFFFF;

  if (!bestTrailer.isDict()) {
    // No trailer at all: look for the catalog.
    for (uint32_t num = 1; num < size; num++) {
      Obj o;
      if (load(num, o) && o.isDict() && o.get("Type") && o.get("Type")->isName("Catalog") && o.get("Pages")) {
        bestTrailer = Obj::makeContainer(ObjType::Dict);
        if (!bestTrailer.payload) return Status::OutOfMemory;
        bestTrailer.payload->items.push_back(Obj::makeText(ObjType::Name, "Root"));
        bestTrailer.payload->items.push_back(Obj::makeRef(static_cast<int32_t>(num), 0));
        break;
      }
    }
  }
  if (!bestTrailer.isDict()) return Status::Damaged;
  trailerDict = std::move(bestTrailer);
  Obj root;
  const Obj* r = trailerDict.get("Root");
  if (!r || !r->isRef() || !load(r->i, root) || !root.isDict()) return Status::Damaged;
  return Status::Ok;
}

bool Document::lookup(uint32_t num, XrefEntry& e) {
  if (!xref || num >= xrefSize) return false;
  const uint32_t block = num / 64 * 64;
  if (block != xrefCacheFirst) {
    const size_t want = sizeof(xrefCache);
    const size_t got = xref->readAt(block * 8, xrefCache, want);
    if (got < want) memset(xrefCache + got, 0, want - got);
    xrefCacheFirst = block;
  }
  const uint8_t* p = xrefCache + (num - block) * 8;
  e.type = p[0];
  e.genOrIndex = static_cast<uint16_t>(p[2] | (p[3] << 8));
  e.offsetOrStream = get32(p + 4);
  return e.type != 0;
}

// ---------------------------------------------------------------- objects

bool Document::load(uint32_t num, Obj& out, StreamRef* stream, const ParseFilter* filter) {
  out = Obj();
  if (stream) *stream = StreamRef();
  XrefEntry e;
  if (!lookup(num, e)) return false;
  if (loadDepth >= MAX_LOAD_DEPTH) return false;
  loadDepth++;
  bool ok;
  if (e.type == 1) {
    ok = loadAt(e.offsetOrStream, num, out, stream, filter);
  } else {
    ok = e.offsetOrStream != num && loadCompressed(e.offsetOrStream, e.genOrIndex, num, out, filter);
  }
  loadDepth--;
  return ok;
}

const Obj& Document::deref(const Obj& o, Obj& holder) {
  if (!o.isRef()) return o;
  if (!load(static_cast<uint32_t>(o.i), holder)) holder = Obj();
  return holder;
}

bool Document::loadAt(uint32_t offset, uint32_t num, Obj& out, StreamRef* stream, const ParseFilter* filter) {
  // On the recursive path (load -> /Length -> load …): keep this frame small.
  SmallFileReader r(pdfFile, offset, pdfFile.size());
  Lexer lex(r, offset);
  lex.maxSkip = MAX_OBJECT_GAP;
  Token a, b, c;
  if (!lex.next(a) || !lex.next(b) || !lex.next(c)) return false;
  if (a.type != TokType::Int || b.type != TokType::Int || !isKeyword(c, "obj")) return false;
  if (num != 0xFFFFFFFF && static_cast<uint32_t>(a.ival) != num) return false;
  if (!parseObject(lex, out, 0, filter)) return false;
  if (!out.isDict()) return true;
  const Token& next = lex.peek(0);
  if (!isKeyword(next, "stream")) return true;
  if (!stream) return true;
  Token kw;
  lex.next(kw);
  int ch = lex.rawGet();
  if (ch == '\r') {
    // CR LF; a bare CR is also seen in the wild.
    uint8_t next = 0;
    if (pdfFile.readAt(lex.position(), &next, 1) == 1 && next == '\n') lex.rawGet();
  } else if (ch != '\n') {
    // No end-of-line at all: the data starts right here.
  }
  stream->dataStart = (ch == '\r' || ch == '\n') ? lex.position() : lex.position() - 1;
  // The lexer may hold one byte of look-ahead past the EOL; position() counts consumed bytes only.
  const Obj* len = out.get("Length");
  int32_t length = -1;
  if (len) {
    Obj holder;
    length = deref(*len, holder).integer(-1);
  }
  stream->dataLength = length >= 0 ? static_cast<uint32_t>(length) : 0;
  stream->valid = true;
  if (length < 0 || !fixStreamLength(*stream)) {
    stream->dataLength = 0;
    stream->valid = fixStreamLength(*stream);
  }
  return true;
}

// Checks that `endstream` follows the stated length; if not, finds it by scanning.
[[gnu::noinline]] bool Document::fixStreamLength(StreamRef& s) {
  const uint32_t fsize = pdfFile.size();
  if (s.dataStart > fsize) return false;
  if (s.dataLength > 0 && s.dataStart + s.dataLength <= fsize) {
    char buf[24] = {};
    const size_t n = pdfFile.readAt(s.dataStart + s.dataLength, buf, sizeof(buf) - 1);
    for (size_t k = 0; k + 9 <= n; k++) {
      if (memcmp(buf + k, "endstream", 9) == 0) {
        for (size_t j = 0; j < k; j++) {
          if (buf[j] != '\r' && buf[j] != '\n' && buf[j] != ' ') return false;
        }
        return true;
      }
    }
    if (s.dataLength != 0) return false;
  }
  auto r = makeUniqueNoThrow<BufferedFileReader<256>>(pdfFile, s.dataStart, fsize);
  if (!r) return false;
  const char* kw = "endstream";
  int matched = 0;
  uint32_t pos = s.dataStart;
  int c;
  while ((c = r->get()) >= 0) {
    pos++;
    matched = (c == kw[matched]) ? matched + 1 : (c == kw[0] ? 1 : 0);
    if (kw[matched] == 0) {
      uint32_t end = pos - 9;
      // Drop the EOL that precedes `endstream`.
      char eol[2];
      if (end >= s.dataStart + 2 && pdfFile.readAt(end - 2, eol, 2) == 2) {
        if (eol[1] == '\n') end--;
        if (eol[1] == '\r' || (eol[1] == '\n' && eol[0] == '\r')) end--;
      } else if (end >= s.dataStart + 1 && pdfFile.readAt(end - 1, eol, 1) == 1 && (eol[0] == '\n' || eol[0] == '\r')) {
        end--;
      }
      s.dataLength = end - s.dataStart;
      return true;
    }
  }
  return false;
}

// Writes a decoded object stream to its scratch file: an 8-byte header (/First, /N), then the data.
// Out of line so its buffer is not part of the recursive load path's frames.
[[gnu::noinline]] static bool copyObjectStream(ByteReader& s, WritableFile& out, uint32_t first, uint32_t n) {
  uint8_t buf[256];
  put32(buf, first);
  put32(buf + 4, n);
  size_t fill = 8;
  int c;
  bool ok = true;
  while ((c = s.get()) >= 0) {
    buf[fill++] = static_cast<uint8_t>(c);
    if (fill == sizeof(buf)) {
      ok = ok && out.write(buf, fill);
      fill = 0;
    }
  }
  return ok && out.write(buf, fill) && out.close();
}

bool Document::ensureObjectStream(uint32_t streamNum) {
  if (objStm && objStmNum == streamNum) return true;
  objStm.reset();
  char name[20];
  objStmName(name, sizeof(name), streamNum);
  if (!scratch.exists(name)) {
    Obj dict;
    StreamRef where;
    if (!load(streamNum, dict, &where) || !where.valid) return false;
    const int32_t n = dict.get("N") ? dict.get("N")->integer(-1) : -1;
    Obj h1;
    const int32_t first = dict.get("First") ? deref(*dict.get("First"), h1).integer(-1) : -1;
    if (n < 0 || first < 0) return false;
    auto s = openStream(dict, where);
    if (!s) return false;
    auto out = scratch.create(name);
    if (!out) return false;
    const bool ok = copyObjectStream(*s, *out, static_cast<uint32_t>(first), static_cast<uint32_t>(n));
    s.reset();
    if (!ok) {
      out.reset();
      scratch.remove(name);
      return false;
    }
  }
  objStm = scratch.open(name);
  if (!objStm) return false;
  uint8_t hdr[8];
  if (objStm->readAt(0, hdr, 8) != 8) {
    objStm.reset();
    return false;
  }
  objStmNum = streamNum;
  objStmFirst = get32(hdr);
  objStmCount = get32(hdr + 4);
  return true;
}

bool Document::loadCompressed(uint32_t streamNum, uint32_t index, uint32_t num, Obj& out, const ParseFilter* filter) {
  if (!ensureObjectStream(streamNum) || index >= objStmCount) return false;
  uint32_t offset = 0;
  bool found = false;
  {
    SmallFileReader r(*objStm, 8, 8 + objStmFirst);
    Lexer lex(r, 8);
    lex.allowRefs = false;
    Token a, b;
    // The header lists `num offset` pairs; the index from the xref is usually right, but check the
    // number and fall back to a scan when a writer got it wrong.
    for (uint32_t k = 0; k < objStmCount; k++) {
      if (!lex.next(a) || !lex.next(b)) break;
      if (k < index && static_cast<uint32_t>(a.ival) != num) continue;
      if (static_cast<uint32_t>(a.ival) == num) {
        offset = static_cast<uint32_t>(b.ival);
        found = true;
        break;
      }
    }
  }
  if (!found) return false;
  SmallFileReader r(*objStm, 8 + objStmFirst + offset, objStm->size());
  Lexer lex(r, 8 + objStmFirst + offset);
  return parseObject(lex, out, 0, filter);
}

// ---------------------------------------------------------------- streams

std::unique_ptr<DecodedStream> Document::openStream(const Obj& ref, Obj& dict) {
  StreamRef where;
  if (!ref.isRef() || !load(static_cast<uint32_t>(ref.i), dict, &where) || !where.valid) return nullptr;
  return openStream(dict, where);
}

std::unique_ptr<DecodedStream> Document::openStream(const Obj& dict, const StreamRef& where) {
  // Resolve every parameter first: once the Flate layer exists the inflate window is taken, and
  // loading a compressed object would need it again.
  Obj fHolder, pHolder;
  const Obj* fRaw = dict.get("Filter");
  const Obj& filters = fRaw ? deref(*fRaw, fHolder) : Obj::null();
  const Obj* pRaw = dict.get("DecodeParms");
  const Obj& parms = pRaw ? deref(*pRaw, pHolder) : Obj::null();

  struct Step {
    char kind;  // 'F' flate, 'H' hex, '8' a85
    int predictor, colors, bpc, columns;
  } steps[3];
  int stepCount = 0;
  const size_t nf = filters.isArray() ? filters.size() : (filters.isName() ? 1 : 0);
  if (nf > 3) return nullptr;
  for (size_t k = 0; k < nf; k++) {
    const Obj& f = filters.isArray() ? filters.at(k) : filters;
    const Obj& pRef = parms.isArray() ? parms.at(k) : parms;
    Obj ph;
    const Obj& p = deref(pRef, ph);
    Step s{};
    if (f.isName("FlateDecode") || f.isName("Fl")) {
      s.kind = 'F';
    } else if (f.isName("ASCIIHexDecode") || f.isName("AHx")) {
      s.kind = 'H';
    } else if (f.isName("ASCII85Decode") || f.isName("A85")) {
      s.kind = '8';
    } else {
      return nullptr;  // DCT, LZW, CCITT, JBIG2, JPX, Crypt…: not text
    }
    if (p.isDict() && s.kind == 'F') {
      Obj h;
      s.predictor = p.get("Predictor") ? deref(*p.get("Predictor"), h).integer(1) : 1;
      s.colors = p.get("Colors") ? deref(*p.get("Colors"), h).integer(1) : 1;
      s.bpc = p.get("BitsPerComponent") ? deref(*p.get("BitsPerComponent"), h).integer(8) : 8;
      s.columns = p.get("Columns") ? deref(*p.get("Columns"), h).integer(1) : 1;
    }
    steps[stepCount++] = s;
  }

  auto ds = std::unique_ptr<DecodedStream>(
      new (std::nothrow) DecodedStream(pdfFile, where.dataStart, where.dataStart + where.dataLength));
  if (!ds) return nullptr;
  ByteReader* top = &ds->raw;
  int layer = 0;
  for (int k = 0; k < stepCount; k++) {
    const Step& s = steps[k];
    std::unique_ptr<ByteReader> next;
    if (s.kind == 'F') {
      next = makeUniqueNoThrow<FlateReader>(*top, window);
      if (!next || next->failed()) return nullptr;
      ds->layers[layer++] = std::move(next);
      top = ds->layers[layer - 1].get();
      if (s.predictor >= 2) {
        bool bad = false;
        auto pr = PredictorReader::create(*top, s.predictor, s.colors, s.bpc, s.columns, &bad);
        if (bad) return nullptr;
        if (pr) {
          ds->layers[layer++] = std::move(pr);
          top = ds->layers[layer - 1].get();
        }
      }
      continue;
    }
    if (s.kind == 'H') {
      next = makeUniqueNoThrow<AsciiHexReader>(*top);
    } else {
      next = makeUniqueNoThrow<Ascii85Reader>(*top);
    }
    if (!next) return nullptr;
    ds->layers[layer++] = std::move(next);
    top = ds->layers[layer - 1].get();
  }
  ds->top = top;
  return ds;
}

// ---------------------------------------------------------------- pages

Status Document::collectPages() {
  Obj root;
  const Obj* r = trailerDict.get("Root");
  if (!r || !load(static_cast<uint32_t>(r->i), root)) return Status::Damaged;
  const Obj* pagesRef = root.get("Pages");
  if (!pagesRef || !pagesRef->isRef()) return Status::NoPages;

  auto out = scratch.create(PAGES_FILE);
  if (!out) return Status::Io;

  struct Frame {
    uint32_t node;
    uint32_t next;   // index of the next kid to visit
    uint32_t total;  // kids the node has
    uint32_t resources;
  };
  std::vector<Frame> stack;
  stack.reserve(8);
  uint32_t count = 0;
  uint32_t visited = 0;
  // Two windows (2 KB, too large for the stack): `win` holds kids of the node on top of the stack,
  // `probe` reads the node being visited, which is a page far more often than another /Pages node.
  auto win = makeUniqueNoThrow<ArrayWindow>(true);
  auto probe = makeUniqueNoThrow<ArrayWindow>(true);
  if (!win || !probe) return Status::OutOfMemory;

  // Loads `num` with its kids from index `first` on into `w`.
  auto readNode = [&](uint32_t num, uint32_t first, ArrayWindow& w, Obj& node) -> bool {
    w.begin(num, first);
    const ParseFilter kidsOf{"Kids", &w, false};
    if (!load(num, node, nullptr, &kidsOf) || !node.isDict()) return false;
    const Obj* kids = node.get("Kids");
    if (kids && kids->isRef()) {
      // The array as an object of its own.
      Obj holder;
      const ParseFilter whole{nullptr, &w, false};
      load(static_cast<uint32_t>(kids->i), holder, nullptr, &whole);
    }
    return true;
  };

  // Visits one node: a page is written out, a /Pages node pushes a frame for its kids.
  auto visit = [&](uint32_t num, uint32_t inheritedRes) -> bool {
    if (++visited > MAX_PAGES * 2) return false;
    Obj node;
    if (!readNode(num, 0, *probe, node)) return true;  // a missing page: skip it
    const uint32_t res = node.get("Resources") ? num : inheritedRes;
    const Obj* kids = node.get("Kids");  // streamed into the probe: an empty array, or a reference
    const Obj* type = node.get("Type");
    if (kids && (kids->isArray() || kids->isRef()) && !(type && type->isName("Page"))) {
      if (stack.size() >= 32) return true;
      stack.push_back({num, 0, probe->total, res});
      win.swap(probe);
      return true;
    }
    if (count >= MAX_PAGES) return true;
    uint8_t rec[8];
    put32(rec, num);
    put32(rec + 4, res);
    if (!out->write(rec, 8)) return false;
    count++;
    return true;
  };

  if (!visit(static_cast<uint32_t>(pagesRef->i), 0)) return Status::Io;
  while (!stack.empty()) {
    Frame& top = stack.back();
    if (top.next >= top.total) {
      stack.pop_back();
      continue;
    }
    if (win->owner != top.node || !win->holds(top.next)) {
      // Back from a child node, or past the end of the window: read this node's kids again.
      Obj node;
      if (!readNode(top.node, top.next, *win, node) || win->count == 0) {
        stack.pop_back();
        continue;
      }
    }
    const uint32_t kid = win->values[top.next - win->first];
    const uint32_t res = top.resources;
    top.next++;
    if (!visit(kid, res)) return Status::Io;
  }
  if (!out->close()) return Status::Io;
  pageList = scratch.open(PAGES_FILE);
  if (!pageList) return Status::Io;
  pages = count;
  return count > 0 ? Status::Ok : Status::NoPages;
}

bool Document::page(uint32_t idx, uint32_t& pageObj, uint32_t& resourcesObj) {
  if (!pageList || idx >= pages) return false;
  uint8_t rec[8];
  if (pageList->readAt(idx * 8, rec, 8) != 8) return false;
  pageObj = get32(rec);
  resourcesObj = get32(rec + 4);
  return true;
}

}  // namespace pdf
