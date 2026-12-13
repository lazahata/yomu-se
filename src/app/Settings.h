#pragma once

#include <cstddef>
#include <cstdint>

struct Settings {
  static constexpr uint32_t MAGIC = 0x48585443;  // "HXTC"
  static constexpr uint16_t VERSION = 9;
  static constexpr uint16_t kMinVersion = 3;
  static constexpr const char* kDir = "/.yomu";
  static constexpr const char* kPath = "/.yomu/settings.bin";
  // trueSleepMinutes: 0 = none, else 5 / 10 / 15 minutes.
  static constexpr uint8_t kSleepNone = 0;
  static constexpr uint8_t kSleep5Min = 5;
  static constexpr uint8_t kSleep10Min = 10;
  static constexpr uint8_t kSleep15Min = 15;
  static constexpr uint8_t kGyroAutoOffOptions[] = {0, 30, 45, 60};
  static constexpr uint8_t kTrueSleepOptions[] = {kSleepNone, kSleep5Min, kSleep10Min, kSleep15Min};
  static constexpr uint8_t kRefreshOptions[] = {1, 5, 10, 15, 20};
  static constexpr uint8_t kLanguageEnglish = 0;
  static constexpr uint8_t kLanguageJapanese = 1;
  static constexpr uint8_t kLanguageChinese = 2;
  static constexpr uint8_t kLanguageUnset = 0xFF;
  // UTC offset in 15-minute steps: 0 = UTC-12, 48 = UTC+0, 104 = UTC+14.
  static constexpr uint8_t kUtcOffsetBias = 48;
  static constexpr uint8_t kUtcOffsetMax = 104;
  // clockHasBeenSynced: 0 = unset, 1 = auto-synced from browser, 2 = manually chosen.
  static constexpr uint8_t kClockTzUnset = 0;
  static constexpr uint8_t kClockTzAuto = 1;
  static constexpr uint8_t kClockTzManual = 2;

  template <size_t N>
  static bool isValidOption(const uint8_t value, const uint8_t (&options)[N]) {
    for (uint8_t opt : options) {
      if (opt == value) {
        return true;
      }
    }
    return false;
  }

  template <size_t N>
  static uint8_t nextOption(const uint8_t current, const uint8_t (&options)[N]) {
    for (size_t i = 0; i < N; ++i) {
      if (options[i] == current) {
        return options[(i + 1) % N];
      }
    }
    return options[0];
  }

  uint32_t magic = MAGIC;
  uint16_t version = VERSION;
  uint8_t gyroAutoOffSeconds = 60;  // IMU auto-lock; 0 = none, else 30/45/60. Same slot as old clockModeSeconds.
  uint8_t refreshEveryNPages = 5;
  uint8_t nightMode = 0;
  uint8_t tiltPageTurn = 0;  // 0 = off, 1 = on (flick either direction pages forward)
  char lastBookPath[200]{};
  uint8_t trueSleepMinutes = kSleepNone;  // deep sleep; see kSleep*
  uint8_t clockHasBeenSynced = kClockTzUnset;  // kClockTzUnset / kClockTzAuto / kClockTzManual
  uint8_t clockUtcOffsetQ = kUtcOffsetBias;
  uint16_t ntpSyncYear = 0;   // unused; kept so a v9 settings.bin does not shift
  uint8_t ntpSyncMonth = 0;   // unused; kept so a v9 settings.bin does not shift
  char fontFile[80]{};             // unused; kept so a v9 settings.bin does not shift
  uint8_t language = kLanguageUnset;  // kLanguageEnglish/Japanese/Chinese; unset until first pick

  void load();
  // False when the file cannot be created or the write is short. The in-memory
  // settings are kept either way.
  bool save() const;
  unsigned long gyroAutoOffTimeoutMs() const;
  unsigned long trueSleepTimeoutMs() const;
  bool languageChosen() const { return language <= kLanguageChinese; }
};

extern Settings settings;
