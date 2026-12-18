#include "HalStorage.h"

#include <HalTime.h>
#include <Logging.h>
#include <Memory.h>
#ifndef SS
#define SS 0
#endif
#include <SdFat.h>
#include <driver/gpio.h>

#include <algorithm>
#include <string>

#include "X3Spi.h"

void sdCsInit(const SdCsPin_t pin) {
  gpio_config_t cfg{};
  cfg.pin_bit_mask = 1ULL << pin;
  cfg.mode = GPIO_MODE_OUTPUT;
  gpio_config(&cfg);
  gpio_set_level(static_cast<gpio_num_t>(pin), 1);
}

void sdCsWrite(const SdCsPin_t pin, const bool level) { gpio_set_level(static_cast<gpio_num_t>(pin), level ? 1 : 0); }

namespace {

class IdfSdSpiDriver : public SdSpiBaseClass {
 public:
  void begin(SdSpiConfig /*config*/) override {
    x3spi::ensureBus();
    dev = x3spi::sdDevice(clockHz);
  }

  void activate() override {
    if (!dev) {
      dev = x3spi::sdDevice(clockHz);
    }
    if ((++wdtCounter & 0x3Fu) == 0) {
      feedLoopWDT();
    }
    x3spi::acquire(dev);
  }

  void deactivate() override { x3spi::release(dev); }

  uint8_t receive() override { return x3spi::transferByte(dev, 0xFF); }

  uint8_t receive(uint8_t* buf, const size_t count) override {
    x3spi::readBytes(dev, buf, count);
    return 0;
  }

  void send(const uint8_t data) override { x3spi::writeByte(dev, data); }

  void send(const uint8_t* buf, const size_t count) override { x3spi::writeBytes(dev, buf, count); }

  void setSckSpeed(const uint32_t maxSck) override {
    clockHz = maxSck;
    dev = x3spi::sdDevice(clockHz);
  }

 private:
  uint32_t clockHz = 400000;
  uint32_t wdtCounter = 0;
  spi_device_handle_t dev = nullptr;
};

IdfSdSpiDriver g_sdSpi;
SdFs g_sd;

void pinOutput(const int8_t pin, const int level) {
  gpio_config_t cfg{};
  cfg.pin_bit_mask = 1ULL << pin;
  cfg.mode = GPIO_MODE_OUTPUT;
  gpio_config(&cfg);
  gpio_set_level(static_cast<gpio_num_t>(pin), level);
}

void cutSdRail() {
  feedLoopWDT();
  pinOutput(x3::kSdCs, 0);
  gpio_hold_dis(static_cast<gpio_num_t>(x3::kSdPowerPin));
  pinOutput(x3::kSdPowerPin, 0);
  delay(60);
  gpio_set_level(static_cast<gpio_num_t>(x3::kSdCs), 1);
  feedLoopWDT();
}

}  // namespace

HalStorage HalStorage::instance;

struct HalFile::Impl {
  explicit Impl(FsFile&& fsFile) : file(std::move(fsFile)) {}
  FsFile file;
};

HalFile::HalFile() = default;
HalFile::HalFile(std::unique_ptr<Impl> impl) : impl(std::move(impl)) {}
HalFile::~HalFile() = default;
HalFile::HalFile(HalFile&&) = default;
HalFile& HalFile::operator=(HalFile&&) = default;

bool HalStorage::begin() {
  // Release any deep-sleep hold on the SD power rail before enabling it.
  gpio_hold_dis(static_cast<gpio_num_t>(x3::kSdPowerPin));
  pinOutput(x3::kSdPowerPin, 1);
  delay(10);

  // Deselect the display on the shared SPI bus before probing the SD card.
  pinOutput(x3::kEpdCs, 1);

  x3spi::ensureBus();

  const bool cardReady = g_sd.cardBegin(SdSpiConfig(x3::kSdCs, SHARED_SPI, currentSpiHz, &g_sdSpi));
  const bool volumeReady = cardReady && g_sd.volumeBegin();
  if (!volumeReady) {
    LOG_ERR("SD", "init failed (err=0x%02X data=0x%02X clk=%luHz)", g_sd.sdErrorCode(), g_sd.sdErrorData(),
            static_cast<unsigned long>(currentSpiHz));
    initialized = false;
    return false;
  }

  initialized = true;
  LOG_DBG("SD", "mounted (%luHz)", static_cast<unsigned long>(currentSpiHz));
  return true;
}

bool HalStorage::syncFilesystem() {
  if (!initialized) {
    return false;
  }
  FsFile root;
  if (!root.openRoot(&g_sd)) {
    return false;
  }
  const bool synced = root.sync();
  const bool closed = root.close();
  return synced && closed;
}

void HalStorage::shutdown() {
  if (initialized) {
    syncFilesystem();
  }
}

bool HalStorage::remount(const uint32_t spiHz, const bool powerCycle) {
  feedLoopWDT();
  if (!powerCycle && initialized) {
    syncFilesystem();
  }
  if (spiHz != 0) {
    currentSpiHz = spiHz;
  }
  if (powerCycle) {
    cutSdRail();
  }
  if (begin()) {
    feedLoopWDT();
    return true;
  }
  if (!powerCycle) {
    cutSdRail();
    const bool ok = begin();
    feedLoopWDT();
    return ok;
  }
  feedLoopWDT();
  return false;
}

bool HalStorage::getFreeBytes(uint64_t* out) {
  if (!initialized || !out) {
    return false;
  }
  feedLoopWDT();
  const int32_t freeClusters = g_sd.vol()->freeClusterCount();
  const uint32_t bpc = g_sd.vol()->bytesPerCluster();
  feedLoopWDT();
  if (freeClusters < 0 || bpc == 0) {
    return false;
  }
  *out = static_cast<uint64_t>(freeClusters) * static_cast<uint64_t>(bpc);
  return true;
}

size_t HalStorage::readFileToBuffer(const char* path, char* buffer, const size_t bufferSize) {
  if (!buffer || bufferSize == 0) {
    return 0;
  }
  buffer[0] = '\0';
  if (!initialized || !path) {
    return 0;
  }

  FsFile f = g_sd.open(path, O_RDONLY);
  if (!f) {
    return 0;
  }

  const size_t maxToRead = bufferSize - 1;
  size_t total = 0;
  while (f.available() && total < maxToRead) {
    const size_t want = std::min(maxToRead - total, static_cast<size_t>(64));
    const int r = f.read(buffer + total, want);
    if (r <= 0) {
      break;
    }
    total += static_cast<size_t>(r);
  }
  buffer[total] = '\0';
  f.close();
  return total;
}

bool HalStorage::writeFileAtomic(const char* path, const char* tmpPath, const void* data, const size_t len) {
  if (!initialized || !path || !tmpPath || (!data && len > 0)) {
    return false;
  }
  FsFile tmp = g_sd.open(tmpPath, O_WRONLY | O_CREAT | O_TRUNC);
  if (!tmp) {
    return false;
  }
  const bool wrote = tmp.write(data, len) == len && tmp.sync() && tmp.close();
  if (!wrote) {
    tmp.close();
    g_sd.remove(tmpPath);
    return false;
  }
  // Preserve the previous file under a backup name until the replacement is in place.
  const std::string bakPath = std::string(path) + ".bak";
  bool backedUp = false;
  if (g_sd.exists(path)) {
    g_sd.remove(bakPath.c_str());
    if (g_sd.rename(path, bakPath.c_str())) {
      backedUp = true;
    } else {
      g_sd.remove(path);
    }
  }
  if (!g_sd.rename(tmpPath, path)) {
    g_sd.remove(tmpPath);
    if (backedUp) {
      g_sd.rename(bakPath.c_str(), path);
    }
    return false;
  }
  if (backedUp) {
    g_sd.remove(bakPath.c_str());
  }
  return true;
}

bool HalStorage::ensureDirectoryExists(const char* path) {
  if (!initialized || !path) {
    return false;
  }
  if (g_sd.exists(path)) {
    FsFile dir = g_sd.open(path);
    const bool isDir = dir && dir.isDirectory();
    dir.close();
    if (isDir) {
      return true;
    }
  }
  return g_sd.mkdir(path);
}

HalFile HalStorage::open(const char* path, const oflag_t oflag) {
  if (!initialized) {
    return HalFile();
  }
  FsFile fsFile = g_sd.open(path, oflag);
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

bool HalStorage::mkdir(const char* path, const bool pFlag) { return initialized && g_sd.mkdir(path, pFlag); }
bool HalStorage::exists(const char* path) { return initialized && g_sd.exists(path); }
bool HalStorage::remove(const char* path) { return initialized && g_sd.remove(path); }
bool HalStorage::rename(const char* oldPath, const char* newPath) {
  return initialized && g_sd.rename(oldPath, newPath);
}
bool HalStorage::rmdir(const char* path) { return initialized && g_sd.rmdir(path); }

bool HalStorage::openFileForRead(const char* moduleName, const char* path, HalFile& file) {
  file = open(path, O_RDONLY);
  if (!file) {
    LOG_DBG(moduleName, "Failed to open for read: %s", path ? path : "");
    return false;
  }
  return true;
}

bool HalStorage::openFileForWrite(const char* moduleName, const char* path, HalFile& file) {
  file = open(path, O_RDWR | O_CREAT | O_TRUNC);
  if (!file) {
    LOG_DBG(moduleName, "Failed to open for write: %s", path ? path : "");
    return false;
  }
  return true;
}

// -----------------------------------------------------------------------------
// HalFile forwarding
// -----------------------------------------------------------------------------

size_t HalFile::getName(char* name, size_t len) { return impl ? impl->file.getName(name, len) : 0; }
uint64_t HalFile::fileSize64() { return impl ? impl->file.fileSize() : 0; }
uint64_t HalFile::validLength() const { return impl ? impl->file.validLength() : 0; }
bool HalFile::sync() { return impl && impl->file.sync(); }
bool HalFile::seek64(uint64_t pos) { return impl && impl->file.seekSet(pos); }

bool HalFile::probeContiguous() {
  if (!impl) {
    return false;
  }
  uint32_t bgn = 0;
  uint32_t end = 0;
  return impl->file.contiguousRange(&bgn, &end);
}

bool HalFile::getPos(uint64_t* position, uint32_t* cluster) {
  if (!impl || !position || !cluster) {
    return false;
  }
  fspos_t pos{};
  impl->file.fgetpos(&pos);
  *position = pos.position;
  *cluster = pos.cluster;
  return pos.cluster != 0;
}

void HalFile::setPos(const uint64_t position, const uint32_t cluster) {
  if (!impl) {
    return;
  }
  fspos_t pos{};
  pos.position = position;
  pos.cluster = cluster;
  impl->file.fsetpos(&pos);
}

bool HalFile::preAllocate(uint64_t length) { return impl && impl->file.preAllocate(length); }
bool HalFile::truncate(uint64_t length) { return impl && impl->file.truncate(length); }
int HalFile::read(void* buf, size_t count) { return impl ? impl->file.read(buf, count) : -1; }
size_t HalFile::write(const void* buf, size_t count) { return impl ? impl->file.write(buf, count) : 0; }
bool HalFile::isDirectory() const { return impl && impl->file.isDirectory(); }
bool HalFile::close() { return !impl || impl->file.close(); }
void HalFile::clearWriteError() {
  if (impl) impl->file.clearWriteError();
}

HalFile HalFile::openNextFile() {
  if (!impl) {
    return HalFile();
  }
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

bool HalFile::isOpen() const { return impl && impl->file.isOpen(); }
HalFile::operator bool() const { return isOpen(); }
