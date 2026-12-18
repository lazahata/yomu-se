#include "X3Spi.h"

#include <esp_memory_utils.h>

#include <cstring>

#include "X3Pins.h"

namespace x3spi {

namespace {

constexpr size_t kMaxDmaBytes = 16384;
constexpr size_t kTxStageBytes = 64;
constexpr size_t kFfBlockBytes = 512;

// DRAM-resident 0xFF filler and RX stage so 512-byte SD sector reads run as a
// single DMA transfer even when the caller's destination buffer is unaligned.
alignas(4) uint8_t s_ffBlock[kFfBlockBytes];
alignas(4) uint8_t s_rxStage[kFfBlockBytes];
bool s_ffBlockReady = false;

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
  if (!s_ffBlockReady) {
    memset(s_ffBlock, 0xFF, sizeof(s_ffBlock));
    s_ffBlockReady = true;
  }
  spi_bus_config_t busCfg{};
  busCfg.mosi_io_num = x3::kSpiMosi;
  busCfg.miso_io_num = x3::kSpiMiso;
  busCfg.sclk_io_num = x3::kSpiSclk;
  busCfg.quadwp_io_num = -1;
  busCfg.quadhd_io_num = -1;
  busCfg.max_transfer_sz = static_cast<int>(kMaxDmaBytes);
  const esp_err_t err = spi_bus_initialize(SPI2_HOST, &busCfg, SPI_DMA_CH_AUTO);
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

void writeByte(spi_device_handle_t dev, const uint8_t tx) {
  spi_transaction_t t{};
  t.flags = SPI_TRANS_USE_TXDATA;
  t.length = 8;
  t.tx_data[0] = tx;
  spi_device_polling_transmit(dev, &t);
}

void writeBytes(spi_device_handle_t dev, const uint8_t* data, const size_t len) {
  if (!dev || !data || len == 0) {
    return;
  }
  if (esp_ptr_dma_capable(data)) {
    size_t off = 0;
    while (off < len) {
      const size_t n = (len - off > kMaxDmaBytes) ? kMaxDmaBytes : (len - off);
      spi_transaction_t t{};
      t.length = n * 8;
      t.tx_buffer = data + off;
      spi_device_polling_transmit(dev, &t);
      off += n;
    }
    return;
  }
  // Flash .rodata (e.g. panel LUTs) is not GDMA-accessible; stage through DRAM.
  alignas(4) uint8_t stage[kTxStageBytes];
  size_t off = 0;
  while (off < len) {
    const size_t n = (len - off > sizeof(stage)) ? sizeof(stage) : (len - off);
    memcpy(stage, data + off, n);
    spi_transaction_t t{};
    t.length = n * 8;
    t.tx_buffer = stage;
    spi_device_polling_transmit(dev, &t);
    off += n;
  }
}

void readBytes(spi_device_handle_t dev, uint8_t* dst, const size_t len) {
  if (!dev || !dst || len == 0) {
    return;
  }
  // ESP32-C3 GDMA RX requires 4-byte aligned buffer and length for zero-copy DMA.
  if (esp_ptr_dma_capable(dst) && ((reinterpret_cast<uintptr_t>(dst) | len) & 3u) == 0) {
    size_t off = 0;
    while (off < len) {
      const size_t n = (len - off > sizeof(s_ffBlock)) ? sizeof(s_ffBlock) : (len - off);
      spi_transaction_t t{};
      t.length = n * 8;
      t.rxlength = n * 8;
      t.tx_buffer = s_ffBlock;
      t.rx_buffer = dst + off;
      spi_device_polling_transmit(dev, &t);
      off += n;
    }
    return;
  }
  size_t off = 0;
  while (len - off >= 4) {
    const size_t avail = len - off;
    const size_t n = (avail > sizeof(s_rxStage)) ? sizeof(s_rxStage) : (avail & ~size_t{3});
    spi_transaction_t t{};
    t.length = n * 8;
    t.rxlength = n * 8;
    t.tx_buffer = s_ffBlock;
    t.rx_buffer = s_rxStage;
    spi_device_polling_transmit(dev, &t);
    memcpy(dst + off, s_rxStage, n);
    off += n;
  }
  while (off < len) {
    dst[off++] = transferByte(dev, 0xFF);
  }
}

}  // namespace x3spi
