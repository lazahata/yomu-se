#pragma once

#include <Arduino.h>
#include <cstdint>

class HalGPIO {
 public:
  HalGPIO() = default;

  const char* shortName() const { return "x3"; }

  void begin();
  void update();

  bool isPressed(uint8_t buttonIndex) const { return (_currentState & (1u << buttonIndex)) != 0; }
  bool wasPressed(uint8_t buttonIndex) const { return (_pressedEvents & (1u << buttonIndex)) != 0; }
  bool wasAnyPressed() const { return _pressedEvents != 0; }
  bool wasReleased(uint8_t buttonIndex) const { return (_releasedEvents & (1u << buttonIndex)) != 0; }
  bool wasAnyReleased() const { return _releasedEvents != 0; }
  unsigned long getPowerButtonHeldTime() const;

  bool isUsbConnected() const;

  enum class WakeupReason { PowerButton, AfterFlash, AfterUSBPower, Other };
  WakeupReason getWakeupReason() const;

  static constexpr uint8_t BTN_BACK = 0;
  static constexpr uint8_t BTN_CONFIRM = 1;
  static constexpr uint8_t BTN_LEFT = 2;
  static constexpr uint8_t BTN_RIGHT = 3;
  static constexpr uint8_t BTN_UP = 4;
  static constexpr uint8_t BTN_DOWN = 5;
  static constexpr uint8_t BTN_POWER = 6;

 private:
  uint8_t readRawState() const;

  uint8_t _currentState = 0;
  uint8_t _lastState = 0;
  uint8_t _pressedEvents = 0;
  uint8_t _releasedEvents = 0;
  unsigned long _lastDebounceMs = 0;
  unsigned long _powerPressStartMs = 0;
  unsigned long _powerPressFinishMs = 0;
};

extern HalGPIO gpio;
