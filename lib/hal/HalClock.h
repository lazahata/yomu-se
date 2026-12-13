#pragma once

#include <cstdint>

class HalClock {
 public:
  void begin();
  bool isAvailable() const { return _available; }

  // Set UTC time on the DS3231 (24-hour clock) and clear its OSF flag.
  bool setUtc(uint8_t hour, uint8_t minute, uint8_t second);

  // Local hour (0-23) and minute. Offset is biased quarter-hours: 48 = UTC+0,
  // 0 = UTC-12, 104 = UTC+14.
  bool getLocalTime(uint8_t& hour, uint8_t& minute, uint8_t utcOffsetQuarterHoursBiased = 48) const;

 private:
  bool getTime(uint8_t& hour, uint8_t& minute) const;

  bool _available = false;
  mutable uint8_t _cachedHour = 0;
  mutable uint8_t _cachedMinute = 0;
  mutable bool _hasCachedTime = false;
  mutable unsigned long _lastPollMs = 0;

  static constexpr unsigned long CLOCK_POLL_MS = 10000;  // 10 seconds
};

extern HalClock halClock;
