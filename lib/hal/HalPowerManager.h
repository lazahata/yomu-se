#pragma once

#include <Arduino.h>
#include <cstdint>

class HalPowerManager {
  int normalFreq = 0;  // MHz
  bool isLowPower = false;
  uint32_t lockCount = 0;

  mutable uint16_t _batteryCachedPercent = 0;
  mutable bool _batteryHasSample = false;
  mutable unsigned long _batteryLastPollMs = 0;

 public:
  static constexpr int LOW_POWER_FREQ = 10;                    // MHz
  static constexpr unsigned long IDLE_POWER_SAVING_MS = 3000;  // ms
  static constexpr unsigned long BATTERY_POLL_MS = 1500;       // ms

  void begin();
  // Latches the X3 battery/SD rail HIGH with pad hold so long writes don't brown out.
  void latchPowerRail() const;
  void setPowerSaving(bool enabled);
  [[noreturn]] void startDeepSleep() const;
  uint16_t getBatteryPercentage() const;

  class Lock {
    friend class HalPowerManager;

   public:
    explicit Lock();
    ~Lock();

    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
    Lock(Lock&&) = delete;
    Lock& operator=(Lock&&) = delete;
  };
};

extern HalPowerManager powerManager;
