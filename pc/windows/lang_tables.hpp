// The translations from pc/lang/*.json, as lang/embed.cmake generates them.
#pragma once

#include <cstddef>

namespace c5::pc::win {

struct Translation {
    const wchar_t *en, *text;
};
struct Language {
    const wchar_t *code;                        // the file's name, e.g. "de"
    const Translation *texts;
    size_t count;
};
extern const Language kLanguages[];
extern const size_t kLanguageCount;

}  // namespace c5::pc::win
