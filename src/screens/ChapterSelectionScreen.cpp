#include "screens/ChapterSelectionScreen.h"

#include <Gfx.h>
#include <Utf8.h>

#include <cstdio>
#include <cstring>

#include "ui/UiText.h"
#include "ui/UiWidgets.h"
#include "screens/PageJumpScreen.h"

ChapterSelectionScreen::ChapterSelectionScreen(Gfx& gfx, MappedInput& input,
                                               const std::vector<xtc::ChapterInfo>& chapterList,
                                               const uint32_t currentPage, const uint16_t pageCount,
                                               OnSelectPage onSelectPage, const bool unreadable)
    : Screen("Chapters", gfx, input),
      chapters(chapterList),
      currentPage(currentPage),
      pageCount(pageCount),
      onSelectPage(std::move(onSelectPage)) {
  if (unreadable) {
    notice = uiText::tr().couldNotReadFile;
  }
  // Row 0 is the synthetic "Go to page" item; chapters start at row 1.
  for (size_t i = 0; i < chapters.size(); ++i) {
    if (currentPage >= chapters[i].startPage && currentPage <= chapters[i].endPage) {
      index = static_cast<int>(i) + 1;
      break;
    }
  }
}

void ChapterSelectionScreen::activate() {
  if (index == 0) {
    pushNew<PageJumpScreen>("page jump", currentPage, pageCount, /*popOnConfirm=*/2, onSelectPage);
    return;
  }
  const size_t chapterIdx = static_cast<size_t>(index - 1);
  if (chapterIdx >= chapters.size()) {
    return;
  }
  if (onSelectPage) {
    onSelectPage(chapters[chapterIdx].startPage);
  }
  finish();
}

void ChapterSelectionScreen::loop() {
  if (input.wasReleased(MappedInput::Button::Back)) {
    finish();
    return;
  }
  const int count = static_cast<int>(chapters.size()) + 1;
  if (ui::applyDelta(index, input.consumeNavigationDelta(), count)) {
    requestUpdate();
  } else if (input.wasReleased(MappedInput::Button::Confirm)) {
    activate();
  }
}

void ChapterSelectionScreen::render() {
  const auto& t = uiText::tr();
  gfx.clear(false);
  gfx.drawCenteredText(FONT_UI_BOLD, ui::kHeaderY, t.chapters);

  const int count = static_cast<int>(chapters.size()) + 1;
  char label[192];
  ui::drawWindowedList(gfx, 48, notice ? 56 : 24, count, index, window, [&](const int i) {
    if (i == 0) {
      snprintf(label, sizeof(label), t.goToPageRange, static_cast<unsigned long>(currentPage + 1), pageCount);
    } else {
      const xtc::ChapterInfo& chapter = chapters[static_cast<size_t>(i - 1)];
      if (chapter.name.empty()) {
        snprintf(label, sizeof(label), t.chapterN, i, chapter.startPage + 1, chapter.endPage + 1);
      } else {
        snprintf(label, sizeof(label), t.chapterNamed, chapter.name.c_str(), chapter.startPage + 1,
                 chapter.endPage + 1);
      }
    }
    label[utf8SafeTruncateBuffer(label, static_cast<int>(strlen(label)))] = '\0';
    return label;
  });
  drawNotice();
  presentUi();
}
