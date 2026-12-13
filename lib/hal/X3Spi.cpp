#include "X3Spi.h"

#include <cstring>

#include "X3Pins.h"

namespace x3spi {

namespace {

constexpr size_t kMaxFifoBytes = 64;

// Stored in flash .rodata (0 bytes DRAM); valid because SPI_DMA_DISABLED uses CPU FIFO writes.
constexpr uint8_t kFfBlock[kMaxFifoBytes] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};

bool s_busInitialized = false;
spi_device_handle_t s_epdDev = nullptr;
spi_device_handle_t s_sdDev = nullptr;
uint32_t s_sdClockHz = 0;

spi_device_handle_t addDevice(const uint32_t clockHz) {
  spi_device_interface_config_t devCfg{};
  devCfg.mode = 0;
  devCfg.clock_speed_hz = static_cast<int>(clockHz);
  devCfg.spics_io_num = -1;
  devCfg.queue_size = 1;
  spi_device_handle_t dev = nullptr;
  if (spi_bus_add_device(SPI2_HOST, &devCfg, &dev) != ESP_OK) {
    return nullptr;
  }
  return dev;
}

}  // namespace

bool ensureBus() {
  if (s_busInitialized) {
    return true;
  }
  spi_bus_config_t busCfg{};
  busCfg.mosi_io_num = x3::kSpiMosi;
  busCfg.miso_io_num = x3::kSpiMiso;
  busCfg.sclk_io_num = x3::kSpiSclk;
  busCfg.quadwp_io_num = -1;
  busCfg.quadhd_io_num = -1;
  busCfg.max_transfer_sz = static_cast<int>(kMaxFifoBytes);
  const esp_err_t err = spi_bus_initialize(SPI2_HOST, &busCfg, SPI_DMA_DISABLED);
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    return false;
  }
  s_busInitialized = true;
  return true;
}

spi_device_handle_t epdDevice() {
  if (!ensureBus()) {
    return nullptr;
  }
  if (!s_epdDev) {
    s_epdDev = addDevice(x3::kEpdSpiHz);
  }
  return s_epdDev;
}

spi_device_handle_t sdDevice(const uint32_t clockHz) {
  if (!ensureBus()) {
    return nullptr;
  }
  const uint32_t targetHz = clockHz > 0 ? clockHz : x3::kSdDefaultSpiHz;
  if (s_sdDev && s_sdClockHz == targetHz) {
    return s_sdDev;
  }
  if (s_sdDev) {
    spi_bus_remove_device(s_sdDev);
    s_sdDev = nullptr;
    s_sdClockHz = 0;
  }
  s_sdDev = addDevice(targetHz);
  if (s_sdDev) {
    s_sdClockHz = targetHz;
  }
  return s_sdDev;
}

void acquire(spi_device_handle_t dev) {
  if (dev) {
    spi_device_acquire_bus(dev, portMAX_DELAY);
  }
}

void release(spi_device_handle_t dev) {
  if (dev) {
    spi_device_release_bus(dev);
  }
}

uint8_t transferByte(spi_device_handle_t dev, const uint8_t tx) {
  spi_transaction_t t{};
  t.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
  t.length = 8;
  t.rxlength = 8;
  t.tx_data[0] = tx;
  spi_device_polling_transmit(dev, &t);
  return t.rx_data[0];
}

void writeBytes(spi_device_handle_t dev, const uint8_t* data, const size_t len) {
  if (!dev || !data || len == 0) {
    return;
  }
  size_t off = 0;
  while (off < len) {
    const size_t n = (len - off > kMaxFifoBytes) ? kMaxFifoBytes : (len - off);
    spi_transaction_t t{};
    t.length = n * 8;
    t.tx_buffer = data + off;
    spi_device_polling_transmit(dev, &t);
    off += n;
  }
}

void readBytes(spi_device_handle_t dev, uint8_t* dst, const size_t len) {
  if (!dev || !dst || len == 0) {
    return;
  }
  size_t off = 0;
  while (off < len) {
    const size_t n = (len - off > kMaxFifoBytes) ? kMaxFifoBytes : (len - off);
    spi_transaction_t t{};
    t.length = n * 8;
    t.rxlength = n * 8;
    t.tx_buffer = kFfBlock;
    t.rx_buffer = dst + off;
    spi_device_polling_transmit(dev, &t);
    off += n;
  }
}

}  // namespace x3spi
