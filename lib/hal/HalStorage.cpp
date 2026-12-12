#include "HalStorage.h"

#include <Arduino.h>
#include <BoardConfig.h>
#include <FS.h>  // need to be included before SdFat.h for compatibility with FS.h's File class
#include <Logging.h>
#include <Memory.h>
#include <SDCardManager.h>

#include <cassert>

#define SDCard SDCardManager::getInstance()

HalStorage HalStorage::instance;

HalStorage::HalStorage() {
  // Recursive so the same task can re-enter StorageLock without self-deadlock.
  // openFileForRead/Write take the lock and then assign to a HalFile&
  // out-param; if that out-param already held an Impl, its destructor takes
  // the lock again to close the prior FsFile under serialization (see
  // HalFile::Impl::~Impl below). Priority inheritance still applies to
  // recursive mutexes.
  storageMutex = xSemaphoreCreateRecursiveMutex();
  assert(storageMutex != nullptr);
}

class HalStorage::StorageLock {
 public:
  StorageLock() { xSemaphoreTakeRecursive(HalStorage::getInstance().storageMutex, portMAX_DELAY); }
  ~StorageLock() { xSemaphoreGiveRecursive(HalStorage::getInstance().storageMutex); }
};

bool HalStorage::begin() {
  StorageLock lock;
  return SDCard.begin();
}

bool HalStorage::ready() const { return SDCard.ready(); }

#define HAL_STORAGE_WRAPPED_CALL(method, ...) \
  HalStorage::StorageLock lock;               \
  return SDCard.method(__VA_ARGS__);

void HalStorage::shutdown() {
  StorageLock lock;
  SDCard.shutdown();
}

bool HalStorage::remount(const uint32_t spiHz, const bool powerCycle) {
  StorageLock lock;
#if FREEINK_SD_SDMMC
  (void)spiHz;
  (void)powerCycle;
  SDCard.shutdown();
  return SDCard.begin();
#else
  const auto cutRail = []() {
    const auto& sd = BoardConfig::ACTIVE.sd;
    if (sd.powerEnable < 0) {
      return false;
    }
    if (sd.cs >= 0) {
      pinMode(sd.cs, OUTPUT);
      digitalWrite(sd.cs, LOW);
    }
    pinMode(sd.powerEnable, OUTPUT);
    digitalWrite(sd.powerEnable, sd.powerActiveHigh ? LOW : HIGH);
    delay(60);
    if (sd.cs >= 0) {
      digitalWrite(sd.cs, HIGH);
    }
    return true;
  };

  if (spiHz != 0) {
    BoardConfig::ACTIVE.sd.spiHz = spiHz;
  }
  if (powerCycle) {
    cutRail();
  }
  if (SDCard.begin()) {
    return true;
  }
  if (!powerCycle && cutRail()) {
    return SDCard.begin();
  }
  return false;
#endif
}

std::vector<String> HalStorage::listFiles(const char* path, int maxFiles) {
  HAL_STORAGE_WRAPPED_CALL(listFiles, path, maxFiles);
}

String HalStorage::readFile(const char* path) { HAL_STORAGE_WRAPPED_CALL(readFile, path); }

bool HalStorage::readFileToStream(const char* path, Print& out, size_t chunkSize) {
  HAL_STORAGE_WRAPPED_CALL(readFileToStream, path, out, chunkSize);
}

size_t HalStorage::readFileToBuffer(const char* path, char* buffer, size_t bufferSize, size_t maxBytes) {
  HAL_STORAGE_WRAPPED_CALL(readFileToBuffer, path, buffer, bufferSize, maxBytes);
}

bool HalStorage::writeFile(const char* path, const String& content) {
  HAL_STORAGE_WRAPPED_CALL(writeFile, path, content);
}

bool HalStorage::ensureDirectoryExists(const char* path) { HAL_STORAGE_WRAPPED_CALL(ensureDirectoryExists, path); }

class HalFile::Impl {
 public:
  Impl(FsFile&& fsFile) : file(std::move(fsFile)) {}
  // SdFat is not thread-safe; FsFile::close() touches SD/SPI and must run
  // under StorageLock or it races SdSpiCard::m_spiActive across tasks and
  // trips FreeRTOS's xTaskPriorityDisinherit assert. The FsFile member
  // destructor (DESTRUCTOR_CLOSES_FILE=1) will close() again after the lock
  // releases, but close() on an already-closed FsFile is a no-op. See SdFat
  // issue #518 and the HAL note in CLAUDE.md.
  ~Impl() {
    HalStorage::StorageLock lock;
    file.close();
  }
  FsFile file;
};

HalFile::HalFile() = default;
HalFile::HalFile(std::unique_ptr<Impl> impl) : impl(std::move(impl)) {}
HalFile::~HalFile() = default;
HalFile::HalFile(HalFile&&) = default;
HalFile& HalFile::operator=(HalFile&&) = default;

HalFile HalStorage::open(const char* path, const oflag_t oflag) {
  StorageLock lock;  // ensure thread safety for the duration of this function
  FsFile fsFile = SDCard.open(path, oflag);
  if (!fsFile.isOpen()) {
    return HalFile();
  }
  auto impl = makeUniqueNoThrow<HalFile::Impl>(std::move(fsFile));
  if (!impl) {
    fsFile.close();
    return HalFile();
  }
  return HalFile(std::move(impl));
}

bool HalStorage::mkdir(const char* path, const bool pFlag) { HAL_STORAGE_WRAPPED_CALL(mkdir, path, pFlag); }

bool HalStorage::exists(const char* path) { HAL_STORAGE_WRAPPED_CALL(exists, path); }

bool HalStorage::remove(const char* path) { HAL_STORAGE_WRAPPED_CALL(remove, path); }
bool HalStorage::rename(const char* oldPath, const char* newPath) {
  HAL_STORAGE_WRAPPED_CALL(rename, oldPath, newPath);
}

bool HalStorage::rmdir(const char* path) { HAL_STORAGE_WRAPPED_CALL(rmdir, path); }

bool HalStorage::openFileForRead(const char* moduleName, const char* path, HalFile& file) {
  StorageLock lock;  // ensure thread safety for the duration of this function
  FsFile fsFile;
  if (!SDCard.openFileForRead(moduleName, path, fsFile) || !fsFile.isOpen()) {
    file = HalFile();
    return false;
  }
  auto impl = makeUniqueNoThrow<HalFile::Impl>(std::move(fsFile));
  if (!impl) {
    fsFile.close();
    file = HalFile();
    return false;
  }
  file = HalFile(std::move(impl));
  return true;
}

bool HalStorage::openFileForRead(const char* moduleName, const std::string& path, HalFile& file) {
  return openFileForRead(moduleName, path.c_str(), file);
}

bool HalStorage::openFileForRead(const char* moduleName, const String& path, HalFile& file) {
  return openFileForRead(moduleName, path.c_str(), file);
}

bool HalStorage::openFileForWrite(const char* moduleName, const char* path, HalFile& file) {
  StorageLock lock;  // ensure thread safety for the duration of this function
  FsFile fsFile;
  if (!SDCard.openFileForWrite(moduleName, path, fsFile) || !fsFile.isOpen()) {
    file = HalFile();
    return false;
  }
  auto impl = makeUniqueNoThrow<HalFile::Impl>(std::move(fsFile));
  if (!impl) {
    fsFile.close();
    file = HalFile();
    return false;
  }
  file = HalFile(std::move(impl));
  return true;
}

bool HalStorage::openFileForWrite(const char* moduleName, const std::string& path, HalFile& file) {
  return openFileForWrite(moduleName, path.c_str(), file);
}

bool HalStorage::openFileForWrite(const char* moduleName, const String& path, HalFile& file) {
  return openFileForWrite(moduleName, path.c_str(), file);
}

bool HalStorage::removeDir(const char* path) { HAL_STORAGE_WRAPPED_CALL(removeDir, path); }

// HalFile implementation
// Allow doing file operations while ensuring thread safety via HalStorage's mutex.
// Please keep the list below in sync with the HalFile.h header

#define HAL_FILE_WRAPPED_CALL(fallback, method, ...) \
  if (impl == nullptr) {                             \
    return fallback;                                 \
  }                                                  \
  HalStorage::StorageLock lock;                      \
  return impl->file.method(__VA_ARGS__);

#define HAL_FILE_FORWARD_CALL(fallback, method, ...) \
  if (impl == nullptr) {                             \
    return fallback;                                 \
  }                                                  \
  return impl->file.method(__VA_ARGS__);

void HalFile::flush() {
  if (impl == nullptr) {
    return;
  }
  HalStorage::StorageLock lock;
  impl->file.flush();
}
size_t HalFile::getName(char* name, size_t len) { HAL_FILE_WRAPPED_CALL(0, getName, name, len); }
size_t HalFile::size() { HAL_FILE_FORWARD_CALL(0, size, ); }              // already thread-safe, no need to wrap
size_t HalFile::fileSize() { HAL_FILE_FORWARD_CALL(0, fileSize, ); }      // already thread-safe, no need to wrap
uint64_t HalFile::fileSize64() { HAL_FILE_FORWARD_CALL(0, fileSize, ); }  // already thread-safe, no need to wrap
uint64_t HalFile::validLength() const { HAL_FILE_WRAPPED_CALL(0, validLength, ); }
bool HalFile::sync() { HAL_FILE_WRAPPED_CALL(false, sync, ); }
bool HalFile::seek(size_t pos) { HAL_FILE_WRAPPED_CALL(false, seekSet, pos); }
bool HalFile::seek64(uint64_t pos) { HAL_FILE_WRAPPED_CALL(false, seekSet, pos); }
bool HalFile::probeContiguous() {
  if (impl == nullptr) {
    return false;
  }
  HalStorage::StorageLock lock;
  uint32_t bgn = 0;
  uint32_t end = 0;
  return impl->file.contiguousRange(&bgn, &end);
}
bool HalFile::getPos(uint64_t* position, uint32_t* cluster) {
  if (impl == nullptr || !position || !cluster) {
    return false;
  }
  HalStorage::StorageLock lock;
  fspos_t pos{};
  impl->file.fgetpos(&pos);
  *position = pos.position;
  *cluster = pos.cluster;
  return pos.cluster != 0;
}
void HalFile::setPos(const uint64_t position, const uint32_t cluster) {
  if (impl == nullptr) {
    return;
  }
  HalStorage::StorageLock lock;
  fspos_t pos;
  pos.position = position;
  pos.cluster = cluster;
  impl->file.fsetpos(&pos);
}
bool HalFile::seekCur(int64_t offset) { HAL_FILE_WRAPPED_CALL(false, seekCur, offset); }
bool HalFile::seekSet(size_t offset) { HAL_FILE_WRAPPED_CALL(false, seekSet, offset); }
bool HalFile::preAllocate(uint64_t length) { HAL_FILE_WRAPPED_CALL(false, preAllocate, length); }
bool HalFile::truncate(uint64_t length) { HAL_FILE_WRAPPED_CALL(false, truncate, length); }
int HalFile::available() const { HAL_FILE_WRAPPED_CALL(0, available, ); }
size_t HalFile::position() const { HAL_FILE_WRAPPED_CALL(0, position, ); }
int HalFile::read(void* buf, size_t count) { HAL_FILE_WRAPPED_CALL(-1, read, buf, count); }
int HalFile::read() { HAL_FILE_WRAPPED_CALL(-1, read, ); }
size_t HalFile::write(const uint8_t* buf, size_t count) { HAL_FILE_WRAPPED_CALL(0, write, buf, count); }
size_t HalFile::write(const void* buf, size_t count) { HAL_FILE_WRAPPED_CALL(0, write, buf, count); }
size_t HalFile::write(uint8_t b) { HAL_FILE_WRAPPED_CALL(0, write, b); }
bool HalFile::rename(const char* newPath) { HAL_FILE_WRAPPED_CALL(false, rename, newPath); }
bool HalFile::isDirectory() const { HAL_FILE_FORWARD_CALL(false, isDirectory, ); }  // already thread-safe, no need to wrap
void HalFile::rewindDirectory() {
  if (impl == nullptr) {
    return;
  }
  HalStorage::StorageLock lock;
  impl->file.rewindDirectory();
}
bool HalFile::close() { HAL_FILE_WRAPPED_CALL(true, close, ); }
void HalFile::clearWriteError() {
  if (impl == nullptr) {
    return;
  }
  HalStorage::StorageLock lock;
  impl->file.clearWriteError();
}
HalFile HalFile::openNextFile() {
  if (impl == nullptr) {
    return HalFile();
  }
  HalStorage::StorageLock lock;
  FsFile next = impl->file.openNextFile();
  if (!next.isOpen()) {
    return HalFile();
  }
  auto nextImpl = makeUniqueNoThrow<Impl>(std::move(next));
  if (!nextImpl) {
    next.close();
    return HalFile();
  }
  return HalFile(std::move(nextImpl));
}
bool HalFile::isOpen() const { return impl != nullptr && impl->file.isOpen(); }  // already thread-safe, no need to wrap
HalFile::operator bool() const { return isOpen(); }
