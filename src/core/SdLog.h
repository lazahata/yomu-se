#pragma once

// INF and ERR go to /.yomu/log.txt. DBG stays on Serial. Call begin() only
// after Storage.begin() succeeds.
namespace sdlog {
void begin();
void flush();
void poll();
}  // namespace sdlog
