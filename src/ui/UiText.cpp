#include "ui/UiText.h"

#include "app/Settings.h"

namespace uiText {

namespace {
#define UI_EN(name, en, ja, zh) en,
#define UI_JA(name, en, ja, zh) ja,
#define UI_ZH(name, en, ja, zh) zh,

constexpr Strings kEn = {UI_STRINGS(UI_EN) kLanguageNames[0]};
constexpr Strings kJa = {UI_STRINGS(UI_JA) kLanguageNames[1]};
constexpr Strings kZh = {UI_STRINGS(UI_ZH) kLanguageNames[2]};

#undef UI_EN
#undef UI_JA
#undef UI_ZH
}  // namespace

const Strings* current = &kEn;

void apply() {
  if (::settings.language == Settings::kLanguageJapanese) {
    current = &kJa;
  } else if (::settings.language == Settings::kLanguageChinese) {
    current = &kZh;
  } else {
    current = &kEn;
  }
}

}  // namespace uiText
