#pragma once

#include <driver/spi_master.h>

#include <cstddef>
#include <cstdint>

// Shared SPI2 bus (display + SD card) backed by GDMA. Callers may pass flash
// .rodata (panel LUTs), stack, or heap buffers; non-DMA or unaligned buffers
// are staged internally.
namespace x3spi {

bool ensureBus();
spi_device_handle_t epdDevice();
spi_device_handle_t sdDevice(uint32_t clockHz);

void acquire(spi_device_handle_t dev);
void release(spi_device_handle_t dev);

// All transfer helpers require the caller to hold `acquire(dev)`.
uint8_t transferByte(spi_device_handle_t dev, uint8_t tx);
void writeByte(spi_device_handle_t dev, uint8_t tx);
void writeBytes(spi_device_handle_t dev, const uint8_t* data, size_t len);
void readBytes(spi_device_handle_t dev, uint8_t* dst, size_t len);

}  // namespace x3spi
