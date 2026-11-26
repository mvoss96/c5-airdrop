#include "ui.hpp"

#include <dwmapi.h>

#include <winrt/Windows.UI.ViewManagement.h>

namespace c5::pc::win {

namespace {

COLORREF rgb(winrt::Windows::UI::Color c)
{
    return RGB(c.R, c.G, c.B);
}

// The first of faces that exists, at height px.
HFONT make_font(HWND w, std::initializer_list<const wchar_t *> faces, int px, int weight)
{
    for (const wchar_t *face : faces) {
        HFONT f = CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                              CLEARTYPE_QUALITY, 0, face);
        HDC dc = GetDC(w);
        HGDIOBJ old = SelectObject(dc, f);
        wchar_t used[LF_FACESIZE] = {};
        GetTextFaceW(dc, LF_FACESIZE, used);
        SelectObject(dc, old);
        ReleaseDC(w, dc);
        if (_wcsicmp(used, face) == 0) {
            return f;
        }
        DeleteObject(f);
    }
    return nullptr;
}

ULONG_PTR g_gdiplus = 0;

}  // namespace

bool light_taskbar()
{
    DWORD light = 0, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light != 0;
}

Theme current_theme()
{
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    Theme t;
    t.dark = light == 0;
    COLORREF accent = t.dark ? RGB(0x76, 0xB9, 0xED) : RGB(0x00, 0x5F, 0xB8);
    try {
        using winrt::Windows::UI::ViewManagement::UIColorType;
        winrt::Windows::UI::ViewManagement::UISettings ui;
        accent = rgb(ui.GetColorValue(t.dark ? UIColorType::AccentLight2 : UIColorType::Accent));
    } catch (const winrt::hresult_error &) {
    }
    if (t.dark) {
        t.window = RGB(0x20, 0x20, 0x20);
        t.card = RGB(0x2B, 0x2B, 0x2B);
        t.card_border = RGB(0x1D, 0x1D, 0x1D);
        t.card_hover = RGB(0x32, 0x32, 0x32);
        t.text = RGB(0xFF, 0xFF, 0xFF);
        t.text2 = RGB(0xC5, 0xC5, 0xC5);
        t.button = RGB(0x37, 0x37, 0x37);
        t.button_hover = RGB(0x3C, 0x3C, 0x3C);
        t.button_border = RGB(0x45, 0x45, 0x45);
        t.on_accent = RGB(0x00, 0x00, 0x00);
        t.ok = RGB(0x6C, 0xCB, 0x5F);
        t.track = RGB(0x45, 0x45, 0x45);
        t.caution = RGB(0xFC, 0xE1, 0x00);
        t.caution_bg = RGB(0x43, 0x35, 0x19);
    } else {
        t.window = RGB(0xF3, 0xF3, 0xF3);
        t.card = RGB(0xFB, 0xFB, 0xFB);
        t.card_border = RGB(0xE5, 0xE5, 0xE5);
        t.card_hover = RGB(0xF6, 0xF6, 0xF6);
        t.text = RGB(0x1B, 0x1B, 0x1B);
        t.text2 = RGB(0x5D, 0x5D, 0x5D);
        t.button = RGB(0xFD, 0xFD, 0xFD);
        t.button_hover = RGB(0xF6, 0xF6, 0xF6);
        t.button_border = RGB(0xD5, 0xD5, 0xD5);
        t.on_accent = RGB(0xFF, 0xFF, 0xFF);
        t.ok = RGB(0x0F, 0x7B, 0x0F);
        t.track = RGB(0xD5, 0xD5, 0xD5);
        t.caution = RGB(0x9D, 0x5D, 0x00);
        t.caution_bg = RGB(0xFF, 0xF4, 0xCE);
    }
    t.accent = accent;
    return t;
}

void apply_title_bar(HWND w, const Theme &t)
{
    const BOOL dark = t.dark;
    DwmSetWindowAttribute(w, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
}

void match_menus_to_theme(bool dark)
{
    // ordinal 135 SetPreferredAppMode(mode): 2 force dark, 3 force light; 136 FlushMenuThemes
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) {
        return;
    }
    using SetMode = int(WINAPI *)(int);
    using Flush = void(WINAPI *)();
    const auto set_mode = reinterpret_cast<SetMode>(GetProcAddress(ux, MAKEINTRESOURCEA(135)));
    const auto flush = reinterpret_cast<Flush>(GetProcAddress(ux, MAKEINTRESOURCEA(136)));
    if (set_mode && flush) {
        set_mode(dark ? 2 : 3);
        flush();
    }
}

int scale(UINT dpi, int dip)
{
    return MulDiv(dip, static_cast<int>(dpi), 96);
}

void Fonts::make(HWND w, UINT dpi)
{
    free();
    title = make_font(w, {L"Segoe UI Variable Display", L"Segoe UI"}, scale(dpi, 20), FW_SEMIBOLD);
    body = make_font(w, {L"Segoe UI Variable Text", L"Segoe UI"}, scale(dpi, 14), FW_NORMAL);
    caption = make_font(w, {L"Segoe UI Variable Text", L"Segoe UI"}, scale(dpi, 12), FW_NORMAL);
    icons = make_font(w, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}, scale(dpi, 18), FW_NORMAL);
    glyphs = make_font(w, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}, scale(dpi, 14), FW_NORMAL);
    large = make_font(w, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}, scale(dpi, 32), FW_NORMAL);
    tiny = make_font(w, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}, scale(dpi, 10), FW_NORMAL);
}

void Fonts::free()
{
    for (HFONT *f : {&title, &body, &caption, &icons, &glyphs, &large, &tiny}) {
        if (*f) {
            DeleteObject(*f);
            *f = nullptr;
        }
    }
}

void start_gdiplus()
{
    if (!g_gdiplus) {
        Gdiplus::GdiplusStartupInput in;
        Gdiplus::GdiplusStartup(&g_gdiplus, &in, nullptr);
    }
}

Gdiplus::Color gp(COLORREF c)
{
    return Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c));
}

void rounded_path(Gdiplus::GraphicsPath &p, const RECT &r, float radius)
{
    // half a pixel in, so a 1 px border lands on whole pixels
    const Gdiplus::RectF f(r.left + 0.5f, r.top + 0.5f, r.right - r.left - 1.0f,
                           r.bottom - r.top - 1.0f);
    const float d = std::min(radius * 2, std::min(f.Width, f.Height));
    p.AddArc(f.X, f.Y, d, d, 180, 90);
    p.AddArc(f.GetRight() - d, f.Y, d, d, 270, 90);
    p.AddArc(f.GetRight() - d, f.GetBottom() - d, d, d, 0, 90);
    p.AddArc(f.X, f.GetBottom() - d, d, d, 90, 90);
    p.CloseFigure();
}

void rounded(Gdiplus::Graphics &g, const RECT &r, float radius, COLORREF fill, COLORREF border,
             bool with_border)
{
    Gdiplus::GraphicsPath p;
    rounded_path(p, r, radius);
    Gdiplus::SolidBrush b(gp(fill));
    g.FillPath(&b, &p);
    if (with_border) {
        Gdiplus::Pen pen(gp(border), 1.0f);
        g.DrawPath(&pen, &p);
    }
}

int text(HDC dc, HFONT font, COLORREF color, const std::wstring &s, RECT r, UINT flags)
{
    SelectObject(dc, font);
    SetTextColor(dc, color);
    RECT measure = r;
    DrawTextW(dc, s.c_str(), static_cast<int>(s.size()), &measure,
              DT_SINGLELINE | DT_NOPREFIX | DT_CALCRECT);
    DrawTextW(dc, s.c_str(), static_cast<int>(s.size()), &r,
              flags | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    return measure.right - measure.left;
}

std::wstring wide(const std::string &utf8)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                      nullptr, 0);
    std::wstring s(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), s.data(), n);
    return s;
}

std::wstring size_text(uint64_t bytes)
{
    wchar_t buf[32];
    if (bytes < 1000 * 1000) {
        // at least 1 KB for a file with anything in it, as Explorer shows it
        swprintf(buf, 32, L"%.0f KB", bytes ? std::max(1.0, bytes / 1e3) : 0.0);
    } else if (bytes < 1000ull * 1000 * 1000) {
        swprintf(buf, 32, L"%.1f MB", bytes / 1e6);
    } else {
        swprintf(buf, 32, L"%.2f GB", bytes / 1e9);
    }
    // the decimal separator of the user's number format, e.g. "6,1 MB" in Germany
    wchar_t sep[4] = L".";
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, sep, 4);
    for (wchar_t *p = buf; *p; p++) {
        *p = *p == L'.' ? sep[0] : *p;
    }
    return buf;
}

std::string utf8(const std::wstring &w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr,
                                      0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr,
                        nullptr);
    return s;
}

}  // namespace c5::pc::win
