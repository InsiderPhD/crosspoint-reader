#pragma once

// Object access for one PDF: the cross-reference table (kept on SD as xref.bin), object streams
// (decoded once each to scratch files), stream decoding and the page list (pages.bin).

#include <cstdint>
#include <memory>

#include "PdfIo.h"
#include "PdfObject.h"
#include "PdfStream.h"

namespace pdf {

enum class Status : uint8_t {
  Ok,
  NotPdf,
  Encrypted,
  Damaged,
  NoPages,
  NoText,
  Io,
  Cancelled,
  OutOfMemory,
};
const char* statusName(Status s);

// Where a stream's raw (still encoded) bytes are in the file.
struct StreamRef {
  uint32_t dataStart = 0;
  uint32_t dataLength = 0;
  bool valid = false;
};

// A decoded stream: the file range under up to three filters and a predictor.
class DecodedStream final : public ByteReader {
 public:
  int get() override { return top ? top->get() : -1; }
  bool failed() const override;

 private:
  friend class Document;
  explicit DecodedStream(RandomAccessFile& file, uint32_t start, uint32_t end) : raw(file, start, end) {}
  BufferedFileReader<256> raw;
  std::unique_ptr<ByteReader> layers[4];
  ByteReader* top = nullptr;
};

class Document {
 public:
  Document(RandomAccessFile& file, ScratchDir& scratch, InflateWindow& window);
  ~Document();

  // Reads the header and cross-reference data (rebuilding it by scanning a damaged file) and lists
  // the pages.
  Status open();

  const Obj& trailer() const { return trailerDict; }
  // Loads indirect object `num`. `stream` (optional) receives the data range when it is a stream.
  // `filter` (optional) keeps a value that is too large to build out of `out` (see ParseFilter).
  bool load(uint32_t num, Obj& out, StreamRef* stream = nullptr, const ParseFilter* filter = nullptr);
  // Follows `o` if it is a reference (into `holder`); returns the direct object (Null when missing).
  const Obj& deref(const Obj& o, Obj& holder);
  // Loads `o` (a reference to a stream) and opens its decoded data. nullptr for unsupported
  // filters, missing objects or when the inflate window is busy. `dict` receives the stream dict.
  std::unique_ptr<DecodedStream> openStream(const Obj& ref, Obj& dict);
  std::unique_ptr<DecodedStream> openStream(const Obj& dict, const StreamRef& where);

  uint32_t pageCount() const { return pages; }
  // Page `idx`: its object number and the object holding its (possibly inherited) /Resources.
  bool page(uint32_t idx, uint32_t& pageObj, uint32_t& resourcesObj);

  RandomAccessFile& file() { return pdfFile; }
  ScratchDir& scratchDir() { return scratch; }
  InflateWindow& inflateWindow() { return window; }

 private:
  struct XrefEntry {
    uint8_t type = 0;  // 0 none, 1 offset, 2 in object stream
    uint16_t genOrIndex = 0;
    uint32_t offsetOrStream = 0;
  };
  class XrefWriter;

  Status buildXref();
  bool readXrefChain(uint32_t startxref);
  bool applyClassicSection(uint32_t offset, XrefWriter* writer, Obj* trailerOut);
  bool applyXrefStream(uint32_t offset, XrefWriter* writer, Obj* trailerOut);
  Status reconstruct();
  bool lookup(uint32_t num, XrefEntry& e);
  bool loadAt(uint32_t offset, uint32_t num, Obj& out, StreamRef* stream, const ParseFilter* filter = nullptr);
  bool loadCompressed(uint32_t streamNum, uint32_t index, uint32_t num, Obj& out, const ParseFilter* filter);
  bool ensureObjectStream(uint32_t streamNum);
  bool fixStreamLength(StreamRef& s);
  Status collectPages();

  RandomAccessFile& pdfFile;
  ScratchDir& scratch;
  InflateWindow& window;
  Obj trailerDict;
  uint32_t xrefSize = 0;
  uint32_t pages = 0;
  std::unique_ptr<RandomAccessFile> xref;
  std::unique_ptr<RandomAccessFile> pageList;
  // Last object stream read back (compressed objects come in runs from the same stream).
  std::unique_ptr<RandomAccessFile> objStm;
  uint32_t objStmNum = 0;
  uint32_t objStmFirst = 0;
  uint32_t objStmCount = 0;
  int loadDepth = 0;
  // 64-entry window onto xref.bin, so runs of nearby lookups cost one SD read.
  uint32_t xrefCacheFirst = 0xFFFFFFFF;
  uint8_t xrefCache[64 * 8];
};

}  // namespace pdf
