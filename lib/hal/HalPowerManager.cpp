#include "HalPowerManager.h"

#include <Logging.h>
#include <WiFi.h>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <esp_system.h>

#include "X3I2c.h"
#include "X3Pins.h"

HalPowerManager powerManager;

namespace {

constexpr uint8_t kBq27220SocReg = 0x2C;

void holdPinLevel(const int8_t pin, const uint8_t level) {
  const auto g = static_cast<gpio_num_t>(pin);
  gpio_hold_dis(g);
  pinMode(pin, OUTPUT);
  digitalWrite(pin, level);
  gpio_hold_en(g);
}

}  // namespace

void HalPowerManager::begin() { normalFreq = getCpuFrequencyMhz(); }

void HalPowerManager::latchPowerRail() const { holdPinLevel(x3::kSdPowerPin, HIGH); }

void HalPowerManager::setPowerSaving(bool enabled) {
  if (normalFreq <= 0) {
    return;
  }
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    enabled = false;
  }

  if (lockCount == 0 && enabled && !isLowPower) {
    LOG_DBG("PWR", "Going to low-power mode");
    if (setCpuFrequencyMhz(LOW_POWER_FREQ)) {
      isLowPower = true;
    } else {
      LOG_DBG("PWR", "Failed to set CPU frequency = %d MHz", LOW_POWER_FREQ);
    }
  } else if ((!enabled || lockCount > 0) && isLowPower) {
    LOG_DBG("PWR", "Restoring normal CPU frequency");
    if (setCpuFrequencyMhz(normalFreq)) {
      isLowPower = false;
    } else {
      LOG_DBG("PWR", "Failed to set CPU frequency = %d MHz", normalFreq);
    }
  }
}

void HalPowerManager::startDeepSleep() const {
#ifdef ENABLE_SERIAL_LOG
  logSerial.end();
#endif

  // Cut X3 battery MOSFET / SD rail (GPIO13 LOW) and keep EPD RST HIGH so the
  // controller stays in deep sleep while rails settle.
  holdPinLevel(x3::kEpdRst, HIGH);
  holdPinLevel(x3::kSdPowerPin, LOW);

  // Wait for power button release so holding it does not immediately re-wake.
  pinMode(x3::kBtnPower, INPUT_PULLUP);
  while (digitalRead(x3::kBtnPower) == LOW) {
    delay(50);
  }

  esp_deep_sleep_enable_gpio_wakeup(1ULL << x3::kBtnPower, ESP_GPIO_WAKEUP_GPIO_LOW);
  esp_sleep_config_gpio_isolate();
  gpio_deep_sleep_hold_en();
  esp_deep_sleep_start();
  esp_restart();
}

uint16_t HalPowerManager::getBatteryPercentage() const {
  const unsigned long now = millis();
  if (_batteryHasSample && (now - _batteryLastPollMs) < BATTERY_POLL_MS) {
    return _batteryCachedPercent;
  }

  uint16_t soc = 0;
  if (!x3i2c::readReg16LE(x3::kAddrBq27220, kBq27220SocReg, soc)) {
    return _batteryCachedPercent;
  }
  _batteryCachedPercent = soc > 100 ? 100 : soc;
  _batteryLastPollMs = now;
  _batteryHasSample = true;
  return _batteryCachedPercent;
}

HalPowerManager::Lock::Lock() {
  ++powerManager.lockCount;
  powerManager.setPowerSaving(false);
}

HalPowerManager::Lock::~Lock() {
  if (powerManager.lockCount > 0) {
    --powerManager.lockCount;
  }
}
