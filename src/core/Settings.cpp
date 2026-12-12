#include "core/Settings.h"

#include <HalStorage.h>
#include <Logging.h>

#include <cstring>

Settings settings;

void Settings::load() {
  Settings loaded{};
  HalFile f;
  if (!Storage.openFileForRead("SET", kPath, f)) {
    LOG_INF("SET", "No settings file, using defaults");
    return;
  }
  const int rawRead = f.read(reinterpret_cast<uint8_t*>(&loaded), sizeof(loaded));
  if (rawRead < 10 || loaded.magic != MAGIC || loaded.version < kMinVersion || loaded.version > VERSION ||
      (loaded.version == VERSION && static_cast<size_t>(rawRead) != sizeof(loaded))) {
    LOG_ERR("SET", "Ignoring settings file (n=%d magic=0x%08lX ver=%u, need %u/0x%08lX/%u-%u)", rawRead,
            static_cast<unsigned long>(loaded.magic), loaded.version, static_cast<unsigned>(sizeof(loaded)),
            static_cast<unsigned long>(MAGIC), kMinVersion, VERSION);
    return;
  }
  if (loaded.version < 4) {
    loaded.trueSleepMinutes = 0;
  }
  if (loaded.version < 5) {
    loaded.clockHasBeenSynced = 0;
  }
  if (loaded.version < 6) {
    loaded.clockUtcOffsetQ = 48;
  }
  if (loaded.version < 7) {
    loaded.ntpSyncYear = 0;
    loaded.ntpSyncMonth = 0;
  }
  if (loaded.version < 8) {
    loaded.fontFile[0] = '\0';
  }
  if (loaded.version < 9) {
    loaded.language = kLanguageUnset;
  }
  loaded.version = VERSION;
  *this = loaded;
  lastBookPath[sizeof(lastBookPath) - 1] = '\0';
  fontFile[sizeof(fontFile) - 1] = '\0';
  if (gyroAutoOffSeconds != 0 && gyroAutoOffSeconds != 30 && gyroAutoOffSeconds != 45 &&
      gyroAutoOffSeconds != 60) {
    gyroAutoOffSeconds = 60;
  }
  if (trueSleepMinutes != kSleepNone && trueSleepMinutes != kSleep5Min && trueSleepMinutes != kSleep10Min &&
      trueSleepMinutes != kSleep15Min) {
    trueSleepMinutes = kSleep15Min;
  }
  if (refreshEveryNPages == 0 || refreshEveryNPages > 50) {
    refreshEveryNPages = 5;
  }
  if (clockUtcOffsetQ > 104) {
    clockUtcOffsetQ = 48;
  }
  if (language != kLanguageUnset && language > kLanguageChinese) {
    language = kLanguageUnset;
  }
  LOG_INF("SET",
          "Loaded gyroOff=%u sec sleep=%u refresh=%u night=%u tilt=%u clock=%u tzq=%u lang=%u last='%s'",
          gyroAutoOffSeconds, trueSleepMinutes, refreshEveryNPages, nightMode, tiltPageTurn, clockHasBeenSynced,
          clockUtcOffsetQ, language, lastBookPath);
}

bool Settings::save() const {
  Storage.ensureDirectoryExists(kDir);
  constexpr const char* kTmpPath = "/.yomu/settings.bin.tmp";
  if (!Storage.writeFileAtomic(kPath, kTmpPath, this, sizeof(*this))) {
    LOG_ERR("SET", "Could not save %s", kPath);
    return false;
  }
  LOG_DBG("SET", "Saved gyroOff=%u sleep=%u refresh=%u night=%u tilt=%u lang=%u last='%s'", gyroAutoOffSeconds,
          trueSleepMinutes, refreshEveryNPages, nightMode, tiltPageTurn, language, lastBookPath);
  return true;
}

unsigned long Settings::gyroAutoOffTimeoutMs() const {
  return static_cast<unsigned long>(gyroAutoOffSeconds) * 1000UL;
}

unsigned long Settings::trueSleepTimeoutMs() const {
  return static_cast<unsigned long>(trueSleepMinutes) * 60UL * 1000UL;
}
