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
constexpr uint64_t kMaxPreallocateBytes = 2ull * 1024 * 1024;
// Commit the directory entry often enough that a power loss leaves a file
// the next attempt can stat and resume, instead of a torn long name.
constexpr uint64_t kSyncStride = 256ull * 1024;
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
  static const char* kCollectedHeaders[] = {"X-File-Path", "X-File-Name", "X-File-Offset"};
  server->collectHeaders(kCollectedHeaders, 3);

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

void FileTransferServer::handleRoot() const { server->send_P(200, "text/html", FILE_MANAGER_PAGE); }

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
  if (Storage.openFileForRead("XFER", partial.c_str(), file)) {
    size = file.fileSize64();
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

  std::string header = "attachment; filename=\"";
  header += basenameOf(path.c_str());
  header += '"';
  server->sendHeader("Content-Disposition", header.c_str());
  server->sendHeader("Cache-Control", "no-store");
  server->setContentLength(file.fileSize());
  server->send(200, "application/octet-stream", "");
  server->client().setNoDelay(true);
  server->client().setTimeout(kUploadSocketTimeoutMs);

  while (true) {
    const int n = file.read(buffer.get(), kChunkSize);
    if (n < 0) {
      LOG_ERR("XFER", "Download read failed: %s", path.c_str());
      break;
    }
    if (n == 0) {
      break;
    }
    if (!writeAll(server->client(), buffer.get(), static_cast<size_t>(n))) {
      const RadioSnap radio = radioSnap();
      LOG_ERR("XFER", "Download stalled: %s wifi=%d rssi=%d usb=%d heap=%u", path.c_str(), radio.status, radio.rssi,
              radio.usb, radio.heap);
      break;
    }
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
    upload.committed += n;
    pumpNetwork();
    if (before / kSyncStride != upload.committed / kSyncStride) {
      upload.file.flush();
      pumpNetwork();
    }
    off += n;
  }
}

void FileTransferServer::resetUpload() {
  upload.writeBufferPos = 0;
  upload.preallocatedSize = 0;
  upload.offset = 0;
  upload.committed = 0;
  upload.conflictSize = 0;
  upload.file = HalFile();
  upload.success = false;
  upload.rejected = false;
  upload.conflict = false;
  upload.rejectReason.clear();
  upload.destPath.clear();
  upload.partialPath.clear();
}

void FileTransferServer::closeUploadFile(bool publish) {
  if (upload.success) {
    flushWriteBuffer();
  }
  if (upload.file) {
    if (upload.preallocatedSize > upload.committed) {
      if (!upload.file.truncate(upload.committed)) {
        LOG_ERR("XFER", "Failed to trim %s", upload.partialPath.c_str());
        upload.success = false;
        const std::string partial = upload.partialPath;
        upload.file = HalFile();
        if (!partial.empty()) {
          Storage.remove(partial.c_str());
        }
        return;
      }
    }
    upload.file.flush();
    upload.file.close();
    upload.file = HalFile();
  }
  if (publish && upload.success && !publishPartial()) {
    upload.success = false;
  }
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

  upload.destPath = joinPath(dir.empty() ? "/" : dir.c_str(), name.c_str());
  upload.partialPath = partialFor(upload.destPath);
  if (!leftoverPartial.empty() && leftoverPartial != upload.partialPath) {
    Storage.remove(leftoverPartial.c_str());
  }
  upload.offset = offset;
  // FAT open/preAllocate can block; yield so lwIP can ACK bytes already in flight.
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
    // Full-file preAllocate of a large book can stall SPI long enough to trip
    // the task WDT and leave the card mid-FAT-update (needs a power cycle).
    if (contentLength > 0 && static_cast<uint64_t>(contentLength) <= kMaxPreallocateBytes) {
      pumpNetwork();
      if (upload.file.preAllocate(static_cast<uint64_t>(contentLength))) {
        upload.preallocatedSize = static_cast<uint64_t>(contentLength);
        LOG_INF("XFER", "preAllocate %d bytes", contentLength);
      } else {
        LOG_ERR("XFER", "preAllocate %d failed", contentLength);
      }
    }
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
  const uint64_t have = upload.file.fileSize64();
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
