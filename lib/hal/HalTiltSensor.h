#pragma once

#include <Arduino.h>
#include <cstdint>

// Portrait flick detector backed by the X3's QMI8658 IMU.
// Either direction is one event; the reader pages forward.
class HalTiltSensor {
 public:
  void begin();
  bool deepSleep();
  bool isAvailable() const { return _available; }

  // `enabled` is tilt page-turn on and not locked. The IMU sleeps outside the reader.
  void update(bool enabled, bool inReader);

  bool consumeFlick();
  bool hadActivity();
  void clearPendingEvents();

 private:
  bool wake();
  bool powerDown() const;
  bool readTiltRate(float& dps) const;

  bool _available = false;
  uint8_t _addr = 0;

  bool _flickEvent = false;
  bool _hadActivity = false;
  bool _inTilt = false;
  bool _isAwake = false;
  bool _hasTilted = false;
  unsigned long _lastTiltMs = 0;
  unsigned long _wakeMs = 0;
  unsigned long _lastRetryMs = 0;
  mutable unsigned long _lastPollMs = 0;

  static constexpr float RATE_THRESHOLD_DPS = 150.0f;
  static constexpr float NEUTRAL_RATE_DPS = 50.0f;
  static constexpr unsigned long COOLDOWN_MS = 1000;
  static constexpr unsigned long POLL_INTERVAL_MS = 50;
  static constexpr unsigned long WAKE_STABILIZE_MS = 300;
  static constexpr unsigned long POWER_RETRY_MS = 1000;
};

extern HalTiltSensor halTiltSensor;
