#include "HalPowerManager.h"

#include <HalTime.h>
#include <Logging.h>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <esp_wifi.h>
#include <soc/rtc.h>

#include "X3I2c.h"
#include "X3Pins.h"

HalPowerManager powerManager;

namespace {

constexpr uint8_t kBq27220SocReg = 0x2C;

bool setCpuFrequencyMhz(const uint32_t mhz) {
  rtc_cpu_freq_config_t cur{};
  rtc_clk_cpu_freq_get_config(&cur);
  if (cur.freq_mhz == mhz) {
    return true;
  }
  rtc_cpu_freq_config_t next{};
  if (!rtc_clk_cpu_freq_mhz_to_config(mhz, &next)) {
    return false;
  }
  rtc_clk_cpu_freq_set_config_fast(&next);
  return true;
}

void holdPinLevel(const int8_t pin, const uint8_t level) {
  const auto g = static_cast<gpio_num_t>(pin);
  gpio_hold_dis(g);
  gpio_config_t cfg{};
  cfg.pin_bit_mask = 1ULL << pin;
  cfg.mode = GPIO_MODE_OUTPUT;
  gpio_config(&cfg);
  gpio_set_level(g, level);
  gpio_hold_en(g);
}

}  // namespace

void HalPowerManager::begin() { normalFreq = static_cast<int>(getCpuFrequencyMhz()); }

void HalPowerManager::latchPowerRail() const { holdPinLevel(x3::kSdPowerPin, 1); }

void HalPowerManager::setPowerSaving(bool enabled) {
  if (normalFreq <= 0) {
    return;
  }
  wifi_mode_t mode = WIFI_MODE_NULL;
  if (esp_wifi_get_mode(&mode) == ESP_OK && mode != WIFI_MODE_NULL) {
    enabled = false;
  }

  if (lockCount == 0 && enabled && !isLowPower) {
    LOG_DBG("PWR", "Going to low-power mode");
    if (setCpuFrequencyMhz(static_cast<uint32_t>(LOW_POWER_FREQ))) {
      isLowPower = true;
    } else {
      LOG_DBG("PWR", "Failed to set CPU frequency = %d MHz", LOW_POWER_FREQ);
    }
  } else if ((!enabled || lockCount > 0) && isLowPower) {
    LOG_DBG("PWR", "Restoring normal CPU frequency");
    if (setCpuFrequencyMhz(static_cast<uint32_t>(normalFreq))) {
      isLowPower = false;
    } else {
      LOG_DBG("PWR", "Failed to set CPU frequency = %d MHz", normalFreq);
    }
  }
}

void HalPowerManager::startDeepSleep() const {
  // Cut X3 battery MOSFET / SD rail (GPIO13 LOW) and keep EPD RST HIGH so the
  // controller stays in deep sleep while rails settle.
  holdPinLevel(x3::kEpdRst, 1);
  holdPinLevel(x3::kSdPowerPin, 0);

  // Wait for power button release so holding it does not immediately re-wake.
  gpio_config_t pwrCfg{};
  pwrCfg.pin_bit_mask = 1ULL << x3::kBtnPower;
  pwrCfg.mode = GPIO_MODE_INPUT;
  pwrCfg.pull_up_en = GPIO_PULLUP_ENABLE;
  gpio_config(&pwrCfg);
  while (gpio_get_level(static_cast<gpio_num_t>(x3::kBtnPower)) == 0) {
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
