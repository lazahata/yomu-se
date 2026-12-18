#include "Xtc.h"

#include <Gfx.h>
#include <HalTime.h>
#include <Logging.h>
#include <esp_heap_caps.h>
#include <miniz.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

static_assert(sizeof(xtc::Header) == 56, "XTC header is 56 bytes");
static_assert(sizeof(xtc::PageTableEntry) == 16, "page table entry is 16 bytes");
static_assert(sizeof(xtc::PageHeader) == 22, "XTG page header is 22 bytes");

uint8_t* XtcBook::pageBuffer = nullptr;
size_t XtcBook::pageBufferCapacity = 0;
uint8_t* XtcBook::inflateBuffer = nullptr;
void* XtcBook::inflateState = nullptr;

bool isXtcPath(const char* path) {
  if (!path) {
    return false;
  }
  const size_t n = std::strlen(path);
  return n >= 4 && strcasecmp(path + (n - 4), ".xtc") == 0;
}

namespace {
// Round buffer growth up to a fixed granularity so repeated regrowth (compressed
// page sizes vary page-to-page) converges on a small set of block sizes instead
// of a new exact byte count every time a slightly-bigger page is seen. Most
// "new max" pages then already fit the current (rounded-up) capacity and need
// no malloc/free at all, which is what was fragmenting the heap: distinctly
// sized free()/malloc() cycles scattered variously-sized holes through the same
// region, so a later ~18-20 KB request could fail even with more than that much
// free heap in aggregate (see XTC OOM logs with freeHeap >> largestFreeBlock).
constexpr size_t kBufferGrowthBlock = 4096;
size_t roundUpToBlock(const size_t size) {
  return (size + (kBufferGrowthBlock - 1)) & ~(kBufferGrowthBlock - 1);
}

void logHeap(const char* what) {
  LOG_INF("XTC", "%s: freeHeap=%u largestFreeBlock=%u", what, static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
          static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
}

// SD streaming window for ROM tinfl_decompress(): 4 KB aligns cleanly with
// 512-byte FAT sectors while staying small enough to reserve without fragmenting heap.
constexpr size_t kInflateChunk = 4096;

bool inflateFromFile(HalFile& file, size_t remaining, uint8_t* dst, const size_t dstSize, tinfl_decompressor* decomp,
                     uint8_t* inBuf, const size_t inCap, bool& ioError, int& statusOut, size_t& decodedOut,
                     size_t& remainingOut) {
  tinfl_init(decomp);
  size_t inPos = 0;
  size_t inAvail = 0;
  size_t outPos = 0;

  for (;;) {
    if (inAvail == 0 && remaining > 0) {
      inPos = 0;
      const size_t want = remaining < inCap ? remaining : inCap;
      const int got = file.read(inBuf, want);
      if (got <= 0) {
        ioError = true;
        statusOut = -100;
        decodedOut = outPos;
        remainingOut = remaining;
        return false;
      }
      inAvail = static_cast<size_t>(got);
      remaining -= inAvail;
    }

    size_t inBytes = inAvail;
    size_t outBytes = dstSize - outPos;
    const mz_uint32 flags =
        TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF | (remaining > 0 ? TINFL_FLAG_HAS_MORE_INPUT : 0u);
    const tinfl_status status =
        tinfl_decompress(decomp, inBuf + inPos, &inBytes, dst, dst + outPos, &outBytes, flags);

    inPos += inBytes;
    inAvail -= inBytes;
    outPos += outBytes;

    if (status == TINFL_STATUS_DONE) {
      statusOut = static_cast<int>(status);
      decodedOut = outPos;
      remainingOut = remaining + inAvail;
      return outPos == dstSize;
    }
    if (status == TINFL_STATUS_NEEDS_MORE_INPUT) {
      if (remaining == 0 && (inAvail == 0 || (inBytes == 0 && outBytes == 0))) {
        statusOut = static_cast<int>(status);
        decodedOut = outPos;
        remainingOut = remaining + inAvail;
        return false;
      }
      if (inAvail > 0 && inPos > 0) {
        memmove(inBuf, inBuf + inPos, inAvail);
        inPos = 0;
      }
      if (inAvail > 0 && remaining > 0 && inAvail < inCap) {
        const size_t space = inCap - inAvail;
        const size_t want = remaining < space ? remaining : space;
        const int got = file.read(inBuf + inAvail, want);
        if (got <= 0) {
          ioError = true;
          statusOut = -100;
          decodedOut = outPos;
          remainingOut = remaining;
          return false;
        }
        inAvail += static_cast<size_t>(got);
        remaining -= static_cast<size_t>(got);
      }
      continue;
    }
    statusOut = static_cast<int>(status);
    decodedOut = outPos;
    remainingOut = remaining + inAvail;
    return false;
  }
}

// malloc the new block first so a failure keeps the existing buffer instead of
// dropping it on the floor (free-then-malloc lost the old page on OOM and then
// still had nothing to decode into).
bool growBuffer(uint8_t*& buf, size_t& cap, const size_t needed) {
  if (needed == 0) {
    return false;
  }
  if (buf != nullptr && cap >= needed) {
    return true;
  }
  const size_t newCap = roundUpToBlock(needed);
  uint8_t* next = static_cast<uint8_t*>(malloc(newCap));
  if (!next) {
    return false;
  }
  free(buf);
  buf = next;
  cap = newCap;
  return true;
}
}  // namespace

bool XtcBook::reserveScratchBuffers(const uint16_t maxWidth, const uint16_t maxHeight) {
  // Panel size is landscape; pages are the swapped portrait. Take the larger
  // 1-bit plane so a full-frame page fits either way.
  const size_t asPassed = ((static_cast<size_t>(maxWidth) + 7) / 8) * maxHeight;
  const size_t swapped = ((static_cast<size_t>(maxHeight) + 7) / 8) * maxWidth;
  const size_t bitmapSize = asPassed > swapped ? asPassed : swapped;
  if (!inflateBuffer) {
    inflateBuffer = static_cast<uint8_t*>(malloc(kInflateChunk));
  }
  if (!inflateState) {
    inflateState = malloc(sizeof(tinfl_decompressor));
  }
  if (growBuffer(pageBuffer, pageBufferCapacity, bitmapSize)) {
    logHeap("Reserved page buffer");
    return true;
  }
  LOG_ERR("XTC", "Failed to reserve page buffer (%lu bytes): freeHeap=%u largestFreeBlock=%u",
          static_cast<unsigned long>(bitmapSize), static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
          static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
  return false;
}

void XtcBook::releaseScratchBuffers() {
  free(pageBuffer);
  pageBuffer = nullptr;
  pageBufferCapacity = 0;
  free(inflateBuffer);
  inflateBuffer = nullptr;
  free(inflateState);
  inflateState = nullptr;
  logHeap("Released scratch buffers");
}

XtcBook::~XtcBook() { close(); }

void XtcBook::closeFile() {
  if (file.isOpen()) {
    file.close();
  }
}

void XtcBook::close() {
  closeFile();
  // pageBuffer is intentionally NOT freed here: it's a static scratch buffer
  // sized for the panel's worst-case page, kept alive for the app's lifetime
  // rather than reacquired (and possibly failing to find a large-enough
  // contiguous block) every time a book is reopened. Only the logical
  // "nothing decoded yet" state resets.
  loadedPageIndex = 0xFFFFFFFFu;
  pageTableWindowStart = 0;
  pageTableWindowCount = 0;
  clusterLruCount = 0;
  opened = false;
  defaultWidth = 0;
  defaultHeight = 0;
  bookTitle[0] = '\0';
  memset(&header, 0, sizeof(header));
  chapters.clear();
  chaptersAvailable = false;
  chaptersLoaded = false;
  chaptersBroken = false;
}

bool XtcBook::ensureOpen() {
  if (file.isOpen()) {
    return true;
  }
  return Storage.openFileForRead("XTC", filepath, file);
}

xtc::Error XtcBook::open(const char* path) {
  close();
  if (!path || path[0] == '\0') {
    LOG_ERR("XTC", "Empty path");
    error = xtc::Error::FileNotFound;
    return error;
  }
  snprintf(filepath, sizeof(filepath), "%s", path);

  if (!Storage.openFileForRead("XTC", filepath, file)) {
    LOG_ERR("XTC", "Not found %s", filepath);
    error = xtc::Error::FileNotFound;
    return error;
  }

  error = readHeader();
  if (error != xtc::Error::Ok) {
    closeFile();
    return error;
  }
  chaptersAvailable = (header.hasChapters == 1 && header.pageTableOffset >= sizeof(header));
  if (header.hasMetadata) {
    error = readMetadata();
    if (error != xtc::Error::Ok) {
      closeFile();
      return error;
    }
  }
  if (bookTitle[0] == '\0') {
    const char* slash = strrchr(filepath, '/');
    const char* name = slash ? slash + 1 : filepath;
    snprintf(bookTitle, sizeof(bookTitle), "%s", name);
  }

  error = loadPageTable();
  if (error != xtc::Error::Ok) {
    closeFile();
    LOG_ERR("XTC", "Page table: %s", xtc::errorName(error));
    return error;
  }

  if (file.probeContiguous()) {
    LOG_DBG("XTC", "File is contiguous");
  } else {
    LOG_DBG("XTC", "File is not contiguous");
  }

  opened = true;
  LOG_INF("XTC", "Opened %s (%u pages, %dx%d, title='%s') freeHeap=%u largestFreeBlock=%u", filepath,
          header.pageCount, defaultWidth, defaultHeight, bookTitle,
          static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
          static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
  return xtc::Error::Ok;
}

xtc::Error XtcBook::readHeader() {
  uint8_t raw[sizeof(xtc::Header)];
  const size_t n = static_cast<size_t>(file.read(raw, sizeof(raw)));
  if (n != sizeof(raw)) {
    LOG_ERR("XTC", "Short header read (%u of %u)", static_cast<unsigned>(n), static_cast<unsigned>(sizeof(raw)));
    return xtc::Error::ReadError;
  }
  memcpy(&header, raw, sizeof(header));

  if (header.magic != xtc::XTC_MAGIC) {
    LOG_ERR("XTC", "Bad magic 0x%08lX (need XTC)", static_cast<unsigned long>(header.magic));
    return xtc::Error::InvalidMagic;
  }

  const bool validVersion =
      (header.versionMajor == 1 && header.versionMinor == 0) || (header.versionMajor == 0 && header.versionMinor == 1);
  if (!validVersion) {
    LOG_ERR("XTC", "Unsupported version %u.%u", header.versionMajor, header.versionMinor);
    return xtc::Error::InvalidVersion;
  }
  if (header.pageCount == 0) {
    LOG_ERR("XTC", "Header pageCount is 0");
    return xtc::Error::CorruptedHeader;
  }
  return xtc::Error::Ok;
}

size_t XtcBook::decodedBitmapBytes(const uint16_t width, const uint16_t height) const {
  return ((static_cast<size_t>(width) + 7) / 8) * static_cast<size_t>(height);
}

xtc::Error XtcBook::readMetadata() {
  const uint64_t metaBase = header.metadataOffset >= sizeof(header) ? header.metadataOffset : 0x38;
  char titleBuf[sizeof(bookTitle)] = {};
  if (!file.seek64(metaBase)) {
    LOG_ERR("XTC", "Seek title failed");
    return xtc::Error::ReadError;
  }
  if (file.read(titleBuf, sizeof(titleBuf) - 1) < 0) {
    LOG_ERR("XTC", "Read title failed");
    return xtc::Error::ReadError;
  }
  snprintf(bookTitle, sizeof(bookTitle), "%s", titleBuf);
  return xtc::Error::Ok;
}

xtc::Error XtcBook::loadPageTable() {
  pageTableWindowStart = 0;
  pageTableWindowCount = 0;
  clusterLruCount = 0;
  const uint64_t fileSize = file.fileSize64();
  if (header.pageCount == 0 || header.pageTableOffset < sizeof(header) ||
      header.pageTableOffset >= fileSize || fileSize - header.pageTableOffset < sizeof(xtc::PageTableEntry)) {
    LOG_ERR("XTC", "Page table missing (count=%u offset=%llu size=%llu)", header.pageCount,
            static_cast<unsigned long long>(header.pageTableOffset), static_cast<unsigned long long>(fileSize));
    return xtc::Error::CorruptedHeader;
  }

  // First row only: default pixel size. The window is left empty so the first
  // real lookup (often a resumed page, not 0) recenters around that page.
  if (!file.seek64(header.pageTableOffset)) {
    LOG_ERR("XTC", "Page table seek failed");
    return xtc::Error::ReadError;
  }
  xtc::PageTableEntry first{};
  if (static_cast<size_t>(file.read(reinterpret_cast<uint8_t*>(&first), sizeof(first))) != sizeof(first)) {
    LOG_ERR("XTC", "First page table entry unreadable");
    return xtc::Error::ReadError;
  }
  defaultWidth = first.width;
  defaultHeight = first.height;
  return xtc::Error::Ok;
}

bool XtcBook::ensurePageTableWindow(const uint32_t pageIndex) {
  if (pageTableWindowCount > 0 && pageIndex >= pageTableWindowStart &&
      pageIndex < pageTableWindowStart + pageTableWindowCount) {
    return true;
  }
  if (header.pageCount == 0 || header.pageTableOffset == 0 || !ensureOpen()) {
    return false;
  }

  uint32_t start = pageIndex >= kPageTableLookbehind ? pageIndex - kPageTableLookbehind : 0;
  if (start + kPageTableWindowSize > header.pageCount) {
    start = header.pageCount > kPageTableWindowSize
                ? static_cast<uint32_t>(header.pageCount - kPageTableWindowSize)
                : 0;
  }
  const uint32_t remaining = static_cast<uint32_t>(header.pageCount) - start;
  const uint16_t count =
      remaining < kPageTableWindowSize ? static_cast<uint16_t>(remaining) : kPageTableWindowSize;
  if (count == 0) {
    return false;
  }

  const uint64_t offset =
      header.pageTableOffset + static_cast<uint64_t>(start) * sizeof(xtc::PageTableEntry);
  const size_t bytes = static_cast<size_t>(count) * sizeof(xtc::PageTableEntry);
  if (!file.seek64(offset) ||
      static_cast<size_t>(file.read(reinterpret_cast<uint8_t*>(pageTableWindow), bytes)) != bytes) {
    pageTableWindowCount = 0;
    LOG_ERR("XTC", "Page table window read failed (start=%lu count=%u)", static_cast<unsigned long>(start),
            count);
    return false;
  }
  pageTableWindowStart = start;
  pageTableWindowCount = count;
  LOG_DBG("XTC", "Page table window [%lu, %lu)", static_cast<unsigned long>(start),
          static_cast<unsigned long>(start + count));
  return true;
}

xtc::Error XtcBook::readPageTableEntry(const uint32_t pageIndex, xtc::PageInfo& info) {
  if (pageIndex >= header.pageCount) {
    return xtc::Error::PageOutOfRange;
  }
  if (header.pageTableOffset == 0) {
    return xtc::Error::CorruptedHeader;
  }
  if (ensurePageTableWindow(pageIndex)) {
    const xtc::PageTableEntry& entry = pageTableWindow[pageIndex - pageTableWindowStart];
    info.offset = entry.dataOffset;
    info.size = entry.dataSize;
    info.width = entry.width;
    info.height = entry.height;
    return xtc::Error::Ok;
  }
  // Window refill failed; still try a single row so the page can load.
  if (!ensureOpen()) {
    return xtc::Error::FileNotFound;
  }
  const uint64_t entryOffset =
      header.pageTableOffset + static_cast<uint64_t>(pageIndex) * sizeof(xtc::PageTableEntry);
  if (!file.seek64(entryOffset)) {
    LOG_ERR("XTC", "Page table entry %lu seek failed", static_cast<unsigned long>(pageIndex));
    return xtc::Error::ReadError;
  }
  xtc::PageTableEntry entry{};
  if (static_cast<size_t>(file.read(reinterpret_cast<uint8_t*>(&entry), sizeof(entry))) != sizeof(entry)) {
    LOG_ERR("XTC", "Page table entry %lu unreadable", static_cast<unsigned long>(pageIndex));
    return xtc::Error::ReadError;
  }
  info.offset = entry.dataOffset;
  info.size = entry.dataSize;
  info.width = entry.width;
  info.height = entry.height;
  return xtc::Error::Ok;
}

uint32_t XtcBook::clusterLruLookup(const uint32_t pageIndex) {
  for (uint8_t i = 0; i < clusterLruCount; ++i) {
    if (clusterLru[i].pageIndex != pageIndex) {
      continue;
    }
    const uint32_t cluster = clusterLru[i].cluster;
    if (i != 0) {
      const ClusterLruSlot hit = clusterLru[i];
      memmove(&clusterLru[1], &clusterLru[0], static_cast<size_t>(i) * sizeof(ClusterLruSlot));
      clusterLru[0] = hit;
    }
    return cluster;
  }
  return 0;
}

void XtcBook::clusterLruRemember(const uint32_t pageIndex, const uint32_t cluster) {
  if (cluster == 0) {
    return;
  }
  uint8_t found = clusterLruCount;
  for (uint8_t i = 0; i < clusterLruCount; ++i) {
    if (clusterLru[i].pageIndex == pageIndex) {
      found = i;
      break;
    }
  }
  if (found == 0 && clusterLruCount > 0 && clusterLru[0].pageIndex == pageIndex) {
    clusterLru[0].cluster = cluster;
    return;
  }
  const ClusterLruSlot slot{pageIndex, cluster};
  if (found < clusterLruCount) {
    memmove(&clusterLru[1], &clusterLru[0], static_cast<size_t>(found) * sizeof(ClusterLruSlot));
    clusterLru[0] = slot;
    return;
  }
  const uint8_t shift = clusterLruCount < kClusterLruSize ? clusterLruCount : static_cast<uint8_t>(kClusterLruSize - 1);
  if (shift > 0) {
    memmove(&clusterLru[1], &clusterLru[0], static_cast<size_t>(shift) * sizeof(ClusterLruSlot));
  }
  clusterLru[0] = slot;
  if (clusterLruCount < kClusterLruSize) {
    ++clusterLruCount;
  }
}

xtc::Error XtcBook::loadPageData(const uint32_t pageIndex, const xtc::PageInfo& page) {
  loadedPageIndex = 0xFFFFFFFFu;
  if (!ensureOpen()) {
    return xtc::Error::FileNotFound;
  }

  const size_t bitmapSize = decodedBitmapBytes(page.width, page.height);
  const size_t totalOnDisk = page.size;

  if (totalOnDisk < sizeof(xtc::PageHeader)) {
    LOG_ERR("XTC", "Page %lu on-disk size %lu too small for header", static_cast<unsigned long>(pageIndex),
            static_cast<unsigned long>(totalOnDisk));
    return xtc::Error::CorruptedHeader;
  }

  if (!growBuffer(pageBuffer, pageBufferCapacity, bitmapSize)) {
    LOG_ERR("XTC", "Failed to allocate page buffer (%lu bytes): freeHeap=%u largestFreeBlock=%u",
            static_cast<unsigned long>(bitmapSize), static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
    return xtc::Error::OutOfMemory;
  }

  const uint32_t tSeek = millis();
  bool clusterHit = false;
  const uint32_t cachedCluster = clusterLruLookup(pageIndex);
  if (cachedCluster != 0) {
    file.setPos(page.offset, cachedCluster);
    clusterHit = true;
  } else if (!file.seek64(page.offset)) {
    LOG_ERR("XTC", "Seek page %lu offset %llu failed", static_cast<unsigned long>(pageIndex),
            static_cast<unsigned long long>(page.offset));
    return xtc::Error::ReadError;
  } else {
    uint64_t pos = 0;
    uint32_t cluster = 0;
    if (file.getPos(&pos, &cluster)) {
      clusterLruRemember(pageIndex, cluster);
    }
  }
  const uint32_t seekMs = millis() - tSeek;

  xtc::PageHeader pageHeader{};
  if (static_cast<size_t>(file.read(reinterpret_cast<uint8_t*>(&pageHeader), sizeof(pageHeader))) !=
      sizeof(pageHeader)) {
    LOG_ERR("XTC", "Short page header read for page %lu", static_cast<unsigned long>(pageIndex));
    return xtc::Error::ReadError;
  }
  if (pageHeader.magic != xtc::XTG_MAGIC) {
    LOG_ERR("XTC", "Bad page magic 0x%08lX (need XTG)", static_cast<unsigned long>(pageHeader.magic));
    return xtc::Error::InvalidMagic;
  }
  if (pageHeader.width != page.width || pageHeader.height != page.height) {
    LOG_ERR("XTC", "Page %lu size mismatch: header=%ux%u table=%ux%u", static_cast<unsigned long>(pageIndex),
            pageHeader.width, pageHeader.height, page.width, page.height);
    return xtc::Error::CorruptedHeader;
  }

  const uint32_t hdrMs = millis() - tSeek - seekMs;
  const uint32_t tBody = millis();

  if (pageHeader.compression == 0) {
    if (pageHeader.dataSize != bitmapSize || totalOnDisk != sizeof(xtc::PageHeader) + bitmapSize) {
      LOG_ERR("XTC", "Unsupported page %lu encoding: compression=0 dataSize=%lu expected=%lu",
              static_cast<unsigned long>(pageIndex), static_cast<unsigned long>(pageHeader.dataSize),
              static_cast<unsigned long>(bitmapSize));
      return xtc::Error::CorruptedHeader;
    }
    if (static_cast<size_t>(file.read(pageBuffer, bitmapSize)) != bitmapSize) {
      LOG_ERR("XTC", "Short page body read for page %lu", static_cast<unsigned long>(pageIndex));
      return xtc::Error::ReadError;
    }
  } else if (pageHeader.compression == 1) {
    const size_t compressedSize = static_cast<size_t>(pageHeader.dataSize);
    if (compressedSize != totalOnDisk - sizeof(xtc::PageHeader)) {
      LOG_ERR("XTC", "Page %lu compressed size mismatch: dataSize=%lu on-disk=%lu",
              static_cast<unsigned long>(pageIndex), static_cast<unsigned long>(pageHeader.dataSize),
              static_cast<unsigned long>(totalOnDisk));
      return xtc::Error::CorruptedHeader;
    }
    if (!inflateBuffer) {
      inflateBuffer = static_cast<uint8_t*>(malloc(kInflateChunk));
      if (!inflateBuffer) {
        LOG_ERR("XTC", "Failed to allocate inflate buffer");
        return xtc::Error::OutOfMemory;
      }
    }
    if (!inflateState) {
      inflateState = malloc(sizeof(tinfl_decompressor));
      if (!inflateState) {
        LOG_ERR("XTC", "Failed to allocate inflate state");
        return xtc::Error::OutOfMemory;
      }
    }
    bool ioError = false;
    int tinflStatus = 0;
    size_t decodedLen = 0;
    size_t remaining = compressedSize;
    if (!inflateFromFile(file, compressedSize, pageBuffer, bitmapSize, static_cast<tinfl_decompressor*>(inflateState),
                         inflateBuffer, kInflateChunk, ioError, tinflStatus, decodedLen, remaining)) {
      LOG_ERR("XTC", "Page %lu decompression failed: status=%d io=%d decoded=%lu expected=%lu remaining=%u",
              static_cast<unsigned long>(pageIndex), tinflStatus, ioError ? 1 : 0,
              static_cast<unsigned long>(decodedLen), static_cast<unsigned long>(bitmapSize),
              static_cast<unsigned>(remaining));
      return ioError ? xtc::Error::ReadError : xtc::Error::DecodeFailed;
    }
  } else {
    LOG_ERR("XTC", "Page %lu has unsupported compression id %u", static_cast<unsigned long>(pageIndex),
            pageHeader.compression);
    return xtc::Error::CorruptedHeader;
  }

  loadedPageIndex = pageIndex;
  LOG_INF("PERF", "load p=%lu comp=%u cluster=%d seek=%lums hdr=%lums body=%lums disk=%lu dec=%lu",
          static_cast<unsigned long>(pageIndex + 1), pageHeader.compression, clusterHit ? 1 : 0,
          static_cast<unsigned long>(seekMs), static_cast<unsigned long>(hdrMs),
          static_cast<unsigned long>(millis() - tBody), static_cast<unsigned long>(totalOnDisk),
          static_cast<unsigned long>(bitmapSize));
  return xtc::Error::Ok;
}

// 96-byte entries at chapterOffset|padding<<32: 80-byte name, startPage, endPage, 12 reserved.
void XtcBook::readChapters() {
  chapters.clear();
  chaptersLoaded = true;
  chaptersBroken = false;
  if (!chaptersAvailable) {
    return;
  }
  const uint64_t chapterOffset =
      static_cast<uint64_t>(header.chapterOffset) | (static_cast<uint64_t>(header.padding) << 32);
  if (chapterOffset == 0) {
    chaptersAvailable = false;
    return;
  }
  if (!ensureOpen()) {
    LOG_ERR("XTC", "Chapter table reopen failed");
    chaptersAvailable = false;
    chaptersBroken = true;
    return;
  }
  constexpr uint64_t kChapterEntrySize = 96;
  const uint64_t fileSize = file.fileSize64();
  if (chapterOffset < sizeof(header) || chapterOffset >= fileSize || chapterOffset + kChapterEntrySize > fileSize) {
    LOG_ERR("XTC", "Chapter table offset %llu outside file (%llu)", static_cast<unsigned long long>(chapterOffset),
            static_cast<unsigned long long>(fileSize));
    chaptersAvailable = false;
    chaptersBroken = true;
    closeFile();
    return;
  }

  // Clamp to the nearest known table following the chapter table so a bogus
  // header can't scan into page data or inflate the derived chapter count.
  uint64_t maxOffset = fileSize;
  const uint64_t candidates[] = {header.pageTableOffset, header.dataOffset, header.thumbOffset, header.metadataOffset};
  for (const uint64_t off : candidates) {
    if (off > chapterOffset && off < maxOffset) {
      maxOffset = off;
    }
  }
  if (maxOffset <= chapterOffset || !file.seek64(chapterOffset)) {
    LOG_ERR("XTC", "Chapter table seek failed");
    chaptersAvailable = false;
    chaptersBroken = true;
    return;
  }

  constexpr size_t kMaxChapters = 512;
  const uint64_t rawCount = (maxOffset - chapterOffset) / kChapterEntrySize;
  if (rawCount == 0 || rawCount > header.pageCount) {
    if (rawCount > header.pageCount) {
      LOG_ERR("XTC", "Chapter count %llu exceeds pageCount %u", static_cast<unsigned long long>(rawCount),
              header.pageCount);
      chaptersBroken = true;
    }
    chaptersAvailable = false;
    return;
  }
  const size_t chapterCount = rawCount > kMaxChapters ? kMaxChapters : static_cast<size_t>(rawCount);
  if (rawCount > kMaxChapters) {
    LOG_INF("XTC", "Capping chapters %llu -> %u", static_cast<unsigned long long>(rawCount),
            static_cast<unsigned>(kMaxChapters));
  }

  chapters.reserve(chapterCount);
  uint8_t buf[kChapterEntrySize];
  for (size_t i = 0; i < chapterCount; ++i) {
    if (static_cast<size_t>(file.read(buf, sizeof(buf))) != sizeof(buf)) {
      LOG_ERR("XTC", "Short chapter read at %u of %u", static_cast<unsigned>(i), static_cast<unsigned>(chapterCount));
      chaptersBroken = true;
      break;
    }
    char nameBuf[81];
    memcpy(nameBuf, buf, 80);
    nameBuf[80] = '\0';
    std::string name(nameBuf, strnlen(nameBuf, 80));

    uint16_t startPage = 0;
    uint16_t endPage = 0;
    memcpy(&startPage, buf + 0x50, sizeof(startPage));
    memcpy(&endPage, buf + 0x52, sizeof(endPage));
    if (name.empty() && startPage == 0 && endPage == 0) {
      break;  // trailing unused entries
    }

    // On-disk pages are 1-based; PageInfo/drawPage use 0-based indices.
    if (startPage > 0) {
      --startPage;
    }
    if (endPage > 0) {
      --endPage;
    }
    if (startPage >= header.pageCount) {
      continue;
    }
    if (endPage >= header.pageCount) {
      endPage = header.pageCount - 1;
    }
    if (startPage > endPage) {
      continue;
    }
    chapters.push_back(xtc::ChapterInfo{std::move(name), startPage, endPage});
  }
  chaptersAvailable = !chapters.empty();
  LOG_DBG("XTC", "Chapters: %u", static_cast<unsigned>(chapters.size()));
}

const std::vector<xtc::ChapterInfo>& XtcBook::getChapters() {
  if (!chaptersLoaded) {
    readChapters();
  }
  return chapters;
}

namespace {
// XTG is portrait row-major: 8 pixels per byte, MSB leftmost, 0 = black, 1 = white.
// The framebuffer is stored in panel wire order (phyX = y, phyY = x, MSB is the
// leftmost panel pixel). Each 8×8 block transposes directly into 8 rows of one
// framebuffer byte-column via a 3-stage 32-bit bit-matrix transpose.
__attribute__((optimize("O2"))) void blitXtgFullFrame(uint8_t* fb, const uint8_t* src, const uint16_t pageWidth,
                                                      const uint16_t pageHeight, const uint16_t stride) {
  const size_t rowBytes = static_cast<size_t>(pageWidth) / 8;
  const size_t yGroups = static_cast<size_t>(pageHeight) / 8;
  const size_t stride8 = static_cast<size_t>(stride) * 8;
  for (size_t col = 0; col < yGroups; ++col) {
    const uint8_t* r0 = src + (col * 8) * rowBytes;
    const uint8_t* r1 = r0 + rowBytes;
    const uint8_t* r2 = r1 + rowBytes;
    const uint8_t* r3 = r2 + rowBytes;
    const uint8_t* r4 = r3 + rowBytes;
    const uint8_t* r5 = r4 + rowBytes;
    const uint8_t* r6 = r5 + rowBytes;
    const uint8_t* r7 = r6 + rowBytes;
    uint8_t* dst = fb + col;
    for (size_t xb = 0; xb < rowBytes; ++xb, dst += stride8) {
      uint32_t x = (static_cast<uint32_t>(r0[xb]) << 24) | (static_cast<uint32_t>(r1[xb]) << 16) |
                   (static_cast<uint32_t>(r2[xb]) << 8) | static_cast<uint32_t>(r3[xb]);
      uint32_t y = (static_cast<uint32_t>(r4[xb]) << 24) | (static_cast<uint32_t>(r5[xb]) << 16) |
                   (static_cast<uint32_t>(r6[xb]) << 8) | static_cast<uint32_t>(r7[xb]);
      if ((x & y) == 0xFFFFFFFFu) {
        dst[0] = 0xFF;
        dst[stride] = 0xFF;
        dst[stride * 2] = 0xFF;
        dst[stride * 3] = 0xFF;
        dst[stride * 4] = 0xFF;
        dst[stride * 5] = 0xFF;
        dst[stride * 6] = 0xFF;
        dst[stride * 7] = 0xFF;
        continue;
      }
      if ((x | y) == 0u) {
        dst[0] = 0x00;
        dst[stride] = 0x00;
        dst[stride * 2] = 0x00;
        dst[stride * 3] = 0x00;
        dst[stride * 4] = 0x00;
        dst[stride * 5] = 0x00;
        dst[stride * 6] = 0x00;
        dst[stride * 7] = 0x00;
        continue;
      }
      uint32_t t = (x ^ (x >> 7)) & 0x00AA00AAu;
      x = x ^ t ^ (t << 7);
      t = (y ^ (y >> 7)) & 0x00AA00AAu;
      y = y ^ t ^ (t << 7);

      t = (x ^ (x >> 14)) & 0x0000CCCCu;
      x = x ^ t ^ (t << 14);
      t = (y ^ (y >> 14)) & 0x0000CCCCu;
      y = y ^ t ^ (t << 14);

      t = (x & 0xF0F0F0F0u) | ((y >> 4) & 0x0F0F0F0Fu);
      y = ((x << 4) & 0xF0F0F0F0u) | (y & 0x0F0F0F0Fu);
      x = t;

      dst[0] = static_cast<uint8_t>(x >> 24);
      dst[stride] = static_cast<uint8_t>(x >> 16);
      dst[stride * 2] = static_cast<uint8_t>(x >> 8);
      dst[stride * 3] = static_cast<uint8_t>(x);
      dst[stride * 4] = static_cast<uint8_t>(y >> 24);
      dst[stride * 5] = static_cast<uint8_t>(y >> 16);
      dst[stride * 6] = static_cast<uint8_t>(y >> 8);
      dst[stride * 7] = static_cast<uint8_t>(y);
    }
  }
}

// Caller has filled the framebuffer with white. Clears the black XTG pixels.
// Page must already fit on the panel; ox/oy are the centering offsets.
void blitXtgMasked(uint8_t* fb, const uint16_t stride, const uint8_t* src, const uint16_t pageWidth,
                   const uint16_t pageHeight, const int ox, const int oy) {
  const size_t rowBytes = (static_cast<size_t>(pageWidth) + 7) / 8;
  for (uint16_t y = 0; y < pageHeight; ++y) {
    const uint8_t* row = src + static_cast<size_t>(y) * rowBytes;
    const int phyX = oy + static_cast<int>(y);
    const size_t byteCol = static_cast<size_t>(phyX >> 3);
    const uint8_t clearMask = static_cast<uint8_t>(~(1u << (7 - (phyX & 7))));
    for (uint16_t x = 0; x < pageWidth; ++x) {
      if ((row[x >> 3] >> (7 - (x & 7))) & 1) {
        continue;
      }
      const int phyY = ox + static_cast<int>(x);
      fb[static_cast<size_t>(phyY) * stride + byteCol] &= clearMask;
    }
  }
}
}  // namespace

bool XtcBook::blitPageInternal(Gfx& gfx, const uint32_t pageIndex, bool& prefetched, bool& fullFrame,
                               unsigned long& blitMs) {
  if (!opened) {
    LOG_ERR("XTC", "drawPage but book is closed");
    error = xtc::Error::FileNotFound;
    return false;
  }

  auto fail = [this](const xtc::Error err) {
    loadedPageIndex = 0xFFFFFFFFu;
    closeFile();
    error = err;
    return false;
  };

  xtc::PageInfo page{};
  const xtc::Error tableErr = readPageTableEntry(pageIndex, page);
  if (tableErr != xtc::Error::Ok) {
    LOG_ERR("XTC", "Page %lu %s", static_cast<unsigned long>(pageIndex), xtc::errorName(tableErr));
    return fail(tableErr);
  }
  if (static_cast<int>(page.width) > gfx.width() || static_cast<int>(page.height) > gfx.height()) {
    LOG_ERR("XTC", "Page %lu is %ux%u, screen %dx%d", static_cast<unsigned long>(pageIndex), page.width, page.height,
            gfx.width(), gfx.height());
    return fail(xtc::Error::TooLarge);
  }
  if (!ensureOpen()) {
    LOG_ERR("XTC", "Reopen failed for page %lu", static_cast<unsigned long>(pageIndex));
    return fail(xtc::Error::FileNotFound);
  }

  prefetched = loadedPageIndex == pageIndex && pageBuffer != nullptr;
  if (!prefetched) {
    xtc::Error loadErr = loadPageData(pageIndex, page);
    if (loadErr == xtc::Error::ReadError || loadErr == xtc::Error::FileNotFound) {
      LOG_INF("XTC", "Retry page %lu after %s", static_cast<unsigned long>(pageIndex), xtc::errorName(loadErr));
      closeFile();
      clusterLruCount = 0;
      loadErr = loadPageData(pageIndex, page);
    }
    if (loadErr != xtc::Error::Ok) {
      return fail(loadErr);
    }
  }

  const int ox = (gfx.width() - static_cast<int>(page.width)) / 2;
  const int oy = (gfx.height() - static_cast<int>(page.height)) / 2;
  uint8_t* fb = gfx.frameBuffer();
  fullFrame = fb != nullptr && ox == 0 && oy == 0 && static_cast<int>(page.width) == gfx.width() &&
              static_cast<int>(page.height) == gfx.height() && (page.width % 8) == 0 &&
              (page.height % 8) == 0 && gfx.stride() == static_cast<uint16_t>(page.height / 8);

  const uint32_t tBlit = millis();
  if (fullFrame) {
    blitXtgFullFrame(fb, pageBuffer, page.width, page.height, gfx.stride());
  } else {
    gfx.clear(false);
    blitXtgMasked(fb, gfx.stride(), pageBuffer, page.width, page.height, ox, oy);
  }
  blitMs = static_cast<unsigned long>(millis() - tBlit);
  error = xtc::Error::Ok;
  return true;
}

bool XtcBook::blitPage(Gfx& gfx, const uint32_t pageIndex) {
  bool prefetched = false;
  bool fullFrame = false;
  unsigned long blitMs = 0;
  return blitPageInternal(gfx, pageIndex, prefetched, fullFrame, blitMs);
}

bool XtcBook::drawPage(Gfx& gfx, const uint32_t pageIndex, int& pagesUntilFullRefresh, const int refreshFrequency) {
  const uint32_t tPage = millis();
  bool prefetched = false;
  bool fullFrame = false;
  unsigned long blitMs = 0;
  if (!blitPageInternal(gfx, pageIndex, prefetched, fullFrame, blitMs)) {
    return false;
  }

  const char* mode = "fast";
  if (pagesUntilFullRefresh <= 1) {
    mode = "half";
    gfx.present(HalDisplay::HALF_REFRESH);
    pagesUntilFullRefresh = refreshFrequency;
  } else {
    gfx.present(HalDisplay::FAST_REFRESH);
    --pagesUntilFullRefresh;
  }

  LOG_INF("PERF", "page %lu/%u bw %s hit=%d full=%d mhz=%u blit=%lums total=%lums",
          static_cast<unsigned long>(pageIndex + 1), header.pageCount, mode, prefetched ? 1 : 0, fullFrame ? 1 : 0,
          static_cast<unsigned>(getCpuFrequencyMhz()), blitMs, static_cast<unsigned long>(millis() - tPage));
  return true;
}

void XtcBook::prefetchPage(const uint32_t targetPage, const int maxWidth, const int maxHeight) {
  if (!opened || targetPage >= header.pageCount) {
    return;
  }
  if (loadedPageIndex == targetPage && pageBuffer != nullptr) {
    return;
  }
  xtc::PageInfo nextInfo{};
  if (readPageTableEntry(targetPage, nextInfo) != xtc::Error::Ok) {
    return;
  }
  if (maxWidth > 0 && maxHeight > 0 &&
      (static_cast<int>(nextInfo.width) > maxWidth || static_cast<int>(nextInfo.height) > maxHeight)) {
    return;
  }
  const xtc::Error err = loadPageData(targetPage, nextInfo);
  if (err != xtc::Error::Ok) {
    LOG_DBG("XTC", "Prefetch page %lu failed: %s", static_cast<unsigned long>(targetPage), xtc::errorName(err));
    if (err == xtc::Error::ReadError || err == xtc::Error::FileNotFound) {
      closeFile();
    }
  }
}
