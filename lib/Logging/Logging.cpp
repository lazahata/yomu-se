#include "Logging.h"

#include <BoardConfig.h>
#include <esp_rom_sys.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>

#include <algorithm>
#include <string>

#define MAX_ENTRY_LEN 256
#define MAX_LOG_LINES 16

// Simple ring buffer log, useful for error reporting when we encounter a crash
RTC_NOINIT_ATTR char logMessages[MAX_LOG_LINES][MAX_ENTRY_LEN];
RTC_NOINIT_ATTR size_t logHead = 0;
// Magic word written alongside logHead to detect uninitialized RTC memory.
// RTC_NOINIT_ATTR is not zeroed on cold boot, so logHead may appear in-range
// (0..MAX_LOG_LINES-1) by chance even though logMessages is garbage. The magic
// value is only set by clearLastLogs(), so its absence means the buffer was
// never properly initialized.
RTC_NOINIT_ATTR uint32_t rtcLogMagic;
static constexpr uint32_t LOG_RTC_MAGIC = 0xDEADBEEF;

static LogSinkFn logSink = nullptr;
static portMUX_TYPE logMux = portMUX_INITIALIZER_UNLOCKED;

void setLogSink(LogSinkFn fn) { logSink = fn; }

void addToLogRingBuffer(const char* message) {
  portENTER_CRITICAL(&logMux);
  // Add the message to the ring buffer, overwriting old messages if necessary.
  // If the magic is wrong or logHead is out of range (RTC_NOINIT_ATTR garbage
  // on cold boot), clear the entire buffer so subsequent reads are safe.
  if (rtcLogMagic != LOG_RTC_MAGIC || logHead >= MAX_LOG_LINES) {
    memset(logMessages, 0, sizeof(logMessages));
    logHead = 0;
    rtcLogMagic = LOG_RTC_MAGIC;
  }
  strncpy(logMessages[logHead], message, MAX_ENTRY_LEN - 1);
  logMessages[logHead][MAX_ENTRY_LEN - 1] = '\0';
  logHead = (logHead + 1) % MAX_LOG_LINES;
  portEXIT_CRITICAL(&logMux);
}

// Since logging can take a large amount of flash, we want to make the format string as short as possible.
// This logPrintf prepend the timestamp, level and origin to the user-provided message, so that the user only needs to
// provide the format string for the message itself.
void logPrintf(const char* level, const char* origin, const char* format, ...) {
  va_list args;
  va_start(args, format);
  char buf[MAX_ENTRY_LEN];
  char* c = buf;
  // add timestamp, level and origin
  {
    unsigned long ms = millis();
    int len = snprintf(c, sizeof(buf), "[%lu] [%s] [%s] ", ms, level, origin);
    // error while writing => return
    if (len < 0) {
      va_end(args);
      return;
    }
    // clamp c to stay within buf[0 .. MAX_ENTRY_LEN-1]
    c += std::min(len, MAX_ENTRY_LEN - 1);
  }
  // add the user message
  {
    int len = vsnprintf(c, sizeof(buf) - (c - buf), format, args);
    if (len < 0) {
      va_end(args);
      return;
    }
  }
  va_end(args);
#if FREEINK_LOG_TRANSPORT == FREEINK_LOG_TRANSPORT_ROM_PRINTF
  // IDF/ROM console path for boards monitored over USB-Serial-JTAG, where the
  // HWCDC `operator bool` reads false under `pio device monitor` and logs would
  // otherwise be silently dropped (e.g. Sticky).
  esp_rom_printf("%s", buf);
#else
  if (logSerial) {
    logSerial.print(buf);
  }
#endif
  addToLogRingBuffer(buf);
  // INF and ERR. urgent is ERR only; the sink flushes those and buffers the rest.
  if (logSink && level[0] != 'D') {
    logSink(buf, level[0] == 'E');
  }
}

std::string getLastLogs() {
  std::string output;
  output.reserve(1024);
  char line[MAX_ENTRY_LEN];
  for (size_t i = 0; i < MAX_LOG_LINES; i++) {
    size_t len = 0;
    portENTER_CRITICAL(&logMux);
    if (rtcLogMagic == LOG_RTC_MAGIC && logHead < MAX_LOG_LINES) {
      const size_t idx = (logHead + i) % MAX_LOG_LINES;
      if (logMessages[idx][0] != '\0') {
        len = strnlen(logMessages[idx], MAX_ENTRY_LEN);
        memcpy(line, logMessages[idx], len);
      }
    }
    portEXIT_CRITICAL(&logMux);
    if (len > 0) {
      output.append(line, len);
    }
  }
  return output;
}

bool sanitizeLogHead() {
  portENTER_CRITICAL(&logMux);
  const bool corrupt = rtcLogMagic != LOG_RTC_MAGIC || logHead >= MAX_LOG_LINES;
  if (corrupt) {
    logHead = 0;
  }
  portEXIT_CRITICAL(&logMux);
  return corrupt;
}

void clearLastLogs() {
  portENTER_CRITICAL(&logMux);
  for (size_t i = 0; i < MAX_LOG_LINES; i++) {
    logMessages[i][0] = '\0';
  }
  logHead = 0;
  rtcLogMagic = LOG_RTC_MAGIC;
  portEXIT_CRITICAL(&logMux);
}
