#pragma once

#include <cstddef>
#include <cstdint>

// Xteink X3 (ESP32-C3) fixed hardware pinout and geometry.
namespace x3 {

// Display geometry (792x528 landscape panel, 1bpp).
constexpr uint16_t kDisplayWidth = 792;
constexpr uint16_t kDisplayHeight = 528;
constexpr uint16_t kDisplayWidthBytes = kDisplayWidth / 8;
constexpr size_t kFrameBufferSize = static_cast<size_t>(kDisplayWidthBytes) * kDisplayHeight;

// Shared SPI bus (display + SD card).
constexpr int8_t kSpiSclk = 8;
constexpr int8_t kSpiMiso = 7;
constexpr int8_t kSpiMosi = 10;

// E-paper panel (UC8253 or UC8279d).
constexpr int8_t kEpdCs = 21;
constexpr int8_t kEpdDc = 4;
constexpr int8_t kEpdRst = 5;
constexpr int8_t kEpdBusy = 6;
constexpr uint32_t kEpdSpiHz = 16000000;

// SD card (SPI) and battery/SD power rail latch (active-high).
constexpr int8_t kSdCs = 12;
constexpr int8_t kSdPowerPin = 13;
constexpr uint32_t kSdDefaultSpiHz = 10000000;

// Input (2 ADC button ladders + active-LOW power button).
constexpr int8_t kBtnAdc1 = 1;
constexpr int8_t kBtnAdc2 = 2;
constexpr int8_t kBtnPower = 3;

// Shared I2C bus (fuel gauge, RTC, IMU).
constexpr int8_t kI2cSda = 20;
constexpr int8_t kI2cScl = 0;
constexpr uint32_t kI2cHz = 400000;

constexpr uint8_t kAddrBq27220 = 0x55;
constexpr uint8_t kAddrDs3231 = 0x68;
constexpr uint8_t kAddrQmi8658Primary = 0x6B;
constexpr uint8_t kAddrQmi8658Alt = 0x6A;

}  // namespace x3
