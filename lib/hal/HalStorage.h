#pragma once

#include <Print.h>
#include <common/FsApiConstants.h>  // for oflag_t
#include <freertos/semphr.h>

#include <memory>
#include <string>
#include <vector>

class HalFile;

// USB Drive (FREEINK_CAP_USB_MSC, the S3 boards): what the host is doing with
// the raw SD card. Unsupported on builds without the capability.
enum class UsbDriveState : uint8_t {
  Unsupported,
  WaitingForHost,
  Connected,
  Ejected,
  Disconnected,
  IoError,
};

class HalStorage {
 public:
  HalStorage();
  bool begin();
  bool ready() const;
  // USB Drive exclusively owns the SD card while active (ported from upstream
  // CrossPoint). Callers must stop all filesystem work before beginUsbDrive(),
  // then reboot after endUsbDrive(): the filesystem is not remounted in place.
  bool beginUsbDrive();
  bool disconnectUsbDriveHost();
  void endUsbDrive();
  UsbDriveState usbDriveState() const;
  bool usbDriveHostSuspended() const;
  // Unmount and power-quiesce the card for deep sleep (X4 Pro SDMMC: stops the
  // host and floats the bus pads; a no-op on SPI boards). Call only after every
  // file is closed; a deep-sleep wake remounts through begin().
  void shutdown();
  std::vector<String> listFiles(const char* path = "/", int maxFiles = 200);
  // Read the entire file at `path` into a String. Returns an empty string on failure,
  // which includes a file larger than the 50KB ceiling — oversized files are refused
  // and logged rather than truncated into content the caller cannot parse.
  String readFile(const char* path);
  // Low-memory helpers:
  // Stream the file contents to a `Print` (e.g. `Serial`, or any `Print`-derived object).
  // Returns true on success, false on failure.
  bool readFileToStream(const char* path, Print& out, size_t chunkSize = 256);
  // Read up to `bufferSize-1` bytes into `buffer`, null-terminating it. Returns bytes read.
  size_t readFileToBuffer(const char* path, char* buffer, size_t bufferSize, size_t maxBytes = 0);
  // Read the whole file at `path` into `out`. Fails (without allocating) on
  // missing, directory, empty, above-`cap`, or short-read files.
  bool readFileToString(const char* moduleName, const std::string& path, size_t cap, std::string& out);
  // Write a string to `path` on the SD card. Overwrites existing file.
  // Returns true on success.
  bool writeFile(const char* path, const String& content);
  // Ensure a directory exists, creating it if necessary. Returns true on success.
  bool ensureDirectoryExists(const char* path);
  // Card capacity in bytes, cached by the SDK at mount. 0 when no card is mounted.
  uint64_t sdTotalBytes();
  // Bytes in use. The SDK walks the whole FAT for this (it can take seconds on
  // a large card over SPI) and then caches the answer for 20 s, so call it from
  // a screen that has already drawn, never on a hot path. 0 when unmounted.
  uint64_t sdUsedBytes();

  HalFile open(const char* path, const oflag_t oflag = O_RDONLY);
  bool mkdir(const char* path, const bool pFlag = true);
  bool exists(const char* path);
  bool remove(const char* path);
  bool rename(const char* oldPath, const char* newPath);
  bool rmdir(const char* path);

  bool openFileForRead(const char* moduleName, const char* path, HalFile& file);
  bool openFileForRead(const char* moduleName, const std::string& path, HalFile& file);
  bool openFileForRead(const char* moduleName, const String& path, HalFile& file);
  bool openFileForWrite(const char* moduleName, const char* path, HalFile& file);
  bool openFileForWrite(const char* moduleName, const std::string& path, HalFile& file);
  bool openFileForWrite(const char* moduleName, const String& path, HalFile& file);
  // Open an existing file for reading and writing in place (no create, no truncate): the
  // fixed-size slot files (ReadingStatsSlotFile) seek and rewrite one record at a time.
  bool openFileForUpdate(const char* moduleName, const char* path, HalFile& file);
  bool openFileForUpdate(const char* moduleName, const std::string& path, HalFile& file);
  bool removeDir(const char* path);

  static HalStorage& getInstance() { return instance; }

  class StorageLock;  // private class, used internally

 private:
  static HalStorage instance;

  bool initialized = false;
  SemaphoreHandle_t storageMutex = nullptr;
};

#define Storage HalStorage::getInstance()

class HalFile : public Print {
  friend class HalStorage;
  class Impl;
  std::unique_ptr<Impl> impl;
  explicit HalFile(std::unique_ptr<Impl> impl);

 public:
  HalFile();
  ~HalFile();
  HalFile(HalFile&&);
  HalFile& operator=(HalFile&&);
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;

  void flush();
  size_t getName(char* name, size_t len);
  size_t size();
  size_t fileSize();
  uint64_t fileSize64();
  bool seek(size_t pos);
  bool seek64(uint64_t pos);
  bool seekCur(int64_t offset);
  bool seekSet(size_t offset);
  // Cut the file to `length` bytes (an append journal rolling back a torn record).
  bool truncate(size_t length);
  int available() const;
  size_t position() const;
  int read(void* buf, size_t count);
  int read();  // read a single byte
  size_t write(const void* buf, size_t count);
  size_t write(uint8_t b) override;
  // Print's block write. Without this override a block written through a Print&
  // (BufferedPrint flushes, readFileToStream sinks) falls into Arduino's default
  // Print::write(const uint8_t*, size_t), which loops over write(uint8_t): one
  // storage-mutex round trip per byte.
  size_t write(const uint8_t* buf, size_t count) override { return write(static_cast<const void*>(buf), count); }
  bool rename(const char* newPath);
  bool isDirectory() const;
  void rewindDirectory();
  bool close();
  HalFile openNextFile();
  bool isOpen() const;
  operator bool() const;

  // Read FAT modify date/time. Returns false if the file is not open or the read fails.
  bool getModifyDateTime(uint16_t* date, uint16_t* time);
  // Packed (date << 16) | time. FAT layout makes this directly comparable as a wall-clock-ordered
  // uint32_t — newer files have higher values. Returns 0 on failure.
  uint32_t getModifyDateTimePacked();
};

// Only do renaming FsFile to HalFile if this header is included by downstream code
// The renaming is to allow using the thread-safe HalFile instead of the raw FsFile, without needing to change the
// downstream code
#ifndef HAL_STORAGE_IMPL
using FsFile = HalFile;
#endif

// Downstream code must use Storage instead of SdMan
#ifdef SdMan
#undef SdMan
#endif
