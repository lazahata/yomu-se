#include "HalGPIO.h"

#include <HalTime.h>
#include <driver/gpio.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_sleep.h>
#include <esp_system.h>

#include <climits>

#include "HalDisplay.h"
#include "X3I2c.h"
#include "X3Pins.h"
#include "X3Spi.h"

HalGPIO gpio;

namespace {

constexpr int kAdcNoButton = 3900;
constexpr int kAdcRanges1[] = {kAdcNoButton, 3100, 2090, 750, INT32_MIN};
constexpr int kAdcRanges2[] = {kAdcNoButton, 1120, INT32_MIN};
constexpr unsigned long kDebounceDelayMs = 5;

constexpr uint8_t kBq27220CurrentReg = 0x0C;

adc_oneshot_unit_handle_t s_adcUnit = nullptr;
adc_channel_t s_adcCh1 = ADC_CHANNEL_1;
adc_channel_t s_adcCh2 = ADC_CHANNEL_2;

int buttonFromAdc(const int adcValue, const int ranges[], const int count) {
  for (int i = 0; i < count; ++i) {
    if (ranges[i + 1] < adcValue && adcValue <= ranges[i]) {
      return i;
    }
  }
  return -1;
}

int readAdc(const adc_channel_t ch) {
  if (!s_adcUnit) {
    return 4095;
  }
  int raw = 4095;
  if (adc_oneshot_read(s_adcUnit, ch, &raw) != ESP_OK) {
    return 4095;
  }
  return raw;
}

}  // namespace

void HalGPIO::begin() {
  // Probe panel controller (UC8253 vs UC8279d) before SPI owns the display pins.
  display.detectPanel();

  x3spi::ensureBus();

  gpio_config_t pwrCfg{};
  pwrCfg.pin_bit_mask = 1ULL << x3::kBtnPower;
  pwrCfg.mode = GPIO_MODE_INPUT;
  pwrCfg.pull_up_en = GPIO_PULLUP_ENABLE;
  pwrCfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
  gpio_config(&pwrCfg);

  adc_unit_t unit1 = ADC_UNIT_1;
  adc_unit_t unit2 = ADC_UNIT_1;
  (void)adc_oneshot_io_to_channel(x3::kBtnAdc1, &unit1, &s_adcCh1);
  (void)adc_oneshot_io_to_channel(x3::kBtnAdc2, &unit2, &s_adcCh2);

  adc_oneshot_unit_init_cfg_t unitCfg{};
  unitCfg.unit_id = unit1;
  if (adc_oneshot_new_unit(&unitCfg, &s_adcUnit) == ESP_OK) {
    adc_oneshot_chan_cfg_t chanCfg{};
    chanCfg.atten = ADC_ATTEN_DB_12;
    chanCfg.bitwidth = ADC_BITWIDTH_12;
    (void)adc_oneshot_config_channel(s_adcUnit, s_adcCh1, &chanCfg);
    (void)adc_oneshot_config_channel(s_adcUnit, s_adcCh2, &chanCfg);
  }
}

uint8_t HalGPIO::readRawState() const {
  uint8_t state = 0;

  const int b1 = buttonFromAdc(readAdc(s_adcCh1), kAdcRanges1, 4);
  if (b1 >= 0) {
    state |= static_cast<uint8_t>(1u << b1);
  }
  const int b2 = buttonFromAdc(readAdc(s_adcCh2), kAdcRanges2, 2);
  if (b2 >= 0) {
    state |= static_cast<uint8_t>(1u << (b2 + 4));
  }
  if (gpio_get_level(static_cast<gpio_num_t>(x3::kBtnPower)) == 0) {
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
