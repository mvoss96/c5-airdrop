#include "lang.hpp"

#include <windows.h>

#include <unordered_map>

#include "lang_tables.hpp"

namespace c5::pc::win {

namespace {

// The translations of the program's language; empty for English.
struct Current {
    std::wstring code = L"en";
    std::unordered_map<std::wstring_view, const wchar_t *> texts;
};

const Current &current()
{
    static const Current c = [] {
        // "de-DE" from the display language, or what C5AIRDROP_LANG says
        wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
        if (GetEnvironmentVariableW(L"C5AIRDROP_LANG", name, LOCALE_NAME_MAX_LENGTH) == 0) {
            LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), name,
                             LOCALE_NAME_MAX_LENGTH, 0);
        }
        std::wstring code(name);
        code = code.substr(0, code.find(L'-'));
        Current r;
        for (size_t i = 0; i < kLanguageCount; i++) {
            const Language &l = kLanguages[i];
            if (code == l.code) {
                r.code = code;
                for (size_t j = 0; j < l.count; j++) {
                    r.texts.emplace(l.texts[j].en, l.texts[j].text);
                }
            }
        }
        return r;
    }();
    return c;
}

}  // namespace

const std::wstring &language()
{
    return current().code;
}

const wchar_t *tr(const wchar_t *en)
{
    const auto &texts = current().texts;
    const auto it = texts.find(en);
    return it == texts.end() ? en : it->second;
}

std::wstring fmt_list(std::wstring_view pattern, std::initializer_list<std::wstring_view> args)
{
    std::wstring s;
    for (size_t i = 0; i < pattern.size(); i++) {
        const size_t n = i + 2 < pattern.size() && pattern[i] == L'{' && pattern[i + 2] == L'}'
                             ? static_cast<size_t>(pattern[i + 1] - L'0')
                             : args.size();
        if (n < args.size()) {
            s += *(args.begin() + n);
            i += 2;
        } else {
            s += pattern[i];
        }
    }
    return s;
}

}  // namespace c5::pc::win
