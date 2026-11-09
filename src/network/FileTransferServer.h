#pragma once

#include <HalStorage.h>

#include <memory>
#include <string>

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

  // One upload at a time. The body is staged at `dest + ".part"` and renamed
  // over the destination only after a read-back of the card matches the bytes
  // just written and, when the page sends it, the whole-file CRC-32. A dropped
  // connection leaves any previous file intact and a retry can append from the
  // partial (X-File-Offset). Resume length is validLength, not the allocated
  // size: preAllocate used to make a half-written file look complete, and the
  // next attempt published it with HTTP 200. HTTP_RAW_BUFLEN chunks are
  // coalesced into a 16 KB buffer, then written in 4 KB slices so the Wi-Fi
  // task runs between SPI bursts on the single-core C3.
  struct UploadState {
    HalFile file;
    std::string destPath;
    std::string partialPath;
    std::string rejectReason;
    bool success = false;
    bool rejected = false;
    bool conflict = false;
    bool verifyFailed = false;
    uint64_t conflictSize = 0;
    uint64_t offset = 0;
    // Bytes of `partialPath` that match what this device accepted.
    uint64_t committed = 0;
    // Body length of this request, set before publish. committed must land on
    // offset + bodyBytes.
    uint64_t bodyBytes = 0;
    bool hasExpectSize = false;
    uint64_t expectSize = 0;
    bool hasExpectCrc = false;
    uint32_t expectCrc = 0;
    // Running CRC-32 residue (init 0xFFFFFFFF, not yet final-xored) of the
    // bytes accepted from this request.
    uint32_t streamCrc = 0xFFFFFFFFu;
    static constexpr size_t kWriteBufferSize = 16384;
    std::unique_ptr<uint8_t[]> writeBuffer;
    size_t writeBufferPos = 0;
  } upload;

  void handleRoot() const;
  void handleStatus() const;
  void handleTimezone();
  void handleFileList() const;
  void handlePartial() const;
  void handleDownload() const;
  void handleMkdir() const;
  void handleRename() const;
  void handleMove() const;
  void handleDelete() const;
  void handleNotFound() const;

  // Raw (non-multipart) upload: registered via a custom RequestHandler so
  // WebServer bulk-reads the body straight into our buffer instead of
  // parsing it byte-by-byte through multipart boundary matching. Path,
  // filename, and resume offset travel as request headers (X-File-Path /
  // X-File-Name / X-File-Offset) since the query string isn't parsed for
  // raw-body requests. See RawUploadHandler.
  //
  // Non-owning: WebServer::addHandler() takes ownership and deletes every
  // registered handler in ~WebServer(), so this must NOT also be deleted
  // here (that previously caused a double-free/heap corruption on stop()).
  class RawUploadHandler;
  RawUploadHandler* uploadHandler = nullptr;
  void handleUploadStart();
  void handleUploadChunk(const uint8_t* data, size_t len);
  void handleUploadEnd(size_t totalBytes);
  void handleUploadAbort();
  void sendUploadResponse() const;
  void writeUploadBytes(const uint8_t* data, size_t len);
  void flushWriteBuffer();
  // Sync, then CRC the bytes on the card. False means do not publish.
  bool verifyStoredUpload();
  // Flush, trim a torn tail, and close. `publish` renames `.part` onto the
  // destination only after verifyStoredUpload. The partial is kept when
  // `publish` is false. A failed verify deletes it.
  void closeUploadFile(bool publish);
  bool publishPartial();
  // Drop the in-memory upload. The `.part` file on the card is left as-is.
  void resetUpload();
};
