#include "network/FileTransferServer.h"

#include <Arduino.h>
#include <ESPmDNS.h>
#include <HalGPIO.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <WebServer.h>
#include <WiFi.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

#include "core/BookCache.h"
#include "core/SdLog.h"
#include "core/Settings.h"
#include "network/html/FileManagerPage.h"

#ifndef YOMU_VERSION
#define YOMU_VERSION "dev"
#endif

namespace {
// Appends `s` to `out`, escaping quotes, backslashes, and JSON control bytes.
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
    if (*p == '"' || *p == '\\') {
      out.push_back('_');
    } else {
      out.push_back(static_cast<char>(*p));
    }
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

// Directory portion of `path` (parent folder). "/" if path has no parent.
std::string dirnameOf(const char* path) {
  const char* slash = strrchr(path, '/');
  if (!slash || slash == path) {
    return "/";
  }
  return std::string(path, static_cast<size_t>(slash - path));
}

// Final path segment (file/folder name) of `path`.
const char* basenameOf(const char* path) {
  const char* slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

bool hasSuffix(const char* name, const char* suffix) {
  const size_t nameLen = strlen(name);
  const size_t suffixLen = strlen(suffix);
  return nameLen >= suffixLen && memcmp(name + nameLen - suffixLen, suffix, suffixLen) == 0;
}

// True for a single path component that holds internal or in-progress state.
bool isProtectedSegment(const char* name) {
  if (!name || name[0] == '\0') {
    return true;
  }
  // ".part"/".part.meta"/".part.meta.tmp" are an in-progress upload. Hide them
  // so a resume can finish the file without the partial showing up as a book.
  return name[0] == '.' || hasSuffix(name, ".part") || hasSuffix(name, ".part.meta") ||
         hasSuffix(name, ".part.meta.tmp") || strcmp(name, "System Volume Information") == 0;
}

bool isDisallowedBookExt(const char* name) {
  const char* ext = strrchr(name, '.');
  return ext && (strcasecmp(ext, ".xgf2") == 0 || strcasecmp(ext, ".xtch") == 0);
}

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

// FAT/exFAT LFN max is 255 UTF-16 units; sidecar temp adds ".part.meta.tmp" (14).
constexpr size_t kMaxUploadNameUnits = 241;
constexpr size_t kMaxNameUnits = 255;
constexpr size_t kMetaTmpSuffixLen = 14;

bool validEntryName(const std::string& name, bool forUpload) {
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

// Normalizes `raw` to canonical "/a/b" (or "/" when `allowRoot`). Rejects
// backslashes, control bytes, ".", "..", and any protected ancestor/leaf
// component (such as "/.yomu" or "//" when root is disallowed).
bool normalizePath(const char* raw, std::string* out, bool allowRoot) {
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
std::string metaFor(const std::string& dest) { return dest + ".part.meta"; }
std::string metaTmpFor(const std::string& dest) { return dest + ".part.meta.tmp"; }

// Strict base-10 unsigned integer parser. Rejects empty strings, whitespace,
// signs, non-digits, and uint64_t overflow so malformed/missing headers can
// never silently parse as 0 or wrap around.
bool parseU64Strict(const String& text, uint64_t* out) {
  if (text.isEmpty() || !out) {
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

// Per-read socket timeout inside NetworkClient::readBytes(). That timer starts
// fresh *after* chunkWrite() returns, so SD write duration does not eat into
// it. Keep it short (5s): Parsing.cpp can hit two timeouts back-to-back on a
// partial buffer read, so 30s previously caused 60-second dead hangs whenever
// a TCP stream stalled.
constexpr uint32_t kChunkSocketTimeoutMs = 5000;
// Mirror progress to the sidecar this often. A power loss costs at most this
// much re-send; the cost is one tiny file rewrite per stride.
constexpr uint64_t kMetaStride = 1024ull * 1024;
// Sanity cap on a declared body. Independent of what we advertise, since a
// client is free to send less.
constexpr uint64_t kMaxChunkBytes = 4ull * 1024 * 1024;
constexpr uint32_t kWriteErrorRetryMs = 350;
constexpr uint32_t kRecoveryRetryMs = 700;
const char kChunkUri[] = "/api/upload/chunk";

// CRC-32/ISO-HDLC (the zlib / PNG polynomial). Residue starts at 0xFFFFFFFF
// and the finished value is residue ^ 0xFFFFFFFF. "123456789" -> 0xCBF43926.
const uint32_t* crc32Table() {
  static uint32_t table[256];
  static bool ready = false;
  if (!ready) {
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int bit = 0; bit < 8; ++bit) {
        c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      }
      table[i] = c;
    }
    ready = true;
  }
  return table;
}

uint32_t crc32Feed(uint32_t crc, const uint8_t* data, size_t len) {
  const uint32_t* table = crc32Table();
  for (size_t i = 0; i < len; ++i) {
    crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
  }
  return crc;
}

uint32_t crc32Finish(uint32_t crc) { return crc ^ 0xFFFFFFFFu; }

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

// Combines finalized CRCs of A and B (of length len2) into CRC(A || B).
uint32_t crc32Combine(uint32_t crc1, uint32_t crc2, uint64_t len2) {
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

constexpr size_t kMaxListEntries = 256;

void pumpNetwork() {
  feedLoopWDT();
  yield();
}

// Milestone and error lines only. isUsbConnected() is I2C on the X3.
struct RadioSnap {
  int status;
  int rssi;
  int usb;
  unsigned heap;
};

RadioSnap radioSnap() {
  return RadioSnap{static_cast<int>(WiFi.status()), WiFi.RSSI(), gpio.isUsbConnected() ? 1 : 0,
                   static_cast<unsigned>(ESP.getFreeHeap())};
}

// NetworkClient::write() retries internally, then returns a short count.
// Ignoring that count shifts the rest of the body and the browser reports a
// failed download. A 0 return already burned that retry budget, so stop.
bool writeAll(NetworkClient& client, const uint8_t* data, size_t len) {
  size_t off = 0;
  while (off < len) {
    if (!client.connected()) {
      return false;
    }
    const size_t n = client.write(data + off, len - off);
    if (n == 0) {
      return false;
    }
    off += n;
    pumpNetwork();
  }
  return true;
}

// Removes directory contents (including hidden files the file list hides), then
// the caller rmdirs `path`. Deletes in bounded batches so large directories
// never OOM-abort on the PSRAM-less X3, and caps recursion depth.
constexpr int kMaxDeleteDepth = 16;
constexpr size_t kDeleteBatch = 24;

bool deleteDirContents(const char* path, int depth = 0) {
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
      BookCache::removeFor(full.c_str());
    }
    // Release file names before recursing into subdirectories.
    std::vector<std::string>().swap(files);
    if (!dirs.empty()) {
      // Only recurse once no more files were queued in this pass, keeping
      // peak memory low.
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
}  // namespace

class FileTransferServer::ChunkHandler : public RequestHandler {
  FileTransferServer& owner;

 public:
  explicit ChunkHandler(FileTransferServer& owner) : owner(owner) {}

  bool canHandle(WebServer& /*server*/, HTTPMethod method, const String& uri) override {
    return method == HTTP_POST && uri == kChunkUri;
  }
  bool canRaw(WebServer& server, const String& uri) override {
    return server.method() == HTTP_POST && uri == kChunkUri;
  }

  void raw(WebServer& /*server*/, const String& /*uri*/, HTTPRaw& raw) override {
    switch (raw.status) {
      case RAW_START:
        owner.chunkStart();
        break;
      case RAW_WRITE:
        owner.chunkWrite(raw.buf, raw.currentSize);
        break;
      case RAW_END:
        owner.chunkEnd();
        break;
      case RAW_ABORTED:
        owner.chunkAbort();
        break;
    }
  }

  bool handle(WebServer& /*server*/, HTTPMethod /*method*/, const String& /*uri*/) override {
    owner.sendChunkResponse();
    return true;
  }
};

FileTransferServer::FileTransferServer() = default;
FileTransferServer::~FileTransferServer() { stop(); }

bool FileTransferServer::begin() {
  server = makeUniqueNoThrow<WebServer>(80);
  if (!server) {
    LOG_ERR("XFER", "OOM: WebServer");
    return false;
  }

  // Query-string args aren't parsed for raw-body requests, so a chunk's
  // session id, offset, and checksum travel as headers. Body size is clientContentLength().
  static const char* kCollectedHeaders[] = {"X-Up-Offset", "X-Up-Crc", "X-Up-Id"};
  server->collectHeaders(kCollectedHeaders, 3);

  chunkHandler = new (std::nothrow) ChunkHandler(*this);
  if (!chunkHandler) {
    LOG_ERR("XFER", "OOM: chunk handler");
    server.reset();
    return false;
  }
  server->addHandler(chunkHandler);

  server->on("/", HTTP_GET, [this]() { handleRoot(); });
  server->on("/api/status", HTTP_GET, [this]() { handleStatus(); });
  server->on("/api/timezone", HTTP_POST, [this]() { handleTimezone(); });
  server->on("/api/files", HTTP_GET, [this]() { handleFileList(); });
  server->on("/api/upload/begin", HTTP_POST, [this]() { handleUploadBegin(); });
  server->on("/api/upload/commit", HTTP_POST, [this]() { handleUploadCommit(); });
  server->on("/api/upload/cancel", HTTP_POST, [this]() { handleUploadCancel(); });
  server->on("/download", HTTP_GET, [this]() { handleDownload(); });
  server->on("/mkdir", HTTP_POST, [this]() { handleMkdir(); });
  server->on("/rename", HTTP_POST, [this]() { handleRename(); });
  server->on("/move", HTTP_POST, [this]() { handleMove(); });
  server->on("/delete", HTTP_POST, [this]() { handleDelete(); });
  server->onNotFound([this]() { handleNotFound(); });

  pacer.begin();
  server->begin();
  running = true;

  mdnsHostname = gpio.shortName();
  mdnsStarted = MDNS.begin(mdnsHostname.c_str());
  const RadioSnap radio = radioSnap();
  if (mdnsStarted) {
    MDNS.addService("http", "tcp", 80);
    LOG_INF("XFER", "Server started on port 80, mdns=%s.local freeHeap=%u maxAlloc=%u wifi=%d rssi=%d usb=%d",
            mdnsHostname.c_str(), radio.heap, static_cast<unsigned>(ESP.getMaxAllocHeap()), radio.status, radio.rssi,
            radio.usb);
  } else {
    LOG_ERR("XFER", "mDNS failed to start");
    mdnsHostname.clear();
    LOG_INF("XFER", "Server started on port 80, freeHeap=%u maxAlloc=%u wifi=%d rssi=%d usb=%d", radio.heap,
            static_cast<unsigned>(ESP.getMaxAllocHeap()), radio.status, radio.rssi, radio.usb);
  }
  return true;
}

void FileTransferServer::stop() {
  sdlog::setDeferred(false);
  // Keep `.part` and the sidecar. Unlike the old whole-file POST, an
  // interrupted transfer is resumable across screen exits and reboots:
  // the next begin() for the same file picks up where this one stopped.
  closeUpload();
  pacer.stop();
  if (mdnsStarted) {
    MDNS.end();
    mdnsStarted = false;
    mdnsHostname.clear();
  }
  if (server) {
    // ~WebServer() deletes every handler registered via addHandler(),
    // including chunkHandler, so just drop our (non-owning) pointer.
    server->stop();
    server.reset();
  }
  chunkHandler = nullptr;
  running = false;
  LOG_INF("XFER", "Server stopped");
}

void FileTransferServer::handleClient() {
  if (server) {
    server->handleClient();
  }
}

void FileTransferServer::handleRoot() const {
  server->sendHeader("Cache-Control", "no-store");
  server->send_P(200, "text/html", FILE_MANAGER_PAGE);
}

void FileTransferServer::handleStatus() const {
  std::string json;
  json.reserve(256);
  json += "{\"version\":\"";
  appendJsonEscaped(json, YOMU_VERSION);
  json += "\",\"ip\":\"";
  appendJsonEscaped(json, WiFi.localIP().toString().c_str());
  json += "\",\"ssid\":\"";
  appendJsonEscaped(json, WiFi.SSID().c_str());
  json += "\",\"freeHeap\":";
  json += std::to_string(static_cast<unsigned long>(ESP.getFreeHeap()));
  json += ",\"uptime\":";
  json += std::to_string(static_cast<unsigned long>(millis() / 1000));
  json += ",\"utcOffsetQ\":";
  json += std::to_string(static_cast<unsigned>(settings.clockUtcOffsetQ));
  json += "}";
  server->sendHeader("Cache-Control", "no-store");
  server->send(200, "application/json", json.c_str());
}

void FileTransferServer::handleTimezone() {
  uint64_t parsed = 0;
  if (!server->hasArg("offsetQ") || !parseU64Strict(server->arg("offsetQ"), &parsed) || parsed > 104) {
    server->send(400, "text/plain", "offsetQ must be 0–104 (UTC−12 to UTC+14, 15 min steps)");
    return;
  }
  const uint8_t prevQ = settings.clockUtcOffsetQ;
  const uint8_t prevSynced = settings.clockHasBeenSynced;
  settings.clockUtcOffsetQ = static_cast<uint8_t>(parsed);
  // Manual choice wins over the one-shot HTTP timezone lookup.
  if (!settings.clockHasBeenSynced) {
    settings.clockHasBeenSynced = 1;
  }
  if (!settings.save()) {
    settings.clockUtcOffsetQ = prevQ;
    settings.clockHasBeenSynced = prevSynced;
    server->send(500, "text/plain", "Could not save timezone");
    return;
  }
  LOG_INF("XFER", "Timezone set to q=%u", static_cast<unsigned>(parsed));
  server->send(200, "text/plain", "OK");
}

void FileTransferServer::handleFileList() const {
  std::string path;
  const String rawArg = server->hasArg("path") ? server->arg("path") : String("/");
  if (!normalizePath(rawArg.c_str(), &path, true)) {
    server->send(403, "application/json", "{\"error\":\"Protected path\"}");
    return;
  }

  HalFile dir = Storage.open(path.c_str());
  if (!dir || !dir.isDirectory()) {
    server->send(404, "application/json", "[]");
    return;
  }

  auto name = makeUniqueNoThrow<char[]>(HalFile::kMaxNameBytes);
  if (!name) {
    LOG_ERR("XFER", "OOM: file list name");
    server->send(500, "application/json", "{\"error\":\"Out of memory\"}");
    return;
  }

  // Stream the JSON array in small chunks so a 256-entry directory never
  // allocates two 20-40 KB buffers at once on the PSRAM-less X3.
  server->sendHeader("Cache-Control", "no-store");
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");

  std::string out;
  out.reserve(1024);
  out.push_back('[');
  bool first = true;
  size_t listed = 0;
  for (HalFile file = dir.openNextFile(); file; file = dir.openNextFile()) {
    pumpNetwork();
    if (listed >= kMaxListEntries) {
      break;
    }
    if (file.getName(name.get(), HalFile::kMaxNameBytes) == 0) {
      LOG_ERR("XFER", "Skipping file with unreadable name");
      continue;
    }
    if (isProtectedSegment(name.get())) {
      continue;
    }
    if (!first) {
      out.push_back(',');
    }
    first = false;
    ++listed;
    const bool isDir = file.isDirectory();
    out += "{\"name\":\"";
    appendJsonEscaped(out, name.get());
    out += "\",\"size\":";
    out += std::to_string(isDir ? 0ull : file.fileSize64());
    out += ",\"isDirectory\":";
    out += isDir ? "true" : "false";
    out += "}";
    if (out.size() >= 512) {
      server->sendContent(out.c_str());
      out.clear();
    }
  }
  out.push_back(']');
  server->sendContent(out.c_str());
  server->sendContent("");
}

void FileTransferServer::handleDownload() const {
  if (!server->hasArg("path")) {
    server->send(400, "text/plain", "Missing path");
    return;
  }
  std::string path;
  if (!normalizePath(server->arg("path").c_str(), &path, false)) {
    server->send(403, "text/plain", "Protected file");
    return;
  }

  HalFile file;
  if (!Storage.openFileForRead("XFER", path.c_str(), file) || file.isDirectory()) {
    server->send(404, "text/plain", "File not found");
    return;
  }

  // Reads don't busy-wait the way writes do, so this is sized for throughput
  // rather than for how long it blocks the loop.
  constexpr size_t kChunkSize = 4096;
  auto buffer = makeUniqueNoThrow<uint8_t[]>(kChunkSize);
  if (!buffer) {
    LOG_ERR("XFER", "OOM: download buffer");
    server->send(500, "text/plain", "Out of memory");
    return;
  }

  const uint64_t bytes = file.validLength();
  if (bytes > SIZE_MAX) {
    server->send(500, "text/plain", "File too large");
    return;
  }

  std::string header = "attachment; filename=\"";
  appendDispositionFilename(header, basenameOf(path.c_str()));
  header += '"';
  server->sendHeader("Content-Disposition", header.c_str());
  server->sendHeader("Cache-Control", "no-store");
  server->setContentLength(static_cast<size_t>(bytes));
  server->send(200, "application/octet-stream", "");
  server->client().setNoDelay(true);
  server->client().setTimeout(kChunkSocketTimeoutMs);

  uint64_t sent = 0;
  while (sent < bytes) {
    const uint64_t left = bytes - sent;
    const size_t want = left < kChunkSize ? static_cast<size_t>(left) : kChunkSize;
    const int n = file.read(buffer.get(), want);
    if (n <= 0 || static_cast<size_t>(n) > want) {
      LOG_ERR("XFER", "Download read failed: %s at %llu", path.c_str(), static_cast<unsigned long long>(sent));
      break;
    }
    if (!writeAll(server->client(), buffer.get(), static_cast<size_t>(n))) {
      const RadioSnap radio = radioSnap();
      LOG_ERR("XFER", "Download stalled: %s wifi=%d rssi=%d usb=%d heap=%u", path.c_str(), radio.status, radio.rssi,
              radio.usb, radio.heap);
      break;
    }
    sent += static_cast<uint64_t>(n);
  }
  if (sent != bytes) {
    LOG_ERR("XFER", "Download short: %s sent %llu of %llu", path.c_str(), static_cast<unsigned long long>(sent),
            static_cast<unsigned long long>(bytes));
  }
}

std::string FileTransferServer::progressJson(const char* error, const uint32_t retryMs) const {
  const WritePacer::Profile& prof = pacer.profile();
  std::string out = "{\"id\":";
  out += std::to_string(upload.id);
  out += ",\"received\":";
  out += std::to_string(upload.received);
  out += ",\"size\":";
  out += std::to_string(upload.size);
  out += ",\"chunk\":";
  out += std::to_string(prof.initChunk);
  out += ",\"chunkMax\":";
  out += std::to_string(prof.maxChunk);
  out += ",\"level\":";
  out += std::to_string(static_cast<unsigned>(pacer.level() + 1));
  out += ",\"levels\":";
  out += std::to_string(static_cast<unsigned>(pacer.levelCount()));
  out += ",\"paceMs\":";
  out += std::to_string(static_cast<unsigned>(pacer.responsePaceMs()));
  if (retryMs > 0) {
    out += ",\"retryMs\":";
    out += std::to_string(retryMs);
  }
  if (error) {
    out += ",\"error\":\"";
    appendJsonEscaped(out, error);
    out += "\"";
  }
  out += "}";
  return out;
}

bool FileTransferServer::conflictsWithActiveUpload(const std::string& normPath) const {
  if (!upload.active || upload.destPath.empty()) {
    return false;
  }
  if (normPath == "/" || normPath == upload.destPath) {
    return true;
  }
  return upload.destPath.size() > normPath.size() &&
         upload.destPath.compare(0, normPath.size(), normPath) == 0 && upload.destPath[normPath.size()] == '/';
}

void FileTransferServer::resetUpload() {
  upload.file = HalFile();
  upload.destPath.clear();
  upload.partialPath.clear();
  upload.metaPath.clear();
  upload.active = false;
  upload.id = 0;
  upload.size = 0;
  upload.crc = 0;
  upload.received = 0;
  upload.residue = 0xFFFFFFFFu;
  upload.metaReceived = 0;
}

void FileTransferServer::closeUpload() {
  if (!upload.active) {
    resetUpload();
    return;
  }
  if (upload.file && !upload.file.sync()) {
    LOG_ERR("XFER", "Sync failed %s", upload.partialPath.c_str());
  }
  // After the sync, so the sidecar never claims more than the card holds.
  writeMeta();
  if (upload.file) {
    upload.file.close();
  }
  LOG_INF("XFER", "Upload paused: %s at %llu of %llu", upload.destPath.c_str(),
          static_cast<unsigned long long>(upload.received), static_cast<unsigned long long>(upload.size));
  resetUpload();
}

void FileTransferServer::discardUpload() {
  if (upload.file) {
    upload.file.close();
    upload.file = HalFile();
  }
  if (!upload.partialPath.empty()) {
    Storage.remove(metaTmpFor(upload.destPath).c_str());
    Storage.remove(upload.metaPath.c_str());
    Storage.remove(upload.partialPath.c_str());
  }
  resetUpload();
}

bool FileTransferServer::readMeta(uint64_t* received, uint32_t* residue) const {
  char buf[192];
  if (Storage.readFileToBuffer(upload.metaPath.c_str(), buf, sizeof(buf)) == 0) {
    return false;
  }
  int version = 0;
  unsigned long long storedSize = 0;
  unsigned long long storedReceived = 0;
  unsigned long storedCrc = 0;
  unsigned long storedResidue = 0;
  if (sscanf(buf, "yomu-upload %d %llu %lx %llu %lx", &version, &storedSize, &storedCrc, &storedReceived,
             &storedResidue) != 5) {
    return false;
  }
  // A sidecar describing different bytes belongs to an abandoned transfer of
  // another file under this name, so its partial cannot be appended to.
  if (version != 1 || storedSize != upload.size || static_cast<uint32_t>(storedCrc) != upload.crc ||
      storedReceived > upload.size) {
    return false;
  }
  *received = storedReceived;
  *residue = static_cast<uint32_t>(storedResidue);
  return true;
}

bool FileTransferServer::writeMeta() {
  if (!upload.active || upload.metaPath.empty()) {
    return false;
  }
  char line[160];
  const int n = snprintf(line, sizeof(line), "yomu-upload 1 %llu %08lx %llu %08lx\n",
                         static_cast<unsigned long long>(upload.size), static_cast<unsigned long>(upload.crc),
                         static_cast<unsigned long long>(upload.received), static_cast<unsigned long>(upload.residue));
  if (n <= 0 || static_cast<size_t>(n) >= sizeof(line)) {
    return false;
  }
  const std::string tmpPath = metaTmpFor(upload.destPath);
  HalFile tmp = Storage.open(tmpPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!tmp) {
    LOG_ERR("XFER", "Failed to open %s", tmpPath.c_str());
    return false;
  }
  const bool wrote = tmp.write(line, static_cast<size_t>(n)) == static_cast<size_t>(n) && tmp.sync() && tmp.close();
  tmp = HalFile();
  if (!wrote) {
    Storage.remove(tmpPath.c_str());
    LOG_ERR("XFER", "Failed to write %s", tmpPath.c_str());
    return false;
  }
  Storage.remove(upload.metaPath.c_str());
  if (!Storage.rename(tmpPath.c_str(), upload.metaPath.c_str())) {
    Storage.remove(tmpPath.c_str());
    LOG_ERR("XFER", "Failed to replace %s", upload.metaPath.c_str());
    return false;
  }
  upload.metaReceived = upload.received;
  return true;
}

FileTransferServer::VerifyResult FileTransferServer::verifyPartialOnCard(const bool sendKeepAlive) {
  const uint64_t allocated = upload.file.fileSize64();
  const uint64_t valid = upload.file.validLength();
  if (allocated != upload.size || valid != upload.size) {
    LOG_ERR("XFER", "Card length mismatch %s size=%llu valid=%llu want=%llu", upload.partialPath.c_str(),
            static_cast<unsigned long long>(allocated), static_cast<unsigned long long>(valid),
            static_cast<unsigned long long>(upload.size));
    return VerifyResult::Mismatch;
  }
  if (!upload.file.seek64(0)) {
    LOG_ERR("XFER", "Verify seek failed %s", upload.partialPath.c_str());
    return VerifyResult::IoError;
  }
  size_t bufCap = 4096;
  auto buf = makeUniqueNoThrow<uint8_t[]>(bufCap);
  if (!buf) {
    bufCap = 1024;
    buf = makeUniqueNoThrow<uint8_t[]>(bufCap);
  }
  if (!buf) {
    LOG_ERR("XFER", "OOM: verify buffer");
    return VerifyResult::IoError;
  }
  uint32_t cardCrc = 0xFFFFFFFFu;
  uint64_t pos = 0;
  uint64_t nextKeepAlive = 1024ull * 1024;
  while (pos < upload.size) {
    const uint64_t left = upload.size - pos;
    const size_t want = left < bufCap ? static_cast<size_t>(left) : bufCap;
    int got = -1;
    for (int attempt = 0; attempt < 3; ++attempt) {
      if (attempt > 0) {
        delay(15 * attempt);
        pumpNetwork();
        if (!upload.file.seek64(pos)) {
          break;
        }
      }
      got = upload.file.read(buf.get(), want);
      if (got > 0 && static_cast<size_t>(got) <= want) {
        break;
      }
      got = -1;
    }
    if (got <= 0) {
      LOG_ERR("XFER", "Verify read failed %s at %llu", upload.partialPath.c_str(),
              static_cast<unsigned long long>(pos));
      return VerifyResult::IoError;
    }
    cardCrc = crc32Feed(cardCrc, buf.get(), static_cast<size_t>(got));
    pos += static_cast<uint64_t>(got);
    if (sendKeepAlive && pos >= nextKeepAlive) {
      server->sendContent(" ");
      nextKeepAlive = pos + (1024ull * 1024);
    }
    pumpNetwork();
  }
  const uint32_t finished = crc32Finish(cardCrc);
  if (finished != upload.crc) {
    LOG_ERR("XFER", "Card verify CRC mismatch %s got=%08lx want=%08lx", upload.destPath.c_str(),
            static_cast<unsigned long>(finished), static_cast<unsigned long>(upload.crc));
    return VerifyResult::Mismatch;
  }
  return VerifyResult::Ok;
}

bool FileTransferServer::publishPartial() {
  if (upload.partialPath.empty() || upload.destPath.empty()) {
    return false;
  }
  if (Storage.exists(upload.destPath.c_str())) {
    BookCache::removeFor(upload.destPath.c_str());
    if (!Storage.remove(upload.destPath.c_str())) {
      LOG_ERR("XFER", "Failed to replace %s", upload.destPath.c_str());
      return false;
    }
  }
  if (!Storage.rename(upload.partialPath.c_str(), upload.destPath.c_str())) {
    LOG_ERR("XFER", "Failed to publish %s", upload.destPath.c_str());
    return false;
  }
  BookCache::removeFor(upload.destPath.c_str());
  return true;
}

bool FileTransferServer::openUpload(const std::string& dest, uint64_t size, uint32_t crc) {
  // Any session for another file keeps its partial, so the page can come
  // back and resume that one later.
  closeUpload();
  upload.destPath = dest;
  upload.partialPath = partialFor(dest);
  upload.metaPath = metaFor(dest);
  upload.size = size;
  upload.crc = crc;
  upload.id = nextUploadId++;
  if (nextUploadId == 0) {
    nextUploadId = 1;
  }

  uint64_t received = 0;
  uint32_t residue = 0xFFFFFFFFu;
  if (readMeta(&received, &residue)) {
    HalFile file = Storage.open(upload.partialPath.c_str(), O_RDWR);
    // Seek, don't truncate: the sidecar's `received` is authoritative and
    // commit refuses anything short of `size`, so a torn tail is simply
    // overwritten. Truncating here would free the preallocated extent below
    // and put the rest of the transfer back on per-cluster FAT updates.
    if (file && !file.isDirectory() && file.validLength() >= received && file.seek64(received)) {
      upload.file = std::move(file);
      upload.received = received;
      upload.residue = residue;
      upload.metaReceived = received;
      upload.active = true;
      const RadioSnap radio = radioSnap();
      LOG_INF("XFER", "Resume %s at %llu of %llu id=%lu wifi=%d rssi=%d usb=%d heap=%u", dest.c_str(),
              static_cast<unsigned long long>(received), static_cast<unsigned long long>(size),
              static_cast<unsigned long>(upload.id), radio.status, radio.rssi, radio.usb, radio.heap);
      return true;
    }
    LOG_ERR("XFER", "Unusable partial for %s, starting over", dest.c_str());
  }

  Storage.remove(metaTmpFor(dest).c_str());
  Storage.remove(upload.metaPath.c_str());
  Storage.remove(upload.partialPath.c_str());
  upload.file = Storage.open(upload.partialPath.c_str(), O_RDWR | O_CREAT | O_TRUNC);
  if (!upload.file) {
    LOG_ERR("XFER", "Failed to create %s", upload.partialPath.c_str());
    resetUpload();
    return false;
  }
  upload.received = 0;
  upload.residue = 0xFFFFFFFFu;
  upload.metaReceived = 0;
  upload.active = true;
  // Reserve the whole file as one extent so the writes below never stop to
  // chase the FAT: this card formats with 8KB clusters, so a 48MB book would
  // otherwise cost ~6000 read-modify-write cluster allocations interleaved
  // with the data. Needs a contiguous free run, so treat failure as normal and
  // fall back to growing the file. commit truncates the unused tail away.
  pumpNetwork();
  if (!upload.file.preAllocate(size)) {
    LOG_INF("XFER", "No contiguous extent for %llu bytes, growing instead",
            static_cast<unsigned long long>(size));
  }
  pumpNetwork();
  writeMeta();
  const RadioSnap radio = radioSnap();
  LOG_INF("XFER", "Upload %s size=%llu crc=%08lx id=%lu wifi=%d rssi=%d usb=%d heap=%u", dest.c_str(),
          static_cast<unsigned long long>(size), static_cast<unsigned long>(crc),
          static_cast<unsigned long>(upload.id), radio.status, radio.rssi, radio.usb, radio.heap);
  return true;
}

void FileTransferServer::handleUploadBegin() {
  server->sendHeader("Cache-Control", "no-store");
  if (!Storage.ready()) {
    pacer.requestRecovery();
  }
  if (pacer.needsBusAction()) {
    applyPendingPacerAction();
  }
  std::string dir;
  const String rawDir = server->hasArg("path") ? server->arg("path") : String("/");
  if (!normalizePath(rawDir.c_str(), &dir, true)) {
    LOG_ERR("XFER", "Rejected upload dir");
    server->send(403, "application/json", "{\"error\":\"Protected folder\"}");
    return;
  }
  const std::string name = server->hasArg("name") ? server->arg("name").c_str() : "";
  if (!validEntryName(name, true)) {
    LOG_ERR("XFER", "Rejected upload name");
    server->send(400, "application/json", "{\"error\":\"Invalid file name\"}");
    return;
  }
  if (isDisallowedBookExt(name.c_str())) {
    LOG_ERR("XFER", "Rejected disallowed upload ext");
    server->send(400, "application/json", "{\"error\":\"File type not allowed\"}");
    return;
  }
  uint64_t size = 0;
  if (!server->hasArg("size") || !parseU64Strict(server->arg("size"), &size) || size == 0) {
    server->send(400, "application/json", "{\"error\":\"Bad size\"}");
    return;
  }
  uint64_t crc = 0;
  if (!server->hasArg("crc") || !parseU64Strict(server->arg("crc"), &crc) || crc > 0xFFFFFFFFull) {
    server->send(400, "application/json", "{\"error\":\"Bad crc\"}");
    return;
  }

  const std::string dest = joinPath(dir.c_str(), name.c_str());
  // Refuse overwriting an existing directory before creating a partial.
  {
    HalFile existing = Storage.open(dest.c_str());
    if (existing && existing.isDirectory()) {
      server->send(409, "application/json", "{\"error\":\"A folder with that name exists\"}");
      return;
    }
  }
  // Idempotent: the page calls this to start and again to resync after a
  // dropped connection. Re-opening the same file would cost a close/open
  // round trip on the card for nothing.
  if (upload.active && upload.file && upload.destPath == dest && upload.size == size &&
      upload.crc == static_cast<uint32_t>(crc)) {
    server->send(200, "application/json", progressJson(nullptr).c_str());
    return;
  }
  if (!openUpload(dest, size, static_cast<uint32_t>(crc))) {
    server->send(500, "application/json", "{\"error\":\"Could not open file on card\"}");
    return;
  }
  server->send(200, "application/json", progressJson(nullptr).c_str());
}

void FileTransferServer::handleUploadCommit() {
  server->sendHeader("Cache-Control", "no-store");
  uint64_t reqId = 0;
  if (server->hasArg("id") && !server->arg("id").isEmpty()) {
    if (!parseU64Strict(server->arg("id"), &reqId) || reqId > 0xFFFFFFFFull) {
      server->send(400, "application/json", "{\"error\":\"Bad upload id\"}");
      return;
    }
  }
  // Idempotent commit: if the previous commit published the file and only the
  // 200 reply was lost over Wi-Fi, report success on retry.
  if (reqId != 0 && reqId == lastCommittedId && !upload.active) {
    std::string body = "{\"ok\":true,\"name\":\"";
    appendJsonEscaped(body, lastCommittedName.c_str());
    body += "\"}";
    server->send(200, "application/json", body.c_str());
    return;
  }
  if (!upload.active || !upload.file) {
    resetUpload();
    server->send(409, "application/json", progressJson("no upload in progress").c_str());
    return;
  }
  if (reqId != 0 && reqId != upload.id) {
    server->send(409, "application/json", progressJson("upload superseded").c_str());
    return;
  }
  if (upload.received != upload.size) {
    server->send(409, "application/json", progressJson("incomplete").c_str());
    return;
  }
  const uint32_t stored = crc32Finish(upload.residue);
  if (stored != upload.crc) {
    LOG_ERR("XFER", "Checksum mismatch %s got=%08lx want=%08lx", upload.destPath.c_str(),
            static_cast<unsigned long>(stored), static_cast<unsigned long>(upload.crc));
    discardUpload();
    server->send(422, "application/json", "{\"error\":\"checksum mismatch\"}");
    return;
  }
  // Drop whatever preAllocate reserved past the real end and flush before
  // verifying the bytes on the card.
  if (!upload.file.truncate(upload.size) || !upload.file.sync()) {
    LOG_ERR("XFER", "Failed to finalize %s", upload.partialPath.c_str());
    closeUpload();
    server->send(500, "application/json", progressJson("could not finalize file").c_str());
    return;
  }
  // Stream a chunked 200 JSON reply while reading back the SD card so large
  // books (20-50 MB) emit periodic whitespace and never hit browser/OS idle
  // HTTP timeouts during verification.
  sdlog::setDeferred(true);
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");

  auto finishChunked = [&](const std::string& json) {
    server->sendContent(json.c_str());
    server->sendContent("");
    sdlog::setDeferred(false);
  };

  const VerifyResult verified = verifyPartialOnCard(true);
  if (verified == VerifyResult::Mismatch) {
    discardUpload();
    finishChunked("{\"ok\":false,\"error\":\"checksum mismatch\"}");
    return;
  }
  if (verified == VerifyResult::IoError) {
    closeUpload();
    finishChunked("{\"ok\":false,\"error\":\"could not verify file on card\"}");
    return;
  }
  if (!upload.file.close()) {
    LOG_ERR("XFER", "Failed to close %s", upload.partialPath.c_str());
    resetUpload();
    finishChunked("{\"ok\":false,\"error\":\"could not close file\"}");
    return;
  }
  upload.file = HalFile();
  const std::string dest = upload.destPath;
  const uint64_t bytes = upload.received;
  const uint32_t committedId = upload.id;
  if (!publishPartial()) {
    // Keep `.part` and `.part.meta` on disk, but clear the in-memory session so
    // `upload.active` is never left true with a closed HalFile.
    resetUpload();
    finishChunked("{\"ok\":false,\"error\":\"could not store file\"}");
    return;
  }
  Storage.remove(metaTmpFor(dest).c_str());
  Storage.remove(upload.metaPath.c_str());
  lastCommittedId = committedId;
  lastCommittedName = basenameOf(dest.c_str());
  resetUpload();
  LOG_INF("XFER", "Stored %s (%llu bytes, crc=%08lx)", dest.c_str(), static_cast<unsigned long long>(bytes),
          static_cast<unsigned long>(stored));
  std::string body = "{\"ok\":true,\"name\":\"";
  appendJsonEscaped(body, lastCommittedName.c_str());
  body += "\"}";
  finishChunked(body);
  if (pacer.needsSave()) {
    applyPendingPacerAction();
  }
  sdlog::flush();
}

void FileTransferServer::handleUploadCancel() {
  server->sendHeader("Cache-Control", "no-store");
  uint64_t reqId = 0;
  if (server->hasArg("id") && !server->arg("id").isEmpty()) {
    if (!parseU64Strict(server->arg("id"), &reqId) || reqId > 0xFFFFFFFFull) {
      server->send(400, "application/json", "{\"error\":\"Bad upload id\"}");
      return;
    }
  }
  if (upload.active) {
    if (reqId != 0 && reqId != upload.id) {
      // Stale cancel from an earlier attempt must not wipe a newly started upload.
      server->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    LOG_INF("XFER", "Upload canceled: %s at %llu", upload.destPath.c_str(),
            static_cast<unsigned long long>(upload.received));
    discardUpload();
    server->send(200, "application/json", "{\"ok\":true}");
    return;
  }
  // No session: still clear a partial left by an earlier run, so cancelling
  // from a reloaded page removes it instead of orphaning it on the card.
  std::string dir;
  const String rawDir = server->hasArg("path") ? server->arg("path") : String("/");
  const std::string name = server->hasArg("name") ? server->arg("name").c_str() : "";
  if (normalizePath(rawDir.c_str(), &dir, true) && validEntryName(name, true)) {
    const std::string dest = joinPath(dir.c_str(), name.c_str());
    Storage.remove(metaTmpFor(dest).c_str());
    Storage.remove(metaFor(dest).c_str());
    Storage.remove(partialFor(dest).c_str());
  }
  server->send(200, "application/json", "{\"ok\":true}");
}

void FileTransferServer::failChunk(int status, const char* error, const uint32_t retryMs) {
  chunk.accepting = false;
  chunk.status = status;
  chunk.body = progressJson(error, retryMs);
}

void FileTransferServer::rollbackChunk() {
  chunk.accepting = false;
  if (!upload.active || !upload.file) {
    return;
  }
  if (upload.file.seek64(upload.received)) {
    return;
  }
  // Leave `.part` and `.part.meta` intact on the card so the browser can resume
  // from the last synced checkpoint after the card recovers.
  LOG_ERR("XFER", "Could not rewind %s to %llu, pausing session for recovery", upload.partialPath.c_str(),
          static_cast<unsigned long long>(upload.received));
  upload.file.close();
  resetUpload();
  pacer.requestRecovery();
}

void FileTransferServer::applyPendingPacerAction() {
  if (!pacer.needsBusAction()) {
    return;
  }
  // Saving the learned level alone does not need a remount or closing `.part`.
  if (!pacer.needsRecovery() && !pacer.needsClockChange()) {
    pacer.applyBusAction();
    return;
  }
  const bool recovering = pacer.needsRecovery();
  const bool hadUpload = upload.active;
  if (hadUpload && upload.file) {
    if (!recovering) {
      if (!upload.file.sync()) {
        LOG_ERR("XFER", "Pre-remount sync failed %s", upload.partialPath.c_str());
      } else if (upload.received > upload.metaReceived) {
        writeMeta();
      }
    }
    upload.file.close();
    upload.file = HalFile();
  }
  const bool mounted = pacer.applyBusAction();
  if (!hadUpload) {
    return;
  }
  if (!mounted) {
    resetUpload();
    return;
  }
  HalFile reopened = Storage.open(upload.partialPath.c_str(), O_RDWR);
  if (reopened && !reopened.isDirectory() && reopened.validLength() >= upload.received &&
      reopened.seek64(upload.received)) {
    upload.file = std::move(reopened);
    return;
  }
  LOG_ERR("XFER", "Reopen after remount failed for %s, resuming via begin", upload.partialPath.c_str());
  resetUpload();
}

void FileTransferServer::chunkStart() {
  sdlog::setDeferred(true);
  chunk = Chunk();
  chunk.started = true;
  server->client().setNoDelay(true);
  server->client().setTimeout(kChunkSocketTimeoutMs);

  if (!upload.active || !upload.file) {
    failChunk(409, "no upload in progress");
    return;
  }
  uint64_t reqId = 0;
  if (!server->hasHeader("X-Up-Id") || !parseU64Strict(server->header("X-Up-Id"), &reqId) ||
      reqId == 0 || reqId > 0xFFFFFFFFull) {
    failChunk(400, "bad X-Up-Id");
    return;
  }
  if (reqId != upload.id) {
    failChunk(409, "upload superseded");
    return;
  }
  uint64_t offset = 0;
  if (!server->hasHeader("X-Up-Offset") || !parseU64Strict(server->header("X-Up-Offset"), &offset)) {
    failChunk(400, "bad X-Up-Offset");
    return;
  }
  uint64_t declaredCrc = 0;
  if (!server->hasHeader("X-Up-Crc") || !parseU64Strict(server->header("X-Up-Crc"), &declaredCrc) ||
      declaredCrc > 0xFFFFFFFFull) {
    failChunk(400, "bad X-Up-Crc");
    return;
  }
  const int contentLength = server->clientContentLength();
  if (contentLength <= 0 || static_cast<uint64_t>(contentLength) > kMaxChunkBytes) {
    failChunk(400, "bad chunk length");
    return;
  }
  const uint64_t len = static_cast<uint64_t>(contentLength);
  if (offset > upload.size || len > upload.size - offset) {
    failChunk(400, "chunk past end of file");
    return;
  }
  // A retransmit whose response was lost on the way back: the bytes are
  // already on the card. Report where we are instead of refusing, or the
  // page and the device would deadlock trading 409s.
  if (offset + len <= upload.received) {
    chunk.status = 200;
    chunk.body = progressJson(nullptr);
    return;
  }
  if (offset != upload.received) {
    failChunk(409, "offset mismatch");
    return;
  }
  if (!upload.file.seek64(upload.received)) {
    LOG_ERR("XFER", "Seek to %llu failed", static_cast<unsigned long long>(upload.received));
    pacer.onWriteFailed("seek failed", upload.received);
    pacer.requestRecovery();
    upload.file.close();
    resetUpload();
    failChunk(503, "seek failed", kRecoveryRetryMs);
    return;
  }
  chunk.declared = len;
  chunk.expectCrc = static_cast<uint32_t>(declaredCrc);
  chunk.crc = 0xFFFFFFFFu;
  chunk.retries = 0;
  chunk.written = 0;
  chunk.accepting = true;
}

void FileTransferServer::chunkWrite(const uint8_t* data, size_t len) {
  if (!chunk.accepting || !len) {
    pumpNetwork();
    return;
  }
  if (chunk.written + len > chunk.declared) {
    rollbackChunk();
    failChunk(400, "body longer than declared");
    return;
  }
  const WritePacer::Profile& prof = pacer.profile();
  const size_t sliceMax = prof.sliceBytes;
  const int maxAttempts = pacer.maxWriteAttempts();
  const uint8_t sliceYieldMs = prof.sliceYieldMs;

  size_t off = 0;
  while (off < len) {
    const size_t n = std::min(sliceMax, len - off);
    const uint64_t at = upload.received + chunk.written;
    bool wrote = false;
    int attemptsUsed = 0;
    for (int attempt = 0; attempt < maxAttempts; ++attempt) {
      attemptsUsed = attempt;
      if (attempt > 0) {
        upload.file.clearWriteError();
        // Brief progressive backoff lets a Wi-Fi TX burst or SD flash erase
        // settle instead of burning all retries in a few milliseconds.
        delay(15 * attempt);
        pumpNetwork();
        // A failed write can leave the cursor past `at` and still return 0.
        if (!upload.file.seek64(at)) {
          break;
        }
      }
      if (upload.file.write(data + off, n) == n) {
        wrote = true;
        break;
      }
    }
    if (!wrote) {
      LOG_ERR("XFER", "Card write failed at %llu (level=%u/%u slice=%u)", static_cast<unsigned long long>(at),
              static_cast<unsigned>(pacer.level() + 1), static_cast<unsigned>(pacer.levelCount()),
              static_cast<unsigned>(n));
      pacer.onWriteFailed("card write failed", at);
      if (pacer.needsRecovery()) {
        chunk.accepting = false;
        failChunk(503, "card recovering", kRecoveryRetryMs);
      } else {
        rollbackChunk();
        failChunk(503, "card write failed", pacer.needsRecovery() ? kRecoveryRetryMs : kWriteErrorRetryMs);
      }
      return;
    }
    if (attemptsUsed > 0) {
      ++chunk.retries;
    }
    chunk.crc = crc32Feed(chunk.crc, data + off, n);
    chunk.written += n;
    off += n;
    if (sliceYieldMs > 0) {
      delay(sliceYieldMs);
    }
    pumpNetwork();
  }
}

void FileTransferServer::chunkEnd() {
  if (chunk.status != 0) {
    return;
  }
  if (!chunk.accepting) {
    failChunk(500, "upload failed");
    return;
  }
  if (chunk.written != chunk.declared) {
    LOG_ERR("XFER", "Short chunk at %llu: %llu of %llu", static_cast<unsigned long long>(upload.received),
            static_cast<unsigned long long>(chunk.written), static_cast<unsigned long long>(chunk.declared));
    rollbackChunk();
    failChunk(500, "short body");
    return;
  }
  const uint32_t finishedChunkCrc = crc32Finish(chunk.crc);
  if (finishedChunkCrc != chunk.expectCrc) {
    LOG_ERR("XFER", "Chunk checksum at %llu got=%08lx want=%08lx", static_cast<unsigned long long>(upload.received),
            static_cast<unsigned long>(finishedChunkCrc), static_cast<unsigned long>(chunk.expectCrc));
    rollbackChunk();
    // The bytes were corrupted in flight. Resending this one chunk fixes it,
    // so this is not a session-level failure.
    failChunk(422, "chunk checksum mismatch");
    return;
  }
  if (!upload.file.sync()) {
    LOG_ERR("XFER", "Sync failed at %llu", static_cast<unsigned long long>(upload.received));
    pacer.onWriteFailed("sync failed", upload.received);
    rollbackChunk();
    failChunk(503, "sync failed", pacer.needsRecovery() ? kRecoveryRetryMs : kWriteErrorRetryMs);
    return;
  }
  // Promoted only now: until the chunk passed, these bytes were not ours.
  const uint32_t combinedCrc = crc32Combine(crc32Finish(upload.residue), finishedChunkCrc, chunk.written);
  upload.residue = combinedCrc ^ 0xFFFFFFFFu;
  upload.received += chunk.written;
  chunk.accepting = false;
  if (upload.received == upload.size || upload.received - upload.metaReceived >= kMetaStride) {
    writeMeta();
  }
  pacer.onChunkAccepted(upload.received, chunk.written, chunk.retries);
  chunk.status = 200;
  chunk.body = progressJson(nullptr);
}

void FileTransferServer::chunkAbort() {
  if (upload.active && upload.file && !pacer.needsRecovery()) {
    rollbackChunk();
    if (upload.active && upload.file) {
      writeMeta();
    }
  }
  const RadioSnap radio = radioSnap();
  LOG_ERR("XFER", "Chunk aborted: %s at %llu wifi=%d rssi=%d usb=%d heap=%u", upload.destPath.c_str(),
          static_cast<unsigned long long>(upload.received), radio.status, radio.rssi, radio.usb, radio.heap);
  chunk = Chunk();
  sdlog::setDeferred(false);
  applyPendingPacerAction();
}

void FileTransferServer::sendChunkResponse() {
  server->sendHeader("Cache-Control", "no-store");
  if (!chunk.started) {
    sdlog::setDeferred(false);
    server->send(400, "application/json", progressJson("empty chunk").c_str());
    return;
  }
  const int status = chunk.status != 0 ? chunk.status : 500;
  const std::string body = chunk.status != 0 ? chunk.body : progressJson("upload failed");
  chunk = Chunk();
  server->send(status, "application/json", body.c_str());
  sdlog::setDeferred(false);
  applyPendingPacerAction();
}

void FileTransferServer::handleMkdir() const {
  if (!server->hasArg("name")) {
    server->send(400, "text/plain", "Missing name");
    return;
  }
  std::string parent;
  const String rawParent = server->hasArg("path") ? server->arg("path") : String("/");
  if (!normalizePath(rawParent.c_str(), &parent, true)) {
    server->send(403, "text/plain", "Protected folder");
    return;
  }
  const std::string name = server->arg("name").c_str();
  if (!validEntryName(name, false)) {
    server->send(400, "text/plain", "Invalid folder name");
    return;
  }
  const std::string full = joinPath(parent.c_str(), name.c_str());
  if (Storage.mkdir(full.c_str(), false)) {
    server->send(200, "text/plain", "OK");
  } else {
    server->send(500, "text/plain", "Could not create folder");
  }
}

void FileTransferServer::handleRename() const {
  if (!server->hasArg("path") || !server->hasArg("name")) {
    server->send(400, "text/plain", "Missing path or name");
    return;
  }
  std::string oldPath;
  if (!normalizePath(server->arg("path").c_str(), &oldPath, false)) {
    server->send(403, "text/plain", "Protected file");
    return;
  }
  const std::string newName = server->arg("name").c_str();
  if (!validEntryName(newName, false) || isDisallowedBookExt(newName.c_str())) {
    server->send(400, "text/plain", "Invalid name");
    return;
  }
  const std::string dir = dirnameOf(oldPath.c_str());
  const std::string newPath = joinPath(dir.c_str(), newName.c_str());
  if (conflictsWithActiveUpload(oldPath) || conflictsWithActiveUpload(newPath)) {
    server->send(409, "text/plain", "Upload in progress");
    return;
  }
  if (Storage.rename(oldPath.c_str(), newPath.c_str())) {
    BookCache::removeFor(oldPath.c_str());
    server->send(200, "text/plain", "OK");
  } else {
    server->send(500, "text/plain", "Rename failed");
  }
}

void FileTransferServer::handleMove() const {
  if (!server->hasArg("path") || !server->hasArg("dest")) {
    server->send(400, "text/plain", "Missing path or dest");
    return;
  }
  std::string oldPath;
  if (!normalizePath(server->arg("path").c_str(), &oldPath, false)) {
    server->send(403, "text/plain", "Protected file");
    return;
  }
  std::string dest;
  if (!normalizePath(server->arg("dest").c_str(), &dest, true)) {
    server->send(403, "text/plain", "Protected folder");
    return;
  }
  const std::string newPath = joinPath(dest.c_str(), basenameOf(oldPath.c_str()));
  if (conflictsWithActiveUpload(oldPath) || conflictsWithActiveUpload(newPath)) {
    server->send(409, "text/plain", "Upload in progress");
    return;
  }
  if (Storage.rename(oldPath.c_str(), newPath.c_str())) {
    BookCache::removeFor(oldPath.c_str());
    server->send(200, "text/plain", "OK");
  } else {
    server->send(500, "text/plain", "Move failed");
  }
}

void FileTransferServer::handleDelete() const {
  if (!server->hasArg("path")) {
    server->send(400, "text/plain", "Missing path");
    return;
  }
  std::string path;
  if (!normalizePath(server->arg("path").c_str(), &path, false)) {
    server->send(403, "text/plain", "Protected path");
    return;
  }
  if (conflictsWithActiveUpload(path)) {
    server->send(409, "text/plain", "Upload in progress");
    return;
  }
  HalFile file = Storage.open(path.c_str());
  const bool isDir = file && file.isDirectory();
  file = HalFile();  // close before remove/rmdir
  bool ok = false;
  if (isDir) {
    ok = deleteDirContents(path.c_str()) && Storage.rmdir(path.c_str());
  } else if (Storage.remove(path.c_str())) {
    BookCache::removeFor(path.c_str());
    ok = true;
  }
  if (ok) {
    Storage.remove(metaTmpFor(path).c_str());
    Storage.remove(metaFor(path).c_str());
    Storage.remove(partialFor(path).c_str());
    LOG_INF("XFER", "Deleted %s", path.c_str());
    server->send(200, "text/plain", "OK");
  } else {
    LOG_ERR("XFER", "Delete failed: %s", path.c_str());
    server->send(500, "text/plain", isDir ? "Could not delete folder" : "Delete failed");
  }
}

void FileTransferServer::handleNotFound() const { server->send(404, "text/plain", "Not found"); }
