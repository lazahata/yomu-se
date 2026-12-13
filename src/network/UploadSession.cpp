#include "network/UploadSession.h"

#include <Arduino.h>
#include <Logging.h>
#include <Memory.h>
#include <WebServer.h>

#include <algorithm>
#include <cstdio>
#include <new>

#include "app/BookProgress.h"
#include "app/SdLog.h"
#include "network/TransferUtils.h"

namespace {
// Mirror progress to the sidecar this often. A power loss costs at most this
// much re-send; the cost is one tiny file rewrite per stride.
constexpr uint64_t kMetaStride = 1024ull * 1024;
constexpr uint64_t kMaxChunkBytes = 4ull * 1024 * 1024;
constexpr uint32_t kWriteErrorRetryMs = 350;
constexpr uint32_t kRecoveryRetryMs = 700;
const char kChunkUri[] = "/api/upload/chunk";

std::string committedJson(const std::string& name) {
  std::string body = "{\"ok\":true,\"name\":\"";
  xfer::appendJsonEscaped(body, name.c_str());
  body += "\"}";
  return body;
}
}  // namespace

class UploadSession::ChunkHandler : public RequestHandler {
  UploadSession& owner;

 public:
  explicit ChunkHandler(UploadSession& owner) : owner(owner) {}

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

bool UploadSession::attach(WebServer& webServer) {
  server = &webServer;

  // Query-string args aren't parsed for raw-body requests, so a chunk's
  // session id, offset, and checksum travel as headers.
  static const char* kCollectedHeaders[] = {"X-Up-Offset", "X-Up-Crc", "X-Up-Id"};
  server->collectHeaders(kCollectedHeaders, 3);

  // WebServer::addHandler() takes ownership and deletes handlers in ~WebServer().
  auto* handler = new (std::nothrow) ChunkHandler(*this);
  if (!handler) {
    LOG_ERR("XFER", "OOM: chunk handler");
    server = nullptr;
    return false;
  }
  server->addHandler(handler);
  server->on("/api/upload/begin", HTTP_POST, [this]() { handleBegin(); });
  server->on("/api/upload/commit", HTTP_POST, [this]() { handleCommit(); });
  server->on("/api/upload/cancel", HTTP_POST, [this]() { handleCancel(); });

  pacer.begin();
  return true;
}

void UploadSession::stop() {
  sdlog::setDeferred(false);
  // Keep `.part` and the sidecar so an interrupted transfer resumes on next begin().
  closeUpload();
  pacer.stop();
  server = nullptr;
}

bool UploadSession::conflictsWith(const std::string& normPath) const {
  if (!upload.active || upload.destPath.empty()) {
    return false;
  }
  if (normPath == "/" || normPath == upload.destPath) {
    return true;
  }
  return upload.destPath.size() > normPath.size() &&
         upload.destPath.compare(0, normPath.size(), normPath) == 0 && upload.destPath[normPath.size()] == '/';
}

bool UploadSession::parseOptionalUploadId(uint32_t& idOut) const {
  idOut = 0;
  if (!server->hasArg("id") || server->arg("id").isEmpty()) {
    return true;
  }
  uint64_t parsed = 0;
  if (!xfer::parseU64Strict(server->arg("id"), &parsed) || parsed > 0xFFFFFFFFull) {
    return false;
  }
  idOut = static_cast<uint32_t>(parsed);
  return true;
}

std::string UploadSession::progressJson(const char* error, const uint32_t retryMs) const {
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
    xfer::appendJsonEscaped(out, error);
    out += "\"";
  }
  out += "}";
  return out;
}

void UploadSession::resetUpload() { upload = State{}; }

void UploadSession::closeUpload() {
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

void UploadSession::discardUpload() {
  if (upload.file) {
    upload.file.close();
    upload.file = HalFile();
  }
  if (!upload.destPath.empty()) {
    xfer::removeUploadArtifacts(upload.destPath);
  }
  resetUpload();
}

bool UploadSession::readMeta(uint64_t* received, uint32_t* residue) const {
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
  if (version != 1 || storedSize != upload.size || static_cast<uint32_t>(storedCrc) != upload.crc ||
      storedReceived > upload.size) {
    return false;
  }
  *received = storedReceived;
  *residue = static_cast<uint32_t>(storedResidue);
  return true;
}

bool UploadSession::writeMeta() {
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
  const std::string tmpPath = xfer::metaTmpFor(upload.destPath);
  if (!Storage.writeFileAtomic(upload.metaPath.c_str(), tmpPath.c_str(), line, static_cast<size_t>(n))) {
    LOG_ERR("XFER", "Failed to save %s", upload.metaPath.c_str());
    return false;
  }
  upload.metaReceived = upload.received;
  return true;
}

bool UploadSession::reopenPartial(const uint64_t atOffset) {
  HalFile file = Storage.open(upload.partialPath.c_str(), O_RDWR);
  if (!file || file.isDirectory() || file.validLength() < atOffset || !file.seek64(atOffset)) {
    return false;
  }
  upload.file = std::move(file);
  return true;
}

UploadSession::VerifyResult UploadSession::verifyPartialOnCard() {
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
        xfer::pumpNetwork();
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
    cardCrc = xfer::crc32Feed(cardCrc, buf.get(), static_cast<size_t>(got));
    pos += static_cast<uint64_t>(got);
    if (pos >= nextKeepAlive) {
      server->sendContent(" ");
      nextKeepAlive = pos + (1024ull * 1024);
    }
    xfer::pumpNetwork();
  }
  const uint32_t finished = xfer::crc32Finish(cardCrc);
  if (finished != upload.crc) {
    LOG_ERR("XFER", "Card verify CRC mismatch %s got=%08lx want=%08lx", upload.destPath.c_str(),
            static_cast<unsigned long>(finished), static_cast<unsigned long>(upload.crc));
    return VerifyResult::Mismatch;
  }
  return VerifyResult::Ok;
}

bool UploadSession::publishPartial() {
  if (upload.partialPath.empty() || upload.destPath.empty()) {
    return false;
  }
  if (Storage.exists(upload.destPath.c_str()) && !Storage.remove(upload.destPath.c_str())) {
    LOG_ERR("XFER", "Failed to replace %s", upload.destPath.c_str());
    return false;
  }
  if (!Storage.rename(upload.partialPath.c_str(), upload.destPath.c_str())) {
    LOG_ERR("XFER", "Failed to publish %s", upload.destPath.c_str());
    return false;
  }
  BookProgress::removeFor(upload.destPath.c_str());
  return true;
}

bool UploadSession::openUpload(const std::string& dest, const uint64_t size, const uint32_t crc) {
  closeUpload();
  upload.destPath = dest;
  upload.partialPath = xfer::partialFor(dest);
  upload.metaPath = xfer::metaFor(dest);
  upload.size = size;
  upload.crc = crc;
  upload.id = nextUploadId++;
  if (nextUploadId == 0) {
    nextUploadId = 1;
  }

  uint64_t received = 0;
  uint32_t residue = 0xFFFFFFFFu;
  if (readMeta(&received, &residue)) {
    // Seek without truncating so any preallocated extent stays intact.
    if (reopenPartial(received)) {
      upload.received = received;
      upload.residue = residue;
      upload.metaReceived = received;
      upload.active = true;
      const xfer::RadioSnap radio = xfer::radioSnap();
      LOG_INF("XFER", "Resume %s at %llu of %llu id=%lu wifi=%d rssi=%d usb=%d heap=%u", dest.c_str(),
              static_cast<unsigned long long>(received), static_cast<unsigned long long>(size),
              static_cast<unsigned long>(upload.id), radio.status, radio.rssi, radio.usb, radio.heap);
      return true;
    }
    LOG_ERR("XFER", "Unusable partial for %s, starting over", dest.c_str());
  }

  xfer::removeUploadArtifacts(dest);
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
  // Reserve one contiguous extent so writes don't chase the FAT every 8 KB.
  xfer::pumpNetwork();
  if (!upload.file.preAllocate(size)) {
    LOG_INF("XFER", "No contiguous extent for %llu bytes, growing instead",
            static_cast<unsigned long long>(size));
  }
  xfer::pumpNetwork();
  writeMeta();
  const xfer::RadioSnap radio = xfer::radioSnap();
  LOG_INF("XFER", "Upload %s size=%llu crc=%08lx id=%lu wifi=%d rssi=%d usb=%d heap=%u", dest.c_str(),
          static_cast<unsigned long long>(size), static_cast<unsigned long>(crc),
          static_cast<unsigned long>(upload.id), radio.status, radio.rssi, radio.usb, radio.heap);
  return true;
}

void UploadSession::handleBegin() {
  server->sendHeader("Cache-Control", "no-store");
  if (!Storage.ready()) {
    pacer.requestRecovery();
  }
  if (pacer.needsBusAction()) {
    applyPendingPacerAction();
  }
  std::string dir;
  const String rawDir = server->hasArg("path") ? server->arg("path") : String("/");
  if (!xfer::normalizePath(rawDir.c_str(), &dir, true)) {
    LOG_ERR("XFER", "Rejected upload dir");
    server->send(403, "application/json", "{\"error\":\"Protected folder\"}");
    return;
  }
  const std::string name = server->hasArg("name") ? server->arg("name").c_str() : "";
  if (!xfer::validEntryName(name, true)) {
    LOG_ERR("XFER", "Rejected upload name");
    server->send(400, "application/json", "{\"error\":\"Invalid file name\"}");
    return;
  }
  if (xfer::isDisallowedBookExt(name.c_str())) {
    LOG_ERR("XFER", "Rejected disallowed upload ext");
    server->send(400, "application/json", "{\"error\":\"File type not allowed\"}");
    return;
  }
  uint64_t size = 0;
  if (!server->hasArg("size") || !xfer::parseU64Strict(server->arg("size"), &size) || size == 0) {
    server->send(400, "application/json", "{\"error\":\"Bad size\"}");
    return;
  }
  uint64_t crc = 0;
  if (!server->hasArg("crc") || !xfer::parseU64Strict(server->arg("crc"), &crc) || crc > 0xFFFFFFFFull) {
    server->send(400, "application/json", "{\"error\":\"Bad crc\"}");
    return;
  }

  const std::string dest = xfer::joinPath(dir.c_str(), name.c_str());
  {
    HalFile existing = Storage.open(dest.c_str());
    if (existing && existing.isDirectory()) {
      server->send(409, "application/json", "{\"error\":\"A folder with that name exists\"}");
      return;
    }
  }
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

void UploadSession::handleCommit() {
  server->sendHeader("Cache-Control", "no-store");
  uint32_t reqId = 0;
  if (!parseOptionalUploadId(reqId)) {
    server->send(400, "application/json", "{\"error\":\"Bad upload id\"}");
    return;
  }
  // Idempotent commit if the prior 200 reply was lost over Wi-Fi.
  if (reqId != 0 && reqId == lastCommittedId && !upload.active) {
    server->send(200, "application/json", committedJson(lastCommittedName).c_str());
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
  const uint32_t stored = xfer::crc32Finish(upload.residue);
  if (stored != upload.crc) {
    LOG_ERR("XFER", "Checksum mismatch %s got=%08lx want=%08lx", upload.destPath.c_str(),
            static_cast<unsigned long>(stored), static_cast<unsigned long>(upload.crc));
    discardUpload();
    server->send(422, "application/json", "{\"error\":\"checksum mismatch\"}");
    return;
  }
  if (!upload.file.truncate(upload.size) || !upload.file.sync()) {
    LOG_ERR("XFER", "Failed to finalize %s", upload.partialPath.c_str());
    closeUpload();
    server->send(500, "application/json", progressJson("could not finalize file").c_str());
    return;
  }

  // Stream a chunked 200 JSON reply with whitespace keep-alives during verification.
  sdlog::setDeferred(true);
  ScopedCleanup undeferLog([] { sdlog::setDeferred(false); });
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");

  auto finishChunked = [&](const std::string& json) {
    server->sendContent(json.c_str());
    server->sendContent("");
  };

  const VerifyResult verified = verifyPartialOnCard();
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
    resetUpload();
    finishChunked("{\"ok\":false,\"error\":\"could not store file\"}");
    return;
  }
  Storage.remove(xfer::metaTmpFor(dest).c_str());
  Storage.remove(upload.metaPath.c_str());
  lastCommittedId = committedId;
  lastCommittedName = xfer::basenameOf(dest.c_str());
  resetUpload();
  LOG_INF("XFER", "Stored %s (%llu bytes, crc=%08lx)", dest.c_str(), static_cast<unsigned long long>(bytes),
          static_cast<unsigned long>(stored));
  finishChunked(committedJson(lastCommittedName));
  sdlog::setDeferred(false);
  if (pacer.needsSave()) {
    applyPendingPacerAction();
  }
  sdlog::flush();
}

void UploadSession::handleCancel() {
  server->sendHeader("Cache-Control", "no-store");
  uint32_t reqId = 0;
  if (!parseOptionalUploadId(reqId)) {
    server->send(400, "application/json", "{\"error\":\"Bad upload id\"}");
    return;
  }
  if (upload.active) {
    if (reqId != 0 && reqId != upload.id) {
      server->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    LOG_INF("XFER", "Upload canceled: %s at %llu", upload.destPath.c_str(),
            static_cast<unsigned long long>(upload.received));
    discardUpload();
    server->send(200, "application/json", "{\"ok\":true}");
    return;
  }
  std::string dir;
  const String rawDir = server->hasArg("path") ? server->arg("path") : String("/");
  const std::string name = server->hasArg("name") ? server->arg("name").c_str() : "";
  if (xfer::normalizePath(rawDir.c_str(), &dir, true) && xfer::validEntryName(name, true)) {
    xfer::removeUploadArtifacts(xfer::joinPath(dir.c_str(), name.c_str()));
  }
  server->send(200, "application/json", "{\"ok\":true}");
}

void UploadSession::failChunk(const int status, const char* error, const uint32_t retryMs) {
  chunk.accepting = false;
  chunk.status = status;
  chunk.body = progressJson(error, retryMs);
}

void UploadSession::rollbackChunk() {
  chunk.accepting = false;
  if (!upload.active || !upload.file) {
    return;
  }
  if (upload.file.seek64(upload.received)) {
    return;
  }
  LOG_ERR("XFER", "Could not rewind %s to %llu, pausing session for recovery", upload.partialPath.c_str(),
          static_cast<unsigned long long>(upload.received));
  upload.file.close();
  resetUpload();
  pacer.requestRecovery();
}

void UploadSession::applyPendingPacerAction() {
  if (!pacer.needsBusAction()) {
    return;
  }
  if (!pacer.needsRemount()) {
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
  if (!mounted || !reopenPartial(upload.received)) {
    if (mounted) {
      LOG_ERR("XFER", "Reopen after remount failed for %s, resuming via begin", upload.partialPath.c_str());
    }
    resetUpload();
  }
}

void UploadSession::chunkStart() {
  sdlog::setDeferred(true);
  chunk = Chunk();
  chunk.started = true;
  server->client().setNoDelay(true);
  server->client().setTimeout(xfer::kChunkSocketTimeoutMs);

  if (!upload.active || !upload.file) {
    failChunk(409, "no upload in progress");
    return;
  }
  uint64_t reqId = 0;
  if (!server->hasHeader("X-Up-Id") || !xfer::parseU64Strict(server->header("X-Up-Id"), &reqId) ||
      reqId == 0 || reqId > 0xFFFFFFFFull) {
    failChunk(400, "bad X-Up-Id");
    return;
  }
  if (reqId != upload.id) {
    failChunk(409, "upload superseded");
    return;
  }
  uint64_t offset = 0;
  if (!server->hasHeader("X-Up-Offset") || !xfer::parseU64Strict(server->header("X-Up-Offset"), &offset)) {
    failChunk(400, "bad X-Up-Offset");
    return;
  }
  uint64_t declaredCrc = 0;
  if (!server->hasHeader("X-Up-Crc") || !xfer::parseU64Strict(server->header("X-Up-Crc"), &declaredCrc) ||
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

void UploadSession::chunkWrite(const uint8_t* data, const size_t len) {
  if (!chunk.accepting || !len) {
    xfer::pumpNetwork();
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
        delay(15 * attempt);
        xfer::pumpNetwork();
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
    chunk.crc = xfer::crc32Feed(chunk.crc, data + off, n);
    chunk.written += n;
    off += n;
    if (sliceYieldMs > 0) {
      delay(sliceYieldMs);
    }
    xfer::pumpNetwork();
  }
}

void UploadSession::chunkEnd() {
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
  const uint32_t finishedChunkCrc = xfer::crc32Finish(chunk.crc);
  if (finishedChunkCrc != chunk.expectCrc) {
    LOG_ERR("XFER", "Chunk checksum at %llu got=%08lx want=%08lx", static_cast<unsigned long long>(upload.received),
            static_cast<unsigned long>(finishedChunkCrc), static_cast<unsigned long>(chunk.expectCrc));
    rollbackChunk();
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
  const uint32_t combinedCrc = xfer::crc32Combine(xfer::crc32Finish(upload.residue), finishedChunkCrc, chunk.written);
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

void UploadSession::chunkAbort() {
  if (upload.active && upload.file && !pacer.needsRecovery()) {
    rollbackChunk();
    if (upload.active && upload.file) {
      writeMeta();
    }
  }
  const xfer::RadioSnap radio = xfer::radioSnap();
  LOG_ERR("XFER", "Chunk aborted: %s at %llu wifi=%d rssi=%d usb=%d heap=%u", upload.destPath.c_str(),
          static_cast<unsigned long long>(upload.received), radio.status, radio.rssi, radio.usb, radio.heap);
  chunk = Chunk();
  sdlog::setDeferred(false);
  applyPendingPacerAction();
}

void UploadSession::sendChunkResponse() {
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
