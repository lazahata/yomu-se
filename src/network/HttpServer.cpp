#include "network/HttpServer.h"

#include <HalTime.h>
#include <Logging.h>
#include <Memory.h>
#include <lwip/sockets.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

#include "network/TransferUtils.h"

namespace {

constexpr size_t kMaxHeaderBytes = 1536;
constexpr size_t kMaxFormBodyBytes = 2048;
constexpr size_t kStreamBufSize = 4096;
constexpr size_t kStreamFallbackBufSize = 1024;

const char* statusReason(const int status) {
  switch (status) {
    case 200:
      return "OK";
    case 400:
      return "Bad Request";
    case 403:
      return "Forbidden";
    case 404:
      return "Not Found";
    case 409:
      return "Conflict";
    case 413:
      return "Payload Too Large";
    case 422:
      return "Unprocessable Content";
    case 431:
      return "Request Header Fields Too Large";
    case 500:
      return "Internal Server Error";
    case 503:
      return "Service Unavailable";
    default:
      return "OK";
  }
}

int hexVal(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

std::string urlDecode(const char* data, const size_t len) {
  std::string out;
  out.reserve(len);
  for (size_t i = 0; i < len; ++i) {
    if (data[i] == '+') {
      out.push_back(' ');
    } else if (data[i] == '%' && i + 2 < len) {
      const int hi = hexVal(data[i + 1]);
      const int lo = hexVal(data[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
      } else {
        out.push_back(data[i]);
      }
    } else {
      out.push_back(data[i]);
    }
  }
  return out;
}

bool iequals(const char* a, const size_t aLen, const char* b) {
  const size_t bLen = strlen(b);
  return aLen == bLen && strncasecmp(a, b, aLen) == 0;
}

const char* findHeaderEnd(const char* buf, const size_t len) {
  if (len < 4) {
    return nullptr;
  }
  for (size_t i = 0; i + 3 < len; ++i) {
    if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
      return buf + i;
    }
  }
  return nullptr;
}

}  // namespace

HttpServer::HttpServer(const uint16_t port) : port(port) {}

HttpServer::~HttpServer() { stop(); }

void HttpServer::on(const char* uri, const HttpMethod method, std::function<void()> handler) {
  routes.push_back({uri ? uri : "", method, std::move(handler)});
}

void HttpServer::onRaw(const char* uri, const HttpMethod method, RawHandler handler) {
  rawRoutes.push_back({uri ? uri : "", method, std::move(handler)});
}

void HttpServer::onNotFound(std::function<void()> handler) { notFoundHandler = std::move(handler); }

void HttpServer::collectHeaders(const char* const* names, const size_t count) {
  collectedHeaderNames.clear();
  collectedHeaderNames.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    if (names[i]) {
      collectedHeaderNames.emplace_back(names[i]);
    }
  }
}

bool HttpServer::begin() {
  stop();
  listenFd = socket(AF_INET, SOCK_STREAM, 0);
  if (listenFd < 0) {
    LOG_ERR("HTTP", "socket() failed (errno=%d)", errno);
    return false;
  }

  const int one = 1;
  (void)setsockopt(listenFd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

  const int flags = fcntl(listenFd, F_GETFL, 0);
  if (flags >= 0) {
    (void)fcntl(listenFd, F_SETFL, flags | O_NONBLOCK);
  }

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(port);
  if (bind(listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    LOG_ERR("HTTP", "bind(%u) failed (errno=%d)", static_cast<unsigned>(port), errno);
    close(listenFd);
    listenFd = -1;
    return false;
  }
  if (listen(listenFd, 4) != 0) {
    LOG_ERR("HTTP", "listen() failed (errno=%d)", errno);
    close(listenFd);
    listenFd = -1;
    return false;
  }
  return true;
}

void HttpServer::stop() {
  if (activeFd >= 0) {
    close(activeFd);
    activeFd = -1;
  }
  if (listenFd >= 0) {
    close(listenFd);
    listenFd = -1;
  }
}

void HttpServer::resetRequestState() {
  reqContentLength = -1;
  reqArgs.clear();
  reqHeaders.clear();
  respHeaders.clear();
}

bool HttpServer::isCollectedHeader(const char* name, const size_t nameLen) const {
  for (const auto& wanted : collectedHeaderNames) {
    if (iequals(name, nameLen, wanted.c_str())) {
      return true;
    }
  }
  return false;
}

void HttpServer::parseQueryParams(const char* data, const size_t len) {
  size_t pos = 0;
  while (pos < len) {
    const char* amp = static_cast<const char*>(memchr(data + pos, '&', len - pos));
    const size_t partLen = amp ? static_cast<size_t>(amp - (data + pos)) : (len - pos);
    if (partLen > 0) {
      const char* part = data + pos;
      const char* eq = static_cast<const char*>(memchr(part, '=', partLen));
      if (eq) {
        const size_t kLen = static_cast<size_t>(eq - part);
        const size_t vLen = partLen - kLen - 1;
        reqArgs.push_back({urlDecode(part, kLen), urlDecode(eq + 1, vLen)});
      } else {
        reqArgs.push_back({urlDecode(part, partLen), ""});
      }
    }
    if (!amp) {
      break;
    }
    pos += partLen + 1;
  }
}

bool HttpServer::hasArg(const char* name) const {
  if (!name) return false;
  for (const auto& kv : reqArgs) {
    if (kv.key == name) return true;
  }
  return false;
}

std::string HttpServer::arg(const char* name) const {
  if (!name) return "";
  for (const auto& kv : reqArgs) {
    if (kv.key == name) return kv.value;
  }
  return "";
}

bool HttpServer::hasHeader(const char* name) const {
  if (!name) return false;
  for (const auto& kv : reqHeaders) {
    if (strcasecmp(kv.key.c_str(), name) == 0) return true;
  }
  return false;
}

std::string HttpServer::header(const char* name) const {
  if (!name) return "";
  for (const auto& kv : reqHeaders) {
    if (strcasecmp(kv.key.c_str(), name) == 0) return kv.value;
  }
  return "";
}

void HttpServer::sendHeader(const char* name, const char* value) {
  if (!name || !value) return;
  respHeaders.push_back({name, value});
}

bool HttpServer::sendStatusAndHeaders(const int status, const char* contentType, const char* lengthLine) {
  if (activeFd < 0) return false;
  std::string head;
  head.reserve(256);
  char statusLine[64];
  snprintf(statusLine, sizeof(statusLine), "HTTP/1.1 %d %s\r\n", status, statusReason(status));
  head += statusLine;
  if (contentType && contentType[0] != '\0') {
    head += "Content-Type: ";
    head += contentType;
    head += "\r\n";
  }
  if (lengthLine && lengthLine[0] != '\0') {
    head += lengthLine;
    head += "\r\n";
  }
  for (const auto& kv : respHeaders) {
    head += kv.key;
    head += ": ";
    head += kv.value;
    head += "\r\n";
  }
  head += "Connection: close\r\n\r\n";
  respHeaders.clear();
  return xfer::writeAll(activeFd, reinterpret_cast<const uint8_t*>(head.data()), head.size());
}

void HttpServer::send(const int status, const char* contentType, const char* body) {
  const char* text = body ? body : "";
  sendBytes(status, contentType, reinterpret_cast<const uint8_t*>(text), strlen(text));
}

void HttpServer::sendBytes(const int status, const char* contentType, const uint8_t* data, const size_t len) {
  char lenLine[48];
  snprintf(lenLine, sizeof(lenLine), "Content-Length: %lu", static_cast<unsigned long>(len));
  if (!sendStatusAndHeaders(status, contentType, lenLine)) {
    return;
  }
  if (len > 0 && data) {
    (void)xfer::writeAll(activeFd, data, len);
  }
}

bool HttpServer::beginChunked(const int status, const char* contentType) {
  return sendStatusAndHeaders(status, contentType, "Transfer-Encoding: chunked");
}

bool HttpServer::sendChunk(const char* data, const size_t len) {
  if (activeFd < 0) return false;
  if (len == 0) return true;
  char prefix[20];
  const int pLen = snprintf(prefix, sizeof(prefix), "%lx\r\n", static_cast<unsigned long>(len));
  if (pLen <= 0) return false;
  if (!xfer::writeAll(activeFd, reinterpret_cast<const uint8_t*>(prefix), static_cast<size_t>(pLen))) {
    return false;
  }
  if (!xfer::writeAll(activeFd, reinterpret_cast<const uint8_t*>(data), len)) {
    return false;
  }
  return xfer::writeAll(activeFd, reinterpret_cast<const uint8_t*>("\r\n"), 2);
}

bool HttpServer::sendChunk(const char* str) { return str ? sendChunk(str, strlen(str)) : true; }

bool HttpServer::endChunked() {
  if (activeFd < 0) return false;
  return xfer::writeAll(activeFd, reinterpret_cast<const uint8_t*>("0\r\n\r\n"), 5);
}

bool HttpServer::beginStream(const int status, const char* contentType, const uint64_t totalLength) {
  char lenLine[48];
  snprintf(lenLine, sizeof(lenLine), "Content-Length: %llu", static_cast<unsigned long long>(totalLength));
  return sendStatusAndHeaders(status, contentType, lenLine);
}

bool HttpServer::writeRaw(const uint8_t* data, const size_t len) {
  if (activeFd < 0) return false;
  return xfer::writeAll(activeFd, data, len);
}

void HttpServer::handleRawRequest(const RawRoute& route, const uint8_t* preview, const size_t previewLen) {
  if (route.handler.onStart) {
    route.handler.onStart();
  }

  uint64_t remaining = reqContentLength > 0 ? static_cast<uint64_t>(reqContentLength) : 0;
  if (remaining > 0 && previewLen > 0) {
    const size_t take = remaining < previewLen ? static_cast<size_t>(remaining) : previewLen;
    if (route.handler.onWrite) {
      route.handler.onWrite(preview, take);
    }
    remaining -= take;
  }

  if (remaining > 0) {
    size_t bufCap = kStreamBufSize;
    auto buf = makeUniqueNoThrow<uint8_t[]>(bufCap);
    if (!buf) {
      bufCap = kStreamFallbackBufSize;
      buf = makeUniqueNoThrow<uint8_t[]>(bufCap);
    }
    if (!buf) {
      LOG_ERR("HTTP", "OOM: raw stream buffer");
      if (route.handler.onAbort) {
        route.handler.onAbort();
      }
      send(500, "application/json", "{\"error\":\"Out of memory\"}");
      return;
    }

    while (remaining > 0) {
      xfer::pumpNetwork();
      const size_t want = remaining < bufCap ? static_cast<size_t>(remaining) : bufCap;
      const int n = recv(activeFd, buf.get(), want, 0);
      if (n <= 0) {
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (route.handler.onAbort) {
          route.handler.onAbort();
        }
        return;
      }
      if (route.handler.onWrite) {
        route.handler.onWrite(buf.get(), static_cast<size_t>(n));
      }
      remaining -= static_cast<uint64_t>(n);
    }
  }

  if (route.handler.onEnd) {
    route.handler.onEnd();
  }
  if (route.handler.onRespond) {
    route.handler.onRespond();
  }
}

void HttpServer::handleClient() {
  if (listenFd < 0) {
    return;
  }

  const int fd = accept(listenFd, nullptr, nullptr);
  if (fd < 0) {
    return;
  }

  const int one = 1;
  (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  const timeval tv{static_cast<time_t>(xfer::kChunkSocketTimeoutMs / 1000),
                   static_cast<suseconds_t>((xfer::kChunkSocketTimeoutMs % 1000) * 1000)};
  (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  activeFd = fd;
  resetRequestState();

  char hdrBuf[kMaxHeaderBytes];
  size_t totalRead = 0;
  const char* hdrEnd = nullptr;
  while (totalRead < sizeof(hdrBuf)) {
    xfer::pumpNetwork();
    const int n = recv(fd, hdrBuf + totalRead, sizeof(hdrBuf) - totalRead, 0);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) {
        continue;
      }
      break;
    }
    totalRead += static_cast<size_t>(n);
    hdrEnd = findHeaderEnd(hdrBuf, totalRead);
    if (hdrEnd) {
      break;
    }
  }

  if (!hdrEnd) {
    if (totalRead >= sizeof(hdrBuf)) {
      send(431, "text/plain", "Headers too large");
    }
    close(fd);
    activeFd = -1;
    return;
  }

  const size_t headerBlockLen = static_cast<size_t>(hdrEnd - hdrBuf);
  const size_t bodyOffset = headerBlockLen + 4;
  const uint8_t* preview = reinterpret_cast<const uint8_t*>(hdrBuf + bodyOffset);
  const size_t previewLen = totalRead - bodyOffset;

  // Parse request line: METHOD SP TARGET SP HTTP/1.x\r\n
  const char* firstCrlf = static_cast<const char*>(memchr(hdrBuf, '\r', headerBlockLen));
  if (!firstCrlf || firstCrlf + 1 >= hdrEnd || firstCrlf[1] != '\n') {
    send(400, "text/plain", "Bad request");
    close(fd);
    activeFd = -1;
    return;
  }
  const size_t reqLineLen = static_cast<size_t>(firstCrlf - hdrBuf);
  const char* sp1 = static_cast<const char*>(memchr(hdrBuf, ' ', reqLineLen));
  if (!sp1) {
    send(400, "text/plain", "Bad request");
    close(fd);
    activeFd = -1;
    return;
  }
  const size_t methodLen = static_cast<size_t>(sp1 - hdrBuf);
  HttpMethod method = HttpMethod::Other;
  if (methodLen == 3 && memcmp(hdrBuf, "GET", 3) == 0) {
    method = HttpMethod::Get;
  } else if (methodLen == 4 && memcmp(hdrBuf, "POST", 4) == 0) {
    method = HttpMethod::Post;
  }

  const char* targetStart = sp1 + 1;
  const size_t afterMethod = reqLineLen - methodLen - 1;
  const char* sp2 = static_cast<const char*>(memchr(targetStart, ' ', afterMethod));
  if (!sp2 || sp2 == targetStart) {
    send(400, "text/plain", "Bad request");
    close(fd);
    activeFd = -1;
    return;
  }
  const size_t targetLen = static_cast<size_t>(sp2 - targetStart);
  const char* qMark = static_cast<const char*>(memchr(targetStart, '?', targetLen));
  std::string uri;
  const char* queryStart = nullptr;
  size_t queryLen = 0;
  if (qMark) {
    uri.assign(targetStart, static_cast<size_t>(qMark - targetStart));
    queryStart = qMark + 1;
    queryLen = targetLen - static_cast<size_t>(qMark - targetStart) - 1;
  } else {
    uri.assign(targetStart, targetLen);
  }

  // Parse headers.
  bool isFormUrlEncoded = false;
  bool expectContinue = false;
  const char* line = firstCrlf + 2;
  while (line < hdrEnd) {
    const char* cr = static_cast<const char*>(memchr(line, '\r', static_cast<size_t>(hdrEnd - line)));
    const char* lineEnd = cr ? cr : hdrEnd;
    const size_t lineLen = static_cast<size_t>(lineEnd - line);
    const char* colon = static_cast<const char*>(memchr(line, ':', lineLen));
    if (colon) {
      const char* name = line;
      const size_t nameLen = static_cast<size_t>(colon - line);
      const char* val = colon + 1;
      while (val < lineEnd && (*val == ' ' || *val == '\t')) {
        ++val;
      }
      const char* valEnd = lineEnd;
      while (valEnd > val && (valEnd[-1] == ' ' || valEnd[-1] == '\t')) {
        --valEnd;
      }
      const size_t valLen = static_cast<size_t>(valEnd - val);

      if (iequals(name, nameLen, "Content-Length")) {
        char numBuf[24];
        if (valLen > 0 && valLen < sizeof(numBuf)) {
          memcpy(numBuf, val, valLen);
          numBuf[valLen] = '\0';
          char* endPtr = nullptr;
          const long long parsed = strtoll(numBuf, &endPtr, 10);
          if (endPtr && *endPtr == '\0' && parsed >= 0) {
            reqContentLength = static_cast<int64_t>(parsed);
          }
        }
      } else if (iequals(name, nameLen, "Content-Type")) {
        if (valLen >= 33 && strncasecmp(val, "application/x-www-form-urlencoded", 33) == 0) {
          isFormUrlEncoded = true;
        }
      } else if (iequals(name, nameLen, "Expect")) {
        if (iequals(val, valLen, "100-continue")) {
          expectContinue = true;
        }
      }

      if (isCollectedHeader(name, nameLen)) {
        reqHeaders.push_back({std::string(name, nameLen), std::string(val, valLen)});
      }
    }
    if (!cr || cr + 2 > hdrEnd) {
      break;
    }
    line = cr + 2;
  }

  if (expectContinue) {
    static constexpr char kContinue[] = "HTTP/1.1 100 Continue\r\n\r\n";
    (void)xfer::writeAll(fd, reinterpret_cast<const uint8_t*>(kContinue), sizeof(kContinue) - 1);
  }

  // Raw streaming routes (e.g. POST /api/upload/chunk) bypass body buffering.
  for (const auto& rr : rawRoutes) {
    if (rr.method == method && rr.uri == uri) {
      handleRawRequest(rr, preview, previewLen);
      close(fd);
      activeFd = -1;
      return;
    }
  }

  if (queryStart && queryLen > 0) {
    parseQueryParams(queryStart, queryLen);
  }

  if (method == HttpMethod::Post && isFormUrlEncoded && reqContentLength > 0) {
    if (static_cast<size_t>(reqContentLength) > kMaxFormBodyBytes) {
      send(413, "text/plain", "Body too large");
      close(fd);
      activeFd = -1;
      return;
    }
    const size_t bodyLen = static_cast<size_t>(reqContentLength);
    std::string formBody;
    formBody.resize(bodyLen);
    size_t got = std::min(previewLen, bodyLen);
    if (got > 0) {
      memcpy(&formBody[0], preview, got);
    }
    while (got < bodyLen) {
      xfer::pumpNetwork();
      const int n = recv(fd, &formBody[got], bodyLen - got, 0);
      if (n <= 0) {
        if (n < 0 && errno == EINTR) {
          continue;
        }
        close(fd);
        activeFd = -1;
        return;
      }
      got += static_cast<size_t>(n);
    }
    parseQueryParams(formBody.data(), formBody.size());
  }

  bool handled = false;
  for (const auto& r : routes) {
    if (r.method == method && r.uri == uri) {
      if (r.handler) {
        r.handler();
      }
      handled = true;
      break;
    }
  }
  if (!handled && notFoundHandler) {
    notFoundHandler();
  }

  close(fd);
  activeFd = -1;
}
