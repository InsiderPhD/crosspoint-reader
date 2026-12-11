#pragma once
#include <WString.h>

#include <string>
#include <string_view>
#include <vector>

namespace FsHelpers {

std::string decodeUriEscapes(const std::string& path);

std::string normalisePath(const std::string& path);

void sortFileList(std::vector<std::string>& strs);

// True when `name` can be used as a single FAT32 file name typed by the user:
// non-empty, not "." or "..", no path separators, none of the characters FAT
// long names forbid (\ / : * ? " < > |) or control bytes, and no trailing
// space or dot (FAT silently strips those, so the name on the card would not
// be the name asked for). Bytes >= 0x80 (UTF-8) are allowed.
bool isValidFileName(std::string_view name);

// True for a whole entry name that is a card-management folder the reader
// never lists: "System Volume Information" (Windows) and "XTCache" (the stock
// Xteink firmware's cache). FAT names are case-insensitive, so the match is
// too; prefixes such as "XTCacheArchive" do not match.
bool isSystemFolderName(const char* name);
inline bool isSystemFolderName(const String& name) { return isSystemFolderName(name.c_str()); }
// Root-level folders this firmware owns for fonts, dictionaries and sleep art.
// Books dropped there are not library books; File Browser still shows them.
// Any FAT casing. Only meaningful for an entry directly under "/".
bool isLibraryResourceFolderName(const char* name);

/**
 * Check if the given filename ends with the specified extension (case-insensitive).
 */
bool checkFileExtension(std::string_view fileName, const char* extension);
inline bool checkFileExtension(const String& fileName, const char* extension) {
  return checkFileExtension(std::string_view{fileName.c_str(), fileName.length()}, extension);
}

// Check for either .jpg or .jpeg extension (case-insensitive)
bool hasJpgExtension(std::string_view fileName);
inline bool hasJpgExtension(const String& fileName) {
  return hasJpgExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .png extension (case-insensitive)
bool hasPngExtension(std::string_view fileName);
inline bool hasPngExtension(const String& fileName) {
  return hasPngExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .bmp extension (case-insensitive)
bool hasBmpExtension(std::string_view fileName);

// Any format the on-device image viewer opens: .bmp, .png, .jpg/.jpeg (case-insensitive)
bool hasImageExtension(std::string_view fileName);

// Check for .gif extension (case-insensitive)
bool hasGifExtension(std::string_view fileName);
inline bool hasGifExtension(const String& fileName) {
  return hasGifExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .epub extension (case-insensitive)
bool hasEpubExtension(std::string_view fileName);
inline bool hasEpubExtension(const String& fileName) {
  return hasEpubExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for either .xtc or .xtch extension (case-insensitive)
bool hasXtcExtension(std::string_view fileName);
inline bool hasXtcExtension(const String& fileName) {
  return hasXtcExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .pdf extension (case-insensitive)
bool hasPdfExtension(std::string_view fileName);

// Check for .txt extension (case-insensitive)
bool hasTxtExtension(std::string_view fileName);
inline bool hasTxtExtension(const String& fileName) {
  return hasTxtExtension(std::string_view{fileName.c_str(), fileName.length()});
}

// Check for .md extension (case-insensitive)
bool hasMarkdownExtension(std::string_view fileName);

// Check for .css extension (case-insensitive)
bool hasCssExtension(std::string_view fileName);
inline bool hasCssExtension(const String& fileName) {
  return hasCssExtension(std::string_view{fileName.c_str(), fileName.length()});
}

std::string extractFolderPath(const std::string& filePath);

/**
 * Sanitize a filename/path component for FAT32 in a caller-provided buffer.
 * Replaces invalid path characters, spaces, and control characters with '-'.
 */
void sanitizePathComponentForFat32(const char* input, char* output, size_t maxLen);

}  // namespace FsHelpers
