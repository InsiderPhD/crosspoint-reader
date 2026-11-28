#include "DictionaryLookup.h"

#include <GfxRenderer.h>
#include <InflateReader.h>
#include <Logging.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "CrossPointSettings.h"
#include "DictionaryRegistry.h"

namespace {

// Fed to buildIndex() every ~64KB consumed. The index pass is a long streaming
// read on the loop task, which the watchdog would otherwise treat as a wedge.
void indexBuildYield(void*) { vTaskDelay(1); }

}  // namespace

bool DictionaryLookup::prepare() {
  if (openAttempted) return openOk;
  openAttempted = true;

  if (SETTINGS.dictionaryName[0] == '\0') {
    openOk = false;
    return false;
  }
  openOk = dict.open(SETTINGS.dictionaryName);
  // needsIndex() opens and validates the sidecars, so ask once per open rather
  // than once per word — the answer only changes when run() builds them itself.
  needsIndex = openOk && dict.needsIndex();
  return openOk;
}

bool DictionaryLookup::lookupWithLeadingWords(Dictionary& dictionary, const char* word, Outcome& out,
                                              Dictionary::LookupResult& result) {
  // Working copy for the leading-words fallback; a single word takes one pass.
  // Stack, not heap: this runs with the framebuffer lent out as inflate scratch.
  char candidate[MAX_PHRASE_BYTES];
  snprintf(candidate, sizeof(candidate), "%s", word ? word : "");

  for (;;) {
    result = Dictionary::LookupResult::NotFound;
    if (dictionary.lookup(candidate, out.definition, out.headword, &result)) {
      out.found = true;
      out.html = dictionary.definitionsAreHtml();
      return true;
    }
    // Only a genuine miss is worth retrying shorter: a read, memory or
    // decompression failure would fail the same way and must be reported.
    if (result != Dictionary::LookupResult::NotFound) return false;
    char* lastSpace = strrchr(candidate, ' ');
    if (!lastSpace) return false;
    *lastSpace = '\0';
  }
}

bool DictionaryLookup::lookupInOtherDictionaries(const char* word, Outcome& out) {
  // Heap: the registry's name list (a handful of short strings) and one
  // Dictionary handle (a base path) at a time, all gone before this returns.
  // The lease on the framebuffer is still held by run(), so the .dict.dz
  // inflate needs no further contiguous block.
  std::vector<DictionaryEntry> installed;
  DictionaryRegistry::discover(installed);
  for (const DictionaryEntry& entry : installed) {
    if (strcmp(entry.name.c_str(), SETTINGS.dictionaryName) == 0) continue;
    Dictionary other;
    if (!other.open(entry.name.c_str())) continue;
    // A dictionary that has never been indexed would cost a multi-second scan
    // behind a "Looking up..." popup; selecting it once in Settings builds the
    // sidecars, after which it joins the search.
    if (other.needsIndex()) {
      LOG_INF("DICT", "Skipping unindexed dictionary %s", entry.name.c_str());
      continue;
    }
    Dictionary::LookupResult result = Dictionary::LookupResult::NotFound;
    if (lookupWithLeadingWords(other, word, out, result)) {
      LOG_INF("DICT", "Found in %s", entry.name.c_str());
      return true;
    }
  }
  return false;
}

DictionaryLookup::Outcome DictionaryLookup::run(GfxRenderer& renderer, const char* word) {
  Outcome out;

  if (!prepare()) {
    out.message = StrId::STR_DICT_ERROR;
    return out;
  }

  // Held across the index build AND the lookup: both inflate, and taking the
  // lease once avoids handing the framebuffer back only to want it again.
  InflateScratchLease scratch(renderer.getFrameBuffer(), renderer.getBufferSize());

  if (needsIndex) {
    Dictionary::IndexResult indexResult = Dictionary::IndexResult::Ok;
    const bool built = dict.buildIndex(&indexBuildYield, nullptr, &indexResult);
    // A successful build leaves the sidecars fresh; a failed one is retried on
    // the next lookup rather than poisoning the session.
    needsIndex = !built;
    if (!built) {
      // An index build allocates a scan buffer, so it fails the same way lookups
      // do on a fragmented heap. Name that rather than a generic error.
      out.message =
          indexResult == Dictionary::IndexResult::LowMemory ? StrId::STR_DICT_LOW_MEMORY : StrId::STR_DICT_READ_FAILED;
      return out;
    }
  }

  Dictionary::LookupResult result = Dictionary::LookupResult::NotFound;
  if (lookupWithLeadingWords(dict, word, out, result)) return out;

  // A genuine miss in the chosen dictionary: try every other installed one
  // before reporting it (CrossInk a3ec3f4582). Other failures are reported as
  // they are -- a read or memory error would repeat in the next dictionary.
  if (result == Dictionary::LookupResult::NotFound && lookupInOtherDictionaries(word, out)) return out;

  switch (result) {
    case Dictionary::LookupResult::Decompress:
      out.message = StrId::STR_DICT_DECOMPRESS_ERROR;
      break;
    case Dictionary::LookupResult::LowMemory:
      out.message = StrId::STR_DICT_LOW_MEMORY;
      break;
    case Dictionary::LookupResult::ReadError:
      out.message = StrId::STR_DICT_READ_FAILED;
      break;
    case Dictionary::LookupResult::NotFound:
    default:
      out.message = StrId::STR_DICT_NOT_FOUND;
      break;
  }
  return out;
}
