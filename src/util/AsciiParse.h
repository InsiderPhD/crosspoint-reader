#pragma once

#include <cstddef>
#include <cstdint>

// Small ASCII parsers in place of sscanf. One sscanf call links newlib's whole scanf engine and the
// float parser behind it, about 16 KB of flash on the X3 (Witchhunt Reader 854b27173).
namespace ascii_parse {

// Reads one decimal integer at `text` the way sscanf's %d does: leading spaces skipped, an optional
// sign, then at least one digit. On success `text` is advanced past the digits and `out` is set;
// otherwise both are left unchanged. Stops short of a value that no longer fits an int.
bool decimalInt(const char*& text, int& out);

// Up to `count` %d fields joined by the single literal `separator` ("%d-%d-%d" with '-'). Fills
// `out[0 .. n)` in order and returns n, the number of fields read, the way sscanf's return value
// counts converted fields: the first field that does not parse ends the scan. `text` is advanced
// to just past the last field read (so the caller can match what follows it); fields past n are
// left unchanged. A null `text` reads nothing.
size_t decimalFields(const char*& text, char separator, int* out, size_t count);

}  // namespace ascii_parse
