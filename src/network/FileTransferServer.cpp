#include "network/FileTransferServer.h"

#include <HalClock.h>
#include <HalGPIO.h>
#include <HalStorage.h>
#include <HalTime.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_heap_caps.h>
#include <mdns.h>

#include <cstdint>
#include <cstdio>
#include <string>

#include "app/BookProgress.h"
#include "app/SdLog.h"
#include "app/Settings.h"
#include "app/Version.h"
#include "network/HttpServer.h"
#include "network/TransferUtils.h"
#include "network/WifiManager.h"
#include "network/html/FileManagerPage.generated.h"

namespace {
constexpr size_t kMaxListEntries = 256;
}  // namespace

FileTransferServer::FileTransferServer() = default;
FileTransferServer::~FileTransferServer() { stop(); }

void FileTransferServer::sendJson(const int status, const char* body) const {
  server->sendHeader("Cache-Control", "no-store");
  server->send(status, "application/json", body);
}

bool FileTransferServer::begin() {
  // Keep SD log writes buffered in RAM for the whole transfer session so
  // [XFER] log lines never thrash SdFat's sector cache or open /.yomu/log.txt
  // during card errors or remounts.
  sdlog::setDeferred(true);

  server = makeUniqueNoThrow<HttpServer>(80);
  if (!server) {
    sdlog::setDeferred(false);
    LOG_ERR("XFER", "OOM: HttpServer");
    return false;
  }

  if (!uploads.attach(*server)) {
    server.reset();
    sdlog::setDeferred(false);
    return false;
  }

  server->on("/", HttpMethod::Get, [this]() { handleRoot(); });
  server->on("/api/status", HttpMethod::Get, [this]() { handleStatus(); });
  server->on("/api/time", HttpMethod::Post, [this]() { handleTime(); });
  server->on("/api/files", HttpMethod::Get, [this]() { handleFileList(); });
  server->on("/download", HttpMethod::Get, [this]() { handleDownload(); });
  server->on("/mkdir", HttpMethod::Post, [this]() { handleMkdir(); });
  server->on("/rename", HttpMethod::Post, [this]() { handleRename(); });
  server->on("/move", HttpMethod::Post, [this]() { handleMove(); });
  server->on("/delete", HttpMethod::Post, [this]() { handleDelete(); });
  server->onNotFound([this]() { handleNotFound(); });

  if (!server->begin()) {
    uploads.stop();
    server.reset();
    sdlog::setDeferred(false);
    return false;
  }

  mdnsHostname = gpio.shortName();
  mdnsStarted = (mdns_init() == ESP_OK && mdns_hostname_set(mdnsHostname.c_str()) == ESP_OK &&
                 mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0) == ESP_OK);
  const xfer::RadioSnap radio = xfer::radioSnap();
  const unsigned maxAlloc = static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  if (mdnsStarted) {
    LOG_INF("XFER", "Server started on port 80, mdns=%s.local freeHeap=%u maxAlloc=%u wifi=%d rssi=%d usb=%d",
            mdnsHostname.c_str(), radio.heap, maxAlloc, radio.status, radio.rssi, radio.usb);
  } else {
    mdns_free();
    LOG_ERR("XFER", "mDNS failed to start");
    mdnsHostname.clear();
    LOG_INF("XFER", "Server started on port 80, freeHeap=%u maxAlloc=%u wifi=%d rssi=%d usb=%d", radio.heap, maxAlloc,
            radio.status, radio.rssi, radio.usb);
  }
  return true;
}

void FileTransferServer::stop() {
  uploads.stop();
  if (mdnsStarted) {
    mdns_free();
    mdnsStarted = false;
    mdnsHostname.clear();
  }
  if (server) {
    server->stop();
    server.reset();
  }
  LOG_INF("XFER", "Server stopped");
  sdlog::setDeferred(false);
  sdlog::flush();
}

void FileTransferServer::handleClient() {
  if (server) {
    server->handleClient();
  }
}

void FileTransferServer::handleRoot() const {
  server->sendHeader("Content-Encoding", "gzip");
  server->sendHeader("Cache-Control", "no-store");
  server->sendBytes(200, "text/html; charset=utf-8", kFileManagerPageGz, kFileManagerPageGzLen);
}

void FileTransferServer::handleStatus() const {
  std::string json;
  json.reserve(256);
  json += "{\"version\":\"";
  xfer::appendJsonEscaped(json, YOMU_VERSION);
  json += "\",\"ip\":\"";
  xfer::appendJsonEscaped(json, wifiManager.localIp().c_str());
  json += "\",\"ssid\":\"";
  xfer::appendJsonEscaped(json, wifiManager.connectedSsid().c_str());
  json += "\",\"freeHeap\":";
  json += std::to_string(static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_8BIT)));
  json += ",\"uptime\":";
  json += std::to_string(static_cast<unsigned long>(millis() / 1000));
  json += ",\"utcOffsetQ\":";
  json += std::to_string(static_cast<unsigned>(settings.clockUtcOffsetQ));
  json += ",\"tzManual\":";
  json += (settings.clockHasBeenSynced == Settings::kClockTzManual) ? "true" : "false";
  json += ",\"rtc\":";
  json += halClock.isAvailable() ? "true" : "false";
  json += "}";
  sendJson(200, json.c_str());
}

void FileTransferServer::handleTime() {
  const bool hasTime = server->hasArg("h") || server->hasArg("m") || server->hasArg("s");
  const bool hasOffset = server->hasArg("offsetQ");
  if (!hasTime && !hasOffset) {
    sendJson(400, "{\"ok\":false,\"error\":\"Missing time or offsetQ\"}");
    return;
  }

  uint64_t hour = 0;
  uint64_t minute = 0;
  uint64_t second = 0;
  if (hasTime) {
    if (!server->hasArg("h") || !server->hasArg("m") || !server->hasArg("s") ||
        !xfer::parseU64Strict(server->arg("h"), &hour) || hour > 23 ||
        !xfer::parseU64Strict(server->arg("m"), &minute) || minute > 59 ||
        !xfer::parseU64Strict(server->arg("s"), &second) || second > 59) {
      sendJson(400, "{\"ok\":false,\"error\":\"Invalid UTC time\"}");
      return;
    }
  }

  uint8_t newOffsetQ = settings.clockUtcOffsetQ;
  uint8_t newTzMode = settings.clockHasBeenSynced;
  if (hasOffset) {
    uint64_t parsed = 0;
    if (!xfer::parseU64Strict(server->arg("offsetQ"), &parsed) || parsed > Settings::kUtcOffsetMax) {
      sendJson(400, "{\"ok\":false,\"error\":\"offsetQ must be 0-104\"}");
      return;
    }
    newOffsetQ = static_cast<uint8_t>(parsed);
    const bool manual = server->hasArg("manual") && server->arg("manual") == "1";
    newTzMode = manual ? Settings::kClockTzManual : Settings::kClockTzAuto;
  }

  bool rtcSet = false;
  if (hasTime) {
    if (halClock.isAvailable()) {
      if (!halClock.setUtc(static_cast<uint8_t>(hour), static_cast<uint8_t>(minute), static_cast<uint8_t>(second))) {
        sendJson(500, "{\"ok\":false,\"error\":\"Could not set RTC\"}");
        return;
      }
      rtcSet = true;
      LOG_INF("XFER", "RTC set to %02u:%02u:%02u UTC", static_cast<unsigned>(hour), static_cast<unsigned>(minute),
              static_cast<unsigned>(second));
    } else if (!hasOffset) {
      sendJson(503, "{\"ok\":false,\"error\":\"RTC not available\"}");
      return;
    }
  }

  if (hasOffset && (settings.clockUtcOffsetQ != newOffsetQ || settings.clockHasBeenSynced != newTzMode)) {
    if (!uploads.ensureStorageReady()) {
      sendJson(503, "{\"ok\":false,\"error\":\"SD card unavailable\"}");
      return;
    }
    const uint8_t prevQ = settings.clockUtcOffsetQ;
    const uint8_t prevMode = settings.clockHasBeenSynced;
    settings.clockUtcOffsetQ = newOffsetQ;
    settings.clockHasBeenSynced = newTzMode;
    if (!settings.save()) {
      settings.clockUtcOffsetQ = prevQ;
      settings.clockHasBeenSynced = prevMode;
      sendJson(500, "{\"ok\":false,\"error\":\"Could not save timezone\"}");
      return;
    }
    LOG_INF("XFER", "Timezone set to q=%u (%s)", static_cast<unsigned>(newOffsetQ),
            newTzMode == Settings::kClockTzManual ? "manual" : "auto");
  }

  char json[96];
  snprintf(json, sizeof(json), "{\"ok\":true,\"rtc\":%s,\"utcOffsetQ\":%u}",
           (hasTime ? rtcSet : halClock.isAvailable()) ? "true" : "false",
           static_cast<unsigned>(settings.clockUtcOffsetQ));
  sendJson(200, json);
}

void FileTransferServer::handleFileList() {
  if (!uploads.ensureStorageReady()) {
    sendJson(503, "{\"error\":\"SD card unavailable\"}");
    return;
  }
  std::string path;
  const std::string rawArg = server->hasArg("path") ? server->arg("path") : std::string("/");
  if (!xfer::normalizePath(rawArg.c_str(), &path, true)) {
    sendJson(403, "{\"error\":\"Protected path\"}");
    return;
  }

  HalFile dir = Storage.open(path.c_str());
  if (!dir || !dir.isDirectory()) {
    sendJson(404, "[]");
    return;
  }

  auto name = makeUniqueNoThrow<char[]>(HalFile::kMaxNameBytes);
  if (!name) {
    LOG_ERR("XFER", "OOM: file list name");
    sendJson(500, "{\"error\":\"Out of memory\"}");
    return;
  }

  // Stream the JSON array in small chunks so a 256-entry directory never
  // allocates two 20-40 KB buffers at once on the PSRAM-less X3.
  server->sendHeader("Cache-Control", "no-store");
  if (!server->beginChunked(200, "application/json")) {
    return;
  }

  std::string out;
  out.reserve(1024);
  out.push_back('[');
  bool first = true;
  size_t listed = 0;
  for (HalFile file = dir.openNextFile(); file; file = dir.openNextFile()) {
    xfer::pumpNetwork();
    if (listed >= kMaxListEntries) {
      break;
    }
    if (file.getName(name.get(), HalFile::kMaxNameBytes) == 0) {
      LOG_ERR("XFER", "Skipping file with unreadable name");
      continue;
    }
    if (xfer::isProtectedSegment(name.get())) {
      continue;
    }
    if (!first) {
      out.push_back(',');
    }
    first = false;
    ++listed;
    const bool isDir = file.isDirectory();
    out += "{\"name\":\"";
    xfer::appendJsonEscaped(out, name.get());
    out += "\",\"size\":";
    out += std::to_string(isDir ? 0ull : file.fileSize64());
    out += ",\"isDirectory\":";
    out += isDir ? "true" : "false";
    out += "}";
    if (out.size() >= 512) {
      if (!server->sendChunk(out.data(), out.size())) {
        return;
      }
      out.clear();
    }
  }
  out.push_back(']');
  (void)server->sendChunk(out.data(), out.size());
  (void)server->endChunked();
}

void FileTransferServer::handleDownload() {
  if (!uploads.ensureStorageReady()) {
    server->send(503, "text/plain", "SD card unavailable");
    return;
  }
  if (!server->hasArg("path")) {
    server->send(400, "text/plain", "Missing path");
    return;
  }
  std::string path;
  if (!xfer::normalizePath(server->arg("path").c_str(), &path, false)) {
    server->send(403, "text/plain", "Protected file");
    return;
  }

  HalFile file;
  if (!Storage.openFileForRead("XFER", path.c_str(), file) || file.isDirectory()) {
    server->send(404, "text/plain", "File not found");
    return;
  }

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
  xfer::appendDispositionFilename(header, xfer::basenameOf(path.c_str()));
  header += '"';
  server->sendHeader("Content-Disposition", header.c_str());
  server->sendHeader("Cache-Control", "no-store");
  if (!server->beginStream(200, "application/octet-stream", bytes)) {
    return;
  }

  uint64_t sent = 0;
  while (sent < bytes) {
    const uint64_t left = bytes - sent;
    const size_t want = left < kChunkSize ? static_cast<size_t>(left) : kChunkSize;
    const int n = file.read(buffer.get(), want);
    if (n <= 0 || static_cast<size_t>(n) > want) {
      LOG_ERR("XFER", "Download read failed: %s at %llu", path.c_str(), static_cast<unsigned long long>(sent));
      break;
    }
    if (!server->writeRaw(buffer.get(), static_cast<size_t>(n))) {
      const xfer::RadioSnap radio = xfer::radioSnap();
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

void FileTransferServer::handleMkdir() {
  if (!uploads.ensureStorageReady()) {
    server->send(503, "text/plain", "SD card unavailable");
    return;
  }
  if (!server->hasArg("name")) {
    server->send(400, "text/plain", "Missing name");
    return;
  }
  std::string parent;
  const std::string rawParent = server->hasArg("path") ? server->arg("path") : std::string("/");
  if (!xfer::normalizePath(rawParent.c_str(), &parent, true)) {
    server->send(403, "text/plain", "Protected folder");
    return;
  }
  const std::string name = server->arg("name");
  if (!xfer::validEntryName(name, false)) {
    server->send(400, "text/plain", "Invalid folder name");
    return;
  }
  const std::string full = xfer::joinPath(parent.c_str(), name.c_str());
  if (Storage.mkdir(full.c_str(), false)) {
    server->send(200, "text/plain", "OK");
  } else {
    server->send(500, "text/plain", "Could not create folder");
  }
}

void FileTransferServer::handleRename() {
  if (!uploads.ensureStorageReady()) {
    server->send(503, "text/plain", "SD card unavailable");
    return;
  }
  if (!server->hasArg("path") || !server->hasArg("name")) {
    server->send(400, "text/plain", "Missing path or name");
    return;
  }
  std::string oldPath;
  if (!xfer::normalizePath(server->arg("path").c_str(), &oldPath, false)) {
    server->send(403, "text/plain", "Protected file");
    return;
  }
  const std::string newName = server->arg("name");
  if (!xfer::validEntryName(newName, false) || xfer::isDisallowedBookExt(newName.c_str())) {
    server->send(400, "text/plain", "Invalid name");
    return;
  }
  const std::string dir = xfer::dirnameOf(oldPath.c_str());
  const std::string newPath = xfer::joinPath(dir.c_str(), newName.c_str());
  if (uploads.conflictsWith(oldPath) || uploads.conflictsWith(newPath)) {
    server->send(409, "text/plain", "Upload in progress");
    return;
  }
  if (Storage.rename(oldPath.c_str(), newPath.c_str())) {
    BookProgress::removeFor(oldPath.c_str());
    server->send(200, "text/plain", "OK");
  } else {
    server->send(500, "text/plain", "Rename failed");
  }
}

void FileTransferServer::handleMove() {
  if (!uploads.ensureStorageReady()) {
    server->send(503, "text/plain", "SD card unavailable");
    return;
  }
  if (!server->hasArg("path") || !server->hasArg("dest")) {
    server->send(400, "text/plain", "Missing path or dest");
    return;
  }
  std::string oldPath;
  if (!xfer::normalizePath(server->arg("path").c_str(), &oldPath, false)) {
    server->send(403, "text/plain", "Protected file");
    return;
  }
  std::string dest;
  if (!xfer::normalizePath(server->arg("dest").c_str(), &dest, true)) {
    server->send(403, "text/plain", "Protected folder");
    return;
  }
  const std::string newPath = xfer::joinPath(dest.c_str(), xfer::basenameOf(oldPath.c_str()));
  if (uploads.conflictsWith(oldPath) || uploads.conflictsWith(newPath)) {
    server->send(409, "text/plain", "Upload in progress");
    return;
  }
  if (Storage.rename(oldPath.c_str(), newPath.c_str())) {
    BookProgress::removeFor(oldPath.c_str());
    server->send(200, "text/plain", "OK");
  } else {
    server->send(500, "text/plain", "Move failed");
  }
}

void FileTransferServer::handleDelete() {
  if (!uploads.ensureStorageReady()) {
    server->send(503, "text/plain", "SD card unavailable");
    return;
  }
  if (!server->hasArg("path")) {
    server->send(400, "text/plain", "Missing path");
    return;
  }
  std::string path;
  if (!xfer::normalizePath(server->arg("path").c_str(), &path, false)) {
    server->send(403, "text/plain", "Protected path");
    return;
  }
  if (uploads.conflictsWith(path)) {
    server->send(409, "text/plain", "Upload in progress");
    return;
  }
  HalFile file = Storage.open(path.c_str());
  const bool isDir = file && file.isDirectory();
  file = HalFile();  // close before remove/rmdir
  bool ok = false;
  if (isDir) {
    ok = xfer::deleteDirContents(path.c_str()) && Storage.rmdir(path.c_str());
  } else if (Storage.remove(path.c_str())) {
    BookProgress::removeFor(path.c_str());
    ok = true;
  }
  if (ok) {
    xfer::removeUploadArtifacts(path);
    LOG_INF("XFER", "Deleted %s", path.c_str());
    server->send(200, "text/plain", "OK");
  } else {
    LOG_ERR("XFER", "Delete failed: %s", path.c_str());
    server->send(500, "text/plain", isDir ? "Could not delete folder" : "Delete failed");
  }
}

void FileTransferServer::handleNotFound() const { server->send(404, "text/plain", "Not found"); }
