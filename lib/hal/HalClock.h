#pragma once

#include <Arduino.h>
#include <cstdint>

class HalClock {
 public:
  struct DateTime {
    uint16_t year = 2000;
    uint8_t month = 1;
    uint8_t day = 1;
    uint8_t hour = 0;
    uint8_t minute = 0;
    uint8_t second = 0;
    uint8_t weekday = 0;
  };

  void begin();
  bool isAvailable() const { return _available; }

  // Full UTC wall time from the DS3231. False if missing or oscillator stopped.
  bool nowUtc(DateTime& dt) const;

  // Local hour (0-23) and minute. Offset is biased quarter-hours: 48 = UTC+0,
  // 0 = UTC-12, 104 = UTC+14.
  bool getLocalTime(uint8_t& hour, uint8_t& minute, uint8_t utcOffsetQuarterHoursBiased = 48) const;

  // Sync the DS3231 from an NTP server (blocks up to ~5s). Requires Wi-Fi.
  bool syncFromNTP();

 private:
  bool setUtc(const DateTime& dt) const;
  bool getTime(uint8_t& hour, uint8_t& minute) const;

  bool _available = false;
  mutable uint8_t _cachedHour = 0;
  mutable uint8_t _cachedMinute = 0;
  mutable bool _hasCachedTime = false;
  mutable unsigned long _lastPollMs = 0;

  static constexpr unsigned long CLOCK_POLL_MS = 10000;  // 10 seconds
};

extern HalClock halClock;
