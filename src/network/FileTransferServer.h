#pragma once

#include <HalStorage.h>

#include <memory>
#include <string>

#include "network/WritePacer.h"

class WebServer;

// HTTP-only (no WebSocket/WebDAV) file transfer server: serves a small static
// file manager page and a handful of JSON/file endpoints against the SD card.
class FileTransferServer {
 public:
  FileTransferServer();
  ~FileTransferServer();

  // Starts listening on port 80. Call once Wi-Fi is connected. Advertises
  // "x3.local" or "x4c.local" via mDNS depending on the running device.
  bool begin();
  void stop();
  void handleClient();
  bool isRunning() const { return running; }
  // Empty if mDNS didn't start (e.g. begin() not called or it failed).
  const std::string& hostname() const { return mdnsHostname; }

 private:
  std::unique_ptr<WebServer> server;
  bool running = false;
  bool mdnsStarted = false;
  std::string mdnsHostname;

  // Resumable chunked upload. The page declares the whole file up front
  // (/api/upload/begin with size + CRC-32), sends it as a sequence of
  // independent /api/upload/chunk POSTs, then calls /api/upload/commit.
  //
  // Nothing about a chunk is remembered across requests except `received`
  // and `residue`, so a dropped connection costs one chunk instead of the
  // whole book. Bytes land in `dest + ".part"`; `.part` is renamed onto the
  // destination only by commit, and only once the running CRC-32 over every
  // accepted byte equals the CRC the page declared. Progress is mirrored to
  // a `.part.meta` sidecar every kMetaStride bytes so a power loss resumes
  // from there instead of byte 0.
  //
  // The device holds no chunk buffer: HTTP_RAW_BUFLEN blocks are CRC'd and
  // written straight to the card in slices sized by WritePacer, yielding to
  // the Wi-Fi task between SPI bursts on the single-core C3. Chunk size is
  // adapted by the browser within the bounds advertised in each reply.
  struct Upload {
    HalFile file;
    std::string destPath;
    std::string partialPath;
    std::string metaPath;
    bool active = false;
    // Non-zero token assigned when a session opens so chunks, commits, and
    // cancels from an older tab or stale retry cannot touch a newer transfer.
    uint32_t id = 0;
    // Declared by the page at begin and used as the resume key: a sidecar
    // that disagrees belongs to a different file and is discarded.
    uint64_t size = 0;
    uint32_t crc = 0;
    // Bytes of `partialPath` this device has accepted and synced.
    uint64_t received = 0;
    // Running CRC-32 residue (init 0xFFFFFFFF, not yet final-xored) over
    // [0, received).
    uint32_t residue = 0xFFFFFFFFu;
    // `received` as of the last sidecar write.
    uint64_t metaReceived = 0;
  } upload;
  uint32_t nextUploadId = 1;
  uint32_t lastCommittedId = 0;
  std::string lastCommittedName;

  // Per-request state for one /api/upload/chunk POST. Reset at RAW_START and
  // cleared after sendChunkResponse().
  struct Chunk {
    // True once RAW_START ran for the current request (guards 0-byte bodies).
    bool started = false;
    // Bytes are being written to the card. False once the chunk has been
    // rejected, so RAW_WRITE drains the rest of the body harmlessly.
    bool accepting = false;
    uint64_t declared = 0;
    uint64_t written = 0;
    uint32_t expectCrc = 0;
    // CRC-32 residue over this chunk alone, checked against expectCrc and
    // combined into upload.residue once the chunk passes.
    uint32_t crc = 0xFFFFFFFFu;
    // Count of slices in this chunk that needed at least one retry.
    uint32_t retries = 0;
    // 0 until this request has an answer: set by the first rejection, or by
    // chunkEnd once the chunk is accepted.
    int status = 0;
    std::string body;
  } chunk;
  WritePacer pacer;

  void handleRoot() const;
  void handleStatus() const;
  void handleTimezone();
  void handleFileList() const;
  void handleDownload() const;
  void handleMkdir() const;
  void handleRename() const;
  void handleMove() const;
  void handleDelete() const;
  void handleNotFound() const;

  void handleUploadBegin();
  void handleUploadCommit();
  void handleUploadCancel();

  // Chunk bodies arrive through a custom RequestHandler so WebServer
  // bulk-reads them instead of parsing multipart boundaries byte-by-byte.
  // Offset and chunk checksum travel as headers (X-Up-Offset / X-Up-Crc):
  // the query string isn't parsed for raw-body requests.
  //
  // Non-owning: WebServer::addHandler() takes ownership and deletes every
  // registered handler in ~WebServer(), so this must NOT also be deleted
  // here (that previously caused a double-free/heap corruption on stop()).
  class ChunkHandler;
  ChunkHandler* chunkHandler = nullptr;
  void chunkStart();
  void chunkWrite(const uint8_t* data, size_t len);
  void chunkEnd();
  void chunkAbort();
  void sendChunkResponse();
  // Sets the status/body this request will answer with and stops accepting.
  void failChunk(int status, const char* error, uint32_t retryMs = 0);
  // Drop a half-written chunk: rewind the write cursor to `received` (keeping
  // any preallocated extent) or pause the session for recovery if seeking fails.
  void rollbackChunk();
  // Apply any pending WritePacer recovery, SPI clock change, or profile save
  // between requests, temporarily closing and reopening `upload.file` around
  // a remount.
  void applyPendingPacerAction();

  // {"id":N,"received":N,"size":N,"chunk":N,"chunkMax":N,"level":N,"levels":N,"paceMs":N[,...]}
  // Every upload endpoint answers with this so the page stays in step with the device.
  std::string progressJson(const char* error, uint32_t retryMs = 0) const;

  enum class VerifyResult : uint8_t { Ok, Mismatch, IoError };
  // Reads back `upload.partialPath` from the card and verifies its length and
  // CRC-32 match `upload.size`/`upload.crc` before publishing. When
  // `sendKeepAlive` is true, writes periodic JSON whitespace chunks to keep
  // the HTTP commit response alive across large files.
  VerifyResult verifyPartialOnCard(bool sendKeepAlive);

  bool conflictsWithActiveUpload(const std::string& normPath) const;

  // Opens `dest + ".part"`, resuming from the sidecar when it describes this
  // same file. Replaces any session already in progress.
  bool openUpload(const std::string& dest, uint64_t size, uint32_t crc);
  bool readMeta(uint64_t* received, uint32_t* residue) const;
  bool writeMeta();
  bool publishPartial();
  // Close the file, keeping `.part` and the sidecar so a later session can
  // resume from them.
  void closeUpload();
  // Close and delete `.part` and the sidecar.
  void discardUpload();
  // Drop the in-memory session. Files on the card are left as-is.
  void resetUpload();
};
