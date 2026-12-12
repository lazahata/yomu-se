#include "core/SdUpdate.h"

#include <Arduino.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_app_desc.h>
#include <esp_app_format.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_rom_crc.h>
#include <mbedtls/sha256.h>
#include <spi_flash_mmap.h>

#include <cstring>

namespace {
constexpr size_t kChunk = 4096;
constexpr size_t kFallbackChunk = 1024;
constexpr size_t kMinBytes = 64 * 1024;
constexpr size_t kHeader = 24;
constexpr size_t kSegHeader = 8;
constexpr size_t kShaTrailer = 32;
constexpr uint8_t kMagic = 0xE9;
constexpr uint8_t kChecksumSeed = 0xEF;
constexpr uint8_t kMaxSegments = 16;
constexpr size_t kBlk = 64 * 1024;
constexpr uint32_t kOtaImgNew = 0;
constexpr uint32_t kOtaImgInvalid = 3;
constexpr uint32_t kOtaImgAborted = 4;

const char* gError = "invalid firmware";

void setError(const char* e) { gError = e ? e : "invalid firmware"; }

const esp_partition_t* nextSlot() { return esp_ota_get_next_update_partition(nullptr); }

uint16_t targetChipId() {
#if defined(CONFIG_IDF_TARGET_ESP32C3)
  return static_cast<uint16_t>(ESP_CHIP_ID_ESP32C3);
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
  return static_cast<uint16_t>(ESP_CHIP_ID_ESP32S3);
#else
#error "Unsupported IDF target for SdUpdate"
#endif
}

std::unique_ptr<uint8_t[]> allocChunkBuf(size_t* capOut) {
  auto buf = makeUniqueNoThrow<uint8_t[]>(kChunk);
  if (buf) {
    *capOut = kChunk;
    return buf;
  }
  buf = makeUniqueNoThrow<uint8_t[]>(kFallbackChunk);
  if (buf) {
    *capOut = kFallbackChunk;
    return buf;
  }
  *capOut = 0;
  return nullptr;
}

bool readExact(HalFile& file, void* dst, size_t n) {
  return file.read(dst, n) == static_cast<int>(n);
}

bool feed(HalFile& file, uint8_t* buf, size_t bufCap, size_t length, uint8_t* xorAccum, mbedtls_sha256_context* sha,
          mbedtls_sha256_context* wholeSha, uint32_t* firstWordOut) {
  size_t remaining = length;
  bool wantFirstWord = firstWordOut != nullptr;
  while (remaining > 0) {
    const size_t want = remaining > bufCap ? bufCap : remaining;
    if (!readExact(file, buf, want)) {
      return false;
    }
    if (wantFirstWord) {
      if (want < sizeof(uint32_t)) {
        return false;
      }
      memcpy(firstWordOut, buf, sizeof(uint32_t));
      wantFirstWord = false;
    }
    if (sha) {
      mbedtls_sha256_update(sha, buf, want);
    }
    if (wholeSha) {
      mbedtls_sha256_update(wholeSha, buf, want);
    }
    if (xorAccum) {
      uint8_t acc = *xorAccum;
      for (size_t i = 0; i < want; ++i) {
        acc ^= buf[i];
      }
      *xorAccum = acc;
    }
    remaining -= want;
    feedLoopWDT();
  }
  return true;
}

bool verifyFlashedPartition(const esp_partition_t* dest, size_t imageSize, const uint8_t expectedSha[kShaTrailer],
                            uint8_t* buf, size_t bufCap) {
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  size_t pos = 0;
  while (pos < imageSize) {
    const size_t want = (imageSize - pos > bufCap) ? bufCap : (imageSize - pos);
    if (esp_partition_read(dest, pos, buf, want) != ESP_OK) {
      LOG_ERR("FW", "verify read @%u failed", static_cast<unsigned>(pos));
      mbedtls_sha256_free(&sha);
      return false;
    }
    mbedtls_sha256_update(&sha, buf, want);
    pos += want;
    feedLoopWDT();
  }
  uint8_t actualSha[kShaTrailer];
  mbedtls_sha256_finish(&sha, actualSha);
  mbedtls_sha256_free(&sha);
  if (memcmp(actualSha, expectedSha, kShaTrailer) != 0) {
    LOG_ERR("FW", "flash readback SHA256 mismatch");
    return false;
  }
  return true;
}

struct __attribute__((packed)) OtaSelect {
  uint32_t otaSeq;
  uint8_t seqLabel[20];
  uint32_t otaState;
  uint32_t crc;
};
static_assert(sizeof(OtaSelect) == 32, "OtaSelect must be 32 bytes");

uint32_t seqCrc(uint32_t seq) {
  return esp_rom_crc32_le(UINT32_MAX, reinterpret_cast<const uint8_t*>(&seq), sizeof(seq));
}

bool switchBoot(const esp_partition_t* dest) {
  if (!dest) {
    return false;
  }
  const esp_partition_t* otadata =
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr);
  if (!otadata || otadata->size < 2 * SPI_FLASH_SEC_SIZE) {
    LOG_ERR("FW", "otadata missing");
    return false;
  }

  OtaSelect slots[2] = {};
  if (esp_partition_read(otadata, 0, &slots[0], sizeof(OtaSelect)) != ESP_OK ||
      esp_partition_read(otadata, SPI_FLASH_SEC_SIZE, &slots[1], sizeof(OtaSelect)) != ESP_OK) {
    LOG_ERR("FW", "otadata read failed");
    return false;
  }

  int activeIdx = -1;
  uint32_t activeSeq = 0;
  uint32_t maxValidSeq = 0;
  for (int i = 0; i < 2; ++i) {
    if (slots[i].otaSeq == 0xFFFFFFFFu) {
      continue;
    }
    if (slots[i].crc != seqCrc(slots[i].otaSeq)) {
      continue;
    }
    if (slots[i].otaSeq > maxValidSeq) {
      maxValidSeq = slots[i].otaSeq;
    }
    if (slots[i].otaState == kOtaImgInvalid || slots[i].otaState == kOtaImgAborted) {
      continue;
    }
    if (activeIdx < 0 || slots[i].otaSeq > activeSeq) {
      activeIdx = i;
      activeSeq = slots[i].otaSeq;
    }
  }

  size_t otaCount = esp_ota_get_app_partition_count();
  if (otaCount < 2) {
    otaCount = 2;
  }
  const uint32_t destIdx =
      static_cast<uint32_t>(dest->subtype) - static_cast<uint32_t>(ESP_PARTITION_SUBTYPE_APP_OTA_0);
  if (destIdx >= otaCount || destIdx > 15) {
    LOG_ERR("FW", "dest is not an OTA app");
    return false;
  }

  // Strictly exceed every valid-CRC slot (including INVALID/ABORTED) so
  // bootloaders without rollback enabled still pick the newly flashed slot.
  uint32_t newSeq = maxValidSeq + 1;
  while (((newSeq - 1u) % static_cast<uint32_t>(otaCount)) != destIdx) {
    ++newSeq;
  }

  OtaSelect next = {};
  next.otaSeq = newSeq;
  memset(next.seqLabel, 0xFF, sizeof(next.seqLabel));
  next.otaState = kOtaImgNew;
  next.crc = seqCrc(next.otaSeq);

  const int targetSlot = (activeIdx == 0) ? 1 : 0;
  const size_t targetOff = static_cast<size_t>(targetSlot) * SPI_FLASH_SEC_SIZE;
  if (esp_partition_erase_range(otadata, targetOff, SPI_FLASH_SEC_SIZE) != ESP_OK ||
      esp_partition_write(otadata, targetOff, &next, sizeof(next)) != ESP_OK) {
    LOG_ERR("FW", "otadata write failed");
    return false;
  }
  LOG_INF("FW", "otadata seq=%u -> %s", static_cast<unsigned>(newSeq), dest->label);
  return true;
}

sdUpdate::Check fail(sdUpdate::Check out, const char* error) {
  setError(error);
  out.ok = false;
  out.error = gError;
  return out;
}

sdUpdate::Check inspectInternal(const char* path, uint8_t wholeShaOut[kShaTrailer]) {
  sdUpdate::Check out;
  if (!path || path[0] == '\0' || !Storage.exists(path)) {
    return fail(out, "file not found");
  }
  const esp_partition_t* dest = nextSlot();
  if (!dest || dest == esp_ota_get_running_partition() || dest->size == 0) {
    LOG_ERR("FW", "no next OTA slot");
    return fail(out, "write failed");
  }

  size_t bufCap = 0;
  auto buf = allocChunkBuf(&bufCap);
  if (!buf) {
    LOG_ERR("FW", "OOM: inspect buffer");
    return fail(out, "write failed");
  }

  HalFile file;
  if (!Storage.openFileForRead("FW", path, file) || !file || file.isDirectory()) {
    return fail(out, "could not open file");
  }
  const uint64_t size64 = file.fileSize64();
  if (size64 < kMinBytes) {
    file.close();
    return fail(out, "file too small");
  }
  if (size64 > dest->size) {
    file.close();
    return fail(out, "file too large");
  }
  out.size = static_cast<size_t>(size64);

  uint8_t header[kHeader];
  if (!readExact(file, header, kHeader)) {
    file.close();
    return fail(out, "could not read file");
  }
  if (header[0] != kMagic) {
    file.close();
    return fail(out, "not an ESP32 image");
  }
  uint16_t imageChip = 0;
  memcpy(&imageChip, header + 12, sizeof(imageChip));
  const uint16_t deviceChip = targetChipId();
  if (imageChip != deviceChip) {
    LOG_ERR("FW", "wrong chip image=0x%04X device=0x%04X", imageChip, deviceChip);
    file.close();
    return fail(out, "wrong device");
  }
  const uint8_t segCount = header[1];
  if (segCount == 0 || segCount > kMaxSegments) {
    file.close();
    return fail(out, "invalid firmware");
  }
  const bool hashAppended = header[23] != 0;

  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  mbedtls_sha256_update(&sha, header, kHeader);

  mbedtls_sha256_context wholeSha;
  mbedtls_sha256_init(&wholeSha);
  mbedtls_sha256_starts(&wholeSha, 0);
  mbedtls_sha256_update(&wholeSha, header, kHeader);

  auto cleanup = [&]() {
    mbedtls_sha256_free(&sha);
    mbedtls_sha256_free(&wholeSha);
    file.close();
  };

  uint8_t xorAccum = kChecksumSeed;
  size_t pos = kHeader;
  uint32_t appDescMagic = 0;
  for (uint8_t i = 0; i < segCount; ++i) {
    if (out.size - pos < kSegHeader) {
      cleanup();
      return fail(out, "invalid firmware");
    }
    uint8_t segHdr[kSegHeader];
    if (!readExact(file, segHdr, kSegHeader)) {
      cleanup();
      return fail(out, "could not read file");
    }
    mbedtls_sha256_update(&sha, segHdr, kSegHeader);
    mbedtls_sha256_update(&wholeSha, segHdr, kSegHeader);
    pos += kSegHeader;
    uint32_t dataLen = 0;
    memcpy(&dataLen, segHdr + 4, sizeof(dataLen));
    if (dataLen > out.size - pos) {
      cleanup();
      return fail(out, "invalid firmware");
    }
    uint32_t* firstWord = (i == 0) ? &appDescMagic : nullptr;
    if (!feed(file, buf.get(), bufCap, dataLen, &xorAccum, &sha, &wholeSha, firstWord)) {
      cleanup();
      return fail(out, "could not read file");
    }
    if (i == 0 && appDescMagic != ESP_APP_DESC_MAGIC_WORD) {
      LOG_ERR("FW", "missing esp_app_desc magic (0x%08lX)", static_cast<unsigned long>(appDescMagic));
      cleanup();
      return fail(out, "invalid firmware");
    }
    pos += dataLen;
  }

  const size_t padEnd = (pos + 16) & ~static_cast<size_t>(15);
  const size_t expected = padEnd + (hashAppended ? kShaTrailer : 0);
  if (expected != out.size) {
    LOG_ERR("FW", "size mismatch expected=%u actual=%u", static_cast<unsigned>(expected),
            static_cast<unsigned>(out.size));
    cleanup();
    return fail(out, "invalid firmware");
  }
  const size_t padLen = padEnd - pos;
  uint8_t padBuf[16];
  if (padLen == 0 || padLen > sizeof(padBuf) || !readExact(file, padBuf, padLen)) {
    cleanup();
    return fail(out, "invalid firmware");
  }
  mbedtls_sha256_update(&sha, padBuf, padLen);
  mbedtls_sha256_update(&wholeSha, padBuf, padLen);
  if (xorAccum != padBuf[padLen - 1]) {
    LOG_ERR("FW", "checksum mismatch");
    cleanup();
    return fail(out, "invalid firmware");
  }
  if (hashAppended) {
    uint8_t computed[kShaTrailer];
    uint8_t stored[kShaTrailer];
    mbedtls_sha256_finish(&sha, computed);
    if (!readExact(file, stored, kShaTrailer) || memcmp(computed, stored, kShaTrailer) != 0) {
      LOG_ERR("FW", "SHA256 mismatch");
      cleanup();
      return fail(out, "invalid firmware");
    }
    mbedtls_sha256_update(&wholeSha, stored, kShaTrailer);
  }
  if (wholeShaOut) {
    mbedtls_sha256_finish(&wholeSha, wholeShaOut);
  }
  cleanup();
  setError("invalid firmware");
  out.ok = true;
  out.error = nullptr;
  return out;
}
}  // namespace

const char* sdUpdate::lastError() { return gError; }

sdUpdate::Check sdUpdate::inspect(const char* path) { return inspectInternal(path, nullptr); }

bool sdUpdate::flash(const char* path) {
  setError("write failed");
  uint8_t expectedSha[kShaTrailer] = {};
  const Check check = inspectInternal(path, expectedSha);
  if (!check.ok) {
    LOG_ERR("FW", "Reject %s: %s", path ? path : "", check.error ? check.error : "");
    return false;
  }

  const esp_partition_t* dest = nextSlot();
  if (!dest || dest == esp_ota_get_running_partition()) {
    LOG_ERR("FW", "no next OTA slot");
    setError("write failed");
    return false;
  }

  size_t bufCap = 0;
  auto buf = allocChunkBuf(&bufCap);
  if (!buf) {
    LOG_ERR("FW", "OOM: flash buffer");
    setError("write failed");
    return false;
  }

  HalFile file;
  if (!Storage.openFileForRead("FW", path, file) || !file) {
    LOG_ERR("FW", "Reopen failed %s", path);
    setError("could not open file");
    return false;
  }

  LOG_INF("FW", "Flashing %s (%u bytes) -> %s", path, static_cast<unsigned>(check.size), dest->label);
  size_t pos = 0;
  size_t erased = 0;
  while (pos < check.size) {
    if (pos >= erased) {
      size_t eraseLen = dest->size - pos;
      if (eraseLen > kBlk) {
        eraseLen = kBlk;
      }
      eraseLen = (eraseLen + SPI_FLASH_SEC_SIZE - 1) & ~(SPI_FLASH_SEC_SIZE - 1);
      if (eraseLen > dest->size - pos) {
        eraseLen = dest->size - pos;
      }
      if (esp_partition_erase_range(dest, pos, eraseLen) != ESP_OK) {
        LOG_ERR("FW", "erase @%u failed", static_cast<unsigned>(pos));
        file.close();
        setError("write failed");
        return false;
      }
      erased = pos + eraseLen;
    }
    const size_t want = (check.size - pos > bufCap) ? bufCap : (check.size - pos);
    if (!readExact(file, buf.get(), want)) {
      LOG_ERR("FW", "Short read at %u", static_cast<unsigned>(pos));
      file.close();
      setError("could not read file");
      return false;
    }
    if (esp_partition_write(dest, pos, buf.get(), want) != ESP_OK) {
      LOG_ERR("FW", "write @%u failed", static_cast<unsigned>(pos));
      file.close();
      setError("write failed");
      return false;
    }
    pos += want;
    feedLoopWDT();
    delay(1);
  }
  file.close();

  if (!verifyFlashedPartition(dest, check.size, expectedSha, buf.get(), bufCap)) {
    setError("write failed");
    return false;
  }

  if (!switchBoot(dest)) {
    setError("write failed");
    return false;
  }
  LOG_INF("FW", "Flash ok");
  return true;
}
