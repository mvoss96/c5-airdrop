// Drawing in the style of the Windows 11 settings, shared by the program's windows:
// colors of the light or dark app mode, fonts, rounded cards and buttons, text.
#pragma once
#include <windows.h>

#include <algorithm>
// GDI+ uses min and max, which NOMINMAX removes from windows.h.
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <objidl.h>                             // IUnknown, which GDI+ needs
#include <gdiplus.h>

#include <string>

#include "lang.hpp"

namespace c5::pc::win {

struct Theme {
    bool dark;
    COLORREF window, card, card_border, card_hover, text, text2, button, button_hover,
        button_border;
    COLORREF accent, on_accent, ok, track;
    COLORREF caution, caution_bg;               // a warning: icon and card, as Windows' InfoBar
};

// The colors of the Windows 11 settings in the user's app mode, with the accent color.
Theme current_theme();
// Whether the taskbar is light ("Windows mode" in the colour settings); apps can differ.
bool light_taskbar();
// Dark title bar in dark mode.
void apply_title_bar(HWND w, const Theme &t);
// Draw the program's popup menus dark or light; call before showing one. Uses uxtheme's
// undocumented SetPreferredAppMode (Windows 10 1903 and later); without it menus stay light.
void match_menus_to_theme(bool dark);

struct Fonts {
    HFONT title = nullptr, body = nullptr, caption = nullptr, icons = nullptr, glyphs = nullptr;
    HFONT large = nullptr;                      // icons of empty places, 32 px
    HFONT tiny = nullptr;                       // a drop-down button's chevron, 10 px
    void make(HWND w, UINT dpi);
    void free();
};

int scale(UINT dpi, int dip);
void start_gdiplus();

Gdiplus::Color gp(COLORREF c);
// The outline of a rounded rectangle, half a pixel inside r.
void rounded_path(Gdiplus::GraphicsPath &p, const RECT &r, float radius);
// A rounded rectangle filled, with a 1 px border unless with_border is false.
void rounded(Gdiplus::Graphics &g, const RECT &r, float radius, COLORREF fill, COLORREF border,
             bool with_border = true);
// Draw s in r on one line; returns the width it took.
int text(HDC dc, HFONT font, COLORREF color, const std::wstring &s, RECT r, UINT flags);

std::wstring wide(const std::string &utf8);
std::string utf8(const std::wstring &w);
// "640 KB", "6.1 MB", "4.16 GB", with the decimal separator of the user's number format.
std::wstring size_text(uint64_t bytes);

// Glyphs of Segoe Fluent Icons / Segoe MDL2 Assets.
namespace glyph {
constexpr wchar_t kName[] = L"\xE7F4";          // monitor
constexpr wchar_t kFolder[] = L"\xE8B7";
constexpr wchar_t kOpenFolder[] = L"\xE838";
constexpr wchar_t kPower[] = L"\xE7E8";
constexpr wchar_t kStick[] = L"\xE88E";         // USB
constexpr wchar_t kEdit[] = L"\xE70F";
constexpr wchar_t kInfo[] = L"\xE946";
constexpr wchar_t kChevron[] = L"\xE76C";       // chevron right
constexpr wchar_t kChevronDown[] = L"\xE70D";
constexpr wchar_t kPerson[] = L"\xE77B";
constexpr wchar_t kLibrary[] = L"\xE8F1";
constexpr wchar_t kOpenLink[] = L"\xE8A7";
constexpr wchar_t kPhone[] = L"\xE8EA";
constexpr wchar_t kLaptop[] = L"\xE7F8";
constexpr wchar_t kTablet[] = L"\xE70A";
constexpr wchar_t kFile[] = L"\xE8A5";
constexpr wchar_t kCheck[] = L"\xE73E";
constexpr wchar_t kCancel[] = L"\xE711";
constexpr wchar_t kAdd[] = L"\xE710";
constexpr wchar_t kPhoto[] = L"\xE91B";
constexpr wchar_t kLight[] = L"\xE82F";         // light bulb
constexpr wchar_t kSettings[] = L"\xE713";      // gear
}  // namespace glyph

}  // namespace c5::pc::win
