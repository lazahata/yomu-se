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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

#include "core/BookCache.h"
#include "core/Settings.h"
#include "network/html/FileManagerPage.h"

#ifndef YOMU_VERSION
#define YOMU_VERSION "dev"
#endif

namespace {
// Appends `s` to `out`, escaping '"' and '\' so it stays valid inside a JSON string.
void appendJsonEscaped(std::string& out, const char* s) {
  for (const char* p = s; *p; ++p) {
    if (*p == '"' || *p == '\\') {
      out.push_back('\\');
    }
    out.push_back(*p);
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

bool isProtectedPath(const char* path) {
  const char* name = basenameOf(path);
  // ".part" is an in-progress upload. Hide it so a retry can finish the file
  // without the partial showing up as a book.
  return name[0] == '.' || hasSuffix(name, ".part") || strcmp(name, "System Volume Information") == 0;
}

bool validUploadName(const std::string& name) {
  if (name.empty() || name == "." || name == ".." || name.size() > 250) {
    return false;
  }
  return name.find('/') == std::string::npos && name.find('\\') == std::string::npos;
}

std::string partialFor(const std::string& dest) { return dest + ".part"; }

// Empty header means 0. `ok` is false when the header is present but not a
// base-10 integer, so a bad retry can't append at the wrong place.
uint64_t parseOffset(const String& text, bool* ok) {
  *ok = true;
  if (text.isEmpty()) {
    return 0;
  }
  const std::string value = text.c_str();
  if (value.empty()) {
    return 0;
  }
  if (value[0] == '-') {
    *ok = false;
    return 0;
  }
  char* end = nullptr;
  const unsigned long long parsed = std::strtoull(value.c_str(), &end, 10);
  if (end == value.c_str() || *end != '\0') {
    *ok = false;
    return 0;
  }
  return parsed;
}

// WebServer::handleClient() sets a 5s socket timeout before parsing. That's
// too tight for a book upload: a Wi-Fi hiccup or a blocking SD write on the
// single-core C3 makes client.readBytes() return 0, the raw parser aborts,
// and Chrome logs net::ERR_CONNECTION_RESET. Per-chunk, not overall. Keep
// this short enough that a dead peer unblocks the UI (Back) within seconds.
constexpr uint32_t kUploadSocketTimeoutMs = 20000;
// Commit the directory entry often enough that a power loss leaves a file
// the next attempt can stat and resume, instead of a torn long name.
constexpr uint64_t kSyncStride = 256ull * 1024;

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
constexpr size_t kMaxListEntries = 256;
// Short enough that a blocking SPI write yields back to the Wi-Fi task.
constexpr size_t kSdWriteSlice = 4096;
// SdFat reports a failed sector write as 0 bytes for the whole slice. One
// retry is not enough while the radio is servicing a burst.
constexpr int kWriteAttempts = 5;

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
// the caller rmdirs `path`. Collects names first so we never mutate a directory
// while iterating it. Recurses only for nested folders.
bool deleteDirContents(const char* path) {
  std::vector<std::string> files;
  std::vector<std::string> dirs;
  files.reserve(32);
  dirs.reserve(8);
  {
    HalFile dir = Storage.open(path);
    if (!dir || !dir.isDirectory()) {
      return false;
    }
    auto name = makeUniqueNoThrow<char[]>(HalFile::kMaxNameBytes);
    if (!name) {
      LOG_ERR("XFER", "OOM: delete name");
      return false;
    }
    for (HalFile file = dir.openNextFile(); file; file = dir.openNextFile()) {
      if (file.getName(name.get(), HalFile::kMaxNameBytes) == 0) {
        LOG_ERR("XFER", "Unreadable name in %s", path);
        return false;
      }
      if (file.isDirectory()) {
        dirs.emplace_back(name.get());
      } else {
        files.emplace_back(name.get());
      }
    }
  }
  for (const auto& name : files) {
    pumpNetwork();
    const std::string full = joinPath(path, name.c_str());
    if (!Storage.remove(full.c_str())) {
      LOG_ERR("XFER", "Failed to remove %s", full.c_str());
      return false;
    }
    BookCache::removeFor(full.c_str());
  }
  for (const auto& name : dirs) {
    pumpNetwork();
    const std::string full = joinPath(path, name.c_str());
    if (!deleteDirContents(full.c_str()) || !Storage.rmdir(full.c_str())) {
      LOG_ERR("XFER", "Failed to remove dir %s", full.c_str());
      return false;
    }
  }
  return true;
}
}  // namespace

class FileTransferServer::RawUploadHandler : public RequestHandler {
  FileTransferServer& owner;

 public:
  explicit RawUploadHandler(FileTransferServer& owner) : owner(owner) {}

  bool canHandle(WebServer& /*server*/, HTTPMethod method, const String& uri) override {
    return method == HTTP_POST && uri == "/upload";
  }
  bool canRaw(WebServer& /*server*/, const String& uri) override { return uri == "/upload"; }

  void raw(WebServer& /*server*/, const String& /*uri*/, HTTPRaw& raw) override {
    switch (raw.status) {
      case RAW_START:
        owner.handleUploadStart();
        break;
      case RAW_WRITE:
        owner.handleUploadChunk(raw.buf, raw.currentSize);
        break;
      case RAW_END:
        owner.handleUploadEnd(raw.totalSize);
        break;
      case RAW_ABORTED:
        owner.handleUploadAbort();
        break;
    }
  }

  bool handle(WebServer& /*server*/, HTTPMethod /*method*/, const String& /*uri*/) override {
    owner.sendUploadResponse();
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

  // Query-string args aren't parsed for raw-body requests; path/name travel
  // as headers. Body size is WebServer::clientContentLength().
  static const char* kCollectedHeaders[] = {"X-File-Path", "X-File-Name", "X-File-Offset", "X-File-Size",
                                            "X-File-Crc32"};
  server->collectHeaders(kCollectedHeaders, 5);

  uploadHandler = new (std::nothrow) RawUploadHandler(*this);
  if (!uploadHandler) {
    LOG_ERR("XFER", "OOM: upload handler");
    return false;
  }
  server->addHandler(uploadHandler);

  server->on("/", HTTP_GET, [this]() { handleRoot(); });
  server->on("/api/status", HTTP_GET, [this]() { handleStatus(); });
  server->on("/api/timezone", HTTP_POST, [this]() { handleTimezone(); });
  server->on("/api/files", HTTP_GET, [this]() { handleFileList(); });
  server->on("/api/partial", HTTP_GET, [this]() { handlePartial(); });
  server->on("/download", HTTP_GET, [this]() { handleDownload(); });
  server->on("/mkdir", HTTP_POST, [this]() { handleMkdir(); });
  server->on("/rename", HTTP_POST, [this]() { handleRename(); });
  server->on("/move", HTTP_POST, [this]() { handleMove(); });
  server->on("/delete", HTTP_POST, [this]() { handleDelete(); });
  server->onNotFound([this]() { handleNotFound(); });

  server->begin();
  running = true;

  upload.writeBuffer = makeUniqueNoThrow<uint8_t[]>(UploadState::kWriteBufferSize);
  upload.writeBufferPos = 0;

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
  closeUploadFile(false);
  // Resume only works while this screen is up. Drop the hidden partial so a
  // cancelled transfer doesn't keep a second copy of the book on the card.
  if (!upload.partialPath.empty()) {
    Storage.remove(upload.partialPath.c_str());
  }
  resetUpload();
  if (mdnsStarted) {
    MDNS.end();
    mdnsStarted = false;
    mdnsHostname.clear();
  }
  if (server) {
    // ~WebServer() deletes every handler registered via addHandler(),
    // including uploadHandler, so just drop our (non-owning) pointer.
    server->stop();
    server.reset();
  }
  uploadHandler = nullptr;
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
  char json[256];
  snprintf(json, sizeof(json),
           "{\"version\":\"" YOMU_VERSION
           "\",\"ip\":\"%s\",\"ssid\":\"%s\",\"freeHeap\":%lu,\"uptime\":%lu,\"utcOffsetQ\":%u}",
           WiFi.localIP().toString().c_str(), WiFi.SSID().c_str(), static_cast<unsigned long>(ESP.getFreeHeap()),
           static_cast<unsigned long>(millis() / 1000), settings.clockUtcOffsetQ);
  server->send(200, "application/json", json);
}

void FileTransferServer::handleTimezone() {
  if (!server->hasArg("offsetQ")) {
    server->send(400, "text/plain", "Missing offsetQ");
    return;
  }
  const int q = atoi(server->arg("offsetQ").c_str());
  if (q < 0 || q > 104) {
    server->send(400, "text/plain", "offsetQ must be 0–104 (UTC−12 to UTC+14, 15 min steps)");
    return;
  }
  settings.clockUtcOffsetQ = static_cast<uint8_t>(q);
  // Manual choice wins over the one-shot HTTP timezone lookup.
  if (!settings.clockHasBeenSynced) {
    settings.clockHasBeenSynced = 1;
  }
  settings.save();
  LOG_INF("XFER", "Timezone set to q=%d", q);
  server->send(200, "text/plain", "OK");
}

void FileTransferServer::handleFileList() const {
  std::string path = server->hasArg("path") ? server->arg("path").c_str() : "/";
  if (path.empty()) {
    path = "/";
  }

  HalFile dir = Storage.open(path.c_str());
  if (!dir || !dir.isDirectory()) {
    server->send(404, "application/json", "[]");
    return;
  }

  std::string json;
  json.reserve(1024);
  json.push_back('[');
  bool first = true;
  size_t listed = 0;
  char name[HalFile::kMaxNameBytes];
  for (HalFile file = dir.openNextFile(); file; file = dir.openNextFile()) {
    if (listed >= kMaxListEntries) {
      break;
    }
    if (file.getName(name, sizeof(name)) == 0) {
      LOG_ERR("XFER", "Skipping file with unreadable name");
      continue;
    }
    if (isProtectedPath(name)) {
      continue;
    }
    if (!first) {
      json.push_back(',');
    }
    first = false;
    ++listed;
    json += "{\"name\":\"";
    appendJsonEscaped(json, name);
    json += "\",\"size\":";
    json += std::to_string(file.isDirectory() ? 0 : file.fileSize());
    json += ",\"isDirectory\":";
    json += file.isDirectory() ? "true" : "false";
    json += "}";
  }
  json.push_back(']');
  server->sendHeader("Cache-Control", "no-store");
  server->send(200, "application/json", json.c_str());
}

void FileTransferServer::handlePartial() const {
  if (!server->hasArg("path")) {
    server->send(400, "application/json", "{\"size\":0}");
    return;
  }
  const std::string path = server->arg("path").c_str();
  if (isProtectedPath(path.c_str())) {
    server->send(403, "application/json", "{\"size\":0}");
    return;
  }
  uint64_t size = 0;
  HalFile file;
  const std::string partial = partialFor(path);
  // validLength, not fileSize. A preallocated partial reports the reserved
  // length from fileSize while the tail is still unwritten.
  if (Storage.openFileForRead("XFER", partial.c_str(), file)) {
    size = file.validLength();
  }
  char json[48];
  snprintf(json, sizeof(json), "{\"size\":%llu}", static_cast<unsigned long long>(size));
  server->sendHeader("Cache-Control", "no-store");
  server->send(200, "application/json", json);
}

void FileTransferServer::handleDownload() const {
  if (!server->hasArg("path")) {
    server->send(400, "text/plain", "Missing path");
    return;
  }
  const std::string path = server->arg("path").c_str();
  if (isProtectedPath(path.c_str())) {
    server->send(403, "text/plain", "Protected file");
    return;
  }

  HalFile file;
  if (!Storage.openFileForRead("XFER", path.c_str(), file)) {
    server->send(404, "text/plain", "File not found");
    return;
  }

  constexpr size_t kChunkSize = kSdWriteSlice;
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
  header += basenameOf(path.c_str());
  header += '"';
  server->sendHeader("Content-Disposition", header.c_str());
  server->sendHeader("Cache-Control", "no-store");
  server->setContentLength(static_cast<size_t>(bytes));
  server->send(200, "application/octet-stream", "");
  server->client().setNoDelay(true);
  server->client().setTimeout(kUploadSocketTimeoutMs);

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

void FileTransferServer::writeUploadBytes(const uint8_t* data, size_t len) {
  if (!upload.success || !upload.file || !len) {
    return;
  }
  size_t off = 0;
  while (off < len) {
    const size_t n = std::min(kSdWriteSlice, len - off);
    const uint64_t before = upload.committed;
    bool wrote = false;
    for (int attempt = 0; attempt < kWriteAttempts; ++attempt) {
      if (attempt > 0) {
        pumpNetwork();
        delay(10);
        // A failed write can leave the cursor past `before` and still return 0.
        if (!upload.file.seek64(before)) {
          break;
        }
      }
      if (upload.file.write(data + off, n) == n) {
        wrote = true;
        break;
      }
    }
    if (!wrote) {
      LOG_ERR("XFER", "Short upload write (0 of %u)", static_cast<unsigned>(n));
      upload.success = false;
      return;
    }
    upload.streamCrc = crc32Feed(upload.streamCrc, data + off, n);
    upload.committed += n;
    pumpNetwork();
    if (before / kSyncStride != upload.committed / kSyncStride) {
      if (!upload.file.sync()) {
        LOG_ERR("XFER", "Sync failed at %llu", static_cast<unsigned long long>(upload.committed));
        upload.success = false;
        return;
      }
      pumpNetwork();
    }
    off += n;
  }
}

void FileTransferServer::resetUpload() {
  upload.writeBufferPos = 0;
  upload.offset = 0;
  upload.committed = 0;
  upload.bodyBytes = 0;
  upload.expectSize = 0;
  upload.expectCrc = 0;
  upload.streamCrc = 0xFFFFFFFFu;
  upload.hasExpectSize = false;
  upload.hasExpectCrc = false;
  upload.conflictSize = 0;
  upload.file = HalFile();
  upload.success = false;
  upload.rejected = false;
  upload.conflict = false;
  upload.verifyFailed = false;
  upload.rejectReason.clear();
  upload.destPath.clear();
  upload.partialPath.clear();
}

void FileTransferServer::closeUploadFile(bool publish) {
  if (upload.success) {
    flushWriteBuffer();
  }
  // A failed write can leave the directory size past the last good byte.
  // Trim before sync so a resume does not append after a torn tail.
  bool dropPartial = false;
  if (upload.file) {
    const uint64_t allocated = upload.file.fileSize64();
    const uint64_t valid = upload.file.validLength();
    if (!dropPartial && (allocated != upload.committed || valid != upload.committed)) {
      if (!upload.file.truncate(upload.committed)) {
        LOG_ERR("XFER", "Failed to trim %s", upload.partialPath.c_str());
        upload.success = false;
        dropPartial = true;
      }
    }
    if (!dropPartial && !upload.file.sync()) {
      LOG_ERR("XFER", "Sync failed %s", upload.partialPath.c_str());
      upload.success = false;
      if (publish) {
        dropPartial = true;
      }
    }
    if (publish && upload.success && !verifyStoredUpload()) {
      upload.success = false;
      upload.verifyFailed = true;
      dropPartial = true;
    }
    if (!upload.file.close()) {
      LOG_ERR("XFER", "Close failed %s", upload.partialPath.c_str());
      upload.success = false;
      if (publish) {
        dropPartial = true;
      }
    }
    upload.file = HalFile();
  }
  if (dropPartial && !upload.partialPath.empty()) {
    Storage.remove(upload.partialPath.c_str());
    LOG_ERR("XFER", "Discarded partial %s", upload.partialPath.c_str());
  }
  if (publish && upload.success && !publishPartial()) {
    upload.success = false;
  }
}

bool FileTransferServer::verifyStoredUpload() {
  const uint64_t expectEnd = upload.offset + upload.bodyBytes;
  if (upload.committed != expectEnd) {
    LOG_ERR("XFER", "Length mismatch committed=%llu bodyEnd=%llu", static_cast<unsigned long long>(upload.committed),
            static_cast<unsigned long long>(expectEnd));
    return false;
  }
  if (upload.hasExpectSize && upload.committed != upload.expectSize) {
    LOG_ERR("XFER", "Size header %llu committed %llu", static_cast<unsigned long long>(upload.expectSize),
            static_cast<unsigned long long>(upload.committed));
    return false;
  }
  // A resumed file's prefix was accepted on an earlier attempt. Without the
  // caller's whole-file checksum the read-back can only check the new tail,
  // so a bad prefix would still be published. Refuse and rewrite from offset 0.
  if (upload.offset > 0 && !upload.hasExpectCrc) {
    LOG_ERR("XFER", "Resume without checksum");
    return false;
  }
  if (!upload.file.seek64(0)) {
    LOG_ERR("XFER", "Verify seek failed %s", upload.partialPath.c_str());
    return false;
  }
  std::unique_ptr<uint8_t[]> fallback;
  uint8_t* buf = upload.writeBuffer.get();
  size_t cap = UploadState::kWriteBufferSize;
  if (!buf) {
    fallback = makeUniqueNoThrow<uint8_t[]>(1024);
    buf = fallback.get();
    cap = 1024;
  }
  if (!buf) {
    LOG_ERR("XFER", "OOM: verify buffer");
    return false;
  }

  uint32_t card = 0xFFFFFFFFu;
  uint32_t tail = 0xFFFFFFFFu;
  uint64_t pos = 0;
  while (pos < upload.committed) {
    const uint64_t left = upload.committed - pos;
    const size_t want = left < cap ? static_cast<size_t>(left) : cap;
    const int n = upload.file.read(buf, want);
    if (n <= 0 || static_cast<size_t>(n) > want) {
      LOG_ERR("XFER", "Verify read failed at %llu", static_cast<unsigned long long>(pos));
      return false;
    }
    const auto* bytes = buf;
    const size_t got = static_cast<size_t>(n);
    card = crc32Feed(card, bytes, got);
    if (pos + got > upload.offset) {
      const size_t skip = pos < upload.offset ? static_cast<size_t>(upload.offset - pos) : 0;
      tail = crc32Feed(tail, bytes + skip, got - skip);
    }
    pos += got;
    pumpNetwork();
  }
  if (pos != upload.committed) {
    LOG_ERR("XFER", "Verify short read %llu of %llu", static_cast<unsigned long long>(pos),
            static_cast<unsigned long long>(upload.committed));
    return false;
  }

  const uint32_t cardCrc = crc32Finish(card);
  const uint32_t tailCrc = crc32Finish(tail);
  const uint32_t streamCrc = crc32Finish(upload.streamCrc);
  if (tailCrc != streamCrc) {
    LOG_ERR("XFER", "Card mismatch %s tail=%08lx stream=%08lx", upload.partialPath.c_str(),
            static_cast<unsigned long>(tailCrc), static_cast<unsigned long>(streamCrc));
    return false;
  }
  if (upload.hasExpectCrc && cardCrc != upload.expectCrc) {
    LOG_ERR("XFER", "Checksum mismatch %s card=%08lx expect=%08lx", upload.partialPath.c_str(),
            static_cast<unsigned long>(cardCrc), static_cast<unsigned long>(upload.expectCrc));
    return false;
  }
  LOG_INF("XFER", "Verified %s crc=%08lx (%llu bytes)", upload.partialPath.c_str(),
          static_cast<unsigned long>(cardCrc), static_cast<unsigned long long>(upload.committed));
  return true;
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

void FileTransferServer::flushWriteBuffer() {
  if (upload.writeBufferPos == 0 || !upload.writeBuffer) {
    return;
  }
  writeUploadBytes(upload.writeBuffer.get(), upload.writeBufferPos);
  upload.writeBufferPos = 0;
}

void FileTransferServer::handleUploadStart() {
  // Previous request already closed its file. Remember a leftover partial so
  // a different file doesn't leave it behind, then reset before reading
  // `success` — a stale success flag would publish again.
  const std::string leftoverPartial = upload.partialPath;
  resetUpload();
  server->client().setNoDelay(true);
  server->client().setTimeout(kUploadSocketTimeoutMs);

  const std::string dir = WebServer::urlDecode(server->header("X-File-Path")).c_str();
  const std::string name = WebServer::urlDecode(server->header("X-File-Name")).c_str();
  if (!validUploadName(name) || isProtectedPath(name.c_str())) {
    LOG_ERR("XFER", "Rejected upload name");
    upload.partialPath = leftoverPartial;
    upload.rejected = true;
    upload.rejectReason = name.empty() ? "Missing file name" : "Invalid file name";
    return;
  }
  const char* ext = strrchr(name.c_str(), '.');
  if (ext && (strcasecmp(ext, ".xgf2") == 0 || strcasecmp(ext, ".xtch") == 0)) {
    LOG_ERR("XFER", "Rejected %s upload", ext);
    upload.partialPath = leftoverPartial;
    upload.rejected = true;
    upload.rejectReason = "File type not allowed";
    return;
  }

  bool offsetOk = false;
  const uint64_t offset = parseOffset(server->header("X-File-Offset"), &offsetOk);
  if (!offsetOk) {
    upload.partialPath = leftoverPartial;
    upload.rejected = true;
    upload.rejectReason = "Bad X-File-Offset";
    return;
  }

  bool sizePresent = false;
  const uint64_t expectSize = parseOffset(server->header("X-File-Size"), &sizePresent);
  // parseOffset reports ok=true for an empty header and returns 0. A present
  // but empty value is "not sent". A non-empty bad value sets ok=false.
  if (!server->header("X-File-Size").isEmpty() && !sizePresent) {
    upload.partialPath = leftoverPartial;
    upload.rejected = true;
    upload.rejectReason = "Bad X-File-Size";
    return;
  }
  bool crcOk = false;
  const uint64_t expectCrc = parseOffset(server->header("X-File-Crc32"), &crcOk);
  if (!server->header("X-File-Crc32").isEmpty() && (!crcOk || expectCrc > 0xFFFFFFFFull)) {
    upload.partialPath = leftoverPartial;
    upload.rejected = true;
    upload.rejectReason = "Bad X-File-Crc32";
    return;
  }
  if (!server->header("X-File-Size").isEmpty() && offset > expectSize) {
    upload.partialPath = leftoverPartial;
    upload.rejected = true;
    upload.rejectReason = "Offset past end of file";
    return;
  }

  upload.destPath = joinPath(dir.empty() ? "/" : dir.c_str(), name.c_str());
  upload.partialPath = partialFor(upload.destPath);
  if (!leftoverPartial.empty() && leftoverPartial != upload.partialPath) {
    Storage.remove(leftoverPartial.c_str());
  }
  upload.offset = offset;
  upload.streamCrc = 0xFFFFFFFFu;
  if (!server->header("X-File-Size").isEmpty()) {
    upload.hasExpectSize = true;
    upload.expectSize = expectSize;
  }
  if (!server->header("X-File-Crc32").isEmpty()) {
    upload.hasExpectCrc = true;
    upload.expectCrc = static_cast<uint32_t>(expectCrc);
  }
  // FAT open can block; yield so lwIP can ACK bytes already in flight.
  pumpNetwork();

  if (offset == 0) {
    if (!Storage.openFileForWrite("XFER", upload.partialPath.c_str(), upload.file)) {
      LOG_ERR("XFER", "Failed to create %s", upload.partialPath.c_str());
      return;
    }
    upload.committed = 0;
    upload.success = true;

    const int contentLength = server->clientContentLength();
    const RadioSnap radio = radioSnap();
    LOG_INF("XFER", "Upload %s len=%d off=0 wifi=%d rssi=%d usb=%d heap=%u", upload.destPath.c_str(), contentLength,
            radio.status, radio.rssi, radio.usb, radio.heap);
    pumpNetwork();
    return;
  }

  upload.file = Storage.open(upload.partialPath.c_str(), O_RDWR);
  if (!upload.file) {
    LOG_ERR("XFER", "No partial to resume for %s", upload.destPath.c_str());
    upload.conflict = true;
    upload.conflictSize = 0;
    return;
  }
  const uint64_t have = upload.file.validLength();
  if (offset > have) {
    LOG_ERR("XFER", "Offset %llu past partial %llu for %s", static_cast<unsigned long long>(offset),
            static_cast<unsigned long long>(have), upload.destPath.c_str());
    upload.conflict = true;
    upload.conflictSize = have;
    upload.file = HalFile();
    return;
  }
  if (offset < have && !upload.file.truncate(offset)) {
    LOG_ERR("XFER", "Failed to trim %s", upload.partialPath.c_str());
    upload.file = HalFile();
    return;
  }
  if (!upload.file.seek64(offset)) {
    LOG_ERR("XFER", "Failed to seek %s", upload.partialPath.c_str());
    upload.file = HalFile();
    return;
  }
  upload.committed = offset;
  upload.success = true;
  const RadioSnap radio = radioSnap();
  LOG_INF("XFER", "Resume %s at %llu len=%d wifi=%d rssi=%d usb=%d heap=%u", upload.destPath.c_str(),
          static_cast<unsigned long long>(offset), server->clientContentLength(), radio.status, radio.rssi, radio.usb,
          radio.heap);
  pumpNetwork();
}

void FileTransferServer::handleUploadChunk(const uint8_t* data, size_t len) {
  if (!upload.success || !upload.file || !len) {
    return;
  }
  if (!upload.writeBuffer) {
    writeUploadBytes(data, len);
    return;
  }
  size_t offset = 0;
  while (offset < len) {
    const size_t space = UploadState::kWriteBufferSize - upload.writeBufferPos;
    const size_t chunk = std::min(space, len - offset);
    memcpy(upload.writeBuffer.get() + upload.writeBufferPos, data + offset, chunk);
    upload.writeBufferPos += chunk;
    offset += chunk;
    if (upload.writeBufferPos == UploadState::kWriteBufferSize) {
      flushWriteBuffer();
      if (!upload.success) {
        return;
      }
    }
  }
}

void FileTransferServer::handleUploadEnd(size_t totalBytes) {
  upload.bodyBytes = totalBytes;
  closeUploadFile(true);
  if (upload.success) {
    LOG_INF("XFER", "Uploaded %s (%llu bytes, request %lu)", upload.destPath.c_str(),
            static_cast<unsigned long long>(upload.committed), static_cast<unsigned long>(totalBytes));
  } else if (upload.conflict) {
    LOG_ERR("XFER", "Upload offset mismatch for %s (have %llu)", upload.destPath.c_str(),
            static_cast<unsigned long long>(upload.conflictSize));
  } else if (!upload.rejected) {
    const RadioSnap radio = radioSnap();
    LOG_ERR("XFER", "Upload failed: %s wifi=%d rssi=%d usb=%d heap=%u", upload.destPath.c_str(), radio.status,
            radio.rssi, radio.usb, radio.heap);
  }
  pumpNetwork();
}

void FileTransferServer::handleUploadAbort() {
  closeUploadFile(false);
  const RadioSnap radio = radioSnap();
  LOG_ERR("XFER", "Upload aborted: %s at %llu len=%d wifi=%d rssi=%d usb=%d heap=%u", upload.destPath.c_str(),
          static_cast<unsigned long long>(upload.committed), server->clientContentLength(), radio.status, radio.rssi,
          radio.usb, radio.heap);
  // Keep destPath / partialPath. The browser retries against the bytes on
  // the card; stop() deletes the partial if the screen is left instead.
}

void FileTransferServer::sendUploadResponse() const {
  server->sendHeader("Connection", "close");
  if (upload.success) {
    std::string msg = "File uploaded successfully: ";
    msg += basenameOf(upload.destPath.c_str());
    server->send(200, "text/plain", msg.c_str());
    return;
  }
  if (upload.rejected) {
    server->send(400, "text/plain", upload.rejectReason.empty() ? "Upload rejected" : upload.rejectReason.c_str());
    return;
  }
  if (upload.conflict) {
    char body[48];
    snprintf(body, sizeof(body), "size=%llu", static_cast<unsigned long long>(upload.conflictSize));
    server->send(409, "text/plain", body);
    return;
  }
  if (upload.verifyFailed) {
    // The page treats this as "start over". A resume would append to bytes
    // that already failed the read-back.
    server->send(500, "text/plain", "verify");
    return;
  }
  server->send(500, "text/plain", "Upload failed");
}

void FileTransferServer::handleMkdir() const {
  if (!server->hasArg("name")) {
    server->send(400, "text/plain", "Missing name");
    return;
  }
  const std::string parent = server->hasArg("path") ? server->arg("path").c_str() : "/";
  const std::string name = server->arg("name").c_str();
  const std::string full = joinPath(parent.c_str(), name.c_str());
  if (Storage.mkdir(full.c_str())) {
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
  const std::string oldPath = server->arg("path").c_str();
  const std::string newName = server->arg("name").c_str();
  if (isProtectedPath(oldPath.c_str())) {
    server->send(403, "text/plain", "Protected file");
    return;
  }
  const std::string dir = dirnameOf(oldPath.c_str());
  const std::string newPath = joinPath(dir.c_str(), newName.c_str());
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
  const std::string oldPath = server->arg("path").c_str();
  const std::string dest = server->arg("dest").c_str();
  if (isProtectedPath(oldPath.c_str())) {
    server->send(403, "text/plain", "Protected file");
    return;
  }
  const std::string newPath = joinPath(dest.c_str(), basenameOf(oldPath.c_str()));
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
  const std::string path = server->arg("path").c_str();
  if (path.empty() || path == "/") {
    server->send(403, "text/plain", "Cannot delete root");
    return;
  }
  if (isProtectedPath(path.c_str())) {
    server->send(403, "text/plain", "Protected file");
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
    Storage.remove(partialFor(path).c_str());
    LOG_INF("XFER", "Deleted %s", path.c_str());
    server->send(200, "text/plain", "OK");
  } else {
    LOG_ERR("XFER", "Delete failed: %s", path.c_str());
    server->send(500, "text/plain", isDir ? "Could not delete folder" : "Delete failed");
  }
}

void FileTransferServer::handleNotFound() const { server->send(404, "text/plain", "Not found"); }
