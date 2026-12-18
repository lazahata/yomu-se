#pragma once

#include <HalStorage.h>

#include <cstddef>
#include <cstdint>
#include <string>

#include "network/WritePacer.h"

class HttpServer;

// Resumable chunked upload session for FileTransferServer.
//
// The browser declares the file up front (/api/upload/begin with size + CRC-32),
// streams independent /api/upload/chunk POSTs straight to `dest + ".part"`
// paced by WritePacer, then calls /api/upload/commit which verifies the bytes
// on the SD card before publishing.
class UploadSession {
 public:
  // Registers /api/upload/* routes and the raw chunk handler on `server`.
  bool attach(HttpServer& server);
  void stop();
  bool ensureStorageReady();

  bool conflictsWith(const std::string& normPath) const;

 private:
  struct State {
    HalFile file;
    std::string destPath;
    std::string partialPath;
    std::string metaPath;
    bool active = false;
    uint32_t id = 0;
    uint64_t size = 0;
    uint32_t crc = 0;
    uint64_t received = 0;
    uint32_t residue = 0xFFFFFFFFu;
    uint64_t metaReceived = 0;
  } upload;

  struct Chunk {
    bool started = false;
    bool accepting = false;
    uint64_t declared = 0;
    uint64_t written = 0;
    uint32_t expectCrc = 0;
    uint32_t crc = 0xFFFFFFFFu;
    uint32_t retries = 0;
    int status = 0;
    std::string body;
  } chunk;

  HttpServer* server = nullptr;
  WritePacer pacer;
  uint32_t nextUploadId = 1;
  uint32_t lastCommittedId = 0;
  std::string lastCommittedName;

  void handleBegin();
  void handleCommit();
  void handleCancel();

  bool chunkStart();
  bool chunkWrite(const uint8_t* data, size_t len);
  void chunkEnd();
  void chunkAbort();
  void sendChunkResponse();

  void failChunk(int status, const char* error, uint32_t retryMs = 0);
  void rollbackChunk();
  void applyPendingPacerAction();

  bool parseOptionalUploadId(uint32_t& idOut) const;
  bool hasSpaceForUpload(const std::string& dest, uint64_t size) const;
  std::string progressJson(const char* error, uint32_t retryMs = 0) const;

  enum class VerifyResult : uint8_t { Ok, Mismatch, IoError, ClientGone };
  VerifyResult verifyPartialOnCard();

  bool reopenPartial(uint64_t atOffset);
  bool openUpload(const std::string& dest, uint64_t size, uint32_t crc);
  bool readMeta(uint64_t* received, uint32_t* residue) const;
  bool writeMeta();
  bool publishPartial();
  void closeUpload();
  void discardUpload();
  void resetUpload();
};
