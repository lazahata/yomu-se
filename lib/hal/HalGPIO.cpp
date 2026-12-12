#include "HalGPIO.h"

#include <SPI.h>
#include <esp_sleep.h>

#include <climits>

#include "HalDisplay.h"
#include "X3I2c.h"
#include "X3Pins.h"

HalGPIO gpio;

namespace {

constexpr int kAdcNoButton = 3900;
constexpr int kAdcRanges1[] = {kAdcNoButton, 3100, 2090, 750, INT32_MIN};
constexpr int kAdcRanges2[] = {kAdcNoButton, 1120, INT32_MIN};
constexpr unsigned long kDebounceDelayMs = 5;

constexpr uint8_t kBq27220CurrentReg = 0x0C;

int buttonFromAdc(const int adcValue, const int ranges[], const int count) {
  for (int i = 0; i < count; ++i) {
    if (ranges[i + 1] < adcValue && adcValue <= ranges[i]) {
      return i;
    }
  }
  return -1;
}

}  // namespace

void HalGPIO::begin() {
  // Probe panel controller (UC8253 vs UC8279d) before SPI owns the display pins.
  display.detectPanel();

  SPI.begin(x3::kSpiSclk, x3::kSpiMiso, x3::kSpiMosi, x3::kEpdCs);

  pinMode(x3::kBtnAdc1, INPUT);
  pinMode(x3::kBtnAdc2, INPUT);
  pinMode(x3::kBtnPower, INPUT_PULLUP);
  analogSetAttenuation(ADC_11db);
}

uint8_t HalGPIO::readRawState() const {
  uint8_t state = 0;

  const int b1 = buttonFromAdc(analogRead(x3::kBtnAdc1), kAdcRanges1, 4);
  if (b1 >= 0) {
    state |= static_cast<uint8_t>(1u << b1);
  }
  const int b2 = buttonFromAdc(analogRead(x3::kBtnAdc2), kAdcRanges2, 2);
  if (b2 >= 0) {
    state |= static_cast<uint8_t>(1u << (b2 + 4));
  }
  if (digitalRead(x3::kBtnPower) == LOW) {
    state |= static_cast<uint8_t>(1u << BTN_POWER);
  }
  return state;
}

void HalGPIO::update() {
  const unsigned long now = millis();
  _pressedEvents = 0;
  _releasedEvents = 0;

  const uint8_t state = readRawState();
  if (state != _lastState) {
    _lastDebounceMs = now;
    _lastState = state;
  }

  if ((now - _lastDebounceMs) > kDebounceDelayMs && state != _currentState) {
    _pressedEvents = static_cast<uint8_t>(state & ~_currentState);
    _releasedEvents = static_cast<uint8_t>(_currentState & ~state);
    if (_pressedEvents & (1u << BTN_POWER)) {
      _powerPressStartMs = now;
    }
    if (_releasedEvents & (1u << BTN_POWER)) {
      _powerPressFinishMs = now;
    }
    _currentState = state;
  }
}

unsigned long HalGPIO::getPowerButtonHeldTime() const {
  if (isPressed(BTN_POWER)) {
    return millis() - _powerPressStartMs;
  }
  return _powerPressFinishMs - _powerPressStartMs;
}

bool HalGPIO::isUsbConnected() const {
  // Infer USB/charging via BQ27220 Current() register (0x0C, signed mA > 0).
  for (uint8_t attempt = 0; attempt < 2; ++attempt) {
    uint16_t raw = 0;
    if (x3i2c::readReg16LE(x3::kAddrBq27220, kBq27220CurrentReg, raw)) {
      return static_cast<int16_t>(raw) > 0;
    }
    delay(2);
  }
  return false;
}

HalGPIO::WakeupReason HalGPIO::getWakeupReason() const {
  const auto wakeupCause = esp_sleep_get_wakeup_cause();
  const auto resetReason = esp_reset_reason();
  const bool usbConnected = isUsbConnected();

  if (resetReason == ESP_RST_DEEPSLEEP &&
      (wakeupCause == ESP_SLEEP_WAKEUP_GPIO || wakeupCause == ESP_SLEEP_WAKEUP_EXT1)) {
    return WakeupReason::PowerButton;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_POWERON && !usbConnected) {
    return WakeupReason::PowerButton;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_UNKNOWN && usbConnected) {
    return WakeupReason::AfterFlash;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_POWERON && usbConnected) {
    return WakeupReason::AfterUSBPower;
  }
  return WakeupReason::Other;
}
