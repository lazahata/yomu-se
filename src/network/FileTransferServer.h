#pragma once

#include <memory>
#include <string>

#include "network/UploadSession.h"

class HttpServer;

// HTTP-only file transfer server: serves the gzipped file manager page and
// CRUD / download endpoints against the SD card, delegating resumable chunked
// uploads to UploadSession.
class FileTransferServer {
 public:
  FileTransferServer();
  ~FileTransferServer();

  // Starts listening on port 80 and advertises "x3.local" via mDNS.
  bool begin();
  void stop();
  void handleClient();
  // Empty if mDNS didn't start.
  const std::string& hostname() const { return mdnsHostname; }

 private:
  std::unique_ptr<HttpServer> server;
  UploadSession uploads;
  bool mdnsStarted = false;
  std::string mdnsHostname;

  void sendJson(int status, const char* body) const;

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
};
