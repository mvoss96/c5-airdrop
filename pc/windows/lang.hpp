// The program's texts in the user's language. The code holds them in English; pc/lang has
// one JSON file per further language (English text to translation), which the build
// compiles into the program (lang/embed.cmake).
#pragma once

#include <initializer_list>
#include <string>
#include <string_view>

namespace c5::pc::win {

// The language the program speaks: the Windows display language when pc/lang has it, e.g.
// "de", otherwise "en". The environment variable C5AIRDROP_LANG (e.g. de, en) overrides
// the display language, to test and take screenshots of each.
const std::wstring &language();
// en in the program's language; en itself when there is no translation for it.
// Always pass a literal, so the texts can be found in the code.
const wchar_t *tr(const wchar_t *en);
// pattern with {0}, {1}, ... replaced by the arguments, in order.
std::wstring fmt_list(std::wstring_view pattern, std::initializer_list<std::wstring_view> args);
template <class... Args>
std::wstring fmt(std::wstring_view pattern, const Args &...args)
{
    return fmt_list(pattern, {std::wstring_view(args)...});
}

}  // namespace c5::pc::win
