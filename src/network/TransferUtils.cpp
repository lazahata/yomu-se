#include "network/TransferUtils.h"

#include <HalGPIO.h>
#include <HalStorage.h>
#include <HalTime.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_heap_caps.h>
#include <esp_rom_crc.h>
#include <lwip/sockets.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <vector>

#include "app/BookProgress.h"
#include "network/WifiManager.h"

namespace xfer {

namespace {
// FAT/exFAT LFN max is 255 UTF-16 units; sidecar temp adds ".part.meta.tmp" (14).
constexpr size_t kMaxUploadNameUnits = 241;
constexpr size_t kMaxNameUnits = 255;
constexpr size_t kMetaTmpSuffixLen = 14;
constexpr int kMaxDeleteDepth = 16;
constexpr size_t kDeleteBatch = 24;

// Counts UTF-16 code units (FAT/exFAT LFN limit is 255 UTF-16 units) and
// rejects ASCII control characters.
bool countUtf16Units(const std::string& s, size_t* unitsOut) {
  size_t units = 0;
  size_t i = 0;
  while (i < s.size()) {
    const unsigned char b = static_cast<unsigned char>(s[i]);
    if (b < 0x20 || b == 0x7F) {
      return false;
    }
    if (b < 0x80) {
      ++units;
      ++i;
    } else if ((b & 0xE0) == 0xC0) {
      if (i + 1 >= s.size() || (static_cast<unsigned char>(s[i + 1]) & 0xC0) != 0x80) {
        return false;
      }
      ++units;
      i += 2;
    } else if ((b & 0xF0) == 0xE0) {
      if (i + 2 >= s.size() || (static_cast<unsigned char>(s[i + 1]) & 0xC0) != 0x80 ||
          (static_cast<unsigned char>(s[i + 2]) & 0xC0) != 0x80) {
        return false;
      }
      ++units;
      i += 3;
    } else if ((b & 0xF8) == 0xF0) {
      if (i + 3 >= s.size() || (static_cast<unsigned char>(s[i + 1]) & 0xC0) != 0x80 ||
          (static_cast<unsigned char>(s[i + 2]) & 0xC0) != 0x80 ||
          (static_cast<unsigned char>(s[i + 3]) & 0xC0) != 0x80) {
        return false;
      }
      units += 2;
      i += 4;
    } else {
      return false;
    }
  }
  *unitsOut = units;
  return true;
}

uint32_t gf2MatrixTimes(const uint32_t* mat, uint32_t vec) {
  uint32_t sum = 0;
  while (vec) {
    if (vec & 1u) {
      sum ^= *mat;
    }
    vec >>= 1;
    ++mat;
  }
  return sum;
}

void gf2MatrixSquare(uint32_t* square, const uint32_t* mat) {
  for (int n = 0; n < 32; ++n) {
    square[n] = gf2MatrixTimes(mat, mat[n]);
  }
}
}  // namespace

void appendJsonEscaped(std::string& out, const char* s) {
  if (!s) {
    return;
  }
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
    switch (*p) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (*p < 0x20) {
          char esc[7];
          snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(*p));
          out += esc;
        } else {
          out.push_back(static_cast<char>(*p));
        }
        break;
    }
  }
}

void appendDispositionFilename(std::string& out, const char* name) {
  if (!name) {
    return;
  }
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p) {
    if (*p < 0x20 || *p == 0x7F) {
      continue;
    }
    out.push_back((*p == '"' || *p == '\\') ? '_' : static_cast<char>(*p));
  }
}

std::string joinPath(const char* dir, const char* name) {
  if (!dir || dir[0] == '\0' || (dir[0] == '/' && dir[1] == '\0')) {
    std::string out = "/";
    out += name ? name : "";
    return out;
  }
  std::string out = dir;
  if (out.back() != '/') {
    out += '/';
  }
  out += name ? name : "";
  return out;
}

std::string dirnameOf(const char* path) {
  const char* slash = strrchr(path, '/');
  if (!slash || slash == path) {
    return "/";
  }
  return std::string(path, static_cast<size_t>(slash - path));
}

const char* basenameOf(const char* path) {
  const char* slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

bool hasSuffix(const char* name, const char* suffix) {
  const size_t nameLen = strlen(name);
  const size_t suffixLen = strlen(suffix);
  return nameLen >= suffixLen && memcmp(name + nameLen - suffixLen, suffix, suffixLen) == 0;
}

bool isProtectedSegment(const char* name) {
  if (!name || name[0] == '\0') {
    return true;
  }
  // ".part"/".part.bak"/".part.meta*" are in-progress upload artifacts. Hide them
  // so a resume can finish the file without partials showing up as books.
  return name[0] == '.' || hasSuffix(name, ".part") || hasSuffix(name, ".part.bak") ||
         hasSuffix(name, ".part.meta") || hasSuffix(name, ".part.meta.tmp") ||
         hasSuffix(name, ".part.meta.bak") || strcmp(name, "System Volume Information") == 0;
}

bool isDisallowedBookExt(const char* name) {
  const char* ext = strrchr(name, '.');
  return ext && (strcasecmp(ext, ".xgf2") == 0 || strcasecmp(ext, ".xtch") == 0);
}

bool validEntryName(const std::string& name, const bool forUpload) {
  if (name.empty() || name == "." || name == "..") {
    return false;
  }
  if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) {
    return false;
  }
  if (isProtectedSegment(name.c_str())) {
    return false;
  }
  size_t units = 0;
  if (!countUtf16Units(name, &units)) {
    return false;
  }
  if (forUpload) {
    return units <= kMaxUploadNameUnits && name.size() + kMetaTmpSuffixLen < HalFile::kMaxNameBytes;
  }
  return units <= kMaxNameUnits && name.size() < HalFile::kMaxNameBytes;
}

bool normalizePath(const char* raw, std::string* out, const bool allowRoot) {
  if (!raw || !out) {
    return false;
  }
  out->clear();
  if (raw[0] == '\0') {
    if (!allowRoot) {
      return false;
    }
    *out = "/";
    return true;
  }
  std::string canonical;
  const char* p = raw;
  while (*p) {
    while (*p == '/') {
      ++p;
    }
    if (*p == '\0') {
      break;
    }
    const char* start = p;
    while (*p && *p != '/') {
      const unsigned char c = static_cast<unsigned char>(*p);
      if (c == '\\' || c < 0x20 || c == 0x7F) {
        return false;
      }
      ++p;
    }
    const std::string seg(start, static_cast<size_t>(p - start));
    if (seg == "." || seg == ".." || seg.size() >= HalFile::kMaxNameBytes || isProtectedSegment(seg.c_str())) {
      return false;
    }
    canonical.push_back('/');
    canonical += seg;
  }
  if (canonical.empty()) {
    if (!allowRoot) {
      return false;
    }
    canonical = "/";
  }
  *out = std::move(canonical);
  return true;
}

std::string partialFor(const std::string& dest) { return dest + ".part"; }
std::string backupFor(const std::string& dest) { return dest + ".part.bak"; }
std::string metaFor(const std::string& dest) { return dest + ".part.meta"; }
std::string metaTmpFor(const std::string& dest) { return dest + ".part.meta.tmp"; }
std::string metaBakFor(const std::string& dest) { return dest + ".part.meta.bak"; }

void removeUploadArtifacts(const std::string& dest) {
  Storage.remove(metaTmpFor(dest).c_str());
  Storage.remove(metaBakFor(dest).c_str());
  Storage.remove(metaFor(dest).c_str());
  Storage.remove(backupFor(dest).c_str());
  Storage.remove(partialFor(dest).c_str());
}

bool parseU64Strict(const std::string& text, uint64_t* out) {
  if (text.empty() || !out) {
    return false;
  }
  const char* s = text.c_str();
  if (!s || s[0] == '\0') {
    return false;
  }
  for (const char* p = s; *p; ++p) {
    if (*p < '0' || *p > '9') {
      return false;
    }
  }
  errno = 0;
  char* end = nullptr;
  const unsigned long long parsed = std::strtoull(s, &end, 10);
  if (errno == ERANGE || end == s || *end != '\0') {
    return false;
  }
  *out = static_cast<uint64_t>(parsed);
  return true;
}

uint32_t crc32Feed(const uint32_t residue, const uint8_t* data, const size_t len) {
  return esp_rom_crc32_le(residue ^ 0xFFFFFFFFu, data, len) ^ 0xFFFFFFFFu;
}

uint32_t crc32Combine(uint32_t crc1, const uint32_t crc2, uint64_t len2) {
  if (len2 == 0) {
    return crc1;
  }
  uint32_t even[32];
  uint32_t odd[32];
  odd[0] = 0xEDB88320u;
  uint32_t row = 1;
  for (int n = 1; n < 32; ++n) {
    odd[n] = row;
    row <<= 1;
  }
  gf2MatrixSquare(even, odd);
  gf2MatrixSquare(odd, even);
  do {
    gf2MatrixSquare(even, odd);
    if (len2 & 1ull) {
      crc1 = gf2MatrixTimes(even, crc1);
    }
    len2 >>= 1;
    if (len2 == 0) {
      break;
    }
    gf2MatrixSquare(odd, even);
    if (len2 & 1ull) {
      crc1 = gf2MatrixTimes(odd, crc1);
    }
    len2 >>= 1;
  } while (len2 != 0);
  return crc1 ^ crc2;
}

void pumpNetwork() {
  feedLoopWDT();
  yield();
}

RadioSnap radioSnap() {
  return RadioSnap{wifiManager.statusCode(), wifiManager.rssi(), gpio.isUsbConnected() ? 1 : 0,
                   static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT))};
}

int readSome(const int fd, uint8_t* data, const size_t len, const uint32_t timeoutMs) {
  if (fd < 0 || !data || len == 0) {
    return -1;
  }
  const unsigned long startMs = millis();
  for (;;) {
    pumpNetwork();
    const int n = recv(fd, data, len, 0);
    if (n > 0) {
      return n;
    }
    if (n == 0) {
      return 0;
    }
    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
      if (millis() - startMs >= timeoutMs) {
        return -1;
      }
      continue;
    }
    return -1;
  }
}

bool writeAll(const int fd, const uint8_t* data, const size_t len, const uint32_t timeoutMs) {
  if (fd < 0) {
    return false;
  }
  size_t off = 0;
  unsigned long lastProgressMs = millis();
  while (off < len) {
    pumpNetwork();
    const int n = send(fd, data + off, len - off, 0);
    if (n > 0) {
      off += static_cast<size_t>(n);
      lastProgressMs = millis();
      continue;
    }
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
      if (millis() - lastProgressMs >= timeoutMs) {
        return false;
      }
      continue;
    }
    return false;
  }
  return true;
}

void gracefulClose(const int fd, const bool drainInput) {
  if (fd < 0) {
    return;
  }
  if (drainInput) {
    // Half-close write side first so the browser sees EOF on our error response
    // before we discard any remaining unread request body (avoids TCP RST).
    (void)shutdown(fd, SHUT_WR);
    const timeval shortTv{0, 50000};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &shortTv, sizeof(shortTv));
    uint8_t discard[256];
    const unsigned long startMs = millis();
    while (millis() - startMs < 500) {
      pumpNetwork();
      const int n = recv(fd, discard, sizeof(discard), 0);
      if (n == 0) {
        break;
      }
      if (n < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
        break;
      }
    }
  }
  close(fd);
}

bool deleteDirContents(const char* path, const int depth) {
  if (depth > kMaxDeleteDepth) {
    LOG_ERR("XFER", "Delete depth limit exceeded: %s", path);
    return false;
  }
  auto name = makeUniqueNoThrow<char[]>(HalFile::kMaxNameBytes);
  if (!name) {
    LOG_ERR("XFER", "OOM: delete name");
    return false;
  }
  for (;;) {
    std::vector<std::string> files;
    std::vector<std::string> dirs;
    {
      HalFile dir = Storage.open(path);
      if (!dir || !dir.isDirectory()) {
        return false;
      }
      for (HalFile file = dir.openNextFile(); file; file = dir.openNextFile()) {
        pumpNetwork();
        if (file.getName(name.get(), HalFile::kMaxNameBytes) == 0) {
          LOG_ERR("XFER", "Unreadable name in %s", path);
          return false;
        }
        if (file.isDirectory()) {
          if (dirs.size() < kDeleteBatch) {
            dirs.emplace_back(name.get());
          }
        } else {
          files.emplace_back(name.get());
          if (files.size() >= kDeleteBatch) {
            break;
          }
        }
      }
    }
    if (files.empty() && dirs.empty()) {
      return true;
    }
    for (const auto& entry : files) {
      pumpNetwork();
      const std::string full = joinPath(path, entry.c_str());
      if (!Storage.remove(full.c_str())) {
        LOG_ERR("XFER", "Failed to remove %s", full.c_str());
        return false;
      }
      BookProgress::removeFor(full.c_str());
    }
    std::vector<std::string>().swap(files);
    if (!dirs.empty()) {
      for (const auto& entry : dirs) {
        pumpNetwork();
        const std::string full = joinPath(path, entry.c_str());
        if (!deleteDirContents(full.c_str(), depth + 1) || !Storage.rmdir(full.c_str())) {
          LOG_ERR("XFER", "Failed to remove dir %s", full.c_str());
          return false;
        }
      }
    }
  }
}

}  // namespace xfer
