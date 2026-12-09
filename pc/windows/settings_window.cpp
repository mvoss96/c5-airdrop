#include "settings_window.hpp"

#include <commctrl.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <thread>

#include "firmware.hpp"
#include "paths.hpp"
#include "resource.h"
#include "ui.hpp"
#include "version.hpp"

namespace c5::pc::win {

namespace {

constexpr wchar_t kRepoUrl[] = L"https://github.com/mvoss96/c5-airdrop";
constexpr ULONGLONG kSlideMs = 200;              // page change, as in the Windows settings

// ---- the window ------------------------------------------------------------------------

enum class Hit {
    None, Home, Name, Folder, Toggle, Accept, Originals, StickPage, Info, Back, Repo, Stick, LedPin, Led,
    LedLow
};

// The settings page and the two pages behind it.
enum class Page { Settings, Stick, Info };

// The settings page's cards, top to bottom, in three sections (see kSections). The stick's
// card is its summary and leads to the stick's page.
enum Card {
    kNameCard, kFolderCard, kAcceptCard, kOriginalsCard, kStickCard, kAutostartCard, kInfoCard, kCards
};

// The LED card's choices in its drop-down, by link::LedMode.
const wchar_t *led_label(link::LedMode m)
{
    switch (m) {
    case link::LedMode::Off: return tr(L"Off");
    case link::LedMode::Traffic: return tr(L"Activity");
    default: return tr(L"Always on");
    }
}
// The line under the mode's title, by link::LedMode.
const wchar_t *led_line(link::LedMode m)
{
    switch (m) {
    case link::LedMode::Off: return tr(L"Stays dark");
    case link::LedMode::Traffic: return tr(L"While sending and receiving");
    default: return tr(L"While the stick runs");
    }
}
// "GPIO23", "Keine", or a dash without a stick; pin is an LED setting (link_types.hpp).
std::wstring led_pin_label(int pin)
{
    if (pin < 0) {
        return L"–";
    }
    if (pin == link::kNoLedPin) {
        return tr(L"None");
    }
    return L"GPIO" + std::to_wstring(link::led_gpio(static_cast<uint8_t>(pin)));
}

// The LED card on the stick's page: a heading, then rows for the pin, the mode and the
// polarity, as the devices' card shows several devices.
constexpr int kLedHeadDip = 52, kLedRowDip = 56;

// The sections' first cards; section_title has their titles.
constexpr Card kSections[] = {kNameCard, kStickCard, kAutostartCard};

const wchar_t *section_title(size_t i)
{
    return i == 0 ? tr(L"Receiving") : i == 1 ? tr(L"Stick") : tr(L"General");
}

struct Window {
    HWND hwnd = nullptr;
    HWND edit = nullptr;                        // while the name is being edited
    SettingsHooks hooks;
    PageHost host;                              // empty in a window of its own
    Theme theme{};
    UINT dpi = 96;
    Fonts fonts;
    HBRUSH card_brush = nullptr;
    Hit hover = Hit::None, pressed = Hit::None;
    bool tracking = false;
    Page page = Page::Settings;                 // the page shown, or being slid to
    Page from = Page::Settings;                 // during a slide: the page left
    ULONGLONG slide_start = 0;                  // 0: no slide running
    // layout, in pixels
    RECT header{}, crumb{};                     // page title; "Einstellungen" in a page's path
    RECT home{};                                // "Senden" in the settings page's path
    RECT cards[kCards]{}, name_button{}, folder_button{}, toggle{}, accept_toggle{}, originals_toggle{};
    RECT section_labels[std::size(kSections)]{};
    RECT devices{}, led_card{};                 // the stick's page
    RECT led_button{}, led_pin_button{}, led_low_toggle{};
    StickView stick;                            // as drawn
    std::vector<RECT> stick_buttons;            // per row; empty where a row has none
    int stick_row = -1;                         // the row whose button was clicked
    RECT info_cards[3]{}, note{};
    SIZE client{};                              // all the highest page holds
    int settings_h = 0, stick_h = 0;            // the two pages' heights
    // In a host's window of fixed height (view_h; 0 in a window of its own) the settings
    // and the stick's page scroll under their title.
    int view_h = 0;
    int scroll = 0, scroll_max = 0;             // of the page shown
};

Window *g_win = nullptr;

int px(const Window &w, int dip)
{
    return scale(w.dpi, dip);
}

void make_fonts(Window &w)
{
    w.fonts.make(w.hwnd, w.dpi);
}

// Every page: a title line, then cards. Settings, in sections with a label each as on
// the send page: receiving (name, folder, accepting automatically, original formats),
// the stick (its summary, leading to the stick's page), and general (start with Windows,
// the info card leading to the info page).
// Stick: the devices' card and the LED card.
// Info: program, author with the repository, contained software, and a note under them.
// The LED's mode can be chosen only for a connected stick with an LED pin set.
bool led_mode_usable(const Window &w)
{
    return w.stick.led_pin >= 0 && w.stick.led_pin != link::kNoLedPin;
}

// Row i of the LED card: 0 the pin, 1 the mode, 2 the polarity.
RECT led_row(const Window &w, int i)
{
    const RECT &c = w.led_card;
    const int top = c.top + px(w, kLedHeadDip) + i * px(w, kLedRowDip);
    return {c.left, top, c.right, top + px(w, kLedRowDip)};
}

void layout(Window &w)
{
    const int pad = px(w, 16), gap = px(w, 4), width = px(w, 480);
    w.header = {pad, px(w, 8), width - pad, px(w, 44)};
    const int top = px(w, 52);
    const int heights[kCards] = {px(w, 66), px(w, 66), px(w, 66), px(w, 66), px(w, 66), px(w, 52),
                                 px(w, 66)};
    int y = top;
    size_t section = 0;
    for (int i = 0; i < kCards; i++) {
        if (section < std::size(kSections) && kSections[section] == i) {
            if (section > 0) {
                y += px(w, 14) - gap;           // between sections, as on the send page
            }
            w.section_labels[section++] = {pad + px(w, 2), y, width - pad, y + px(w, 20)};
            y += px(w, 26);
        }
        w.cards[i] = {pad, y, width - pad, y + heights[i]};
        y += heights[i] + gap;
    }
    w.settings_h = y - gap + pad;
    // the stick's page: the devices' card, a heading and a line per device when there are
    // several, then the LED card
    const int rows = static_cast<int>(w.stick.rows.size());
    w.devices = {pad, top, width - pad, top + (rows > 1 ? px(w, 52) + rows * px(w, 56) : px(w, 66))};
    w.led_card = {pad, w.devices.bottom + px(w, 14), width - pad,
                  w.devices.bottom + px(w, 14 + kLedHeadDip + 3 * kLedRowDip)};
    w.stick_h = w.led_card.bottom + pad;
    w.client = {width, std::max(w.settings_h, w.stick_h)};
    // scrolled: the page's cards and labels move up under the title
    const int page_h = w.page == Page::Stick ? w.stick_h : w.page == Page::Settings ? w.settings_h : 0;
    w.scroll_max = w.view_h ? std::max(0, page_h - w.view_h) : 0;
    w.scroll = std::clamp(w.scroll, 0, w.scroll_max);
    if (w.page == Page::Settings) {
        for (RECT &c : w.cards) {
            OffsetRect(&c, 0, -w.scroll);
        }
        for (RECT &l : w.section_labels) {
            OffsetRect(&l, 0, -w.scroll);
        }
    } else if (w.page == Page::Stick) {
        OffsetRect(&w.devices, 0, -w.scroll);
        OffsetRect(&w.led_card, 0, -w.scroll);
    }
    auto right_button = [&](const RECT &card, int bw, int bh) {
        const int cy = (card.top + card.bottom) / 2;
        return RECT{card.right - px(w, 16) - bw, cy - bh / 2, card.right - px(w, 16), cy + bh / 2};
    };
    w.name_button = right_button(w.cards[kNameCard], px(w, 32), px(w, 32));
    w.folder_button = right_button(w.cards[kFolderCard], px(w, 32), px(w, 32));
    w.toggle = right_button(w.cards[kAutostartCard], px(w, 40), px(w, 20));
    w.accept_toggle = right_button(w.cards[kAcceptCard], px(w, 40), px(w, 20));
    w.originals_toggle = right_button(w.cards[kOriginalsCard], px(w, 40), px(w, 20));
    w.led_pin_button = right_button(led_row(w, 0), px(w, 120), px(w, 32));
    w.led_button = right_button(led_row(w, 1), px(w, 120), px(w, 32));
    w.led_low_toggle = right_button(led_row(w, 2), px(w, 40), px(w, 20));

    y = top;
    for (RECT &c : w.info_cards) {
        c = {pad, y, width - pad, y + px(w, 66)};
        y += px(w, 66) + gap;
    }
    w.note = {pad + px(w, 2), y + px(w, 6), width - pad, y + px(w, 26)};
}

// Where the settings page's cards show: under the title, down to the window's bottom.
RECT content_rect(const Window &w)
{
    return {0, w.header.bottom + px(w, 4), static_cast<LONG>(w.client.cx),
            w.view_h ? w.view_h : static_cast<LONG>(w.client.cy)};
}

RECT name_value_rect(const Window &w)
{
    const RECT &c = w.cards[kNameCard];
    return {c.left + px(w, 52), c.top + px(w, 34), w.name_button.left - px(w, 12),
            c.top + px(w, 56)};
}

// ---- drawing ---------------------------------------------------------------------------

// One card with an icon, a title and (if not empty) a second line.
void card_text(const Window &w, HDC dc, const RECT &c, const wchar_t *glyph,
               const std::wstring &title, const std::wstring &value, int right, COLORREF value_color,
               UINT value_flags = DT_END_ELLIPSIS, int title_indent = 0)
{
    const Theme &t = w.theme;
    const int x = c.left + px(w, 52);
    if (glyph) {
        text(dc, w.fonts.icons, t.text2, glyph, {c.left + px(w, 16), c.top, c.left + px(w, 40), c.bottom},
             DT_CENTER);
    }
    if (value.empty()) {
        text(dc, w.fonts.body, t.text, title, {x, c.top, right, c.bottom}, DT_LEFT);
        return;
    }
    text(dc, w.fonts.body, t.text, title,
         {x + title_indent, c.top + px(w, 12), right, c.top + px(w, 32)}, DT_LEFT | DT_END_ELLIPSIS);
    text(dc, w.fonts.caption, value_color, value, {x, c.top + px(w, 34), right, c.top + px(w, 54)},
         DT_LEFT | value_flags);
}

// A switch: a filled pill with a knob when on, an outline when off.
void draw_switch(const Window &w, Gdiplus::Graphics &g, const RECT &sw, bool on)
{
    const Theme &t = w.theme;
    const float kn = static_cast<float>(px(w, 12));
    const float ky = (sw.top + sw.bottom) / 2.0f - kn / 2;
    if (on) {
        rounded(g, sw, (sw.bottom - sw.top) / 2.0f, t.accent, t.accent, false);
        Gdiplus::SolidBrush knob(gp(t.on_accent));
        g.FillEllipse(&knob, sw.right - px(w, 4) - kn, ky, kn, kn);
    } else {
        rounded(g, sw, (sw.bottom - sw.top) / 2.0f, t.card, t.text2);
        Gdiplus::SolidBrush knob(gp(t.text2));
        g.FillEllipse(&knob, static_cast<float>(sw.left + px(w, 4)), ky, kn, kn);
    }
}

COLORREF dot_color(const Theme &t, StickRow::Dot d)
{
    const COLORREF dots[4] = {t.text2, t.ok, RGB(0xD8, 0x9B, 0x00), RGB(0xC4, 0x2B, 0x1C)};
    return dots[static_cast<int>(d)];
}

// A stick row's dot at x, and its progress bar from x to right while a firmware is written.
void row_marks(const Window &w, Gdiplus::Graphics &g, const StickRow &row, int x, int dot_cy, int bar_top,
               int right)
{
    const Theme &t = w.theme;
    const float dd = static_cast<float>(px(w, 8));
    Gdiplus::SolidBrush dot(gp(dot_color(t, row.dot)));
    g.FillEllipse(&dot, static_cast<float>(x), dot_cy - dd / 2, dd, dd);
    if (row.progress >= 0) {
        RECT bar{x, bar_top, right, bar_top + px(w, 3)};
        rounded(g, bar, px(w, 2) * 0.5f, t.track, t.track, false);
        bar.right = bar.left + static_cast<int>((bar.right - bar.left) * std::min(1.0, row.progress));
        if (bar.right - bar.left > px(w, 3)) {
            rounded(g, bar, px(w, 2) * 0.5f, t.accent, t.accent, false);
        }
    }
}

// A stick row's title with its tag after it, and its line under them, from x to right.
void row_text(const Window &w, HDC dc, const StickRow &row, int x, int title_top, int line_top, int right)
{
    const Theme &t = w.theme;
    const int title_w = text(dc, w.fonts.body, t.text, row.title,
                             {x + px(w, 14), title_top, right, title_top + px(w, 20)}, DT_LEFT | DT_END_ELLIPSIS);
    if (!row.tag.empty()) {
        text(dc, w.fonts.caption, row.dot == StickRow::Dot::Warn ? dot_color(t, row.dot) : t.ok, row.tag,
             {x + px(w, 14) + title_w + px(w, 8), title_top, right, title_top + px(w, 20)},
             DT_LEFT | DT_END_ELLIPSIS);
    }
    text(dc, w.fonts.caption, t.text2, row.line, {x, line_top, right, line_top + px(w, 20)},
         DT_LEFT | DT_END_ELLIPSIS);
}

// A page's path, "Einstellungen > Info"; its first part leads back.
void paint_path(Window &w, HDC dc, const wchar_t *title)
{
    const Theme &t = w.theme;
    RECT h = w.header;
    const int first = text(dc, w.fonts.title, w.hover == Hit::Back ? t.text : t.text2, tr(L"Settings"),
                           h, DT_LEFT);
    w.crumb = {h.left, h.top, h.left + first, h.bottom};
    h.left += first + px(w, 8);
    text(dc, w.fonts.glyphs, t.text2, glyph::kChevron, {h.left, h.top + px(w, 2), h.left + px(w, 16), h.bottom},
         DT_CENTER);
    h.left += px(w, 24);
    text(dc, w.fonts.title, t.text, title, h, DT_LEFT);
}

// The scroll position at the right edge, as in the send page's lists.
void paint_scrollbar(const Window &w, HDC dc)
{
    if (w.scroll_max <= 0) {
        return;
    }
    const RECT content = content_rect(w);
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const int lh = content.bottom - content.top;
    const int th = std::max(px(w, 24), lh * lh / (lh + w.scroll_max));
    const int ty = content.top + (lh - th) * w.scroll / w.scroll_max;
    rounded(g, {content.right - px(w, 7), ty + px(w, 3), content.right - px(w, 4), ty + th - px(w, 3)}, 1.5f,
            w.theme.text2, w.theme.text2, false);
}

void paint_settings(Window &w, HDC dc)
{
    const Theme &t = w.theme;
    const Settings s = w.hooks.get();
    const RECT content = content_rect(w);
    const RECT &sc = w.cards[kStickCard];
    const StickRow &sum = w.stick.summary;
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetClip(Gdiplus::Rect(content.left, content.top, content.right - content.left, content.bottom - content.top));
        const float r = static_cast<float>(px(w, 6)), rb = static_cast<float>(px(w, 4));
        for (int i = 0; i < kCards; i++) {
            const bool hot = (i == kAutostartCard && w.hover == Hit::Toggle) ||
                             (i == kAcceptCard && w.hover == Hit::Accept) ||
                             (i == kOriginalsCard && w.hover == Hit::Originals) ||
                             (i == kStickCard && w.hover == Hit::StickPage) ||
                             (i == kInfoCard && w.hover == Hit::Info);
            rounded(g, w.cards[i], r, hot ? t.card_hover : t.card, t.card_border);
        }
        auto button = [&](const RECT &b, Hit h) {
            rounded(g, b, rb, w.hover == h ? t.button_hover : t.button, t.button_border);
        };
        if (!w.edit) {
            button(w.name_button, Hit::Name);
        }
        button(w.folder_button, Hit::Folder);
        draw_switch(w, g, w.toggle, w.hooks.autostart());
        draw_switch(w, g, w.accept_toggle, s.auto_accept);
        draw_switch(w, g, w.originals_toggle, s.originals);
        row_marks(w, g, sum, sc.left + px(w, 52), sc.top + px(w, 22), sc.bottom - px(w, 10), sc.right - px(w, 44));
    }
    if (w.host.back) {
        // the path "Senden > Einstellungen"; its first part leads back
        RECT h = w.header;
        const int first = text(dc, w.fonts.title, w.hover == Hit::Home ? t.text : t.text2, tr(L"Send"), h,
                               DT_LEFT);
        w.home = {h.left, h.top, h.left + first, h.bottom};
        h.left += first + px(w, 8);
        text(dc, w.fonts.glyphs, t.text2, glyph::kChevron, {h.left, h.top + px(w, 2), h.left + px(w, 16), h.bottom},
             DT_CENTER);
        h.left += px(w, 24);
        text(dc, w.fonts.title, t.text, tr(L"Settings"), h, DT_LEFT);
    } else {
        text(dc, w.fonts.title, t.text, tr(L"Settings"), w.header, DT_LEFT);
    }
    SaveDC(dc);                                 // the cards' texts, under the title only
    IntersectClipRect(dc, content.left, content.top, content.right, content.bottom);
    for (size_t i = 0; i < std::size(kSections); i++) {
        text(dc, w.fonts.caption, t.text2, section_title(i), w.section_labels[i], DT_LEFT);
    }
    const std::filesystem::path folder = s.download_dir.empty() ? downloads_dir() : s.download_dir;
    const int gap = px(w, 12);
    if (!w.edit) {
        card_text(w, dc, w.cards[kNameCard], glyph::kName, tr(L"Name on Apple devices"),
                  s.name.empty() ? fmt(tr(L"{0} (the PC's name)"), wide(computer_name()))
                                 : wide(s.name),
                  w.name_button.left - gap, t.text2);
        text(dc, w.fonts.glyphs, t.text, glyph::kEdit, w.name_button, DT_CENTER);
    } else {
        card_text(w, dc, w.cards[kNameCard], glyph::kName, tr(L"Name on Apple devices"), L" ",
                  w.name_button.left - gap, t.text2);
    }
    card_text(w, dc, w.cards[kFolderCard], glyph::kFolder, tr(L"Received files"), folder.wstring(),
              w.folder_button.left - gap, t.text2, DT_PATH_ELLIPSIS);
    text(dc, w.fonts.glyphs, t.text, glyph::kOpenFolder, w.folder_button, DT_CENTER);
    card_text(w, dc, w.cards[kAutostartCard], glyph::kPower, tr(L"Start with Windows"), L"",
              w.toggle.left - gap, t.text2);
    card_text(w, dc, w.cards[kAcceptCard], glyph::kCheck, tr(L"Accept automatically"),
              tr(L"Without asking, from any device nearby"),
              w.accept_toggle.left - gap, t.text2);
    card_text(w, dc, w.cards[kOriginalsCard], glyph::kPhoto, tr(L"Keep original formats"),
              tr(L"HEIC and HEVC unchanged, needs extensions"),
              w.originals_toggle.left - gap, t.text2);
    // the stick's summary, with a chevron to its page
    text(dc, w.fonts.icons, t.text2, glyph::kStick, {sc.left + px(w, 16), sc.top, sc.left + px(w, 40), sc.bottom},
         DT_CENTER);
    row_text(w, dc, sum, sc.left + px(w, 52), sc.top + px(w, 12), sc.top + px(w, 34), sc.right - px(w, 44));
    text(dc, w.fonts.glyphs, t.text2, glyph::kChevron, {sc.right - px(w, 40), sc.top, sc.right - px(w, 16), sc.bottom},
         DT_CENTER);
    const RECT &ic = w.cards[kInfoCard];
    card_text(w, dc, ic, glyph::kInfo, tr(L"About"),
              L"C5 AirDrop " + wide(program_version()) + L" · Marcus Voß",
              ic.right - px(w, 44), t.text2);
    text(dc, w.fonts.glyphs, t.text2, glyph::kChevron, {ic.right - px(w, 40), ic.top, ic.right - px(w, 16), ic.bottom},
         DT_CENTER);
    RestoreDC(dc, -1);
    paint_scrollbar(w, dc);
}

void paint_stick(Window &w, HDC dc)
{
    const Theme &t = w.theme;
    const Settings s = w.hooks.get();
    // Where each row of the devices' card goes: one row fills the card, several sit under a
    // heading.
    const auto &rows = w.stick.rows;
    const bool multi = rows.size() > 1;
    const RECT &sc = w.devices;
    struct Slot {
        RECT r;
        int title_top, line_top, dot_cy, bar_top;
    };
    std::vector<Slot> slots;
    if (!multi) {
        slots.push_back({sc, sc.top + px(w, 12), sc.top + px(w, 34), sc.top + px(w, 22),
                         sc.bottom - px(w, 10)});
    } else {
        for (size_t i = 0; i < rows.size(); i++) {
            const int top = sc.top + px(w, 52) + static_cast<int>(i) * px(w, 56);
            slots.push_back({{sc.left, top, sc.right, top + px(w, 56)}, top + px(w, 8),
                             top + px(w, 29), top + px(w, 18), top + px(w, 49)});
        }
    }
    // the buttons' size follows their text
    w.stick_buttons.assign(rows.size(), RECT{});
    SelectObject(dc, w.fonts.body);
    for (size_t i = 0; i < rows.size(); i++) {
        if (rows[i].button.empty()) {
            continue;
        }
        SIZE size{};
        GetTextExtentPoint32W(dc, rows[i].button.c_str(), static_cast<int>(rows[i].button.size()),
                              &size);
        const RECT &r = slots[i].r;
        const int bw = size.cx + px(w, 24), bh = px(w, 32), cy = (r.top + r.bottom) / 2;
        w.stick_buttons[i] = {sc.right - px(w, 16) - bw, cy - bh / 2, sc.right - px(w, 16),
                              cy + bh / 2};
    }
    const RECT content = content_rect(w);
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetClip(Gdiplus::Rect(content.left, content.top, content.right - content.left, content.bottom - content.top));
        const float r = static_cast<float>(px(w, 6)), rb = static_cast<float>(px(w, 4));
        rounded(g, w.devices, r, t.card, t.card_border);
        rounded(g, w.led_card, r, t.card, t.card_border);
        auto button = [&](const RECT &b, Hit h) {
            rounded(g, b, rb, w.hover == h ? t.button_hover : t.button, t.button_border);
        };
        Gdiplus::Pen separator(gp(t.card_border), 1.0f);
        for (int i = 0; i < 3; i++) {               // a separator above each LED row
            const RECT row = led_row(w, i);
            g.DrawLine(&separator, static_cast<float>(row.left + px(w, 52)), static_cast<float>(row.top),
                       static_cast<float>(row.right - px(w, 16)), static_cast<float>(row.top));
        }
        const bool low = led_mode_usable(w) && link::led_active_low(static_cast<uint8_t>(w.stick.led_pin));
        draw_switch(w, g, w.led_low_toggle, low);
        if (led_mode_usable(w)) {
            button(w.led_button, Hit::Led);
        } else {
            rounded(g, w.led_button, rb, t.card, t.card_border);
        }
        if (w.stick.led_pin >= 0) {
            button(w.led_pin_button, Hit::LedPin);
        } else {                                // no stick: shown, not clickable
            rounded(g, w.led_pin_button, rb, t.card, t.card_border);
        }
        // each row: a dot before its title, a separator above it, its button and bar
        for (size_t i = 0; i < rows.size(); i++) {
            const StickRow &row = rows[i];
            const Slot &sl = slots[i];
            row_marks(w, g, row, sc.left + px(w, 52), sl.dot_cy, sl.bar_top, sc.right - px(w, 16));
            if (multi) {
                g.DrawLine(&separator, static_cast<float>(sc.left + px(w, 52)),
                           static_cast<float>(sl.r.top), static_cast<float>(sc.right - px(w, 16)),
                           static_cast<float>(sl.r.top));
            }
            if (row.action == StickRow::Action::Flash) {
                rounded(g, w.stick_buttons[i], rb, t.accent, t.accent, false);
            } else if (row.action != StickRow::Action::None) {
                rounded(g, w.stick_buttons[i], rb, t.button, t.button_border);
            }
        }
    }
    paint_path(w, dc, tr(L"Stick"));
    SaveDC(dc);                                 // the cards' texts, under the title only
    IntersectClipRect(dc, content.left, content.top, content.right, content.bottom);
    const int gap = px(w, 12);
    // the LED card: its heading, then per row a title, a line and a drop-down ("Aktivität ⌄")
    const RECT &lc = w.led_card;
    card_text(w, dc, {lc.left, lc.top, lc.right, lc.top + px(w, kLedHeadDip)}, glyph::kLight, tr(L"LED on the stick"),
              L"", lc.right - px(w, 16), t.text2);
    auto led_row_text = [&](int i, const wchar_t *title, const std::wstring &line, const RECT &b,
                            const std::wstring &label, COLORREF color) {
        const RECT r = led_row(w, i);
        const int x = r.left + px(w, 52), right = b.left - gap;
        text(dc, w.fonts.body, t.text, title, {x, r.top + px(w, 8), right, r.top + px(w, 28)}, DT_LEFT);
        text(dc, w.fonts.caption, t.text2, line, {x, r.top + px(w, 29), right, r.top + px(w, 49)},
             DT_LEFT | DT_END_ELLIPSIS);
        text(dc, w.fonts.body, color, label, {b.left + px(w, 12), b.top, b.right - px(w, 30), b.bottom}, DT_LEFT);
        text(dc, w.fonts.tiny, color, glyph::kChevronDown, {b.right - px(w, 30), b.top, b.right - px(w, 10), b.bottom},
             DT_CENTER);
    };
    const int pin = w.stick.led_pin;
    led_row_text(0, tr(L"Pin"),
                 pin < 0 ? tr(L"Connect a stick first")
                         : tr(L"Stored on the stick"),
                 w.led_pin_button, led_pin_label(pin), pin < 0 ? t.text2 : t.text);
    led_row_text(1, tr(L"Lights up"), led_line(s.led), w.led_button, led_label(s.led),
                 led_mode_usable(w) ? t.text : t.text2);
    {
        const RECT r = led_row(w, 2);
        const int x = r.left + px(w, 52), right = w.led_low_toggle.left - gap;
        text(dc, w.fonts.body, led_mode_usable(w) ? t.text : t.text2, tr(L"Inverted"),
             {x, r.top + px(w, 8), right, r.top + px(w, 28)}, DT_LEFT);
        text(dc, w.fonts.caption, t.text2, tr(L"For an LED that lights on a low level"),
             {x, r.top + px(w, 29), right, r.top + px(w, 49)}, DT_LEFT | DT_END_ELLIPSIS);
    }
    if (multi) {
        card_text(w, dc, {sc.left, sc.top, sc.right, sc.top + px(w, 52)}, glyph::kStick,
                  tr(L"ESP32 devices"), L"", sc.right - px(w, 16), t.text2);
    } else {
        text(dc, w.fonts.icons, t.text2, glyph::kStick,
             {sc.left + px(w, 16), sc.top, sc.left + px(w, 40), sc.bottom}, DT_CENTER);
    }
    for (size_t i = 0; i < rows.size(); i++) {
        const StickRow &row = rows[i];
        const Slot &sl = slots[i];
        const int right = row.button.empty() ? sc.right - px(w, 16) : w.stick_buttons[i].left - gap;
        row_text(w, dc, row, sc.left + px(w, 52), sl.title_top, sl.line_top, right);
        if (!row.button.empty()) {
            text(dc, w.fonts.body, row.action == StickRow::Action::Flash ? t.on_accent : t.text,
                 row.button, w.stick_buttons[i], DT_CENTER);
        }
    }
    RestoreDC(dc, -1);
    paint_scrollbar(w, dc);
}

void paint_info(Window &w, HDC dc)
{
    const Theme &t = w.theme;
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        for (int i = 0; i < 3; i++) {
            const bool hot = i == 1 && w.hover == Hit::Repo;
            rounded(g, w.info_cards[i], static_cast<float>(px(w, 6)), hot ? t.card_hover : t.card,
                    t.card_border);
        }
    }
    paint_path(w, dc, tr(L"About"));

    const RECT &c0 = w.info_cards[0];
    const int icon = px(w, 24);
    HICON app = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr),
                                              MAKEINTRESOURCEW(dev_build() ? IDI_APP_DEV : IDI_APP),
                                              IMAGE_ICON, icon, icon, 0));
    DrawIconEx(dc, c0.left + px(w, 16), (c0.top + c0.bottom - icon) / 2, app, icon, icon, 0,
               nullptr, DI_NORMAL);
    DestroyIcon(app);
    const int right = w.info_cards[0].right - px(w, 16);
    card_text(w, dc, c0, nullptr, dev_build() ? L"C5 AirDrop Dev" : L"C5 AirDrop",
              L"Version " + wide(program_version()) +
                  L" · " + tr(L"AirDrop for Windows with an ESP32-C5"),
              right, t.text2);
    const RECT &c1 = w.info_cards[1];
    card_text(w, dc, c1, glyph::kPerson, tr(L"© 2026 Marcus Voß · MIT License"),
              L"github.com/mvoss96/c5-airdrop", c1.right - px(w, 44), t.accent);
    text(dc, w.fonts.glyphs, t.text2, glyph::kOpenLink, {c1.right - px(w, 40), c1.top, c1.right - px(w, 16), c1.bottom},
         DT_CENTER);
    card_text(w, dc, w.info_cards[2], glyph::kLibrary, tr(L"Included software"),
              L"OpenSSL (Apache-2.0) · zlib · Velopack (MIT)",
              right, t.text2);
    text(dc, w.fonts.caption, t.text2,
         tr(L"Not an Apple product. AirDrop is a trademark of Apple."),
         w.note, DT_LEFT | DT_END_ELLIPSIS);
}

// One page on the window's background.
void paint_page(Window &w, HDC dc, Page page)
{
    RECT all{0, 0, w.client.cx, w.client.cy};
    HBRUSH bg = CreateSolidBrush(w.theme.window);
    FillRect(dc, &all, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);
    if (page == Page::Info) {
        paint_info(w, dc);
    } else if (page == Page::Stick) {
        paint_stick(w, dc);
    } else {
        paint_settings(w, dc);
    }
}

// How far the slide is, 0 to 1, eased out like the Windows settings.
double slide_progress(const Window &w)
{
    const double p = std::min(1.0, (GetTickCount64() - w.slide_start) / double(kSlideMs));
    return 1 - (1 - p) * (1 - p) * (1 - p);
}

// During a slide both pages are drawn into buffers: the old one moves left and fades,
// the new one comes in from the right.
void paint(Window &w, HDC dc)
{
    if (!w.slide_start) {
        paint_page(w, dc, w.page);
        return;
    }
    const double p = slide_progress(w);
    const int cx = w.client.cx, cy = w.client.cy, shift = px(w, 40);
    HDC pages[2];
    HBITMAP bmps[2];
    HGDIOBJ olds[2];
    for (int i = 0; i < 2; i++) {
        pages[i] = CreateCompatibleDC(dc);
        bmps[i] = CreateCompatibleBitmap(dc, cx, cy);
        olds[i] = SelectObject(pages[i], bmps[i]);
        paint_page(w, pages[i], i == 0 ? w.from : w.page);
    }
    RECT all{0, 0, cx, cy};
    HBRUSH bg = CreateSolidBrush(w.theme.window);
    FillRect(dc, &all, bg);
    DeleteObject(bg);
    const int dir = w.page != Page::Settings ? 1 : -1;  // forwards: new page from the right
    BLENDFUNCTION out{AC_SRC_OVER, 0, static_cast<BYTE>(255 * (1 - p)), 0};
    BLENDFUNCTION in{AC_SRC_OVER, 0, static_cast<BYTE>(255 * p), 0};
    const int out_x = static_cast<int>(-dir * shift * p);
    const int in_x = static_cast<int>(dir * shift * (1 - p));
    AlphaBlend(dc, out_x, 0, cx, cy, pages[0], 0, 0, cx, cy, out);
    AlphaBlend(dc, in_x, 0, cx, cy, pages[1], 0, 0, cx, cy, in);
    for (int i = 0; i < 2; i++) {
        SelectObject(pages[i], olds[i]);
        DeleteObject(bmps[i]);
        DeleteDC(pages[i]);
    }
}

// ---- actions ---------------------------------------------------------------------------

// The folder picker of Windows needs a single-threaded apartment; the program's main
// thread is multi-threaded for the toasts, so it runs on a thread of its own. The window
// thread keeps handling messages meanwhile: the picker disables its owner window, which
// waits for that thread, so a plain join would hang both.
std::wstring pick_folder(HWND owner, const std::wstring &start)
{
    std::wstring result;
    std::atomic<bool> done{false};
    std::thread picker([&] {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
            return;
        }
        IFileOpenDialog *d = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&d)))) {
            DWORD flags = 0;
            d->GetOptions(&flags);
            d->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
            IShellItem *folder = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr,
                                                      IID_PPV_ARGS(&folder)))) {
                d->SetFolder(folder);
                folder->Release();
            }
            IShellItem *item = nullptr;
            if (SUCCEEDED(d->Show(owner)) && SUCCEEDED(d->GetResult(&item))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                    result = path;
                    CoTaskMemFree(path);
                }
                item->Release();
            }
            d->Release();
        }
        CoUninitialize();
        done = true;
        PostMessageW(owner, WM_NULL, 0, 0);     // wake the loop below
    });
    while (!done) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) {
                PostQuitMessage(static_cast<int>(m.wParam));    // for the main loop
                break;
            }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    picker.join();
    return result;
}

void end_edit(Window &w, bool keep)
{
    if (!w.edit) {
        return;
    }
    HWND e = w.edit;
    w.edit = nullptr;                           // before DestroyWindow sends WM_KILLFOCUS
    if (keep) {
        wchar_t buf[128];
        GetWindowTextW(e, buf, 128);
        std::wstring name = buf;
        name.erase(0, name.find_first_not_of(L' '));
        name.erase(name.find_last_not_of(L' ') + 1);
        Settings s = w.hooks.get();
        // Empty or the computer's name: stored as "default", so it follows a renamed
        // computer.
        s.name = utf8(name) == computer_name() ? std::string() : utf8(name);
        w.hooks.set(s);
    }
    DestroyWindow(e);
    InvalidateRect(w.hwnd, nullptr, FALSE);
}

LRESULT CALLBACK edit_proc(HWND e, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR)
{
    if (msg == WM_KEYDOWN && (wp == VK_RETURN || wp == VK_ESCAPE)) {
        end_edit(*g_win, wp == VK_RETURN);
        return 0;
    }
    if (msg == WM_CHAR && (wp == L'\r' || wp == 27)) {
        return 0;                               // no beep
    }
    if (msg == WM_KILLFOCUS && g_win && g_win->edit == e) {
        end_edit(*g_win, true);
        return 0;
    }
    return DefSubclassProc(e, msg, wp, lp);
}

void start_edit(Window &w)
{
    const RECT r = name_value_rect(w);
    w.edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, r.left,
                             r.top, r.right - r.left, r.bottom - r.top, w.hwnd, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    SendMessageW(w.edit, WM_SETFONT, reinterpret_cast<WPARAM>(w.fonts.body), FALSE);
    SendMessageW(w.edit, EM_LIMITTEXT, 63, 0);
    SendMessageW(w.edit, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(wide(computer_name()).c_str()));
    SetWindowTextW(w.edit, wide(w.hooks.get().name).c_str());
    SetWindowSubclass(w.edit, edit_proc, 1, 0);
    SetFocus(w.edit);
    SendMessageW(w.edit, EM_SETSEL, 0, -1);
    InvalidateRect(w.hwnd, nullptr, FALSE);
}

void go_to(Window &w, Page page)
{
    end_edit(w, true);
    w.from = w.page;
    w.page = page;
    w.scroll = 0;
    layout(w);
    w.hover = Hit::None;
    w.slide_start = GetTickCount64();
    SetTimer(w.hwnd, 2, 10, nullptr);
    InvalidateRect(w.hwnd, nullptr, FALSE);
}

void act(Window &w, Hit h)
{
    switch (h) {
    case Hit::Name:
        if (!w.edit) {
            start_edit(w);
        }
        break;
    case Hit::Folder: {
        Settings s = w.hooks.get();
        const std::filesystem::path now = s.download_dir.empty() ? downloads_dir() : s.download_dir;
        const std::wstring picked = pick_folder(w.hwnd, now.wstring());
        if (!picked.empty()) {
            // The Downloads folder is stored as "default", so it follows a moved folder.
            s.download_dir = std::filesystem::path(picked) == downloads_dir()
                                 ? std::filesystem::path()
                                 : std::filesystem::path(picked);
            w.hooks.set(s);
        }
        break;
    }
    case Hit::Toggle:
        w.hooks.set_autostart(!w.hooks.autostart());
        break;
    case Hit::Accept:
    case Hit::Originals: {
        Settings s = w.hooks.get();
        bool &value = h == Hit::Accept ? s.auto_accept : s.originals;
        value = !value;
        w.hooks.set(s);
        break;
    }
    case Hit::LedPin: {
        // "Keine" and every GPIO an LED may be on, the stick's checked. Item ids are the
        // setting + 1; a new GPIO keeps the polarity.
        const uint8_t current = static_cast<uint8_t>(w.stick.led_pin);
        const bool none = current == link::kNoLedPin;
        const uint8_t low = none ? 0 : current & link::kLedActiveLow;
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING | (none ? MF_CHECKED : 0), link::kNoLedPin + 1, tr(L"None"));
        for (int pin = 0; pin < link::kLedActiveLow; pin++) {
            if (link::led_pin_allowed(static_cast<uint8_t>(pin))) {
                const bool checked = !none && link::led_gpio(current) == pin;
                AppendMenuW(m, MF_STRING | (checked ? MF_CHECKED : 0), (pin | low) + 1,
                            led_pin_label(pin).c_str());
            }
        }
        POINT at{w.led_pin_button.left, w.led_pin_button.bottom + px(w, 2)};
        ClientToScreen(w.hwnd, &at);
        match_menus_to_theme(w.theme.dark);
        const UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, at.x, at.y, 0, w.hwnd,
                                        nullptr);
        DestroyMenu(m);
        if (cmd) {
            w.hooks.set_led_pin(static_cast<uint8_t>(cmd - 1));
            w.stick.led_pin = static_cast<int>(cmd - 1);
        }
        break;
    }
    case Hit::LedLow: {
        const uint8_t setting = static_cast<uint8_t>(w.stick.led_pin) ^ link::kLedActiveLow;
        w.hooks.set_led_pin(setting);
        w.stick.led_pin = setting;
        break;
    }
    case Hit::Led: {
        // the choices under the button, the current one checked
        Settings s = w.hooks.get();
        HMENU m = CreatePopupMenu();
        for (UINT i = 0; i < 3; i++) {
            AppendMenuW(m, MF_STRING | (i == static_cast<UINT>(s.led) ? MF_CHECKED : 0), i + 1,
                        led_label(static_cast<link::LedMode>(i)));
        }
        POINT at{w.led_button.left, w.led_button.bottom + px(w, 2)};
        ClientToScreen(w.hwnd, &at);
        match_menus_to_theme(w.theme.dark);
        const UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, at.x, at.y, 0, w.hwnd,
                                        nullptr);
        DestroyMenu(m);
        if (cmd) {
            s.led = static_cast<link::LedMode>(cmd - 1);
            w.hooks.set(s);
        }
        break;
    }
    case Hit::Home:
        end_edit(w, true);
        w.host.back();
        return;
    case Hit::StickPage:
        go_to(w, Page::Stick);
        return;
    case Hit::Info:
        go_to(w, Page::Info);
        return;
    case Hit::Back:
        go_to(w, Page::Settings);
        return;
    case Hit::Repo:
        ShellExecuteW(nullptr, L"open", kRepoUrl, nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case Hit::Stick:
        if (w.stick_row >= 0 && w.stick_row < static_cast<int>(w.stick.rows.size())) {
            w.hooks.stick_button(w.stick.rows[static_cast<size_t>(w.stick_row)]);
        }
        break;
    default:
        return;
    }
    InvalidateRect(w.hwnd, nullptr, FALSE);
}

Hit hit_test(const Window &w, POINT p)
{
    if (w.slide_start) {
        return Hit::None;                       // not while sliding
    }
    if (w.page != Page::Settings && PtInRect(&w.crumb, p)) {
        return Hit::Back;
    }
    if (w.page == Page::Info) {
        if (PtInRect(&w.info_cards[1], p)) {
            return Hit::Repo;                   // the whole card opens the repository
        }
        return Hit::None;
    }
    if (w.page == Page::Settings && w.host.back && PtInRect(&w.home, p)) {
        return Hit::Home;
    }
    if (p.y < content_rect(w).top) {
        return Hit::None;                       // cards scrolled under the title
    }
    if (w.page == Page::Stick) {
        for (const RECT &b : w.stick_buttons) {
            if (PtInRect(&b, p)) {
                return Hit::Stick;
            }
        }
        if (led_mode_usable(w) && PtInRect(&w.led_button, p)) {
            return Hit::Led;
        }
        if (const RECT low_row = led_row(w, 2); led_mode_usable(w) && PtInRect(&low_row, p)) {
            return Hit::LedLow;
        }
        if (w.stick.led_pin >= 0 && PtInRect(&w.led_pin_button, p)) {
            return Hit::LedPin;
        }
        return Hit::None;
    }
    if (PtInRect(&w.name_button, p) && !w.edit) {
        return Hit::Name;
    }
    if (PtInRect(&w.folder_button, p)) {
        return Hit::Folder;
    }
    // the whole card flips its switch
    if (PtInRect(&w.cards[kAutostartCard], p)) {
        return Hit::Toggle;
    }
    if (PtInRect(&w.cards[kAcceptCard], p)) {
        return Hit::Accept;
    }
    if (PtInRect(&w.cards[kOriginalsCard], p)) {
        return Hit::Originals;
    }
    if (PtInRect(&w.cards[kStickCard], p)) {
        return Hit::StickPage;
    }
    if (PtInRect(&w.cards[kInfoCard], p)) {
        return Hit::Info;
    }
    return Hit::None;
}

void apply_theme(Window &w)
{
    w.theme = current_theme();
    apply_title_bar(w.hwnd, w.theme);
    if (w.card_brush) {
        DeleteObject(w.card_brush);
    }
    w.card_brush = CreateSolidBrush(w.theme.card);
}

// Lay out again and fit the window: a window of its own here, the host's otherwise.
void resize(Window &w)
{
    layout(w);
    if (w.host.resized) {
        w.host.resized();
        return;
    }
    RECT r{0, 0, w.client.cx, w.client.cy};
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(w.hwnd, GWL_STYLE));
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, w.dpi);
    SetWindowPos(w.hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// Back a page: from the stick's or the info page to the settings, from there to the host's.
void go_back(Window &w)
{
    if (w.slide_start) {
        return;                                 // not while sliding
    }
    if (w.page != Page::Settings) {
        go_to(w, Page::Settings);
    } else if (w.host.back) {
        end_edit(w, true);
        w.host.back();
    }
}

// The page's part of the window's messages: input, its timers, theme and scale.
bool page_message(Window *w, UINT msg, WPARAM wp, LPARAM lp, LRESULT &result)
{
    const HWND hwnd = w->hwnd;
    result = 0;
    switch (msg) {
    case WM_MOUSEMOVE: {
        if (!w->tracking) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            w->tracking = true;
        }
        const Hit h = hit_test(*w, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (h != w->hover) {
            w->hover = h;
            SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(h == Hit::None ? 32512 : 32649)));
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return true;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            // a hand over things that can be clicked (IDC_HAND), the arrow elsewhere
            SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(w->hover == Hit::None ? 32512 : 32649)));
            result = TRUE;
            return true;
        }
        return false;
    case WM_MOUSELEAVE:
        w->tracking = false;
        w->hover = Hit::None;
        InvalidateRect(hwnd, nullptr, FALSE);
        return true;
    case WM_LBUTTONDOWN:
        w->pressed = hit_test(*w, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (w->edit && w->pressed != Hit::None) {
            end_edit(*w, true);
        }
        return true;
    case WM_LBUTTONUP: {
        const Hit h = hit_test(*w, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        const Hit pressed = w->pressed;
        w->pressed = Hit::None;
        const POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        w->stick_row = -1;
        for (size_t i = 0; w->page == Page::Stick && i < w->stick_buttons.size(); i++) {
            if (PtInRect(&w->stick_buttons[i], p)) {
                w->stick_row = static_cast<int>(i);
            }
        }
        if (h == pressed) {
            act(*w, h);
        }
        return true;
    }
    case WM_MOUSEWHEEL:
        if (w->scroll_max > 0) {
            end_edit(*w, true);
            w->scroll -= GET_WHEEL_DELTA_WPARAM(wp) * px(*w, 48) / WHEEL_DELTA;
            layout(*w);
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};   // screen coordinates here
            ScreenToClient(hwnd, &p);
            w->hover = hit_test(*w, p);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return true;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && w->page != Page::Settings) {
            go_to(*w, Page::Settings);          // Esc goes back a page, then leaves
        } else if (wp == VK_ESCAPE && w->host.back) {
            w->host.back();
        } else if (wp == VK_ESCAPE) {
            DestroyWindow(hwnd);
        }
        return true;
    // "Back" from the mouse or the keyboard. Windows makes it of the mouse's first side button
    // unless the mouse's software assigns that another command.
    case WM_APPCOMMAND:
        if (GET_APPCOMMAND_LPARAM(lp) != APPCOMMAND_BROWSER_BACKWARD) {
            return false;
        }
        go_back(*w);
        result = TRUE;
        return true;
    case WM_CTLCOLOREDIT:
        SetTextColor(reinterpret_cast<HDC>(wp), w->theme.text);
        SetBkColor(reinterpret_cast<HDC>(wp), w->theme.card);
        result = reinterpret_cast<LRESULT>(w->card_brush);
        return true;
    case WM_TIMER:
        if (wp != 1 && wp != 2) {
            return false;                       // not one of the page's
        }
        if (wp == 2) {                          // the slide
            if (GetTickCount64() - w->slide_start >= kSlideMs) {
                w->slide_start = 0;
                KillTimer(hwnd, 2);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (StickView v = w->hooks.stick(); !(v == w->stick)) {
            // the stick's card changed; with another number of rows the window resizes
            const bool rows_changed = v.rows.size() != w->stick.rows.size();
            w->stick = std::move(v);
            if (rows_changed) {
                resize(*w);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (w->page != Page::Info && !w->slide_start) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return true;
    case WM_SETTINGCHANGE:
        if (lp && wcscmp(reinterpret_cast<const wchar_t *>(lp), L"ImmersiveColorSet") == 0) {
            apply_theme(*w);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return true;
    case WM_DPICHANGED: {
        w->dpi = HIWORD(wp);
        make_fonts(*w);
        if (!w->host.resized) {                 // a host places its window itself
            const RECT *s = reinterpret_cast<const RECT *>(lp);
            SetWindowPos(hwnd, nullptr, s->left, s->top, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        }
        resize(*w);
        if (w->edit) {
            const RECT r = name_value_rect(*w);
            SendMessageW(w->edit, WM_SETFONT, reinterpret_cast<WPARAM>(w->fonts.body), FALSE);
            MoveWindow(w->edit, r.left, r.top, r.right - r.left, r.bottom - r.top, TRUE);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return true;
    }
    default:
        return false;
    }
}

void close_page()
{
    Window *w = g_win;
    if (!w) {
        return;
    }
    end_edit(*w, true);
    KillTimer(w->hwnd, 1);
    KillTimer(w->hwnd, 2);
    w->fonts.free();
    DeleteObject(w->card_brush);
    g_win = nullptr;
    delete w;
}

// The window of its own (settingscheck): it draws the page and hands it the rest.
LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    Window *w = g_win;
    if (!w || w->hwnd != hwnd) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, w->client.cx, w->client.cy);
        HGDIOBJ old = SelectObject(mem, bmp);
        paint(*w, mem);
        BitBlt(dc, 0, 0, w->client.cx, w->client.cy, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_DESTROY:
        close_page();
        return 0;
    default: {
        LRESULT result;
        return page_message(w, msg, wp, lp, result) ? result : DefWindowProcW(hwnd, msg, wp, lp);
    }
    }
}

// The page's state for hwnd, with fonts and theme; no hook is called.
Window *make_page(HWND hwnd, const SettingsHooks &hooks, const PageHost &host)
{
    start_gdiplus();
    auto *w = new Window;
    w->hwnd = hwnd;
    w->hooks = hooks;
    w->host = host;
    g_win = w;
    w->dpi = GetDpiForWindow(hwnd);
    apply_theme(*w);
    make_fonts(*w);
    layout(*w);
    return w;
}

}  // namespace

std::wstring detail_text(const std::string &detail)
{
    std::wstring s = wide(detail);
    for (auto [from, to] : {std::pair{L", ", L" · "}, {L"firmware", L"Firmware"},
                            {L"country", tr(L"country")}, {L"channel", tr(L"channel")}}) {
        // search on after the replacement, which may contain from again
        for (size_t at = s.find(from); at != std::wstring::npos; at = s.find(from, at + wcslen(to))) {
            s.replace(at, wcslen(from), to);
        }
    }
    return s;
}

StickView stick_view(const std::vector<Device> &devices, const FlashStatus &flash,
                     const std::optional<std::array<uint8_t, 3>> &bundled,
                     const std::map<std::string, std::string> &chips,
                     const std::string &identifying)
{
    using Dot = StickRow::Dot;
    using Action = StickRow::Action;
    using Phase = FlashStatus::Phase;
    const std::wstring v = bundled ? wide(version_text(*bundled)) : L"";
    const bool flashing = flash.phase == Phase::Writing || flash.phase == Phase::Restarting;
    // the device being written may be gone for a moment while it restarts
    const bool flash_gone = flash.phase != Phase::Idle &&
                            std::none_of(devices.begin(), devices.end(),
                                         [&](const Device &d) { return d.port == flash.port; });
    const bool multi = devices.size() + (flash_gone ? 1 : 0) > 1;
    // Every row: what the device is as the title, its port and what matters below.
    const auto at = [](const std::string &port, const std::wstring &text) {
        return wide(port) + L" · " + text;
    };

    const auto flash_row = [&](const std::string &port) {
        StickRow r;
        r.port = port;
        switch (flash.phase) {
        case Phase::Writing:
            r.dot = Dot::Ok;
            r.title = fmt(tr(L"Writing firmware {0} … {1} %"), v,
                          std::to_wstring(static_cast<int>(flash.fraction * 100)));
            r.line = at(port, tr(L"do not unplug"));
            r.progress = flash.fraction;
            break;
        case Phase::Restarting:
            r.dot = Dot::Ok;
            r.title = fmt(tr(L"ESP32-C5 starting with firmware {0} …"), v);
            r.line = at(port, tr(L"takes about 10 seconds"));
            break;
        default:
            r.dot = Dot::Error;
            r.title = tr(L"Writing the firmware failed");
            r.line = at(port, tr(L"plug it in again and retry"));
            if (!flash_gone) {
                r.button = tr(L"Retry");
                r.action = Action::Flash;
            }
            break;
        }
        return r;
    };

    StickView view;
    for (const Device &d : devices) {
        if (flash.phase != Phase::Idle && d.port == flash.port) {
            view.rows.push_back(flash_row(d.port));
            continue;
        }
        StickRow r;
        r.port = d.port;
        r.serial = d.serial;
        switch (d.kind) {
        case Device::Kind::Stick: {
            r.dot = Dot::Ok;
            const std::wstring chip = L"ESP32-C5";
            if (multi) {
                r.title = chip;
                r.tag = d.active ? tr(L"in use") : L"";
                if (!d.active) {
                    r.button = tr(L"Use");
                    r.action = Action::Use;
                }
            } else {
                r.title = fmt(d.active ? tr(L"{0} connected") : tr(L"{0} found"),
                              chip);
            }
            r.line = d.active ? detail_text(d.detail)
                              : at(d.port, L"Firmware " + wide(version_text(d.firmware)));
            if (!d.matches) {
                r.dot = Dot::Warn;
                r.line += L" · ";
                r.line += tr(L"does not match this program");
            }
            // offered only when it is newer
            if (bundled && d.firmware < *bundled) {
                if (multi) {
                    r.line += L" · " + fmt(tr(L"{0} included"), v);
                } else {
                    r.title += L" · " + fmt(tr(L"firmware {0} included"), v);
                }
                r.button = tr(L"Update");
                r.action = Action::Flash;
            }
            break;
        }
        case Device::Kind::Foreign: {
            // The USB ID is the same for every chip with USB Serial/JTAG; only its ROM loader
            // tells which one it is, and reading that restarts the chip.
            const auto chip = chips.find(d.serial);
            if (d.port == identifying) {
                r.dot = Dot::Warn;
                r.title = tr(L"ESP32 device");
                r.line = at(d.port, tr(L"identifying …"));
            } else if (chip == chips.end()) {
                r.dot = Dot::Warn;
                r.title = tr(L"ESP32 device");
                r.line = at(d.port, tr(L"Identify restarts it briefly"));
                r.button = tr(L"Identify");
                r.action = Action::Identify;
            } else if (chip->second == "ESP32-C5") {
                r.dot = Dot::Warn;
                r.title = L"ESP32-C5";
                r.line = at(d.port, tr(L"Install overwrites its contents"));
                if (bundled) {
                    r.button = tr(L"Install");
                    r.action = Action::Flash;
                }
            } else {
                r.title = wide(chip->second);
                r.line = at(d.port, tr(L"not supported"));  // firmware exists for the C5 only
            }
            break;
        }
        case Device::Kind::Busy:
            r.title = tr(L"ESP32 device");
            r.line = at(d.port, tr(L"opened by another program"));
            break;
        }
        if (flashing || !identifying.empty()) { // one device at a time
            r.button.clear();
            r.action = Action::None;
        }
        view.rows.push_back(r);
    }
    if (flash_gone) {
        view.rows.push_back(flash_row(flash.port));
    }
    if (view.rows.empty()) {
        StickRow r;
        r.title = tr(L"No ESP32-C5 connected");
        r.line = tr(L"Plug the ESP32-C5 into a USB port");
        view.rows.push_back(r);
    }
    // The summary: the device being written, else the stick in use, else the first row;
    // then how many other devices there are.
    const auto active = std::find_if(devices.begin(), devices.end(), [](const Device &d) {
        return d.kind == Device::Kind::Stick && d.active;
    });
    StickRow &s = view.summary;
    if (flash.phase != Phase::Idle) {
        s = flash_row(flash.port);
    } else if (active != devices.end()) {
        s.dot = Dot::Ok;
        s.title = fmt(tr(L"{0} connected"), std::wstring(L"ESP32-C5"));
        s.line = detail_text(active->detail);
        if (!active->matches) {
            s.dot = Dot::Warn;
            s.line += L" · " + std::wstring(tr(L"does not match this program"));
        }
        if (bundled && active->firmware < *bundled) {
            s.dot = Dot::Warn;
            s.tag = fmt(tr(L"firmware {0} included"), v);
        }
    } else {
        s = view.rows.front();
    }
    s.button.clear();
    s.action = Action::None;
    // a device being written that is gone for its restart is not among devices
    const size_t others = devices.empty() ? 0 : devices.size() - (flash_gone ? 0 : 1);
    if (others > 0) {
        s.line += L" · " + (others == 1 ? std::wstring(tr(L"1 more device"))
                                        : fmt(tr(L"{0} more devices"), std::to_wstring(others)));
    }
    return view;
}

void settings_page_open(HWND hwnd, const SettingsHooks &hooks, const PageHost &host)
{
    close_page();
    make_page(hwnd, hooks, host);
}

void settings_page_close()
{
    close_page();
}

void settings_page_show(bool shown)
{
    Window *w = g_win;
    if (!w) {
        return;
    }
    end_edit(*w, true);
    KillTimer(w->hwnd, 2);
    w->slide_start = 0;
    w->page = w->from = Page::Settings;
    w->scroll = 0;
    w->hover = w->pressed = Hit::None;
    w->tracking = false;
    if (shown) {
        w->stick = w->hooks.stick();
        layout(*w);
        SetTimer(w->hwnd, 1, 200, nullptr);     // keeps the stick's card current
    } else {
        KillTimer(w->hwnd, 1);
    }
}

void settings_page_view(int height)
{
    if (g_win) {
        g_win->view_h = height;
        layout(*g_win);
    }
}

void settings_page_paint(HDC dc)
{
    if (g_win) {
        paint(*g_win, dc);
    }
}

bool settings_page_message(UINT msg, WPARAM wp, LPARAM lp, LRESULT &result)
{
    return g_win && page_message(g_win, msg, wp, lp, result);
}

void open_settings_window(const SettingsHooks &hooks)
{
    if (g_win) {
        ShowWindow(g_win->hwnd, SW_SHOWNORMAL);
        SetForegroundWindow(g_win->hwnd);
        return;
    }
    start_gdiplus();
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = window_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = nullptr;                   // set per position in WM_SETCURSOR
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(dev_build() ? IDI_APP_DEV : IDI_APP));
        wc.lpszClassName = L"C5AirDropSettings";
        RegisterClassExW(&wc);
        registered = true;
    }
    // Centered on the monitor with the mouse, at that monitor's scale.
    POINT cursor;
    GetCursorPos(&cursor);
    HMONITOR mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    const DWORD style = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    const HWND hwnd = CreateWindowExW(0, L"C5AirDropSettings", dev_build() ? L"C5 AirDrop Dev" : L"C5 AirDrop", style, mi.rcWork.left,
                                      mi.rcWork.top, 100, 100, nullptr, nullptr,
                                      GetModuleHandleW(nullptr), nullptr);
    Window *w = make_page(hwnd, hooks, {});
    w->stick = hooks.stick();
    resize(*w);
    RECT r;
    GetWindowRect(w->hwnd, &r);
    const int ww = r.right - r.left, wh = r.bottom - r.top;
    SetWindowPos(w->hwnd, nullptr, (mi.rcWork.left + mi.rcWork.right - ww) / 2,
                 (mi.rcWork.top + mi.rcWork.bottom - wh) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    SetTimer(w->hwnd, 1, 200, nullptr);         // keeps the stick's card current
    ShowWindow(w->hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(w->hwnd);
}

}  // namespace c5::pc::win
