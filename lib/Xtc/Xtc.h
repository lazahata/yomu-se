#pragma once

#include <HalStorage.h>

#include <vector>

#include "XtcTypes.h"

class Gfx;

// Path ends in ".xtc", case-insensitive.
bool isXtcPath(const char* path);

// Streaming XTC reader. The source file stays open while the book is open
// so page turns do not re-walk FAT; close() releases it.
class XtcBook {
 public:
  XtcBook() = default;
  ~XtcBook();

  // Allocate the decoded-page scratch buffer from a still-contiguous heap.
  // Call from appSetup() before display.begin() so the framebuffer cannot split
  // the heap underneath it. loadPageData() grows it lazily if this is skipped.
  static bool reserveScratchBuffers(uint16_t maxWidth, uint16_t maxHeight);

  // Give the decoded-page scratch back so Wi-Fi/mDNS can start. Pair with
  // WifiSession::end() — this heap cannot be unfragmented in place.
  static void releaseScratchBuffers();

  xtc::Error open(const char* path);
  void close();
  bool isOpen() const { return opened; }

  uint16_t pageCount() const { return header.pageCount; }
  const char* title() const { return bookTitle; }
  xtc::Error lastError() const { return error; }

  // True after getChapters() if the table was present but could not be read.
  bool chapterReadFailed() const { return chaptersBroken; }
  const std::vector<xtc::ChapterInfo>& getChapters();

  // Paints the page with one black-and-white refresh. Caller must not present() on success.
  // pagesUntilFullRefresh is decremented each call and reset to refreshFrequency at the periodic full refresh.
  bool drawPage(Gfx& gfx, uint32_t pageIndex, int& pagesUntilFullRefresh, int refreshFrequency);

  // Decodes and blits pageIndex into gfx's framebuffer without presenting.
  bool blitPage(Gfx& gfx, uint32_t pageIndex);

  // Best-effort load of targetPage into pageBuffer. No-op if already loaded,
  // out of range, or larger than the panel.
  void prefetchPage(uint32_t targetPage, int maxWidth = 0, int maxHeight = 0);

 private:
  char filepath[512]{};
  char bookTitle[128]{};
  HalFile file;
  xtc::Header header{};
  uint16_t defaultWidth = 0;
  uint16_t defaultHeight = 0;
  bool opened = false;
  xtc::Error error = xtc::Error::Ok;
  std::vector<xtc::ChapterInfo> chapters;
  bool chaptersAvailable = false;
  bool chaptersLoaded = false;
  bool chaptersBroken = false;
  // Shared decoded-page scratch, sized for the panel. Kept across book close()
  // so the next open does not have to find a ~50 KB hole in a fragmented heap.
  static uint8_t* pageBuffer;
  static size_t pageBufferCapacity;
  static uint8_t* inflateBuffer;
  static void* inflateState;
  uint32_t loadedPageIndex = 0xFFFFFFFFu;

  // Spatial page-table window: 4 behind / 59 ahead of the miss, 1 KB, O(1) in
  // book length. Refilled on miss (draw, prefetch N+1, or jump).
  static constexpr uint16_t kPageTableWindowSize = 64;
  static constexpr uint16_t kPageTableLookbehind = 4;
  xtc::PageTableEntry pageTableWindow[kPageTableWindowSize]{};
  uint32_t pageTableWindowStart = 0;
  uint16_t pageTableWindowCount = 0;

  // FAT cluster LRU of pages actually visited. Clusters are not in the file,
  // so this is not a spatial window. 0 means "unknown / not cached".
  static constexpr uint16_t kClusterLruSize = 32;
  struct ClusterLruSlot {
    uint32_t pageIndex;
    uint32_t cluster;
  };
  ClusterLruSlot clusterLru[kClusterLruSize]{};
  uint8_t clusterLruCount = 0;

  bool ensureOpen();
  void closeFile();
  xtc::Error readHeader();
  xtc::Error readMetadata();
  xtc::Error loadPageTable();
  bool ensurePageTableWindow(uint32_t pageIndex);
  // PageOutOfRange when the index is past pageCount. ReadError / FileNotFound
  // when the row cannot be read. CorruptedHeader when the table offset is 0.
  xtc::Error readPageTableEntry(uint32_t pageIndex, xtc::PageInfo& info);
  uint32_t clusterLruLookup(uint32_t pageIndex);
  void clusterLruRemember(uint32_t pageIndex, uint32_t cluster);
  xtc::Error loadPageData(uint32_t pageIndex, const xtc::PageInfo& page);
  // Uncompressed XTG body size: one row-major plane.
  size_t decodedBitmapBytes(uint16_t width, uint16_t height) const;
  bool blitPageInternal(Gfx& gfx, uint32_t pageIndex, bool& prefetched, bool& fullFrame, unsigned long& blitMs);
  void readChapters();
};
