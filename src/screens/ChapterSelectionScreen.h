#pragma once

#include <XtcTypes.h>

#include <functional>
#include <vector>

#include "ui/Screen.h"

class ChapterSelectionScreen final : public Screen {
 public:
  using OnSelectPage = std::function<void(uint32_t)>;

  ChapterSelectionScreen(Gfx& gfx, MappedInput& input, const std::vector<xtc::ChapterInfo>& chapterList,
                         uint32_t currentPage, uint16_t pageCount, OnSelectPage onSelectPage,
                         bool unreadable = false);
  void loop() override;
  void render() override;

 private:
  const std::vector<xtc::ChapterInfo>& chapters;
  uint32_t currentPage;
  uint16_t pageCount;
  OnSelectPage onSelectPage;
  int index = 0;
  int window = 0;

  void activate();
};
