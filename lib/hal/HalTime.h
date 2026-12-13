#pragma once

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif
unsigned long millis(void);
#ifdef __cplusplus
}
#endif

void delay(uint32_t ms);
void delayMicroseconds(uint32_t us);
void yield();
void feedLoopWDT();
uint32_t getCpuFrequencyMhz();
