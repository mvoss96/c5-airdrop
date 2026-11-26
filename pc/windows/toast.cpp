#include "toast.hpp"

// windows.h first; propkey.h needs PROPERTYKEY from propsys.h.
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propsys.h>
#include <propkey.h>
#include <propvarutil.h>
#include <knownfolders.h>

#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Notifications.h>

#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>

#include "lang.hpp"

namespace c5::pc::win {

using namespace winrt::Windows::UI::Notifications;
using winrt::Windows::Data::Xml::Dom::XmlDocument;

namespace {

std::wstring g_app_id;
std::function<void(const std::string &)> g_log;
const wchar_t *kGroup = L"c5";

void log(const std::string &s)
{
    if (g_log) {
        g_log("toast: " + s);
    }
}

std::string hex(int32_t code)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%08x", static_cast<uint32_t>(code));
    return buf;
}

// Report why Windows did not show a toast.
void watch(ToastNotification &t, const std::string &what)
{
    t.Failed([what](const ToastNotification &, const ToastFailedEventArgs &args) {
        log(what + " failed: " + hex(args.ErrorCode().value));
    });
}
const wchar_t *kProgressTag = L"transfer";

// Escape text for the toast XML.
std::wstring xml(const std::wstring &s)
{
    std::wstring out;
    for (wchar_t c : s) {
        switch (c) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        default: out += c;
        }
    }
    return out;
}

// file:/// URI of a local file, with spaces escaped.
std::wstring file_uri(const std::filesystem::path &p)
{
    std::wstring s = L"file:///";
    for (wchar_t c : p.wstring()) {
        s += c == L'\\' ? std::wstring(L"/") : c == L' ' ? std::wstring(L"%20") : std::wstring(1, c);
    }
    return s;
}

ToastNotifier notifier()
{
    return ToastNotificationManager::CreateToastNotifier(g_app_id);
}

ToastNotification make(const std::wstring &xml_text)
{
    XmlDocument doc;
    doc.LoadXml(xml_text);
    return ToastNotification(doc);
}

}  // namespace

void open_in_explorer(const std::filesystem::path &path, bool select)
{
    const std::wstring args = (select ? L"/select,\"" : L"\"") + path.wstring() + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

namespace {

// Open the folder holding items with the first one selected; /select takes one.
void show_items(const std::vector<std::filesystem::path> &items)
{
    if (!items.empty()) {
        open_in_explorer(items.front(), true);
    }
}

}  // namespace

void toast_setup(const std::wstring &app_id, const std::wstring &display_name,
                 const std::filesystem::path &exe,
                 std::function<void(const std::string &)> log_fn)
{
    g_app_id = app_id;
    g_log = std::move(log_fn);
    SetCurrentProcessExplicitAppUserModelID(app_id.c_str());

    // Windows shows toasts of a program without a package only if a Start menu shortcut
    // carries its app ID; a registry entry alone was accepted but never displayed.
    PWSTR programs = nullptr;
    if (SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &programs) != S_OK) {
        return;
    }
    const std::filesystem::path lnk = std::filesystem::path(programs) / (display_name + L".lnk");
    CoTaskMemFree(programs);
    try {
        auto link = winrt::create_instance<IShellLinkW>(CLSID_ShellLink);
        if (std::filesystem::exists(lnk)) {
            // Keep a shortcut (e.g. the installer's) that already starts exe with this ID.
            wchar_t target[MAX_PATH] = {};
            wchar_t id_text[256] = {};
            PROPVARIANT id;
            PropVariantInit(&id);
            // PropVariantToString accepts the ID in any string form the installer wrote.
            const bool same =
                SUCCEEDED(link.as<IPersistFile>()->Load(lnk.c_str(), STGM_READ)) &&
                SUCCEEDED(link->GetPath(target, MAX_PATH, nullptr, 0)) &&
                std::filesystem::path(target) == exe &&
                SUCCEEDED(link.as<IPropertyStore>()->GetValue(PKEY_AppUserModel_ID, &id)) &&
                SUCCEEDED(PropVariantToString(id, id_text, 256)) && app_id == id_text;
            if (!same) {
                log("shortcut differs: target " + winrt::to_string(target) + ", id " +
                    winrt::to_string(id_text) + " (type " + std::to_string(id.vt) + ")");
            }
            PropVariantClear(&id);
            if (same) {
                return;
            }
            link = winrt::create_instance<IShellLinkW>(CLSID_ShellLink);
        }
        winrt::check_hresult(link->SetPath(exe.c_str()));
        winrt::check_hresult(link->SetWorkingDirectory(exe.parent_path().c_str()));
        PROPVARIANT pv;
        winrt::check_hresult(InitPropVariantFromString(app_id.c_str(), &pv));
        auto store = link.as<IPropertyStore>();
        winrt::check_hresult(store->SetValue(PKEY_AppUserModel_ID, pv));
        PropVariantClear(&pv);
        winrt::check_hresult(store->Commit());
        winrt::check_hresult(link.as<IPersistFile>()->Save(lnk.c_str(), TRUE));
        log("created " + winrt::to_string(lnk.wstring()));
    } catch (const winrt::hresult_error &e) {
        log("cannot create the shortcut: " + hex(e.code().value));
    }
}

namespace {

bool ask(const std::wstring &title, const std::wstring &detail,
         const std::filesystem::path &preview, std::chrono::seconds timeout,
         const std::wstring &accept_label, const std::wstring &decline_label,
         const std::wstring &tag)
{
    std::wstring x = L"<toast scenario=\"reminder\"><visual><binding template=\"ToastGeneric\">"
                     L"<text>" + xml(title) + L"</text><text>" + xml(detail) + L"</text>";
    if (!preview.empty()) {
        x += L"<image src=\"" + xml(file_uri(preview)) + L"\"/>";
    }
    x += L"</binding></visual><actions>"
         L"<action content=\"" + xml(accept_label) + L"\" arguments=\"accept\" activationType=\"foreground\"/>"
         L"<action content=\"" + xml(decline_label) + L"\" arguments=\"decline\" activationType=\"foreground\"/>"
         L"</actions></toast>";

    struct Answer {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        bool accept = false;
    };
    auto answer = std::make_shared<Answer>();
    auto finish = [answer](bool accept) {
        std::lock_guard lock(answer->mu);
        if (!answer->done) {
            answer->done = true;
            answer->accept = accept;
            answer->cv.notify_all();
        }
    };
    ToastNotification t = make(x);
    t.Tag(tag);
    t.Group(kGroup);
    t.Activated([finish](const ToastNotification &, const winrt::Windows::Foundation::IInspectable &args) {
        const auto a = args.as<ToastActivatedEventArgs>();
        finish(a.Arguments() == L"accept");
    });
    t.Dismissed([finish](const ToastNotification &, const ToastDismissedEventArgs &args) {
        if (args.Reason() == ToastDismissalReason::UserCanceled) {
            finish(false);
        }
    });
    watch(t, "ask");
    notifier().Show(t);
    std::unique_lock lock(answer->mu);
    answer->cv.wait_for(lock, timeout, [&] { return answer->done; });
    const bool accept = answer->done && answer->accept;
    lock.unlock();
    try {
        ToastNotificationManager::History().Remove(tag, kGroup, g_app_id);
    } catch (const winrt::hresult_error &) {
    }
    return accept;
}

void progress(const std::wstring &title, const std::wstring &file, double fraction,
              const std::wstring &status)
{
    static std::mutex mu;
    static bool shown = false;
    static uint32_t sequence = 0;
    std::lock_guard lock(mu);
    winrt::Windows::Foundation::Collections::StringMap values;
    values.Insert(L"title", file);
    values.Insert(L"value", std::to_wstring(fraction));
    values.Insert(L"status", status);
    NotificationData data(values, ++sequence);
    if (shown && notifier().Update(data, kProgressTag, kGroup) == NotificationUpdateResult::Succeeded) {
        return;
    }
    ToastNotification t = make(
        L"<toast><visual><binding template=\"ToastGeneric\"><text>" + xml(title) +
        L"</text><progress title=\"{title}\" value=\"{value}\" status=\"{status}\"/>"
        L"</binding></visual></toast>");
    t.Tag(kProgressTag);
    t.Group(kGroup);
    t.Data(data);
    notifier().Show(t);
    shown = true;
}

void done(const std::wstring &title, const std::wstring &detail,
          const std::vector<std::filesystem::path> &items)
{
    try {
        ToastNotificationManager::History().Remove(kProgressTag, kGroup, g_app_id);
    } catch (const winrt::hresult_error &) {
    }
    ToastNotification t = make(
        L"<toast><visual><binding template=\"ToastGeneric\"><text>" + xml(title) +
        L"</text><text>" + xml(detail) + L"</text></binding></visual><actions>"
        L"<action content=\"" + xml(tr(L"Show in folder")) +
        L"\" arguments=\"open\" activationType=\"foreground\"/></actions></toast>");
    t.Group(kGroup);
    t.Activated([items](const ToastNotification &, const winrt::Windows::Foundation::IInspectable &) {
        show_items(items);
    });
    notifier().Show(t);
}

// Windows reports problems as winrt::hresult_error, which is not a std::exception.
void report(const char *what, const winrt::hresult_error &e)
{
    log(std::string(what) + ": " + hex(e.code().value) + " " + winrt::to_string(e.message()));
}

}  // namespace

// The public functions never throw: a toast Windows refuses must not end the program.

bool toast_ask(const std::wstring &title, const std::wstring &detail,
               const std::filesystem::path &preview, std::chrono::seconds timeout)
{
    try {
        return ask(title, detail, preview, timeout, tr(L"Accept"),
                   tr(L"Decline"), L"ask");
    } catch (const winrt::hresult_error &e) {
        report("ask", e);                       // not shown: treated as declined
        return false;
    }
}

bool toast_offer(const std::wstring &title, const std::wstring &detail,
                 const std::wstring &accept_label, const std::wstring &decline_label,
                 std::chrono::seconds timeout)
{
    try {
        return ask(title, detail, {}, timeout, accept_label, decline_label, L"offer");
    } catch (const winrt::hresult_error &e) {
        report("offer", e);
        return false;
    }
}

void toast_progress(const std::wstring &title, const std::wstring &file, double fraction,
                    const std::wstring &status)
{
    try {
        progress(title, file, fraction, status);
    } catch (const winrt::hresult_error &e) {
        report("progress", e);
    }
}

void toast_done(const std::wstring &title, const std::wstring &detail,
                const std::vector<std::filesystem::path> &items)
{
    try {
        done(title, detail, items);
    } catch (const winrt::hresult_error &e) {
        report("done", e);
    }
}

}  // namespace c5::pc::win
