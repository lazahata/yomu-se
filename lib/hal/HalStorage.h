#pragma once

#include <common/FsApiConstants.h>  // for oflag_t

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "X3Pins.h"

class HalFile;

class HalStorage {
 public:
  bool begin();
  void shutdown();
  // Re-initialize the card and filesystem. `spiHz` (when > 0) updates the card
  // clock before remounting; `powerCycle` cuts the SD rail first to clear a
  // wedged card. Call only when no HalFile is open.
  bool remount(uint32_t spiHz = 0, bool powerCycle = false);
  bool ready() const { return initialized; }
  uint32_t spiHz() const { return currentSpiHz; }

  // Read up to `bufferSize - 1` bytes into `buffer`, null-terminating it.
  size_t readFileToBuffer(const char* path, char* buffer, size_t bufferSize, size_t maxBytes = 0);
  // Write `data` to `tmpPath`, sync, close, and rename over `path`.
  bool writeFileAtomic(const char* path, const char* tmpPath, const void* data, size_t len);
  bool ensureDirectoryExists(const char* path);

  HalFile open(const char* path, oflag_t oflag = O_RDONLY);
  bool mkdir(const char* path, bool pFlag = true);
  bool exists(const char* path);
  bool remove(const char* path);
  bool rename(const char* oldPath, const char* newPath);
  bool rmdir(const char* path);

  bool openFileForRead(const char* moduleName, const char* path, HalFile& file);
  bool openFileForRead(const char* moduleName, const std::string& path, HalFile& file);
  bool openFileForWrite(const char* moduleName, const char* path, HalFile& file);
  bool openFileForWrite(const char* moduleName, const std::string& path, HalFile& file);

  static HalStorage& getInstance() { return instance; }

 private:
  bool syncFilesystem();

  static HalStorage instance;
  bool initialized = false;
  uint32_t currentSpiHz = x3::kSdDefaultSpiHz;
};

#define Storage HalStorage::getInstance()

class HalFile {
  friend class HalStorage;
  struct Impl;
  std::unique_ptr<Impl> impl;
  explicit HalFile(std::unique_ptr<Impl> impl);

 public:
  HalFile();
  ~HalFile();
  HalFile(HalFile&&);
  HalFile& operator=(HalFile&&);
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;

  // FAT/exFAT LFN is 255 UTF-16 units (up to 765 UTF-8 bytes for BMP + NUL).
  static constexpr size_t kMaxNameBytes = 768;

  size_t getName(char* name, size_t len);
  uint64_t fileSize64();
  uint64_t validLength() const;
  bool sync();
  bool seek64(uint64_t pos);
  bool probeContiguous();
  bool getPos(uint64_t* position, uint32_t* cluster);
  void setPos(uint64_t position, uint32_t cluster);
  bool preAllocate(uint64_t length);
  bool truncate(uint64_t length);
  int read(void* buf, size_t count);
  size_t write(const void* buf, size_t count);
  bool isDirectory() const;
  bool close();
  void clearWriteError();
  HalFile openNextFile();
  bool isOpen() const;
  operator bool() const;
};
