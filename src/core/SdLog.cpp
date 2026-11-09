#include "core/SdLog.h"

#include <HalStorage.h>
#include <Logging.h>

#include <cstring>

#include "core/Settings.h"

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
unsigned long lastFlushMs = 0;

bool contains(const char* line, const char* needle) { return line && strstr(line, needle) != nullptr; }

void writeBuffer() {
  if (!ready || len == 0 || inFlush) {
    return;
  }
  inFlush = true;

  HalFile file = Storage.open(logPath, O_RDWR | O_CREAT | O_AT_END);
  if (file && file.fileSize64() > kRollAt) {
    file.close();
    Storage.remove(rolledPath);
    Storage.rename(logPath, rolledPath);
    file = Storage.open(logPath, O_RDWR | O_CREAT | O_AT_END);
  }
  if (file) {
    const uint64_t size = file.fileSize64();
    if (size > 0) {
      file.seek64(size);
    }
    const size_t wrote = file.write(buf, len);
    file.flush();
    file.close();
    if (wrote < len) {
      memmove(buf, buf + wrote, len - wrote);
      len -= wrote;
    } else {
      len = 0;
    }
  }
  // A failed open must not retry on every loop iteration.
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
    writeBuffer();
  }
  if (len + n > kCap) {
    return;
  }
  memcpy(buf + len, line, n);
  len += n;
  if (urgent || contains(line, "] [XFER] ") || len >= kFlushAt) {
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

void flush() { writeBuffer(); }

void poll() {
  if (!ready || len == 0) {
    return;
  }
  if (millis() - lastFlushMs >= kPollMs) {
    writeBuffer();
  }
}
}  // namespace sdlog
