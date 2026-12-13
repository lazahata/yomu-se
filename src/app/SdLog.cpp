#include "app/SdLog.h"

#include <HalPowerManager.h>
#include <HalStorage.h>
#include <HalTime.h>
#include <Logging.h>

#include <cstring>

#include "app/Settings.h"

namespace {
// Display and SD share SPI. ERR and XFER flush in the sink; other INF waits
// for poll(). PERF lines fire on every panel present, so they stay off the card.
constexpr size_t kCap = 1024;
constexpr size_t kFlushAt = 768;
constexpr uint64_t kRollAt = 64ull * 1024;
constexpr unsigned long kPollMs = 2000;

char logPath[32];
char rolledPath[32];
char buf[kCap];
size_t len = 0;
bool ready = false;
bool inFlush = false;
bool lastFlushFailed = false;
bool deferred = false;
unsigned long lastFlushMs = 0;

bool contains(const char* line, const char* needle) { return line && strstr(line, needle) != nullptr; }

void writeBuffer(bool force = false) {
  if (!ready || len == 0 || inFlush) {
    return;
  }
  const unsigned long now = millis();
  // After an SD open/write failure, respect kPollMs even on urgent ERR calls
  // so a dead/absent card cannot stall the main loop on every log line.
  if (!force && lastFlushFailed && (now - lastFlushMs) < kPollMs) {
    return;
  }
  inFlush = true;
  HalPowerManager::Lock powerLock;

  HalFile file = Storage.open(logPath, O_RDWR | O_CREAT | O_AT_END);
  if (file && file.fileSize64() > kRollAt) {
    file.close();
    Storage.remove(rolledPath);
    if (Storage.rename(logPath, rolledPath)) {
      file = Storage.open(logPath, O_RDWR | O_CREAT | O_AT_END);
    } else {
      // Rename failed: truncate in place rather than growing unboundedly.
      file = Storage.open(logPath, O_RDWR | O_CREAT | O_TRUNC);
    }
  }
  if (file) {
    const uint64_t size = file.fileSize64();
    if (size > 0) {
      file.seek64(size);
    }
    const size_t wrote = file.write(buf, len);
    const bool closed = file.sync() && file.close();
    if (wrote < len) {
      memmove(buf, buf + wrote, len - wrote);
      len -= wrote;
      lastFlushFailed = true;
    } else {
      len = 0;
      lastFlushFailed = !closed;
    }
  } else {
    lastFlushFailed = true;
  }
  lastFlushMs = millis();
  inFlush = false;
}

void onLog(const char* line, bool urgent) {
  if (!ready || inFlush || !line || contains(line, "] [PERF] ")) {
    return;
  }
  const size_t n = strnlen(line, 256);
  if (n == 0) {
    return;
  }
  if (len + n > kCap) {
    if (deferred) {
      return;
    }
    writeBuffer();
  }
  if (len + n > kCap) {
    return;
  }
  memcpy(buf + len, line, n);
  len += n;
  if (!deferred && (urgent || contains(line, "] [XFER] ") || len >= kFlushAt)) {
    writeBuffer();
  }
}
}  // namespace

namespace sdlog {
void begin() {
  if (ready) {
    return;
  }
  if (snprintf(logPath, sizeof(logPath), "%s/log.txt", Settings::kDir) >= static_cast<int>(sizeof(logPath)) ||
      snprintf(rolledPath, sizeof(rolledPath), "%s/log.1.txt", Settings::kDir) >=
          static_cast<int>(sizeof(rolledPath))) {
    return;
  }
  Storage.ensureDirectoryExists(Settings::kDir);
  setLogSink(onLog);
  ready = true;
  lastFlushMs = millis();
}

void flush() { writeBuffer(true); }

void setDeferred(bool d) { deferred = d; }

void poll() {
  if (!ready || deferred || len == 0) {
    return;
  }
  if (millis() - lastFlushMs >= kPollMs) {
    writeBuffer();
  }
}
}  // namespace sdlog
