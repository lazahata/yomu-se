#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

enum class HttpMethod : uint8_t { Get, Post, Other };

// Minimal single-threaded HTTP/1.1 server over lwIP sockets.
// Polled synchronously from the main loop (zero extra task stack, reusable
// request/stream buffers).
class HttpServer {
 public:
  struct RawHandler {
    // Return false from onStart/onWrite to stop reading the remaining body and
    // go straight to onRespond with a graceful close.
    std::function<bool()> onStart;
    std::function<bool(const uint8_t*, size_t)> onWrite;
    std::function<void()> onEnd;
    std::function<void()> onAbort;
    std::function<void()> onRespond;
  };

  explicit HttpServer(uint16_t port = 80);
  ~HttpServer();

  HttpServer(const HttpServer&) = delete;
  HttpServer& operator=(const HttpServer&) = delete;

  void on(const char* uri, HttpMethod method, std::function<void()> handler);
  void onRaw(const char* uri, HttpMethod method, RawHandler handler);
  void onNotFound(std::function<void()> handler);
  void collectHeaders(const char* const* names, size_t count);

  bool begin();
  void stop();
  void handleClient();

  // Request inspection (valid only inside a handler callback).
  bool hasArg(const char* name) const;
  std::string arg(const char* name) const;
  bool hasHeader(const char* name) const;
  std::string header(const char* name) const;
  int64_t contentLength() const { return reqContentLength; }

  // Response building.
  void sendHeader(const char* name, const char* value);
  void send(int status, const char* contentType, const char* body);
  void sendBytes(int status, const char* contentType, const uint8_t* data, size_t len);

  bool beginChunked(int status, const char* contentType);
  bool sendChunk(const char* data, size_t len);
  bool endChunked();

  bool beginStream(int status, const char* contentType, uint64_t totalLength);
  bool writeRaw(const uint8_t* data, size_t len);

 private:
  struct KeyValue {
    std::string key;
    std::string value;
  };

  struct Route {
    std::string uri;
    HttpMethod method;
    std::function<void()> handler;
  };

  struct RawRoute {
    std::string uri;
    HttpMethod method;
    RawHandler handler;
  };

  uint16_t port;
  int listenFd = -1;
  int activeFd = -1;
  int64_t reqContentLength = -1;

  std::vector<Route> routes;
  std::vector<RawRoute> rawRoutes;
  std::function<void()> notFoundHandler;
  std::vector<std::string> collectedHeaderNames;

  std::vector<KeyValue> reqArgs;
  std::vector<KeyValue> reqHeaders;
  std::vector<KeyValue> respHeaders;

  std::unique_ptr<char[]> hdrBuf;
  size_t hdrBufCap = 0;
  std::unique_ptr<uint8_t[]> streamBuf;
  size_t streamBufCap = 0;

  void resetRequestState();
  bool isCollectedHeader(const char* name, size_t nameLen) const;
  void parseQueryParams(const char* data, size_t len);
  bool sendStatusAndHeaders(int status, const char* contentType, const char* lengthLine);
  bool handleRawRequest(const RawRoute& route, const uint8_t* preview, size_t previewLen);
};
