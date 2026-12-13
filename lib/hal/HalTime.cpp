#include "HalTime.h"

#include <esp_rom_sys.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <soc/rtc.h>

extern "C" unsigned long millis(void) {
  return static_cast<unsigned long>(esp_timer_get_time() / 1000ULL);
}

void delay(const uint32_t ms) {
  if (ms == 0) {
    taskYIELD();
    return;
  }
  const TickType_t ticks = pdMS_TO_TICKS(ms);
  vTaskDelay(ticks > 0 ? ticks : 1);
}

void delayMicroseconds(const uint32_t us) { esp_rom_delay_us(us); }

void yield() { taskYIELD(); }

void feedLoopWDT() { (void)esp_task_wdt_reset(); }

uint32_t getCpuFrequencyMhz() {
  rtc_cpu_freq_config_t conf{};
  rtc_clk_cpu_freq_get_config(&conf);
  return conf.freq_mhz;
}
