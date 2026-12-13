#include "HalClock.h"

#include <HalTime.h>
#include <Logging.h>

#include "X3I2c.h"
#include "X3Pins.h"

HalClock halClock;

namespace {

// DS3231 register map.
constexpr uint8_t kRegTime = 0x00;
constexpr uint8_t kRegMin = 0x01;
constexpr uint8_t kRegControl = 0x0E;
constexpr uint8_t kRegStatus = 0x0F;
constexpr uint8_t kControlIntcn = 0x04;
constexpr uint8_t kStatusOsf = 0x80;

uint8_t bcdToDec(const uint8_t v) { return static_cast<uint8_t>((v >> 4) * 10u + (v & 0x0Fu)); }
uint8_t decToBcd(const uint8_t v) { return static_cast<uint8_t>(((v / 10u) << 4) | (v % 10u)); }

}  // namespace

void HalClock::begin() {
  uint8_t status = 0;
  // Shared-bus retry: an earlier IMU address NACK can make the first transfer fail.
  for (int attempt = 0; attempt < 3; ++attempt) {
    if (x3i2c::readRegs(x3::kAddrDs3231, kRegStatus, &status, 1)) {
      _available = true;
      break;
    }
    delay(10);
  }
  if (_available) {
    x3i2c::writeReg(x3::kAddrDs3231, kRegControl, kControlIntcn);  // disable square-wave output
  }
  LOG_INF("CLK", _available ? "DS3231 RTC found" : "RTC not found");
}

bool HalClock::setUtc(const uint8_t hour, const uint8_t minute, const uint8_t second) {
  if (!_available || hour > 23 || minute > 59 || second > 59) {
    return false;
  }
  const uint8_t raw[3] = {decToBcd(second), decToBcd(minute), decToBcd(hour)};
  if (!x3i2c::writeRegs(x3::kAddrDs3231, kRegTime, raw, sizeof(raw))) {
    return false;
  }
  uint8_t status = 0;
  if (x3i2c::readRegs(x3::kAddrDs3231, kRegStatus, &status, 1)) {
    x3i2c::writeReg(x3::kAddrDs3231, kRegStatus, static_cast<uint8_t>(status & ~kStatusOsf));
  }
  _lastPollMs = 0;
  _cachedHour = hour;
  _cachedMinute = minute;
  _hasCachedTime = true;
  return true;
}

bool HalClock::getTime(uint8_t& hour, uint8_t& minute) const {
  if (!_available) {
    return false;
  }
  const unsigned long now = millis();
  if (_lastPollMs != 0 && (now - _lastPollMs) < CLOCK_POLL_MS) {
    hour = _cachedHour;
    minute = _cachedMinute;
    return true;
  }

  uint8_t status = 0;
  uint8_t raw[2] = {};
  if (!x3i2c::readRegs(x3::kAddrDs3231, kRegStatus, &status, 1) || (status & kStatusOsf) ||
      !x3i2c::readRegs(x3::kAddrDs3231, kRegMin, raw, sizeof(raw))) {
    if (!_hasCachedTime) {
      return false;
    }
    _lastPollMs = now;
    hour = _cachedHour;
    minute = _cachedMinute;
    return true;
  }
  _cachedMinute = bcdToDec(raw[0] & 0x7Fu);
  if (raw[1] & 0x40u) {
    uint8_t h12 = bcdToDec(raw[1] & 0x1Fu);
    if (h12 == 12) {
      h12 = 0;
    }
    _cachedHour = static_cast<uint8_t>((raw[1] & 0x20u) ? h12 + 12 : h12);
  } else {
    _cachedHour = bcdToDec(raw[1] & 0x3Fu);
  }
  _lastPollMs = now;
  _hasCachedTime = true;
  hour = _cachedHour;
  minute = _cachedMinute;
  return true;
}

bool HalClock::getLocalTime(uint8_t& hour, uint8_t& minute, uint8_t utcOffsetQuarterHoursBiased) const {
  uint8_t h = 0;
  uint8_t m = 0;
  if (!getTime(h, m)) {
    return false;
  }
  if (utcOffsetQuarterHoursBiased > 104) {
    utcOffsetQuarterHoursBiased = 104;
  }
  const int offsetQuarterHours = static_cast<int>(utcOffsetQuarterHoursBiased) - 48;
  int totalMinutes = static_cast<int>(h) * 60 + static_cast<int>(m) + offsetQuarterHours * 15;
  totalMinutes = ((totalMinutes % 1440) + 1440) % 1440;
  hour = static_cast<uint8_t>(totalMinutes / 60);
  minute = static_cast<uint8_t>(totalMinutes % 60);
  return true;
}
