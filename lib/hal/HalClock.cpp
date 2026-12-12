#include "HalClock.h"

#include <Logging.h>
#include <WiFi.h>
#include <Wire.h>
#include <esp_sntp.h>
#include <time.h>

#include "X3I2c.h"
#include "X3Pins.h"

HalClock halClock;

namespace {

// DS3231 register map.
constexpr uint8_t kRegTime = 0x00;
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

bool HalClock::nowUtc(DateTime& out) const {
  if (!_available) {
    return false;
  }
  uint8_t status = 0;
  if (!x3i2c::readRegs(x3::kAddrDs3231, kRegStatus, &status, 1) || (status & kStatusOsf)) {
    return false;
  }
  uint8_t raw[7] = {};
  if (!x3i2c::readRegs(x3::kAddrDs3231, kRegTime, raw, sizeof(raw))) {
    return false;
  }
  out.second = bcdToDec(raw[0] & 0x7Fu);
  out.minute = bcdToDec(raw[1] & 0x7Fu);
  if (raw[2] & 0x40u) {
    uint8_t h12 = bcdToDec(raw[2] & 0x1Fu);
    if (h12 == 12) {
      h12 = 0;
    }
    out.hour = static_cast<uint8_t>((raw[2] & 0x20u) ? h12 + 12 : h12);
  } else {
    out.hour = bcdToDec(raw[2] & 0x3Fu);
  }
  out.weekday = bcdToDec(raw[3] & 0x07u) % 7u;
  out.day = bcdToDec(raw[4] & 0x3Fu);
  out.month = bcdToDec(raw[5] & 0x1Fu);
  out.year = static_cast<uint16_t>(2000 + bcdToDec(raw[6]));
  return true;
}

bool HalClock::setUtc(const DateTime& dt) const {
  if (!_available) {
    return false;
  }
  x3i2c::ensureBus();
  Wire.beginTransmission(x3::kAddrDs3231);
  Wire.write(kRegTime);
  Wire.write(decToBcd(dt.second));
  Wire.write(decToBcd(dt.minute));
  Wire.write(decToBcd(dt.hour));
  Wire.write(decToBcd(dt.weekday == 0 ? 7 : dt.weekday));
  Wire.write(decToBcd(dt.day));
  Wire.write(decToBcd(dt.month));
  Wire.write(decToBcd(static_cast<uint8_t>(dt.year % 100)));
  if (Wire.endTransmission() != 0) {
    return false;
  }
  uint8_t status = 0;
  if (x3i2c::readRegs(x3::kAddrDs3231, kRegStatus, &status, 1)) {
    x3i2c::writeReg(x3::kAddrDs3231, kRegStatus, static_cast<uint8_t>(status & ~kStatusOsf));
  }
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

  DateTime dt;
  if (!nowUtc(dt)) {
    if (!_hasCachedTime) {
      return false;
    }
    _lastPollMs = now;
    hour = _cachedHour;
    minute = _cachedMinute;
    return true;
  }
  _cachedHour = dt.hour;
  _cachedMinute = dt.minute;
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

bool HalClock::syncFromNTP() {
  if (!_available) {
    return false;
  }
  if (WiFi.status() != WL_CONNECTED) {
    LOG_ERR("CLK", "WiFi not connected, cannot sync NTP");
    return false;
  }

  LOG_INF("CLK", "Starting NTP sync...");
  esp_sntp_stop();
  sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
  configTzTime("UTC0", "pool.ntp.org", "time.nist.gov");

  for (int i = 0; i < 50; ++i) {
    if (WiFi.status() != WL_CONNECTED) {
      LOG_ERR("CLK", "WiFi dropped during NTP sync");
      esp_sntp_stop();
      return false;
    }
    if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
      const time_t now = time(nullptr);
      struct tm timeinfo {};
      gmtime_r(&now, &timeinfo);

      DateTime dt;
      dt.year = static_cast<uint16_t>(timeinfo.tm_year + 1900);
      dt.month = static_cast<uint8_t>(timeinfo.tm_mon + 1);
      dt.day = static_cast<uint8_t>(timeinfo.tm_mday);
      dt.hour = static_cast<uint8_t>(timeinfo.tm_hour);
      dt.minute = static_cast<uint8_t>(timeinfo.tm_min);
      dt.second = static_cast<uint8_t>(timeinfo.tm_sec);
      dt.weekday = static_cast<uint8_t>(timeinfo.tm_wday);

      const bool ok = setUtc(dt);
      esp_sntp_stop();
      if (ok) {
        _lastPollMs = 0;
        _cachedHour = dt.hour;
        _cachedMinute = dt.minute;
        _hasCachedTime = true;
        LOG_INF("CLK", "RTC set to %04u-%02u-%02u %02u:%02u:%02u UTC", dt.year, dt.month, dt.day, dt.hour, dt.minute,
                dt.second);
      }
      return ok;
    }
    delay(100);
  }

  LOG_ERR("CLK", "NTP sync timed out");
  esp_sntp_stop();
  return false;
}
