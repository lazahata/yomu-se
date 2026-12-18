#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace xfer {

constexpr uint32_t kSocketPollTimeoutMs = 500;
constexpr uint32_t kChunkSocketTimeoutMs = 5000;

void appendJsonEscaped(std::string& out, const char* s);
void appendDispositionFilename(std::string& out, const char* name);

std::string joinPath(const char* dir, const char* name);
std::string dirnameOf(const char* path);
const char* basenameOf(const char* path);
bool hasSuffix(const char* name, const char* suffix);
bool isProtectedSegment(const char* name);
bool isDisallowedBookExt(const char* name);
bool validEntryName(const std::string& name, bool forUpload);
bool normalizePath(const char* raw, std::string* out, bool allowRoot);

std::string partialFor(const std::string& dest);
std::string backupFor(const std::string& dest);
std::string metaFor(const std::string& dest);
std::string metaTmpFor(const std::string& dest);
std::string metaBakFor(const std::string& dest);
void removeUploadArtifacts(const std::string& dest);

bool parseU64Strict(const std::string& text, uint64_t* out);

// CRC-32/ISO-HDLC backed by ESP32 ROM (saves 1 KB static DRAM).
// Residue starts at 0xFFFFFFFF; finalized value is crc32Finish(residue).
uint32_t crc32Feed(uint32_t residue, const uint8_t* data, size_t len);
constexpr uint32_t crc32Finish(uint32_t residue) { return residue ^ 0xFFFFFFFFu; }
uint32_t crc32Combine(uint32_t crc1, uint32_t crc2, uint64_t len2);

void pumpNetwork();

struct RadioSnap {
  int status;
  int rssi;
  int usb;
  unsigned heap;
};
RadioSnap radioSnap();

int readSome(int fd, uint8_t* data, size_t len, uint32_t timeoutMs = kChunkSocketTimeoutMs);
bool writeAll(int fd, const uint8_t* data, size_t len, uint32_t timeoutMs = kChunkSocketTimeoutMs);
void gracefulClose(int fd, bool drainInput);
bool deleteDirContents(const char* path, int depth = 0);

}  // namespace xfer
