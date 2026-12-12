#pragma once

#include <Print.h>
#include <common/FsApiConstants.h>  // for oflag_t
#include <freertos/semphr.h>

#include <memory>
#include <string>
#include <vector>

class HalFile;

class HalStorage {
 public:
  HalStorage();
  bool begin();
  void shutdown();
  // Re-initialize the card and filesystem. On SPI boards, `spiHz` (when > 0)
  // updates the card clock before remounting; `powerCycle` cuts the SD rail
  // first to clear a wedged card. Call only when no HalFile is open.
  bool remount(uint32_t spiHz = 0, bool powerCycle = false);
  bool ready() const;
  std::vector<String> listFiles(const char* path = "/", int maxFiles = 200);
  // Read the entire file at `path` into a String. Returns empty string on failure.
  String readFile(const char* path);
  // Low-memory helpers:
  // Stream the file contents to a `Print` (e.g. `Serial`, or any `Print`-derived object).
  // Returns true on success, false on failure.
  bool readFileToStream(const char* path, Print& out, size_t chunkSize = 256);
  // Read up to `bufferSize-1` bytes into `buffer`, null-terminating it. Returns bytes read.
  size_t readFileToBuffer(const char* path, char* buffer, size_t bufferSize, size_t maxBytes = 0);
  // Write a string to `path` on the SD card. Overwrites existing file.
  // Returns true on success.
  bool writeFile(const char* path, const String& content);
  // Ensure a directory exists, creating it if necessary. Returns true on success.
  bool ensureDirectoryExists(const char* path);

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
  // SdFat getName() returns 0 and an empty string if `len` cannot hold the
  // whole UTF-8 name plus NUL. FAT/exFAT LFN is 255 UTF-16 units, which is
  // up to 765 UTF-8 bytes for BMP characters.
  static constexpr size_t kMaxNameBytes = 768;
  size_t getName(char* name, size_t len);
  size_t size();
  size_t fileSize();
  uint64_t fileSize64();
  // Bytes that contain written data. On exFAT this is validLength, which stays
  // below fileSize while a preallocated tail exists. On FAT it is fileSize.
  uint64_t validLength() const;
  // Writes dirty data and the directory entry. flush() drops this result.
  bool sync();
  bool seek(size_t pos);
  bool seek64(uint64_t pos);
  // Walks the FAT once; if the file is one extent, later seekSet is O(1) in both directions.
  bool probeContiguous();
  bool getPos(uint64_t* position, uint32_t* cluster);
  void setPos(uint64_t position, uint32_t cluster);
  bool seekCur(int64_t offset);
  bool seekSet(size_t offset);
  // Reserves `length` bytes as one contiguous extent (skips per-cluster FAT
  // updates during subsequent sequential writes). Only valid on a freshly
  // created, empty file. Call truncate() afterwards to shrink back to the
  // actual byte count if fewer bytes were written than reserved.
  bool preAllocate(uint64_t length);
  bool truncate(uint64_t length);
  int available() const;
  size_t position() const;
  int read(void* buf, size_t count);
  int read();  // read a single byte
  size_t write(const uint8_t* buf, size_t count) override;
  size_t write(const void* buf, size_t count);
  size_t write(uint8_t b) override;
  bool rename(const char* newPath);
  bool isDirectory() const;
  void rewindDirectory();
  bool close();
  void clearWriteError();
  HalFile openNextFile();
  bool isOpen() const;
  operator bool() const;
};

// Downstream code must use Storage instead of SdMan
#ifdef SdMan
#undef SdMan
#endif
