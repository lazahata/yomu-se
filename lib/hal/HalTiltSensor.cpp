#include "HalTiltSensor.h"

#include <HalTime.h>
#include <Logging.h>

#include <cmath>

#include "X3I2c.h"
#include "X3Pins.h"

HalTiltSensor halTiltSensor;

namespace {

// QMI8658 register map.
constexpr uint8_t kRegWhoAmI = 0x00;
constexpr uint8_t kWhoAmIValue = 0x05;
constexpr uint8_t kRegCtrl1 = 0x02;
constexpr uint8_t kRegCtrl2 = 0x03;
constexpr uint8_t kRegCtrl3 = 0x04;
constexpr uint8_t kRegCtrl7 = 0x08;
constexpr uint8_t kRegGxL = 0x3B;

constexpr uint8_t kCtrl1AutoInc = 1u << 6;
constexpr uint8_t kCtrl1SensorDisable = 1u << 0;
constexpr uint8_t kCtrl2Fs2gOdr117Hz = 0x06;
constexpr uint8_t kCtrl3Fs512DpsOdr117Hz = (0b101u << 4) | 0x06;
constexpr uint8_t kCtrl7EnableAccGyro = 0x03;
constexpr uint8_t kCtrl7DisableAll = 0x00;

constexpr float kGyroDpsPerLsb = 1.0f / 64.0f;  // +/-512 dps

bool qmiPresentAt(const uint8_t addr) {
  uint8_t who = 0;
  return x3i2c::readRegs(addr, kRegWhoAmI, &who, 1) && who == kWhoAmIValue;
}

}  // namespace

bool HalTiltSensor::powerDown() const {
  // Disable both sensor engines and internal oscillator (do not short-circuit).
  const bool sensorsOff = x3i2c::writeReg(_addr, kRegCtrl7, kCtrl7DisableAll);
  const bool oscOff = x3i2c::writeReg(_addr, kRegCtrl1, kCtrl1AutoInc | kCtrl1SensorDisable);
  return sensorsOff && oscOff;
}

bool HalTiltSensor::readTiltRate(float& dps) const {
  uint16_t raw = 0;
  if (!x3i2c::readReg16LE(_addr, kRegGxL, raw)) {
    return false;
  }
  dps = static_cast<int16_t>(raw) * kGyroDpsPerLsb;
  return true;
}

void HalTiltSensor::begin() {
  if (qmiPresentAt(x3::kAddrQmi8658Primary)) {
    _addr = x3::kAddrQmi8658Primary;
  } else if (qmiPresentAt(x3::kAddrQmi8658Alt)) {
    _addr = x3::kAddrQmi8658Alt;
  } else {
    LOG_DBG("GYR", "IMU not present");
    return;
  }

  const bool configured = x3i2c::writeReg(_addr, kRegCtrl7, kCtrl7DisableAll) &&
                          x3i2c::writeReg(_addr, kRegCtrl1, kCtrl1AutoInc) &&
                          x3i2c::writeReg(_addr, kRegCtrl2, kCtrl2Fs2gOdr117Hz) &&
                          x3i2c::writeReg(_addr, kRegCtrl3, kCtrl3Fs512DpsOdr117Hz) &&
                          x3i2c::writeReg(_addr, kRegCtrl7, kCtrl7EnableAccGyro);
  if (!configured) {
    powerDown();
    _addr = 0;
    LOG_ERR("GYR", "IMU config failed");
    return;
  }

  _available = true;
  _lastPollMs = millis();
  if (!powerDown()) {
    _isAwake = true;
    _lastRetryMs = millis();
    LOG_ERR("GYR", "IMU standby failed");
  } else {
    _isAwake = false;
  }
  LOG_INF("GYR", "QMI8658 initialized (0x%02X)", _addr);
}

bool HalTiltSensor::wake() {
  if (!_available) {
    return false;
  }
  if (!x3i2c::writeReg(_addr, kRegCtrl1, kCtrl1AutoInc) || !x3i2c::writeReg(_addr, kRegCtrl7, kCtrl7EnableAccGyro)) {
    _lastRetryMs = millis();
    LOG_ERR("GYR", "IMU wake failed");
    return false;
  }
  const unsigned long now = millis();
  _lastPollMs = now;
  _wakeMs = now;
  _hasTilted = false;
  _isAwake = true;
  return true;
}

bool HalTiltSensor::deepSleep() {
  if (!_available) {
    return false;
  }
  if (!powerDown()) {
    _lastRetryMs = millis();
    LOG_ERR("GYR", "IMU sleep failed");
    return false;
  }
  clearPendingEvents();
  _inTilt = false;
  _isAwake = false;
  return true;
}

void HalTiltSensor::update(const bool enabled, const bool inReader) {
  if (!_available) {
    return;
  }

  const unsigned long now = millis();
  const bool wantAwake = enabled && inReader;
  if (wantAwake && !_isAwake) {
    if (_lastRetryMs == 0 || (now - _lastRetryMs) >= POWER_RETRY_MS) {
      _isAwake = wake();
    }
    return;
  }
  if (!wantAwake && _isAwake) {
    if (_lastRetryMs == 0 || (now - _lastRetryMs) >= POWER_RETRY_MS) {
      _isAwake = !deepSleep();
    }
    return;
  }
  if (!wantAwake) {
    return;
  }

  if ((now - _wakeMs) < WAKE_STABILIZE_MS || (now - _lastPollMs) < POLL_INTERVAL_MS) {
    return;
  }
  _lastPollMs = now;

  float tiltAxis = 0;
  if (!readTiltRate(tiltAxis)) {
    return;
  }

  if (_inTilt) {
    if (fabsf(tiltAxis) < NEUTRAL_RATE_DPS) {
      _inTilt = false;
    }
  } else if (!_hasTilted || (now - _lastTiltMs) >= COOLDOWN_MS) {
    if (tiltAxis > RATE_THRESHOLD_DPS || tiltAxis < -RATE_THRESHOLD_DPS) {
      _flickEvent = true;
      _hadActivity = true;
      _inTilt = true;
      _hasTilted = true;
      _lastTiltMs = now;
      LOG_INF("GYR", "Flick (%.1f) dps", tiltAxis);
    }
  }
}

bool HalTiltSensor::consumeFlick() {
  const bool val = _flickEvent;
  _flickEvent = false;
  return val;
}

bool HalTiltSensor::hadActivity() {
  const bool val = _hadActivity;
  _hadActivity = false;
  return val;
}

void HalTiltSensor::clearPendingEvents() {
  _flickEvent = false;
  _hadActivity = false;
}
