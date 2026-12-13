#pragma once

#include <cstdint>

// Per-book sidecar files under /.yomu keyed by FNV-1a of the book path.
// p_*.bin stores the last-read page; a_*/t_*/c_*.bin are legacy typesetter
// caches cleaned up on delete/replace.
namespace BookProgress {

uint32_t key(const char* bookPath);
uint32_t load(const char* bookPath);
void save(const char* bookPath, uint32_t page);
void removeFor(const char* bookPath);

}  // namespace BookProgress
