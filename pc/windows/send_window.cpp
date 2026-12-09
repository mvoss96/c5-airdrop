#include "send_window.hpp"

#include <ole2.h>
#include <shellapi.h>
#include <shlguid.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdio>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

#include "paths.hpp"
#include "resource.h"
#include "version.hpp"
#include "sender.hpp"
#include "ui.hpp"

namespace c5::pc::win {

namespace fs = std::filesystem;

namespace {

constexpr UINT WM_STICK = WM_APP + 20;          // wParam: 1 stick connected, 0 not; lParam: port
constexpr UINT WM_PEER = WM_APP + 21;           // lParam: Peer*, owned by the receiver
constexpr UINT WM_SEND_PROGRESS = WM_APP + 22;  // lParam: Progress*
constexpr UINT WM_SEND_DONE = WM_APP + 23;      // lParam: Done*
constexpr UINT WM_ADD_FILES = WM_APP + 24;      // lParam: vector<path>* from open_send_window
constexpr UINT WM_SHOW_PAGE = WM_APP + 25;      // wParam: 1 the settings page, 0 the send page
constexpr UINT_PTR kSlideTimer = 10;            // the settings page uses 1 and 2
constexpr ULONGLONG kSlideMs = 200;             // page change, as in the Windows settings

// hit_test results besides device cards (0, 1, ...): the links in the empty files card,
// the buttons beside the files' label, and the × of row i as kRemoveBase - i.
constexpr int kAddFiles = -2;
constexpr int kAddFolders = -3;
constexpr int kClearAll = -4;
constexpr int kResume = -5;                     // the hint card while visibility is paused
constexpr int kSettings = -6;                   // the gear beside the title
constexpr int kAddMenu = -7;                    // "Hinzufügen", a menu of files or a folder
constexpr int kNoStick = -8;                    // the hint card while no stick is ready
constexpr int kRemoveBase = -100;
// The page has a fixed height: rows shown at once; more scroll.
constexpr int kFileRows = 8;
constexpr int kDeviceRows = 3;

struct Progress {
    Sender::Phase phase;
    uint64_t done, total;
};
struct Done {
    Sender::Result result;
    std::string error;
};

// Post msg with a heap payload; deletes it if the window is gone.
template <class T>
void post(HWND w, UINT msg, std::unique_ptr<T> payload, WPARAM wp = 0)
{
    if (PostMessageW(w, msg, wp, reinterpret_cast<LPARAM>(payload.get()))) {
        payload.release();
    }
}

// One running search for devices; stop ends it. Shared with its thread, which may outlive
// the window.
struct Search {
    std::atomic<bool> stop{false};
};

struct Item {
    Peer peer;
    enum class State { Idle, Asking, Uploading, Sent, Declined, Failed } state = State::Idle;
    uint64_t done = 0, total = 0;
    std::wstring error;
};

struct Window {
    HWND hwnd = nullptr;
    SendHooks hooks;
    Theme theme{};
    UINT dpi = 96;
    Fonts fonts;
    std::vector<fs::path> files;                // files and folders
    std::vector<uint64_t> sizes;                // of files, same order
    std::vector<bool> folders;                  // whether files[i] is a folder
    uint64_t total = 0;
    std::vector<Item> items;
    bool stick = true;
    std::string port;                           // the stick's, e.g. "COM4"; empty without one
    int sending = -1;                           // index of the item being sent to
    bool drag_over = false;                     // files are dragged over the window
    int hover = -1, pressed = -1;
    bool tracking = false;
    std::shared_ptr<Search> search;
    // layout, in pixels
    RECT header{}, gear{}, files_label{}, files_card{}, list{}, label{};
    RECT devices{};                             // the devices' panel at the window's bottom
    int dev_scroll = 0, dev_scroll_max = 0;     // pixels the device rows are scrolled down
    RECT add_files_link{}, add_folders_link{};  // in the empty card
    RECT add_button{}, clear_link{};            // beside the files' label
    std::vector<RECT> file_rows;                // one per file, moved by scroll; drawn inside list
    int scroll = 0, scroll_max = 0;             // pixels the list is scrolled down
    std::vector<RECT> cards;                    // at least one: the hint while none answered
    SIZE client{};                              // of the send page
    enum class Page { Send, Settings } page = Page::Send;
    SIZE shown{};                               // client size: the larger of both pages
    // the page change: the page left, as it looked, and when the change began
    HBITMAP slide_from = nullptr;
    SIZE slide_from_size{};
    ULONGLONG slide_start = 0;
};

// The window and its thread. Only that thread touches g_win; other threads reach the
// window through g_hwnd.
Window *g_win = nullptr;
std::mutex g_mu;
HWND g_hwnd = nullptr;                          // guarded by g_mu

int px(const Window &w, int dip)
{
    return scale(w.dpi, dip);
}

// ---- searching and sending, on threads of their own ------------------------------------

void start_search(Window &w)
{
    auto search = std::make_shared<Search>();
    w.search = search;
    const HWND hwnd = w.hwnd;
    const SendHooks hooks = w.hooks;
    std::thread([search, hwnd, hooks] {
        while (!search->stop) {
            const bool stick = hooks.discover(
                [&](const std::string &port) { post(hwnd, WM_STICK, std::make_unique<std::string>(port), 1); },
                [&](const Peer &p) { post(hwnd, WM_PEER, std::make_unique<Peer>(p)); }, search->stop);
            if (!stick) {
                post(hwnd, WM_STICK, std::make_unique<std::string>(), 0);
                std::this_thread::sleep_for(1s);
            }
        }
    }).detach();
}

void start_send(Window &w, int index)
{
    w.search->stop = true;                      // the radio is the sender's now
    w.sending = index;
    Item &item = w.items[static_cast<size_t>(index)];
    item.state = Item::State::Asking;
    item.done = 0;
    item.total = w.total;
    const HWND hwnd = w.hwnd;
    const SendHooks hooks = w.hooks;
    const Peer peer = item.peer;
    const std::vector<fs::path> files = w.files;
    hooks.log("send: asking " + peer.name + " to accept " + std::to_string(files.size()) +
              " file(s)");
    std::thread([hwnd, hooks, peer, files] {
        auto done = std::make_unique<Done>();
        done->result = Sender::Result::Failed;
        auto last = std::chrono::steady_clock::now() - 1s;
        auto t0 = std::chrono::steady_clock::now();
        bool uploading = false;
        uint64_t bytes = 0;
        const bool stick = hooks.send(
            peer, files,
            [&](Sender::Phase phase, uint64_t d, uint64_t t) {
                const auto now = std::chrono::steady_clock::now();
                if (phase == Sender::Phase::Uploading && !uploading) {
                    uploading = true;           // the rate counts from the acceptance
                    t0 = now;
                }
                bytes = t;
                if (now - last >= 100ms || d == t) {       // ten updates a second
                    last = now;
                    post(hwnd, WM_SEND_PROGRESS, std::make_unique<Progress>(Progress{phase, d, t}));
                }
            },
            done->result, done->error);
        if (!stick) {
            done->error = "kein Stick verbunden";
        }
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        char line[160];
        if (done->result == Sender::Result::Sent) {
            std::snprintf(line, sizeof(line), "send: sent %llu bytes in %.1f s = %.0f KB/s",
                          static_cast<unsigned long long>(bytes), s, bytes / 1024.0 / s);
        } else {
            std::snprintf(line, sizeof(line), "send: %s",
                          done->result == Sender::Result::Declined ? "declined"
                                                                    : ("failed: " + done->error).c_str());
        }
        hooks.log(line);
        post(hwnd, WM_SEND_DONE, std::move(done));
    }).detach();
}

// ---- the files ---------------------------------------------------------------------------

// Replace the files; every device can be clicked again.
void set_files(Window &w, const std::vector<fs::path> &files)
{
    w.files = files;
    w.sizes.clear();
    w.folders.clear();
    w.total = 0;
    for (const auto &f : files) {
        std::error_code ec;
        w.folders.push_back(fs::is_directory(f, ec));
        w.sizes.push_back(send_size(f));
        w.total += w.sizes.back();
    }
    for (Item &it : w.items) {
        it.state = Item::State::Idle;
    }
}

void resize(Window &w);

// Add the files not listed yet, unless a send runs.
void add_files(Window &w, const std::vector<fs::path> &files, const char *how)
{
    if (files.empty() || w.sending >= 0) {
        return;
    }
    w.hooks.log("send: " + std::to_string(files.size()) + " file(s) " + how);
    std::vector<fs::path> all = w.files;
    for (const auto &f : files) {
        if (std::find(all.begin(), all.end(), f) == all.end()) {
            all.push_back(f);
        }
    }
    set_files(w, all);
    w.scroll = INT_MAX;                         // show the files just added; layout clamps it
    resize(w);
    InvalidateRect(w.hwnd, nullptr, FALSE);
}

void remove_file(Window &w, size_t index)
{
    std::vector<fs::path> rest = w.files;
    rest.erase(rest.begin() + static_cast<std::ptrdiff_t>(index));
    set_files(w, rest);
    resize(w);
    InvalidateRect(w.hwnd, nullptr, FALSE);
}

// The files, or folders, the user picks in the standard dialog; runs it modally on the
// window's thread. The dialog picks either files or folders, not both.
std::vector<fs::path> pick_files(HWND owner, const SendHooks &hooks, bool folders)
{
    std::vector<fs::path> files;
    try {
        auto dialog = winrt::create_instance<IFileOpenDialog>(CLSID_FileOpenDialog);
        FILEOPENDIALOGOPTIONS o = 0;
        dialog->GetOptions(&o);
        dialog->SetOptions(o | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM |
                           (folders ? FOS_PICKFOLDERS : 0));
        dialog->SetTitle(folders ? tr(L"Send folders") : tr(L"Send files"));
        winrt::com_ptr<IShellItemArray> items;
        if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResults(items.put()))) {
            DWORD n = 0;
            items->GetCount(&n);
            for (DWORD i = 0; i < n; i++) {
                winrt::com_ptr<IShellItem> item;
                PWSTR path = nullptr;
                if (SUCCEEDED(items->GetItemAt(i, item.put())) &&
                    SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                    files.emplace_back(path);
                    CoTaskMemFree(path);
                }
            }
        }
    } catch (const winrt::hresult_error &e) {
        hooks.log("send: file dialog failed, " + winrt::to_string(e.message()));
    }
    return files;
}

// The files and folders in dragged data.
std::vector<fs::path> dragged_files(IDataObject *data)
{
    std::vector<fs::path> files;
    FORMATETC f{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM m{};
    if (FAILED(data->GetData(&f, &m))) {
        return files;
    }
    if (auto drop = static_cast<HDROP>(GlobalLock(m.hGlobal))) {
        const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n; i++) {
            std::wstring path(DragQueryFileW(drop, i, nullptr, 0), L'\0');
            DragQueryFileW(drop, i, path.data(), static_cast<UINT>(path.size() + 1));
            std::error_code ec;
            if (fs::is_regular_file(path, ec) || fs::is_directory(path, ec)) {
                files.emplace_back(path);
            }
        }
        GlobalUnlock(m.hGlobal);
    }
    ReleaseStgMedium(&m);
    return files;
}

// Takes files dragged onto the window. The shell's drag helper draws the dragged files'
// image over the window, as Explorer does.
struct DropTarget : winrt::implements<DropTarget, IDropTarget> {
    explicit DropTarget(HWND hwnd) : hwnd_(hwnd)
    {
        helper_ = winrt::try_create_instance<IDropTargetHelper>(CLSID_DragDropHelper);
    }

    HRESULT __stdcall DragEnter(IDataObject *data, DWORD, POINTL pt, DWORD *effect) noexcept final
    {
        FORMATETC f{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        files_ = data->QueryGetData(&f) == S_OK;
        *effect = allowed();
        show(*effect != DROPEFFECT_NONE);
        if (helper_) {
            POINT p{pt.x, pt.y};
            helper_->DragEnter(hwnd_, data, &p, *effect);
        }
        return S_OK;
    }
    HRESULT __stdcall DragOver(DWORD, POINTL pt, DWORD *effect) noexcept final
    {
        *effect = allowed();
        if (helper_) {
            POINT p{pt.x, pt.y};
            helper_->DragOver(&p, *effect);
        }
        return S_OK;
    }
    HRESULT __stdcall DragLeave() noexcept final
    {
        show(false);
        if (helper_) {
            helper_->DragLeave();
        }
        return S_OK;
    }
    HRESULT __stdcall Drop(IDataObject *data, DWORD, POINTL pt, DWORD *effect) noexcept final
    {
        *effect = allowed();
        show(false);
        if (helper_) {
            POINT p{pt.x, pt.y};
            helper_->Drop(data, &p, *effect);
        }
        if (*effect != DROPEFFECT_NONE && g_win) {
            add_files(*g_win, dragged_files(data), "dropped");
        }
        return S_OK;
    }

private:
    DWORD allowed() const
    {
        return files_ && g_win && g_win->sending < 0 ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    }
    void show(bool over)
    {
        if (g_win && g_win->drag_over != over) {
            g_win->drag_over = over;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }

    HWND hwnd_;
    winrt::com_ptr<IDropTargetHelper> helper_;
    bool files_ = false;                        // the dragged data holds files
};

// ---- layout and drawing ----------------------------------------------------------------

// The buttons' words beside the files' label, and the links' in the empty card.
const wchar_t *add_label() { return tr(L"Add"); }
const wchar_t *clear_label() { return tr(L"Remove all"); }
const wchar_t *pick_files_label() { return tr(L"Choose files"); }
const wchar_t *pick_folders_label() { return tr(L"Choose folders"); }

int text_width(const Window &w, HFONT font, const wchar_t *s)
{
    HDC dc = GetDC(w.hwnd);
    SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, s, static_cast<int>(wcslen(s)), &size);
    ReleaseDC(w.hwnd, dc);
    return size.cx;
}

// The buttons on the files' label line, at its right: "+ Hinzufügen ⌄" and, with files,
// "Alle entfernen" before it; and the two links centred in the empty card.
void layout_links(Window &w)
{
    const RECT &l = w.files_label;
    const int cy = (l.top + l.bottom) / 2, bh = px(w, 30);
    // icon 12..28, text from 36, chevron in the last 30
    const int aw = px(w, 36) + text_width(w, w.fonts.body, add_label()) + px(w, 30);
    w.add_button = {l.right - aw, cy - bh / 2, l.right, cy + bh / 2};
    w.clear_link = {};
    if (!w.files.empty()) {
        const int cw = text_width(w, w.fonts.body, clear_label()) + px(w, 24);
        w.clear_link = {w.add_button.left - px(w, 4) - cw, w.add_button.top, w.add_button.left - px(w, 4),
                        w.add_button.bottom};
    }
    w.add_files_link = w.add_folders_link = {};
    if (w.files.empty()) {
        const RECT &c = w.files_card;
        const int fw = text_width(w, w.fonts.caption, pick_files_label()) + px(w, 16);
        const int ow = text_width(w, w.fonts.caption, pick_folders_label()) + px(w, 16);
        const int x = (c.left + c.right - fw - px(w, 16) - ow) / 2;
        const int y = (c.top + c.bottom) / 2 + px(w, 12);      // under the centred title
        w.add_files_link = {x, y, x + fw, y + px(w, 24)};
        w.add_folders_link = {x + fw + px(w, 16), y, x + fw + px(w, 16) + ow, y + px(w, 24)};
    }
}

// Title; the files' label with its buttons, the files as one card (a drop zone while
// empty, else a list); then the devices as a card of rows (or a hint). Both cards have a
// fixed height and scroll when full, so the page keeps its height.
void layout(Window &w)
{
    // 8 file rows of 44 make the page (650) at least as tall as the settings page with one
    // stick (638), so that one need not scroll
    const int pad = px(w, 16), width = px(w, 480), row = px(w, 44), dev_row = px(w, 52);
    w.header = {pad, px(w, 8), width - pad, px(w, 44)};
    const int cy = (w.header.top + w.header.bottom) / 2;
    w.gear = {width - pad - px(w, 32), cy - px(w, 16), width - pad, cy + px(w, 16)};
    w.files_label = {pad + px(w, 2), px(w, 48), width - pad, px(w, 80)};    // tall for the buttons
    const int top = w.files_label.bottom + px(w, 6);
    const int n = static_cast<int>(w.files.size());

    // the files: room for kFileRows, or the drop zone
    w.files_card = {pad, top, width - pad, top + kFileRows * row};

    // the devices: room for kDeviceRows; more scroll
    w.label = {pad + px(w, 2), w.files_card.bottom + px(w, 14), width - pad, w.files_card.bottom + px(w, 34)};
    const int dev_top = w.label.bottom + px(w, 6);
    w.devices = {pad, dev_top, width - pad, dev_top + kDeviceRows * dev_row};
    const int count = static_cast<int>(w.items.size());
    w.dev_scroll_max = std::max(0, (count - kDeviceRows) * dev_row);
    w.dev_scroll = std::clamp(w.dev_scroll, 0, w.dev_scroll_max);
    w.cards.clear();
    for (int i = 0; i < count; i++) {
        const int row_top = dev_top + i * dev_row - w.dev_scroll;
        w.cards.push_back({pad, row_top, width - pad, row_top + dev_row});
    }
    w.client = {width, w.devices.bottom + pad};

    w.file_rows.clear();
    w.list = {};
    w.scroll_max = 0;
    if (n == 0) {
        w.scroll = 0;
    } else {
        w.list = w.files_card;
        w.scroll_max = std::max(0, n * row - static_cast<int>(w.list.bottom - w.list.top));
        w.scroll = std::clamp(w.scroll, 0, w.scroll_max);
        for (int i = 0; i < n; i++) {
            const int row_top = top + i * row - w.scroll;
            w.file_rows.push_back({pad, row_top, width - pad, row_top + row});
        }
    }
    layout_links(w);
}

// Lay out the send page and fit the window to it; the settings page scrolls in the same
// height, so changing pages keeps the window's size.
void resize(Window &w)
{
    layout(w);
    w.shown = w.client;
    settings_page_view(w.shown.cy);
    RECT r{0, 0, w.shown.cx, w.shown.cy};
    AdjustWindowRectExForDpi(&r, static_cast<DWORD>(GetWindowLongPtrW(w.hwnd, GWL_STYLE)), FALSE,
                             0, w.dpi);
    SetWindowPos(w.hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

const wchar_t *icon_for(const Peer &p)
{
    const std::string s = p.name + " " + p.model;
    if (s.find("iPhone") != std::string::npos) {
        return glyph::kPhone;
    }
    if (s.find("iPad") != std::string::npos) {
        return glyph::kTablet;
    }
    if (s.find("Mac") != std::string::npos || s.find("MB-") != std::string::npos) {
        return glyph::kLaptop;
    }
    return glyph::kName;
}

// No stick has a session, and visibility is not paused: the panel shows a warning.
bool stick_missing(const Window &w)
{
    return w.items.empty() && !w.stick && !w.hooks.paused();
}

// The files can change unless a send runs; a device card sends, once there are files.
bool clickable(const Window &w, int i)
{
    if (i == kAddFiles || i == kAddFolders || i == kAddMenu || i <= kRemoveBase) {
        return w.sending < 0;
    }
    if (i == kClearAll) {
        return w.sending < 0 && !w.files.empty();
    }
    if (i == kResume) {
        return w.items.empty() && w.hooks.paused();
    }
    if (i == kNoStick) {
        return stick_missing(w);
    }
    if (i == kSettings) {
        return true;
    }
    if (w.sending >= 0 || w.files.empty() || i < 0 || i >= static_cast<int>(w.items.size())) {
        return false;
    }
    const auto s = w.items[static_cast<size_t>(i)].state;
    return s != Item::State::Asking && s != Item::State::Uploading;
}

// The × at the right end of a file row.
RECT remove_rect(const Window &w, const RECT &row)
{
    const int cy = (row.top + row.bottom) / 2;
    return {row.right - px(w, 40), cy - px(w, 12), row.right - px(w, 16), cy + px(w, 12)};
}

// A row's icon, title and second line, as the rows of the Windows settings; without a
// second line the title sits in the middle.
void row_lines(const Window &w, HDC dc, const RECT &c, const wchar_t *icon, const std::wstring &title,
               const std::wstring &value, COLORREF value_color, int right)
{
    const Theme &t = w.theme;
    const int x = c.left + px(w, 52);
    text(dc, w.fonts.icons, t.text2, icon, {c.left + px(w, 16), c.top, c.left + px(w, 40), c.bottom}, DT_CENTER);
    if (value.empty()) {
        text(dc, w.fonts.body, t.text, title, {x, c.top, right, c.bottom}, DT_LEFT | DT_END_ELLIPSIS);
        return;
    }
    const int cy = (c.top + c.bottom) / 2;
    text(dc, w.fonts.body, t.text, title, {x, cy - px(w, 19), right, cy + px(w, 1)}, DT_LEFT | DT_END_ELLIPSIS);
    text(dc, w.fonts.caption, value_color, value, {x, cy + px(w, 1), right, cy + px(w, 19)},
         DT_LEFT | DT_END_ELLIPSIS);
}

// The files card: its background, hover and lines; the texts follow in paint_files.
void draw_files_card(Window &w, Gdiplus::Graphics &g)
{
    const Theme &t = w.theme;
    const float r = static_cast<float>(px(w, 6));
    Gdiplus::GraphicsPath card;
    rounded_path(card, w.files_card, r);
    Gdiplus::SolidBrush fill(gp(w.drag_over ? t.card_hover : t.card));
    g.FillPath(&fill, &card);
    // the hovered link; the add button with its frame, as a Windows button
    const std::pair<const RECT *, int> links[] = {
        {&w.add_files_link, kAddFiles}, {&w.add_folders_link, kAddFolders}, {&w.clear_link, kClearAll}};
    for (const auto &[rect, code] : links) {
        if (w.hover == code && clickable(w, code)) {
            rounded(g, *rect, static_cast<float>(px(w, 4)), t.card_hover, t.card_hover, false);
        }
    }
    const bool add_hot = w.hover == kAddMenu && clickable(w, kAddMenu);
    rounded(g, w.add_button, static_cast<float>(px(w, 4)), add_hot ? t.button_hover : t.button, t.button_border);
    if (!w.files.empty()) {
        // the list's rows, clipped to it: × highlight, a line under each row from the
        // text's left edge, and the scroll position
        const RECT &l = w.list;
        g.SetClip(Gdiplus::Rect(l.left, l.top, l.right - l.left, l.bottom - l.top));
        for (size_t i = 0; i < w.file_rows.size(); i++) {
            if (w.hover == kRemoveBase - static_cast<int>(i)) {
                rounded(g, remove_rect(w, w.file_rows[i]), static_cast<float>(px(w, 4)), t.card_hover,
                        t.card_hover, false);
            }
        }
        Gdiplus::Pen line(gp(t.card_border), 1.0f);
        for (const RECT &row : w.file_rows) {
            if (row.bottom > l.top && row.top < l.bottom) {
                const float y = row.bottom - 0.5f;
                g.DrawLine(&line, static_cast<float>(row.left + px(w, 52)), y,
                           static_cast<float>(row.right), y);
            }
        }
        if (w.scroll_max > 0) {
            const int lh = l.bottom - l.top;
            const int th = std::max(px(w, 24), lh * lh / (lh + w.scroll_max));
            const int ty = l.top + (lh - th) * w.scroll / w.scroll_max;
            rounded(g, {l.right - px(w, 7), ty + px(w, 3), l.right - px(w, 4), ty + th - px(w, 3)}, 1.5f,
                    t.text2, t.text2, false);
        }
        g.ResetClip();
    }
    if (w.drag_over) {
        Gdiplus::Pen pen(gp(t.accent), static_cast<float>(px(w, 2)));
        g.DrawPath(&pen, &card);
    } else if (w.files.empty()) {
        Gdiplus::Pen pen(gp(t.text2), 1.0f);
        pen.SetDashStyle(Gdiplus::DashStyleDash);
        g.DrawPath(&pen, &card);
    } else {
        Gdiplus::Pen pen(gp(t.card_border), 1.0f);
        g.DrawPath(&pen, &card);
    }
}

void paint_files(Window &w, HDC dc)
{
    const Theme &t = w.theme;
    const COLORREF link = w.sending < 0 ? t.accent : t.text2;
    // "+ Hinzufügen ⌄", and "Alle entfernen" before it
    const RECT &a = w.add_button;
    const COLORREF add = clickable(w, kAddMenu) ? t.text : t.text2;
    text(dc, w.fonts.glyphs, add, glyph::kAdd, {a.left + px(w, 12), a.top, a.left + px(w, 28), a.bottom}, DT_CENTER);
    text(dc, w.fonts.body, add, add_label(), {a.left + px(w, 36), a.top, a.right - px(w, 30), a.bottom}, DT_LEFT);
    text(dc, w.fonts.tiny, add, glyph::kChevronDown, {a.right - px(w, 30), a.top, a.right - px(w, 10), a.bottom},
         DT_CENTER);
    text(dc, w.fonts.body, clickable(w, kClearAll) ? t.text : t.text2, clear_label(), w.clear_link, DT_CENTER);
    if (w.files.empty()) {
        text(dc, w.fonts.caption, t.text2, tr(L"Files"), w.files_label, DT_LEFT);
        const RECT &c = w.files_card;
        const int cy = (c.top + c.bottom) / 2;
        text(dc, w.fonts.large, t.text2, glyph::kOpenFolder, {c.left, cy - px(w, 56), c.right, cy - px(w, 16)},
             DT_CENTER);
        text(dc, w.fonts.body, t.text, tr(L"Drag files or folders here"),
             {c.left, cy - px(w, 12), c.right, cy + px(w, 8)}, DT_CENTER);
        text(dc, w.fonts.caption, link, pick_files_label(), w.add_files_link, DT_CENTER);
        text(dc, w.fonts.caption, t.text2, L"·",
             {w.add_files_link.right, w.add_files_link.top, w.add_folders_link.left, w.add_files_link.bottom},
             DT_CENTER);
        text(dc, w.fonts.caption, link, pick_folders_label(), w.add_folders_link, DT_CENTER);
        return;
    }
    // "3 Dateien", "2 Ordner", or "5 Elemente" for both
    const size_t n = w.files.size();
    const size_t folders = static_cast<size_t>(std::count(w.folders.begin(), w.folders.end(), true));
    const wchar_t *what = folders == 0 ? (n == 1 ? tr(L"{0} file") : tr(L"{0} files"))
                          : folders == n ? (n == 1 ? tr(L"{0} folder") : tr(L"{0} folders"))
                                         : tr(L"{0} items");
    text(dc, w.fonts.caption, t.text2,
         std::wstring(tr(L"Files")) + L" · " + fmt(what, std::to_wstring(n)) + L" · " + size_text(w.total),
         {w.files_label.left, w.files_label.top, w.clear_link.left - px(w, 8), w.files_label.bottom},
         DT_LEFT | DT_END_ELLIPSIS);
    const RECT &l = w.list;
    SaveDC(dc);
    IntersectClipRect(dc, l.left, l.top, l.right, l.bottom);
    for (size_t i = 0; i < w.file_rows.size(); i++) {
        const RECT &row = w.file_rows[i];
        if (row.bottom <= l.top || row.top >= l.bottom) {
            continue;
        }
        text(dc, w.fonts.icons, t.text2, w.folders[i] ? glyph::kFolder : glyph::kFile,
             {row.left + px(w, 16), row.top, row.left + px(w, 40), row.bottom}, DT_CENTER);
        const RECT x = remove_rect(w, row);
        const int size_w = text(dc, w.fonts.caption, t.text2, size_text(w.sizes[i]),
                                {row.left, row.top, x.left - px(w, 12), row.bottom}, DT_RIGHT);
        text(dc, w.fonts.body, t.text, w.files[i].filename().wstring(),
             {row.left + px(w, 52), row.top, x.left - px(w, 24) - size_w, row.bottom},
             DT_LEFT | DT_END_ELLIPSIS);
        if (clickable(w, kRemoveBase - static_cast<int>(i))) {
            text(dc, w.fonts.glyphs, t.text2, glyph::kCancel, x, DT_CENTER);
        }
    }
    RestoreDC(dc, -1);
}

void paint(Window &w, HDC dc)
{
    const Theme &t = w.theme;
    RECT all{0, 0, w.client.cx, w.client.cy};
    HBRUSH bg = CreateSolidBrush(t.window);
    FillRect(dc, &all, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);
    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        const float r = static_cast<float>(px(w, 6));
        if (w.hover == kSettings) {
            rounded(g, w.gear, static_cast<float>(px(w, 4)), t.card_hover, t.card_hover, false);
        }
        draw_files_card(w, g);
        // the devices: one card, a row each as in the files list, with the hover and a
        // line under each row but the last inside it, and a bar while uploading
        Gdiplus::GraphicsPath panel;
        rounded_path(panel, w.devices, r);
        const bool resume_hot = w.hover == kResume && clickable(w, kResume);
        const bool missing = stick_missing(w);
        Gdiplus::SolidBrush fill(gp(missing ? t.caution_bg : resume_hot ? t.card_hover : t.card));
        g.FillPath(&fill, &panel);
        g.SetClip(&panel);
        Gdiplus::SolidBrush hot(gp(t.card_hover));
        Gdiplus::Pen line(gp(t.card_border), 1.0f);
        for (size_t i = 0; i < w.cards.size(); i++) {
            const RECT &c = w.cards[i];
            if (static_cast<int>(i) == w.hover && clickable(w, static_cast<int>(i))) {
                g.FillRectangle(&hot, static_cast<INT>(c.left), static_cast<INT>(c.top),
                                static_cast<INT>(c.right - c.left), static_cast<INT>(c.bottom - c.top));
            }
            if (i + 1 < w.cards.size()) {
                g.DrawLine(&line, static_cast<float>(c.left + px(w, 52)), c.bottom - 0.5f,
                           static_cast<float>(c.right), c.bottom - 0.5f);
            }
        }
        if (w.sending >= 0) {
            const Item &it = w.items[static_cast<size_t>(w.sending)];
            if (it.state == Item::State::Uploading && it.total) {
                const RECT &c = w.cards[static_cast<size_t>(w.sending)];
                const int x0 = c.left + px(w, 52), x1 = c.right - px(w, 16);
                const int y = c.bottom - px(w, 7);
                rounded(g, {x0, y, x1, y + px(w, 3)}, 1.5f, t.track, t.track, false);
                const int xe = x0 + static_cast<int>((x1 - x0) * (double(it.done) / it.total));
                if (xe > x0 + px(w, 3)) {
                    rounded(g, {x0, y, xe, y + px(w, 3)}, 1.5f, t.accent, t.accent, false);
                }
            }
        }
        if (w.dev_scroll_max > 0) {             // the scroll position, as in the files list
            const RECT &l = w.devices;
            const int lh = l.bottom - l.top;
            const int th = std::max(px(w, 24), lh * lh / (lh + w.dev_scroll_max));
            const int ty = l.top + (lh - th) * w.dev_scroll / w.dev_scroll_max;
            rounded(g, {l.right - px(w, 7), ty + px(w, 3), l.right - px(w, 4), ty + th - px(w, 3)}, 1.5f,
                    t.text2, t.text2, false);
        }
        g.ResetClip();
        // the warning card shows the hover with a border in its colour
        Gdiplus::Pen border(gp(missing && w.hover == kNoStick ? t.caution : t.card_border), 1.0f);
        g.DrawPath(&border, &panel);
    }
    text(dc, w.fonts.title, t.text, tr(L"Send"), w.header, DT_LEFT);
    if (w.stick && !w.port.empty()) {           // where the stick is, left of the gear
        text(dc, w.fonts.caption, t.text2, fmt(tr(L"ESP32-C5 on {0}"), wide(w.port)),
             {w.header.left, w.header.top, w.gear.left - px(w, 12), w.header.bottom}, DT_RIGHT);
    }
    text(dc, w.fonts.glyphs, w.hover == kSettings ? t.text : t.text2, glyph::kSettings, w.gear, DT_CENTER);
    paint_files(w, dc);

    // the label, and beside it what is going on: searching, what is missing, or why the
    // last send failed (a tile is too narrow for that)
    text(dc, w.fonts.caption, t.text2, tr(L"Devices nearby"), w.label, DT_LEFT);
    std::wstring state;
    for (const Item &it : w.items) {
        if (it.state == Item::State::Failed) {
            state = fmt(tr(L"Failed: {0}"), it.error);
        }
    }
    if (state.empty() && w.sending < 0 && w.stick && !w.hooks.paused()) {
        state = !w.items.empty() && w.files.empty() ? tr(L"Add files first")
                                                    : tr(L"Searching …");
    }
    const bool missing = stick_missing(w);
    if (state.empty() && missing) {
        state = tr(L"No stick");
    }
    text(dc, w.fonts.caption, missing ? t.caution : t.text2, state,
         {w.label.left + px(w, 140), w.label.top, w.label.right, w.label.bottom}, DT_RIGHT | DT_END_ELLIPSIS);

    if (w.items.empty()) {
        // centred in the panel, as the empty files card
        // also shown for a stick without the program's firmware, which the settings flash
        const wchar_t *icon = glyph::kStick;
        COLORREF icon_color = t.caution;
        std::wstring title = tr(L"No ESP32-C5 ready");
        std::wstring line = tr(L"Plug in the stick, or click here: settings and firmware");
        if (!missing) {
            icon_color = t.text2;
        }
        if (w.hooks.paused()) {
            icon = glyph::kPower;
            title = tr(L"Visibility paused");
            line = tr(L"Click here to resume it and send");
        } else if (w.stick) {
            icon = glyph::kPhone;
            title = tr(L"Looking for devices …");
            line = tr(L"The device must be unlocked with AirDrop set to Everyone.");
        }
        // centred in the card, as the empty files card
        const RECT &c = w.devices;
        const int cy = (c.top + c.bottom) / 2;
        text(dc, w.fonts.large, icon_color, icon, {c.left, cy - px(w, 50), c.right, cy - px(w, 14)}, DT_CENTER);
        text(dc, w.fonts.body, t.text, title, {c.left, cy - px(w, 10), c.right, cy + px(w, 10)}, DT_CENTER);
        text(dc, w.fonts.caption, t.text2, line, {c.left + px(w, 16), cy + px(w, 12), c.right - px(w, 16), cy + px(w, 30)},
             DT_CENTER | DT_END_ELLIPSIS);
        return;
    }
    // each row shown: the device's icon, its name, the state, and a mark at the right
    SaveDC(dc);
    IntersectClipRect(dc, w.devices.left, w.devices.top, w.devices.right, w.devices.bottom);
    for (size_t i = 0; i < w.items.size(); i++) {
        const Item &it = w.items[i];
        const RECT &c = w.cards[i];
        if (c.bottom <= w.devices.top || c.top >= w.devices.bottom) {
            continue;
        }
        std::wstring value;
        COLORREF color = t.text2;
        const wchar_t *mark = nullptr;
        switch (it.state) {
        case Item::State::Idle:
            if (!w.files.empty()) {
                mark = glyph::kChevron;         // the chevron and the hover say it can be clicked
            }
            break;
        case Item::State::Asking:
            value = tr(L"Waiting for acceptance …");
            break;
        case Item::State::Uploading:
            value = fmt(tr(L"{0} of {1}"), size_text(it.done), size_text(it.total));
            break;
        case Item::State::Sent:
            value = tr(L"Sent");
            color = t.ok;
            mark = glyph::kCheck;
            break;
        case Item::State::Declined:
            value = tr(L"Declined");
            break;
        case Item::State::Failed:
            value = tr(L"Failed");
            break;
        }
        row_lines(w, dc, c, icon_for(it.peer), wide(it.peer.name), value, color, c.right - px(w, 44));
        if (mark) {
            text(dc, w.fonts.glyphs, mark == glyph::kCheck ? t.ok : t.text2, mark,
                 {c.right - px(w, 40), c.top, c.right - px(w, 16), c.bottom}, DT_CENTER);
        }
    }
    RestoreDC(dc, -1);
}

int hit_test(const Window &w, POINT p)
{
    if (PtInRect(&w.gear, p)) {
        return kSettings;
    }
    for (size_t i = 0; PtInRect(&w.list, p) && i < w.file_rows.size(); i++) {
        const RECT x = remove_rect(w, w.file_rows[i]);
        const int code = kRemoveBase - static_cast<int>(i);
        if (PtInRect(&x, p) && clickable(w, code)) {
            return code;
        }
    }
    const std::pair<const RECT *, int> links[] = {{&w.add_files_link, kAddFiles},
                                                  {&w.add_folders_link, kAddFolders},
                                                  {&w.clear_link, kClearAll},
                                                  {&w.add_button, kAddMenu}};
    for (const auto &[rect, code] : links) {
        if (PtInRect(rect, p) && clickable(w, code)) {
            return code;
        }
    }
    if (PtInRect(&w.devices, p) && clickable(w, kResume)) {
        return kResume;
    }
    if (PtInRect(&w.devices, p) && clickable(w, kNoStick)) {
        return kNoStick;
    }
    for (size_t i = 0; i < w.cards.size(); i++) {
        if (PtInRect(&w.devices, p) && PtInRect(&w.cards[i], p) && clickable(w, static_cast<int>(i))) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// ---- the pages -------------------------------------------------------------------------

// The page shown, on the window's background where it is smaller than the window.
void paint_page(Window &w, HDC dc)
{
    RECT all{0, 0, w.shown.cx, w.shown.cy};
    HBRUSH bg = CreateSolidBrush(w.theme.window);
    FillRect(dc, &all, bg);
    DeleteObject(bg);
    if (w.page == Window::Page::Settings) {
        settings_page_paint(dc);
    } else {
        paint(w, dc);
    }
}

// Change to page. The page left is kept as a picture that slides out while the new one
// slides in, as the settings page does with its info page.
void show_page(Window &w, Window::Page page)
{
    if (w.page == page) {
        return;
    }
    HDC screen = GetDC(w.hwnd);
    HDC mem = CreateCompatibleDC(screen);
    if (w.slide_from) {
        DeleteObject(w.slide_from);
    }
    w.slide_from = CreateCompatibleBitmap(screen, w.shown.cx, w.shown.cy);
    w.slide_from_size = w.shown;
    HGDIOBJ old = SelectObject(mem, w.slide_from);
    paint_page(w, mem);
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(w.hwnd, screen);
    w.page = page;
    w.hover = w.pressed = -1;
    w.tracking = false;
    settings_page_show(page == Window::Page::Settings);
    resize(w);
    w.slide_start = GetTickCount64();
    SetTimer(w.hwnd, kSlideTimer, 10, nullptr);
    InvalidateRect(w.hwnd, nullptr, FALSE);
}

// During a page change: the page left moves aside and fades, the new one comes in, from
// the right when going to the settings. Eased out like the Windows settings.
void paint_slide(Window &w, HDC dc)
{
    const double t = std::min(1.0, (GetTickCount64() - w.slide_start) / double(kSlideMs));
    const double p = 1 - (1 - t) * (1 - t) * (1 - t);
    const int cx = w.shown.cx, cy = w.shown.cy, shift = px(w, 40);
    HDC page = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, cx, cy);
    HGDIOBJ old_page = SelectObject(page, bmp);
    paint_page(w, page);
    HDC from = CreateCompatibleDC(dc);
    HGDIOBJ old_from = SelectObject(from, w.slide_from);
    RECT all{0, 0, cx, cy};
    HBRUSH bg = CreateSolidBrush(w.theme.window);
    FillRect(dc, &all, bg);
    DeleteObject(bg);
    const int dir = w.page == Window::Page::Settings ? 1 : -1;
    const SIZE f = w.slide_from_size;
    BLENDFUNCTION out{AC_SRC_OVER, 0, static_cast<BYTE>(255 * (1 - p)), 0};
    BLENDFUNCTION in{AC_SRC_OVER, 0, static_cast<BYTE>(255 * p), 0};
    AlphaBlend(dc, static_cast<int>(-dir * shift * p), 0, f.cx, f.cy, from, 0, 0, f.cx, f.cy, out);
    AlphaBlend(dc, static_cast<int>(dir * shift * (1 - p)), 0, cx, cy, page, 0, 0, cx, cy, in);
    SelectObject(from, old_from);
    DeleteDC(from);
    SelectObject(page, old_page);
    DeleteObject(bmp);
    DeleteDC(page);
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    Window *w = g_win;
    if (!w || w->hwnd != hwnd) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    // Input goes to the page shown, and to none while the pages change; the settings page
    // follows theme and scale also while hidden.
    const bool input = msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE || msg == WM_LBUTTONDOWN ||
                       msg == WM_LBUTTONUP || msg == WM_APPCOMMAND || msg == WM_MOUSEWHEEL || msg == WM_KEYDOWN ||
                       msg == WM_SETCURSOR;
    if (input && w->slide_start) {
        return msg == WM_SETCURSOR ? DefWindowProcW(hwnd, msg, wp, lp) : 0;
    }
    if (msg == WM_SETTINGCHANGE || msg == WM_DPICHANGED) {
        LRESULT ignored;
        settings_page_message(msg, wp, lp, ignored);
    } else if (w->page == Window::Page::Settings &&
               (input || msg == WM_CTLCOLOREDIT || (msg == WM_TIMER && wp != kSlideTimer))) {
        LRESULT result;
        return settings_page_message(msg, wp, lp, result) ? result : DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, w->shown.cx, w->shown.cy);
        HGDIOBJ old = SelectObject(mem, bmp);
        if (w->slide_start) {
            paint_slide(*w, mem);
        } else {
            paint_page(*w, mem);
        }
        BitBlt(dc, 0, 0, w->shown.cx, w->shown.cy, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(w->hover != -1 ? 32649 : 32512)));
            return TRUE;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_MOUSEMOVE: {
        if (!w->tracking) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            w->tracking = true;
        }
        const int h = hit_test(*w, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (h != w->hover) {
            w->hover = h;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        w->tracking = false;
        w->hover = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        w->pressed = hit_test(*w, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_MOUSEWHEEL: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};   // screen coordinates
        ScreenToClient(hwnd, &p);
        // the files list or the devices', a row per line of the wheel
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        const int notches = GET_WHEEL_DELTA_WPARAM(wp) * static_cast<int>(lines);
        if (w->scroll_max > 0 && PtInRect(&w->list, p)) {
            w->scroll -= notches * px(*w, 40) / WHEEL_DELTA;
        } else if (w->dev_scroll_max > 0 && PtInRect(&w->devices, p)) {
            w->dev_scroll -= notches * px(*w, 56) / WHEEL_DELTA;
        } else {
            return 0;
        }
        layout(*w);
        w->hover = hit_test(*w, p);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        const int h = hit_test(*w, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        const int pressed = w->pressed;
        w->pressed = -1;
        if (h == -1 || h != pressed) {
            return 0;
        }
        w->hover = -1;
        if (h <= kRemoveBase) {
            remove_file(*w, static_cast<size_t>(kRemoveBase - h));
        } else if (h == kAddFiles || h == kAddFolders) {
            InvalidateRect(hwnd, nullptr, FALSE);
            add_files(*w, pick_files(hwnd, w->hooks, h == kAddFolders), "picked");
        } else if (h == kAddMenu) {
            // under the button, as a Windows drop-down button opens its menu
            HMENU m = CreatePopupMenu();
            AppendMenuW(m, MF_STRING, 1, tr(L"Files …"));
            AppendMenuW(m, MF_STRING, 2, tr(L"Folders …"));
            POINT at{w->add_button.left, w->add_button.bottom + px(*w, 2)};
            ClientToScreen(hwnd, &at);
            match_menus_to_theme(w->theme.dark);
            InvalidateRect(hwnd, nullptr, FALSE);
            const UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, at.x, at.y, 0, hwnd,
                                            nullptr);
            DestroyMenu(m);
            if (cmd) {
                add_files(*w, pick_files(hwnd, w->hooks, cmd == 2), "picked");
            }
        } else if (h == kClearAll) {
            set_files(*w, {});
            resize(*w);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (h == kResume) {
            w->hooks.resume();
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (h == kSettings || h == kNoStick) {
            show_page(*w, Window::Page::Settings);
        } else {
            start_send(*w, h);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_ADD_FILES: {
        std::unique_ptr<std::vector<fs::path>> files(reinterpret_cast<std::vector<fs::path> *>(lp));
        // Restore first: resizing a minimised window would be undone by restoring it.
        if (IsIconic(hwnd)) {
            ShowWindow(hwnd, SW_RESTORE);
        }
        add_files(*w, *files, "added");
        SetForegroundWindow(hwnd);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_TIMER:
        if (wp == kSlideTimer && GetTickCount64() - w->slide_start >= kSlideMs) {
            w->slide_start = 0;
            KillTimer(hwnd, kSlideTimer);
            DeleteObject(w->slide_from);
            w->slide_from = nullptr;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_SHOW_PAGE:
        if (IsIconic(hwnd)) {
            ShowWindow(hwnd, SW_RESTORE);
        }
        show_page(*w, wp ? Window::Page::Settings : Window::Page::Send);
        SetForegroundWindow(hwnd);
        return 0;
    case WM_STICK: {
        std::unique_ptr<std::string> port(reinterpret_cast<std::string *>(lp));
        if (!wp && !w->items.empty() && w->sending < 0) {
            w->items.clear();                   // no session: these cannot be sent to now
            resize(*w);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (w->stick != (wp != 0) || w->port != *port) {
            w->stick = wp != 0;
            w->port = *port;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_PEER: {
        std::unique_ptr<Peer> p(reinterpret_cast<Peer *>(lp));
        for (const Item &it : w->items) {
            if (it.peer.mac == p->mac) {
                return 0;                       // already listed
            }
        }
        w->items.push_back(Item{*p});
        resize(*w);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_SEND_PROGRESS: {
        std::unique_ptr<Progress> p(reinterpret_cast<Progress *>(lp));
        if (w->sending >= 0) {
            Item &it = w->items[static_cast<size_t>(w->sending)];
            it.state = p->phase == Sender::Phase::Asking ? Item::State::Asking : Item::State::Uploading;
            it.done = p->done;
            it.total = p->total;
            InvalidateRect(hwnd, &w->cards[static_cast<size_t>(w->sending)], FALSE);
        }
        return 0;
    }
    case WM_SEND_DONE: {
        std::unique_ptr<Done> d(reinterpret_cast<Done *>(lp));
        if (w->sending >= 0) {
            Item &it = w->items[static_cast<size_t>(w->sending)];
            it.state = d->result == Sender::Result::Sent       ? Item::State::Sent
                       : d->result == Sender::Result::Declined ? Item::State::Declined
                                                               : Item::State::Failed;
            it.error = wide(d->error);
        }
        w->sending = -1;
        start_search(*w);                       // more devices may come
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lp && wcscmp(reinterpret_cast<const wchar_t *>(lp), L"ImmersiveColorSet") == 0) {
            w->theme = current_theme();
            apply_title_bar(hwnd, w->theme);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_DPICHANGED: {
        w->dpi = HIWORD(wp);
        w->fonts.make(hwnd, w->dpi);
        const RECT *s = reinterpret_cast<const RECT *>(lp);
        SetWindowPos(hwnd, nullptr, s->left, s->top, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        resize(*w);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_DESTROY: {
        {
            std::lock_guard lock(g_mu);
            g_hwnd = nullptr;
        }
        RevokeDragDrop(hwnd);
        settings_page_close();
        if (w->slide_from) {
            DeleteObject(w->slide_from);
        }
        w->search->stop = true;                 // a running send finishes on its own
        w->fonts.free();
        g_win = nullptr;
        delete w;
        PostQuitMessage(0);                     // ends the window's thread
        return 0;
    }
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

HWND create_window(const std::vector<fs::path> &files, const SendHooks &hooks)
{
    start_gdiplus();
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = window_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(dev_build() ? IDI_APP_DEV : IDI_APP));
        wc.lpszClassName = L"C5AirDropSend";
        RegisterClassExW(&wc);
        registered = true;
    }
    auto *w = new Window;
    w->hooks = hooks;
    set_files(*w, files);
    g_win = w;
    POINT cursor;
    GetCursorPos(&cursor);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &mi);
    w->hwnd = CreateWindowExW(0, L"C5AirDropSend", dev_build() ? L"C5 AirDrop Dev" : L"C5 AirDrop", WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                              mi.rcWork.left, mi.rcWork.top, 100, 100, nullptr, nullptr,
                              GetModuleHandleW(nullptr), nullptr);
    w->dpi = GetDpiForWindow(w->hwnd);
    w->theme = current_theme();
    apply_title_bar(w->hwnd, w->theme);
    w->fonts.make(w->hwnd, w->dpi);
    // The settings page calls no hook until it shows: the program's thread may be waiting
    // for this window to exist.
    PageHost host;
    host.back = [] {
        if (g_win) {
            show_page(*g_win, Window::Page::Send);
        }
    };
    host.resized = [] {
        if (g_win && g_win->page == Window::Page::Settings) {
            resize(*g_win);
            InvalidateRect(g_win->hwnd, nullptr, FALSE);
        }
    };
    settings_page_open(w->hwnd, hooks.settings, host);
    resize(*w);
    RECT r;
    GetWindowRect(w->hwnd, &r);
    // centred across, a quarter down
    SetWindowPos(w->hwnd, nullptr, (mi.rcWork.left + mi.rcWork.right - (r.right - r.left)) / 2,
                 mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top) / 4, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    ShowWindow(w->hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(w->hwnd);
    start_search(*w);
    return w->hwnd;
}

// The window's own thread. Dropping files needs OLE, which needs a single-threaded
// apartment; the program's main thread is multi-threaded for its notifications.
void run_window(std::vector<fs::path> files, SendHooks hooks, std::promise<HWND> ready)
{
    OleInitialize(nullptr);
    const HWND hwnd = create_window(files, hooks);
    auto target = winrt::make_self<DropTarget>(hwnd);
    RegisterDragDrop(hwnd, target.get());
    ready.set_value(hwnd);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    target = nullptr;
    OleUninitialize();
}

}  // namespace

void open_send_window(const std::vector<fs::path> &files, const SendHooks &hooks, bool settings)
{
    std::lock_guard lock(g_mu);
    if (g_hwnd) {
        post(g_hwnd, WM_ADD_FILES, std::make_unique<std::vector<fs::path>>(files));
        PostMessageW(g_hwnd, WM_SHOW_PAGE, settings ? 1 : 0, 0);
        return;
    }
    std::promise<HWND> ready;
    std::future<HWND> hwnd = ready.get_future();
    std::thread(run_window, files, hooks, std::move(ready)).detach();
    g_hwnd = hwnd.get();
    if (settings) {
        PostMessageW(g_hwnd, WM_SHOW_PAGE, 1, 0);   // opens on the send page, see create_window
    }
}

}  // namespace c5::pc::win
