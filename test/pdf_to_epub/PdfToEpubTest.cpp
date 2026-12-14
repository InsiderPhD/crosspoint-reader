// Host test for lib/Pdf: converts every fixture in test/pdf_to_epub/fixtures and checks the EPUB
// against the fixture's .expect file. Also reports the converter's peak heap (operator new is
// counted) so a change that makes memory scale with the PDF shows up here.

#include <alloca.h>
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "PdfFont.h"
#include "PdfGlyphTables.h"
#include "PdfToEpub.h"

// ---------------------------------------------------------------- heap accounting

namespace {
size_t liveBytes = 0;
size_t peakBytes = 0;
bool counting = false;
}  // namespace

int main(int, char**);
void* operator new(size_t n) {
  auto* p = static_cast<size_t*>(std::malloc(n + sizeof(size_t) * 2));
  if (!p) throw std::bad_alloc();
  p[0] = n;
  if (counting) {
    liveBytes += n;
    if (liveBytes > peakBytes) peakBytes = liveBytes;
    if (getenv("PDF_TRACE_ALLOCS") && n >= 2048)
      fprintf(stderr, "alloc %zu live=%zu at main%+td\n", n, liveBytes,
              (char*)__builtin_return_address(0) - (char*)&main);
  }
  p[1] = counting ? 1 : 0;
  return p + 2;
}
void* operator new(size_t n, const std::nothrow_t&) noexcept {
  try {
    return operator new(n);
  } catch (...) {
    return nullptr;
  }
}
void* operator new[](size_t n) { return operator new(n); }
void* operator new[](size_t n, const std::nothrow_t& t) noexcept { return operator new(n, t); }
void operator delete(void* p) noexcept {
  if (!p) return;
  auto* h = static_cast<size_t*>(p) - 2;
  if (h[1]) liveBytes -= h[0];
  std::free(h);
}
void operator delete(void* p, size_t) noexcept { operator delete(p); }
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete[](void* p, size_t) noexcept { operator delete(p); }

// ---------------------------------------------------------------- host I/O

namespace {

struct IoStats {
  size_t reads = 0;
  size_t readBytes = 0;
} io;

class HostReadFile final : public pdf::RandomAccessFile {
 public:
  explicit HostReadFile(FILE* f) : f(f) {
    fseek(f, 0, SEEK_END);
    len = static_cast<uint32_t>(ftell(f));
  }
  ~HostReadFile() override { fclose(f); }
  uint32_t size() const override { return len; }
  size_t readAt(uint32_t offset, void* buf, size_t n) override {
    if (offset >= len) return 0;
    fseek(f, offset, SEEK_SET);
    const size_t got = fread(buf, 1, n, f);
    io.reads++;
    io.readBytes += got;
    return got;
  }

 private:
  FILE* f;
  uint32_t len;
};

class HostWriteFile final : public pdf::WritableFile {
 public:
  explicit HostWriteFile(FILE* f) : f(f) {}
  ~HostWriteFile() override {
    if (f) fclose(f);
  }
  bool write(const void* buf, size_t n) override {
    fseek(f, pos, SEEK_SET);
    if (fwrite(buf, 1, n, f) != n) return false;
    pos += static_cast<uint32_t>(n);
    return true;
  }
  bool writeAt(uint32_t offset, const void* buf, size_t n) override {
    if (offset + n > pos) return false;
    fseek(f, offset, SEEK_SET);
    return fwrite(buf, 1, n, f) == n;
  }
  uint32_t position() const override { return pos; }
  bool close() override {
    const bool ok = f && fclose(f) == 0;
    f = nullptr;
    return ok;
  }

 private:
  FILE* f;
  uint32_t pos = 0;
};

class HostScratch final : public pdf::ScratchDir {
 public:
  explicit HostScratch(std::string dir) : dir(std::move(dir)) { mkdir(this->dir.c_str(), 0755); }
  std::unique_ptr<pdf::WritableFile> create(const char* name) override {
    FILE* f = fopen(path(name).c_str(), "wb+");
    return f ? std::make_unique<HostWriteFile>(f) : nullptr;
  }
  std::unique_ptr<pdf::RandomAccessFile> open(const char* name) override {
    FILE* f = fopen(path(name).c_str(), "rb");
    return f ? std::make_unique<HostReadFile>(f) : nullptr;
  }
  bool exists(const char* name) override {
    struct stat st;
    return stat(path(name).c_str(), &st) == 0;
  }
  void remove(const char* name) override { unlink(path(name).c_str()); }
  void clear() {
    if (DIR* d = opendir(dir.c_str())) {
      while (dirent* e = readdir(d)) {
        if (e->d_name[0] != '.') unlink(path(e->d_name).c_str());
      }
      closedir(d);
    }
  }

 private:
  std::string path(const char* name) const { return dir + "/" + name; }
  std::string dir;
};

// ---------------------------------------------------------------- EPUB inspection

std::string readAll(const std::string& path) {
  std::string s;
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return s;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
  fclose(f);
  return s;
}

uint32_t rd32(const std::string& s, size_t at) {
  return static_cast<uint8_t>(s[at]) | (static_cast<uint8_t>(s[at + 1]) << 8) |
         (static_cast<uint8_t>(s[at + 2]) << 16) | (static_cast<uint32_t>(static_cast<uint8_t>(s[at + 3])) << 24);
}
uint16_t rd16(const std::string& s, size_t at) {
  return static_cast<uint16_t>(static_cast<uint8_t>(s[at]) | (static_cast<uint8_t>(s[at + 1]) << 8));
}

struct ZipEntry {
  std::string name, data;
};

// Walks the local headers (the converter writes STORE entries only) and checks CRCs.
bool readZip(const std::string& zip, std::vector<ZipEntry>& out, std::string& err) {
  size_t at = 0;
  while (at + 30 <= zip.size() && rd32(zip, at) == 0x04034b50) {
    if (rd16(zip, at + 8) != 0) {
      err = "compressed entry";
      return false;
    }
    const uint32_t crc = rd32(zip, at + 14);
    const uint32_t size = rd32(zip, at + 22);
    const uint16_t nameLen = rd16(zip, at + 26);
    const uint16_t extra = rd16(zip, at + 28);
    ZipEntry e;
    e.name = zip.substr(at + 30, nameLen);
    e.data = zip.substr(at + 30 + nameLen + extra, size);
    if (pdf::crc32Update(0, e.data.data(), e.data.size()) != crc) {
      err = "bad CRC for " + e.name;
      return false;
    }
    at += 30 + nameLen + extra + size;
    out.push_back(std::move(e));
  }
  if (at + 4 > zip.size() || rd32(zip, at) != 0x02014b50) {
    err = "no central directory after the entries";
    return false;
  }
  if (out.empty() || out[0].name != "mimetype" || out[0].data != "application/epub+zip") {
    err = "mimetype is not the first entry";
    return false;
  }
  return true;
}

// Visible text: tags removed, entities decoded, whitespace collapsed.
std::string visibleText(const std::string& html) {
  std::string out;
  bool inTag = false, space = false;
  for (size_t k = 0; k < html.size(); k++) {
    const char c = html[k];
    if (c == '<') {
      inTag = true;
      // Block ends separate words.
      if (html.compare(k, 4, "</p>") == 0 || html.compare(k, 4, "</h") == 0) space = true;
      continue;
    }
    if (c == '>') {
      inTag = false;
      continue;
    }
    if (inTag) continue;
    if (c == ' ' || c == '\n' || c == '\t' || c == '\r') {
      space = true;
      continue;
    }
    if (space && !out.empty()) out.push_back(' ');
    space = false;
    if (c == '&') {
      const size_t semi = html.find(';', k);
      const std::string ent = html.substr(k, semi - k + 1);
      if (ent == "&amp;")
        out.push_back('&');
      else if (ent == "&lt;")
        out.push_back('<');
      else if (ent == "&gt;")
        out.push_back('>');
      else if (ent == "&quot;")
        out.push_back('"');
      else
        out += ent;
      k = semi;
      continue;
    }
    out.push_back(c);
  }
  return out;
}

// Light well-formedness check: tags balance.
bool tagsBalance(const std::string& xml, std::string& err) {
  std::vector<std::string> stack;
  for (size_t k = 0; k < xml.size(); k++) {
    if (xml[k] != '<') continue;
    const size_t end = xml.find('>', k);
    if (end == std::string::npos) {
      err = "unterminated tag";
      return false;
    }
    const std::string tag = xml.substr(k + 1, end - k - 1);
    k = end;
    if (tag.empty() || tag[0] == '?' || tag[0] == '!') continue;
    if (tag.back() == '/') continue;
    std::string name = tag.substr(tag[0] == '/' ? 1 : 0);
    name = name.substr(0, name.find_first_of(" \t\n"));
    if (tag[0] == '/') {
      if (stack.empty() || stack.back() != name) {
        err = "mismatched </" + name + ">" + (stack.empty() ? "" : " (open: " + stack.back() + ")");
        return false;
      }
      stack.pop_back();
    } else {
      stack.push_back(name);
    }
  }
  if (!stack.empty()) {
    err = "unclosed <" + stack.back() + ">";
    return false;
  }
  return true;
}

// Stack high-water of a conversion: run it on a thread whose stack below the entry point is
// painted first, then find the deepest byte that changed. Only meaningful without ASAN (which
// moves locals to a fake stack); the 64-bit host overstates a 32-bit device by roughly 1.5x.
constexpr size_t PAINT_BYTES = 96 * 1024;
// The C3's loop task has 8 KB; the caller needs some of it. 64-bit host frames are larger.
constexpr size_t STACK_BUDGET = 6 * 1024;

// The sanitized build does not measure the stack (ASAN's redzones inflate it). GCC announces
// ASAN with a macro, clang with __has_feature.
#if defined(__SANITIZE_ADDRESS__)
#define PDF_TEST_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PDF_TEST_ASAN 1
#endif
#endif
#ifndef PDF_TEST_ASAN
#define PDF_TEST_ASAN 0
#endif

struct StackJob {
  pdf::RandomAccessFile* pdf;
  pdf::WritableFile* epub;
  pdf::ScratchDir* scratch;
  pdf::InflateWindow* window;
  const pdf::ConvertOptions* options;
  pdf::ConvertResult result;
  size_t used = 0;
};

__attribute__((noinline)) void paintStack() {
  volatile auto* p = static_cast<volatile uint8_t*>(alloca(PAINT_BYTES));
  for (size_t k = 0; k < PAINT_BYTES; k++) p[k] = 0xA5;
}

__attribute__((noinline)) size_t measureFrom(uint8_t* top) {
  const uint8_t* bottom = top - PAINT_BYTES + 256;
  const uint8_t* p = bottom;
  while (p < top && *p == 0xA5) p++;
  return static_cast<size_t>(top - p);
}

[[maybe_unused]] void* stackThread(void* arg) {
  auto* job = static_cast<StackJob*>(arg);
  uint8_t marker;
  paintStack();
  job->result = pdf::convertPdfToEpub(*job->pdf, *job->epub, *job->scratch, *job->window, *job->options);
  job->used = measureFrom(&marker);
  return nullptr;
}

int failures = 0;
void fail(const std::string& fixture, const std::string& msg) {
  printf("  FAIL %s: %s\n", fixture.c_str(), msg.c_str());
  failures++;
}

void runFixture(const std::string& dir, const std::string& name, const std::string& outDir, bool dump) {
  const std::string pdfPath = dir + "/" + name + ".pdf";
  const std::string epubPath = outDir + "/" + name + ".epub";
  std::vector<std::string> expect;
  {
    const std::string e = readAll(dir + "/" + name + ".expect");
    size_t at = 0;
    while (at < e.size()) {
      size_t nl = e.find('\n', at);
      if (nl == std::string::npos) nl = e.size();
      if (nl > at) expect.push_back(e.substr(at, nl - at));
      at = nl + 1;
    }
  }
  std::string wantStatus = "ok";
  for (const auto& e : expect) {
    if (e.compare(0, 7, "status:") == 0) wantStatus = e.substr(7);
  }

  FILE* in = fopen(pdfPath.c_str(), "rb");
  FILE* out = fopen(epubPath.c_str(), "wb+");
  if (!in || !out) {
    fail(name, "cannot open files");
    return;
  }
  HostScratch scratch(outDir + "/" + name + ".scratch");
  scratch.clear();
  io = IoStats();
  pdf::ConvertResult result;
  size_t peak;
  size_t stackUsed = 0;
  {
    HostReadFile pdfFile(in);
    HostWriteFile epub(out);
    std::vector<uint8_t> windowBuf(pdf::INFLATE_WINDOW_BYTES);  // not counted: the device lends its framebuffer
    pdf::InflateWindow window{windowBuf.data(), windowBuf.size(), false};
    pdf::ConvertOptions options;
    options.fallbackTitle = name.c_str();
    liveBytes = peakBytes = 0;
    counting = true;
#if PDF_TEST_ASAN
    result = pdf::convertPdfToEpub(pdfFile, epub, scratch, window, options);
#else
    StackJob job{&pdfFile, &epub, &scratch, &window, &options, {}, 0};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    pthread_t th;
    pthread_create(&th, &attr, stackThread, &job);
    pthread_join(th, nullptr);
    result = job.result;
    stackUsed = job.used;
#endif
    counting = false;
    peak = peakBytes;
    epub.close();
    if (window.inUse) fail(name, "inflate window still marked in use");
  }
  scratch.clear();
  rmdir((outDir + "/" + name + ".scratch").c_str());
  const std::string got = pdf::statusName(result.status);
  printf("%-14s %-10s pages=%-3u text=%-3u chapters=%-2u peak heap=%5zu B  stack=%5zu B  reads=%zu (%zu B)\n",
         name.c_str(), got.c_str(), result.pages, result.textPages, result.chapters, peak, stackUsed, io.reads,
         io.readBytes);
  if (stackUsed > STACK_BUDGET) fail(name, "stack above budget");
  if (got != wantStatus) {
    fail(name, "status " + got + ", expected " + wantStatus);
    return;
  }
  if (peak > 64 * 1024) fail(name, "peak heap above 64 KB");
  for (const auto& e : expect) {
    // maxread:N - at most N bytes read from the PDF (a damaged file must not be read over and over).
    if (e.compare(0, 8, "maxread:") == 0 && io.readBytes > strtoul(e.c_str() + 8, nullptr, 10)) {
      fail(name, "read more than " + e.substr(8) + " bytes of the PDF");
    }
  }
  if (result.status != pdf::Status::Ok) return;

  std::vector<ZipEntry> entries;
  std::string err;
  if (!readZip(readAll(epubPath), entries, err)) {
    fail(name, err);
    return;
  }
  std::string text, ncx;
  for (const auto& e : entries) {
    if (e.name.size() > 6 && e.name.compare(e.name.size() - 6, 6, ".xhtml") == 0) {
      if (!tagsBalance(e.data, err)) fail(name, e.name + ": " + err);
      text += visibleText(e.data) + " ";
      if (dump) printf("---- %s\n%s\n", e.name.c_str(), e.data.c_str());
    }
    if (e.name == "OEBPS/toc.ncx") {
      ncx = e.data;
      if (!tagsBalance(e.data, err)) fail(name, "toc.ncx: " + err);
      if (dump) printf("---- toc.ncx\n%s\n", e.data.c_str());
    }
    if (e.name == "OEBPS/content.opf" && !tagsBalance(e.data, err)) fail(name, "content.opf: " + err);
  }
  for (const auto& e : expect) {
    if (e[0] == '+' && text.find(e.substr(1)) == std::string::npos) fail(name, "missing text: " + e.substr(1));
    if (e[0] == '-' && text.find(e.substr(1)) != std::string::npos) fail(name, "unexpected text: " + e.substr(1));
    if (e.compare(0, 4, "toc:") == 0 && ncx.find("<text>" + e.substr(4) + "</text>") == std::string::npos) {
      fail(name, "missing TOC entry: " + e.substr(4));
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::string dir = argc > 1 ? argv[1] : "test/pdf_to_epub/fixtures";
  const std::string outDir = argc > 2 ? argv[2] : "build/pdf_to_epub";
  const char* only = argc > 3 ? argv[3] : nullptr;
  mkdir(outDir.c_str(), 0755);
  // glyphNameToUnicode binary-searches the generated table.
  if (!std::is_sorted(std::begin(pdf::glyphs::NAMES), std::end(pdf::glyphs::NAMES),
                      [](const auto& a, const auto& b) { return strcmp(a.name, b.name) < 0; })) {
    fail("glyph table", "NAMES is not sorted");
  }
  if (pdf::glyphNameToUnicode("quotedblleft") != 0x201C || pdf::glyphNameToUnicode("uni2014") != 0x2014 ||
      pdf::glyphNameToUnicode("a.sc") != 'a' || pdf::glyphNameToUnicode("u1F600") != 0x1F600 ||
      pdf::glyphNameToUnicode("nosuchglyph") != 0) {
    fail("glyph table", "glyphNameToUnicode lookups");
  }
  std::vector<std::string> names;
  if (DIR* d = opendir(dir.c_str())) {
    while (dirent* e = readdir(d)) {
      const std::string n = e->d_name;
      if (n.size() > 4 && n.compare(n.size() - 4, 4, ".pdf") == 0) names.push_back(n.substr(0, n.size() - 4));
    }
    closedir(d);
  }
  std::sort(names.begin(), names.end());
  for (const auto& n : names) {
    if (only && n != only) continue;
    runFixture(dir, n, outDir, only != nullptr);
  }
  if (names.empty()) {
    printf("no fixtures in %s\n", dir.c_str());
    return 1;
  }
  printf(failures ? "%d failure(s)\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
