#include "resources.h"
#include "wallpaper.hpp"

#include <windows.h>
#include <windowsx.h>
#include <dbt.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>

namespace {
namespace fs = std::filesystem;
using roman::Rect;
constexpr auto app_name = TEXT(APP_NAME);
// Keep the original window class so a launch can find older running copies.
constexpr auto window_class = L"RomanWallpaper.ControlWindow";
constexpr UINT tray_message = WM_APP + 1, job_done = WM_APP + 2, rotate_requested = WM_APP + 3;
constexpr UINT refresh_appearance = WM_APP + 4;
constexpr UINT_PTR rotation_timer = 1, display_timer = 2;
constexpr int slot_count = 3, default_minutes = 60, max_minutes = 24 * 60;

void check(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        char code[16];
        snprintf(code, sizeof(code), " (0x%08lX)", static_cast<unsigned long>(result));
        throw std::runtime_error(std::string(operation) + code);
    }
}

void check_win(BOOL result, const char* operation) {
    if (result) return;
    const auto error = GetLastError();
    if (error) check(HRESULT_FROM_WIN32(error), operation);
    throw std::runtime_error(operation);
}

std::wstring widen(const std::string& text) {
    auto code_page = CP_UTF8;
    auto count = MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, text.data(),
                                     static_cast<int>(text.size()), nullptr, 0);
    if (count == 0) {
        code_page = CP_ACP;
        count = MultiByteToWideChar(code_page, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    }
    std::wstring wide(count, L'\0');
    if (count) MultiByteToWideChar(code_page, 0, text.data(), static_cast<int>(text.size()), wide.data(), count);
    return wide;
}

struct ReleaseCom {
    template<class T>
    void operator()(T* value) const { value->Release(); }
};
struct FreeString {
    void operator()(wchar_t* value) const { CoTaskMemFree(value); }
};
struct CloseFile {
    void operator()(void* value) const { CloseHandle(value); }
};
using ComString = std::unique_ptr<wchar_t, FreeString>;

struct DeleteGdi {
    void operator()(HGDIOBJ handle) const { DeleteObject(handle); }
};
struct DeleteIcon {
    void operator()(HICON icon) const { DestroyIcon(icon); }
};
template<class Handle>
using Gdi = std::unique_ptr<std::remove_pointer_t<Handle>, DeleteGdi>;
using Icon = std::unique_ptr<std::remove_pointer_t<HICON>, DeleteIcon>;

Icon load_icon(HINSTANCE instance, int width, int height) {
    Icon icon(static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                           width, height, LR_DEFAULTCOLOR)));
    check_win(icon != nullptr, "Cannot load the " APP_NAME " icon");
    return icon;
}

class SettingsAppearance {
public:
    void refresh(HINSTANCE instance, HWND dialog) {
        HIGHCONTRASTW contrast{sizeof(contrast)};
        check_win(SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0),
                  "Cannot read Windows contrast settings");
        high_contrast_ = (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
        if (!panel_) {
            panel_.reset(CreateSolidBrush(panel));
            screen_.reset(CreateSolidBrush(screen));
            rule_.reset(CreateSolidBrush(rule));
            check_win(panel_ && screen_ && rule_, "Cannot create the Settings palette");
        }

        const auto dpi = static_cast<int>(GetDpiForWindow(dialog));
        auto new_title = font(dpi, 16, FW_BOLD);
        auto new_readout = font(dpi, 9, FW_NORMAL);
        for (const auto id : {IDC_SUBTITLE, IDC_STATUS_LABEL, IDC_STATUS})
            SendDlgItemMessageW(dialog, id, WM_SETFONT, reinterpret_cast<WPARAM>(new_readout.get()), FALSE);
        SendDlgItemMessageW(dialog, IDC_TITLE, WM_SETFONT, reinterpret_cast<WPARAM>(new_title.get()), FALSE);
        title_ = std::move(new_title);
        readout_ = std::move(new_readout);

        auto caption_icon = load_icon(instance, GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                                      GetSystemMetricsForDpi(SM_CYSMICON, dpi));
        auto window_icon = load_icon(instance, GetSystemMetricsForDpi(SM_CXICON, dpi),
                                     GetSystemMetricsForDpi(SM_CYICON, dpi));
        SendMessageW(dialog, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(caption_icon.get()));
        SendMessageW(dialog, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(window_icon.get()));
        small_ = std::move(caption_icon);
        large_ = std::move(window_icon);

        const auto status = GetDlgItem(dialog, IDC_STATUS);
        RECT text{};
        GetClientRect(status, &text);
        InflateRect(&text, -MulDiv(8, dpi, 96), -MulDiv(5, dpi, 96));
        SendMessageW(status, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&text));
        RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }

    bool paint(HWND dialog, HDC dc) const {
        if (!panel_ || !screen_ || !rule_ || !large_) return false;
        RECT client{}, band{0, 0, 0, 45}, line{0, 45, 0, 46}, emblem{14, 12, 0, 0};
        GetClientRect(dialog, &client);
        MapDialogRect(dialog, &band);
        MapDialogRect(dialog, &line);
        MapDialogRect(dialog, &emblem);
        FillRect(dc, &client, high_contrast_ ? GetSysColorBrush(COLOR_BTNFACE) : panel_.get());
        if (!high_contrast_) {
            band.right = line.right = client.right;
            FillRect(dc, &band, screen_.get());
            FillRect(dc, &line, rule_.get());
        }
        DrawIconEx(dc, emblem.left, emblem.top, large_.get(), 0, 0, 0, nullptr, DI_NORMAL);
        return true;
    }

    HBRUSH color(HDC dc, HWND control) const {
        if (high_contrast_ || !panel_ || !screen_) return nullptr;
        const auto id = GetDlgCtrlID(control);
        if (id == IDC_TITLE || id == IDC_SUBTITLE || id == IDC_STATUS) {
            SetBkColor(dc, screen);
            SetTextColor(dc, id == IDC_TITLE ? RGB(242, 249, 247) : RGB(181, 224, 212));
            return screen_.get();
        }
        if (id == IDC_STATUS_LABEL || id == -1 || id == IDC_LIBRARY_NOTE) {
            SetBkColor(dc, panel);
            SetTextColor(dc, id == IDC_STATUS_LABEL ? RGB(36, 84, 77) : RGB(34, 54, 59));
            return panel_.get();
        }
        return nullptr;
    }

private:
    static Gdi<HFONT> font(int dpi, int points, int weight) {
        Gdi<HFONT> value(CreateFontW(-MulDiv(points, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                     DEFAULT_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas"));
        check_win(value != nullptr, "Cannot load the Settings typeface");
        return value;
    }

    static constexpr COLORREF panel = RGB(239, 244, 243), screen = RGB(24, 46, 54), rule = RGB(99, 164, 149);
    Gdi<HBRUSH> panel_, screen_, rule_;
    Gdi<HFONT> title_, readout_;
    Icon small_, large_;
    bool high_contrast_ = false;
};

template<class T>
auto create_com(REFCLSID clsid, const char* operation) {
    T* raw{};
    check(CoCreateInstance(clsid, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&raw)), operation);
    return std::unique_ptr<T, ReleaseCom>(raw);
}

auto desktop() {
    return create_com<IDesktopWallpaper>(CLSID_DesktopWallpaper, "Cannot reach Windows wallpaper settings");
}

fs::path get_state_folder() {
    wchar_t* raw{};
    check(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw), "Cannot find Local AppData");
    const ComString folder(raw);
    // Keep existing settings and the wallpaper files Windows already references.
    return fs::path(folder.get()) / L"RomanWallpaper";
}

struct Monitor {
    std::wstring id;
    Rect rect;
    bool operator==(const Monitor&) const = default;
};

std::vector<Monitor> monitors() {
    // The wallpaper service can include disconnected or even empty entries.
    // GDI gives the active desktop rectangles after rotation, in pixels for this DPI-aware process.
    struct Handles {
        std::array<HMONITOR, roman::max_monitors + 1> monitors{};
        size_t count{};
    } handles;
    const auto enumerated = EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR handle, HDC, LPRECT, LPARAM data) {
        auto& list = *reinterpret_cast<Handles*>(data);
        list.monitors[list.count++] = handle;
        return static_cast<BOOL>(list.count < list.monitors.size());
    }, reinterpret_cast<LPARAM>(&handles));
    if (handles.count > roman::max_monitors)
        throw std::runtime_error("The desktop exceeds the 16-display wallpaper limit.");
    check_win(enumerated, "Cannot enumerate active Windows displays");

    std::vector<Monitor> result;
    for (const auto handle : std::span(handles.monitors).first(handles.count)) {
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        check_win(GetMonitorInfoW(handle, &info), "Cannot read an active Windows display rectangle");
        const auto& rect = info.rcMonitor;
        const auto before = result.size();
        for (DWORD i = 0;; ++i) {
            DISPLAY_DEVICEW device{};
            device.cb = sizeof(device);
            if (!EnumDisplayDevicesW(info.szDevice, i, &device, EDD_GET_DEVICE_INTERFACE_NAME)) break;
            if (!(device.StateFlags & DISPLAY_DEVICE_ACTIVE) ||
                (device.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER)) continue;
            if (!device.DeviceID[0])
                throw std::runtime_error("An active display has no wallpaper device path.");
            result.push_back({device.DeviceID, {rect.left, rect.top, rect.right, rect.bottom}});
        }
        if (result.size() == before)
            throw std::runtime_error("Cannot find an active display's wallpaper device path.");
    }
    std::ranges::sort(result, {}, &Monitor::id);
    return result;
}

bool same_path(const fs::path& a, const fs::path& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::vector<fs::path> current_wallpapers(IDesktopWallpaper& service, std::span<const Monitor> screens) {
    std::vector<fs::path> result;
    for (const auto& monitor : screens) {
        wchar_t* raw{};
        check(service.GetWallpaper(monitor.id.c_str(), &raw), "Cannot read the current Windows wallpaper");
        const ComString path(raw);
        result.emplace_back(raw ? raw : L"");
    }
    return result;
}

void apply_wallpapers(IDesktopWallpaper& service, std::span<const Monitor> screens,
                      std::span<const fs::path> paths, std::span<const fs::path> previous) {
    DESKTOP_WALLPAPER_POSITION position{};
    check(service.GetPosition(&position), "Cannot read the Windows wallpaper position");
    if (position != DWPOS_CENTER)
        check(service.SetPosition(DWPOS_CENTER), "Cannot set native-pixel wallpaper position");

    size_t touched = 0;
    try {
        for (size_t i = 0; i < screens.size(); ++i) {
            ++touched;
            check(service.SetWallpaper(screens[i].id.c_str(), paths[i].c_str()),
                  "Windows rejected a wallpaper");
        }
        if (!std::ranges::equal(current_wallpapers(service, screens), paths, same_path))
            throw std::runtime_error("Windows did not report the new wallpapers on all active displays.");
    } catch (const std::exception& e) {
        bool restored = true;
        if (std::ranges::all_of(previous, [](const fs::path& path) { return path.empty(); })) {
            restored = SUCCEEDED(service.Enable(FALSE));
        } else {
            for (size_t j = 0; j < touched; ++j)
                restored &= !previous[j].empty() &&
                            SUCCEEDED(service.SetWallpaper(screens[j].id.c_str(), previous[j].c_str()));
        }
        if (position != DWPOS_CENTER) restored &= SUCCEEDED(service.SetPosition(position));
        throw std::runtime_error(std::string(e.what()) +
                                 (restored ? " Previous wallpapers restored."
                                           : " Windows could not fully restore the previous wallpapers."));
    }
}

struct Settings {
    fs::path folder;
    fs::path filename;
    int minutes = default_minutes;
};

bool jpeg_extension(const fs::path& path) {
    const auto ext = path.extension().wstring();
    return _wcsicmp(ext.c_str(), L".jpg") == 0 || _wcsicmp(ext.c_str(), L".jpeg") == 0;
}

Settings read_settings(const fs::path& path) {
    if (!fs::exists(path)) return {};
    std::ifstream file(path, std::ios::binary);
    std::string folder, name;
    int minutes{};
    if (!std::getline(file, folder) || !std::getline(file, name) || !(file >> minutes))
        throw std::runtime_error("Saved settings could not be read. Choose a library again.");
    Settings settings{fs::path(std::u8string(folder.begin(), folder.end())),
                      fs::path(std::u8string(name.begin(), name.end())), minutes};
    if (!settings.folder.is_absolute() || settings.filename != settings.filename.filename() ||
        !jpeg_extension(settings.filename) || minutes < 1 || minutes > max_minutes)
        throw std::runtime_error("Saved settings are invalid. Choose a library again.");
    return settings;
}

void write_settings(const fs::path& path, const Settings& settings) {
    const auto temp = path.parent_path() / L"settings.tmp";
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    for (const auto& value : {settings.folder.u8string(), settings.filename.u8string()}) {
        file.write(reinterpret_cast<const char*>(value.data()), static_cast<std::streamsize>(value.size()));
        file.put('\n');
    }
    file << settings.minutes << '\n';
    file.close();
    if (!file) throw std::runtime_error("Could not write settings in Local AppData.");
    check_win(MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH),
              "Could not save wallpaper settings");
}

fs::path browse_folder(HWND owner, const fs::path& current) {
    auto picker = create_com<IFileOpenDialog>(CLSID_FileOpenDialog, "Cannot open the Windows folder picker");
    FILEOPENDIALOGOPTIONS options{};
    check(picker->GetOptions(&options), "Cannot read folder picker options");
    check(picker->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST),
          "Cannot configure the folder picker");
    check(picker->SetTitle(L"Choose your wallpaper library"), "Cannot name the folder picker");
    if (!current.empty() && fs::is_directory(current)) {
        IShellItem* raw{};
        check(SHCreateItemFromParsingName(current.c_str(), nullptr, IID_PPV_ARGS(&raw)),
              "Cannot open the current library in the folder picker");
        const std::unique_ptr<IShellItem, ReleaseCom> folder(raw);
        check(picker->SetFolder(folder.get()), "Cannot select the current library in the folder picker");
    }
    const auto hr = picker->Show(owner);
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return {};
    check(hr, "Cannot choose a library folder");
    IShellItem* raw{};
    check(picker->GetResult(&raw), "Cannot read the selected library");
    const std::unique_ptr<IShellItem, ReleaseCom> item(raw);
    wchar_t* name{};
    check(item->GetDisplayName(SIGDN_FILESYSPATH, &name), "Cannot read the selected library path");
    const ComString path(name);
    return path.get();
}

struct Job {
    std::vector<Monitor> screens;
    roman::Layout layout;
    std::vector<fs::path> paths;
    std::uint64_t revision{};
    roman::Staged staged;
    std::wstring error;
};

class App {
public:
    explicit App(HINSTANCE instance) : instance_(instance), state_(get_state_folder()),
                                      cache_(state_ / L"wallpapers") {
        fs::create_directories(cache_);
        const auto lock_path = state_ / L"app.lock";
        auto lock = CreateFileW(lock_path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
        if (lock == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_SHARING_VIOLATION) return;
            check_win(FALSE, "Cannot lock " APP_NAME "'s local settings");
        }
        lock_.reset(lock);
    }

    int run() {
        if (!lock_) {
            for (int attempt = 0; attempt < 30; ++attempt) {
                const auto existing = FindWindowW(window_class, nullptr);
                DWORD process{};
                if (existing && GetWindowThreadProcessId(existing, &process) && process) {
                    AllowSetForegroundWindow(process);
                    check_win(PostMessageW(existing, tray_message, 0, NIN_SELECT),
                              "Cannot reopen " APP_NAME " settings");
                    return 0;
                }
                Sleep(50);
            }
            throw std::runtime_error(APP_NAME " is running but its settings window is unavailable.");
        }
        taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
        check_win(taskbar_created_ != 0, "Cannot listen for Windows taskbar changes");
        WNDCLASSW cls{};
        cls.hInstance = instance_;
        cls.lpfnWndProc = window_proc;
        cls.lpszClassName = window_class;
        cls.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_APP));
        check_win(cls.hIcon != nullptr, "Cannot load the main wallpaper icon");
        check_win(RegisterClassW(&cls) != 0, "Cannot register the tray window");
        window_ = CreateWindowExW(0, cls.lpszClassName, app_name, WS_OVERLAPPED, 0, 0, 0, 0,
                                 nullptr, nullptr, instance_, this);
        check_win(window_ != nullptr, "Cannot create the tray window");
        add_icon();

        try {
            settings_ = read_settings(state_ / L"settings.txt");
        } catch (const std::exception& e) {
            status(widen(e.what()));
        }
        if (!settings_.folder.empty()) start_rotation(true);
        if (needs_first_result_ && !closing_) show_settings();

        MSG message{};
        int signal;
        while ((signal = GetMessageW(&message, nullptr, 0, 0)) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        check_win(signal != -1, "Cannot read messages for the tray window");
        return static_cast<int>(message.wParam);
    }

private:
    struct Draft {
        App& app;
        Settings settings;
        std::vector<fs::path> files;
        SettingsAppearance appearance;
    };

    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            auto app = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        }
        auto app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (app && app->window_) {
            try {
                if (app->handle(message, wparam, lparam)) return 0;
            } catch (const std::exception& e) {
                app->status(widen(e.what()));
            }
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    bool handle(UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == taskbar_created_ && !closing_) {
            add_icon();
            return true;
        }
        switch (message) {
        case tray_message:
            switch (LOWORD(lparam)) {
            case NIN_SELECT:
            case NIN_KEYSELECT: show_settings(); break;
            case WM_CONTEXTMENU: tray_menu(wparam); break;
            }
            return true;
        case WM_DISPLAYCHANGE:
        case WM_DEVICECHANGE:
            if (message == WM_DISPLAYCHANGE || wparam == DBT_DEVNODES_CHANGED) queue_display_check();
            return false;
        case WM_POWERBROADCAST:
            if (wparam == PBT_APMRESUMEAUTOMATIC) queue_display_check();
            return false;
        case WM_TIMER:
            if (wparam == rotation_timer) start_rotation();
            if (wparam == display_timer) {
                KillTimer(window_, display_timer);
                check_display_change();
            }
            return true;
        case job_done:
            finish_rotation();
            return true;
        case rotate_requested:
            start_rotation();
            return true;
        case WM_CLOSE:
            closing_ = true;
            KillTimer(window_, rotation_timer);
            KillTimer(window_, display_timer);
            if (dialog_) EndDialog(dialog_, IDCANCEL);
            if (job_) status(L"Finishing the current disk operation before exiting...");
            else DestroyWindow(window_);
            return true;
        case WM_DESTROY: {
            auto icon = tray_data();
            Shell_NotifyIconW(NIM_DELETE, &icon);
            PostQuitMessage(0);
            return true;
        }
        default: return false;
        }
    }

    NOTIFYICONDATAW tray_data() const {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window_;
        data.uID = 1;
        const auto tooltip = std::wstring(app_name) + L": " + status_;
        std::copy_n(tooltip.c_str(), std::min(tooltip.size(), std::size(data.szTip) - 1), data.szTip);
        return data;
    }

    void add_icon() {
        const auto taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
        auto dpi = taskbar ? GetDpiForWindow(taskbar) : 0;
        if (!dpi) dpi = GetDpiForSystem();
        auto glyph = load_icon(instance_, GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                               GetSystemMetricsForDpi(SM_CYSMICON, dpi));
        auto data = tray_data();
        data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        data.uCallbackMessage = tray_message;
        data.hIcon = glyph.get();
        if (!Shell_NotifyIconW(NIM_ADD, &data)) throw std::runtime_error("Cannot add the Windows tray icon.");
        tray_icon_ = std::move(glyph);
        data.uVersion = NOTIFYICON_VERSION_4;
        if (!Shell_NotifyIconW(NIM_SETVERSION, &data))
            throw std::runtime_error("Cannot activate the Windows tray icon.");
    }

    void status(std::wstring text) {
        status_ = std::move(text);
        auto data = tray_data();
        data.uFlags = NIF_TIP | NIF_SHOWTIP;
        Shell_NotifyIconW(NIM_MODIFY, &data);
        if (dialog_) SetDlgItemTextW(dialog_, IDC_STATUS, status_.c_str());
        OutputDebugStringW((std::wstring(app_name) + L": " + status_ + L"\n").c_str());
    }

    bool can_rotate() const { return !closing_ && !job_ && !settings_.folder.empty(); }

    void request_rotation() const {
        // Run wallpaper COM calls outside the button or menu's input callback.
        if (can_rotate())
            check_win(PostMessageW(window_, rotate_requested, 0, 0), "Cannot start a wallpaper rotation");
    }

    void update_rotation_button() const {
        if (dialog_) EnableWindow(GetDlgItem(dialog_, IDC_ROTATE), can_rotate());
    }

    void tray_menu(WPARAM anchor) {
        if (closing_) return;
        HMENU menu = CreatePopupMenu();
        check_win(menu != nullptr, "Cannot open the wallpaper tray menu");
        AppendMenuW(menu, MF_STRING, 1, L"Status and &settings...");
        AppendMenuW(menu, MF_STRING | (can_rotate() ? 0 : MF_GRAYED), 2, L"&Rotate now");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 3, L"E&xit");
        POINT point{GET_X_LPARAM(anchor), GET_Y_LPARAM(anchor)};
        if (point.x == -1 && point.y == -1) GetCursorPos(&point);
        SetForegroundWindow(window_);
        const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y,
                                           0, window_, nullptr);
        DestroyMenu(menu);
        PostMessageW(window_, WM_NULL, 0, 0);
        if (choice == 1) show_settings();
        if (choice == 2) request_rotation();
        if (choice == 3) PostMessageW(window_, WM_CLOSE, 0, 0);
    }

    void show_settings() {
        if (closing_) return;
        if (dialog_) {
            focus_settings(dialog_);
            return;
        }
        Draft draft{*this, settings_, {}, {}};
        const auto result = DialogBoxParamW(instance_, MAKEINTRESOURCEW(IDD_SETTINGS), window_,
                                            settings_proc, reinterpret_cast<LPARAM>(&draft));
        dialog_ = nullptr;
        check_win(result != -1, "Cannot open wallpaper settings");
    }

    static void focus_settings(HWND dialog) {
        const auto popup = GetLastActivePopup(dialog);
        if (IsIconic(dialog)) ShowWindow(dialog, SW_RESTORE);
        if (!SetForegroundWindow(popup)) {
            FLASHWINFO flash{sizeof(flash), dialog, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0};
            FlashWindowEx(&flash);
        }
    }

    static INT_PTR CALLBACK settings_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_INITDIALOG)
            SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        auto draft = reinterpret_cast<Draft*>(GetWindowLongPtrW(dialog, DWLP_USER));
        if (!draft) return FALSE;
        try {
            if (message == WM_INITDIALOG) {
                draft->app.dialog_ = dialog;
                SetDlgItemTextW(dialog, IDC_STATUS, draft->app.status_.c_str());
                SetDlgItemInt(dialog, IDC_INTERVAL, draft->settings.minutes, FALSE);
                SendDlgItemMessageW(dialog, IDC_INTERVAL, EM_SETLIMITTEXT, 4, 0);
                refresh_files(dialog, *draft);
                draft->app.update_rotation_button();
                if (!draft->settings.folder.empty() && draft->app.needs_first_result_)
                    SetDlgItemTextW(dialog, IDCANCEL, L"&Close");
                draft->appearance.refresh(draft->app.instance_, dialog);
                return TRUE;
            }
            if (message == WM_ERASEBKGND)
                return draft->appearance.paint(dialog, reinterpret_cast<HDC>(wparam));
            if (message == WM_CTLCOLORSTATIC)
                return reinterpret_cast<INT_PTR>(draft->appearance.color(reinterpret_cast<HDC>(wparam),
                                                                         reinterpret_cast<HWND>(lparam)));
            if (message == WM_DPICHANGED || message == WM_SETTINGCHANGE || message == WM_SYSCOLORCHANGE) {
                check_win(PostMessageW(dialog, refresh_appearance, 0, 0), "Cannot refresh the Settings appearance");
                return FALSE;
            }
            if (message == refresh_appearance) {
                draft->appearance.refresh(draft->app.instance_, dialog);
                return TRUE;
            }
            if (message == WM_SHOWWINDOW && wparam) focus_settings(dialog);
            if (message != WM_COMMAND) return FALSE;
            switch (LOWORD(wparam)) {
            case IDC_BROWSE: {
                const auto folder = browse_folder(dialog, draft->settings.folder);
                if (!folder.empty()) {
                    draft->settings.folder = folder;
                    draft->settings.filename.clear();
                    refresh_files(dialog, *draft);
                }
                return TRUE;
            }
            case IDC_ROTATE:
                draft->app.request_rotation();
                return TRUE;
            case IDOK: {
                const auto selected = SendDlgItemMessageW(dialog, IDC_SOURCE, CB_GETCURSEL, 0, 0);
                BOOL valid{};
                const auto minutes = GetDlgItemInt(dialog, IDC_INTERVAL, &valid, FALSE);
                if (!valid || minutes < 1 || minutes > max_minutes) {
                    SetFocus(GetDlgItem(dialog, IDC_INTERVAL));
                    throw std::runtime_error("Enter a rotation interval from 1 to 1440 minutes.");
                }
                if (selected == CB_ERR || static_cast<size_t>(selected) >= draft->files.size())
                    throw std::runtime_error("Choose a JPEG from your library first.");
                draft->settings.filename = draft->files[selected];
                draft->settings.minutes = static_cast<int>(minutes);
                const bool show_result = draft->app.needs_first_result_;
                draft->app.save(draft->settings);
                if (show_result) {
                    SetDlgItemTextW(dialog, IDCANCEL, L"&Close");
                    SetFocus(GetDlgItem(dialog, IDC_STATUS));
                } else {
                    EndDialog(dialog, IDOK);
                }
                return TRUE;
            }
            case IDCANCEL:
                EndDialog(dialog, IDCANCEL);
                return TRUE;
            }
        } catch (const std::exception& e) {
            MessageBoxW(dialog, widen(e.what()).c_str(), app_name, MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        return FALSE;
    }

    static void refresh_files(HWND dialog, Draft& draft) {
        const auto& folder = draft.settings.folder;
        SetDlgItemTextW(dialog, IDC_FOLDER, folder.c_str());
        SendDlgItemMessageW(dialog, IDC_SOURCE, CB_RESETCONTENT, 0, 0);
        draft.files.clear();
        const wchar_t* note = L"Choose the folder that holds your original JPEGs.";
        try {
            if (!folder.empty()) {
                if (fs::equivalent(folder, draft.app.cache_))
                    throw std::runtime_error("Choose a library outside the app's wallpaper cache.");
                for (const auto& entry : fs::directory_iterator(folder))
                    if (jpeg_extension(entry.path()) && entry.is_regular_file())
                        draft.files.push_back(entry.path().filename());
                std::ranges::sort(draft.files);
                note = draft.files.empty() ? L"No .jpg or .jpeg files found in this folder."
                                           : L"Images stay in your library. Choose one to display.";
            }
        } catch (const std::exception& e) {
            draft.files.clear();
            SetDlgItemTextW(dialog, IDC_LIBRARY_NOTE, widen(e.what()).c_str());
            EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
            return;
        }
        size_t selected = 0;
        for (size_t i = 0; i < draft.files.size(); ++i) {
            const auto result = SendDlgItemMessageW(dialog, IDC_SOURCE, CB_ADDSTRING, 0,
                reinterpret_cast<LPARAM>(draft.files[i].c_str()));
            if (result != static_cast<LRESULT>(i)) {
                SendDlgItemMessageW(dialog, IDC_SOURCE, CB_RESETCONTENT, 0, 0);
                draft.files.clear();
                EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
                throw std::runtime_error("Cannot list JPEG files in the selected library.");
            }
            if (draft.files[i] == draft.settings.filename) selected = i;
        }
        if (!draft.files.empty()) SendDlgItemMessageW(dialog, IDC_SOURCE, CB_SETCURSEL, selected, 0);
        EnableWindow(GetDlgItem(dialog, IDOK), !draft.files.empty());
        SetDlgItemTextW(dialog, IDC_LIBRARY_NOTE, note);
    }

    void save(const Settings& settings) {
        if (!fs::is_regular_file(settings.folder / settings.filename))
            throw std::runtime_error("The selected JPEG is missing. Choose a source image again.");
        write_settings(state_ / L"settings.txt", settings);
        const bool change_source = settings.folder != settings_.folder || settings.filename != settings_.filename;
        settings_ = settings;
        if (change_source) invalidate();
        else if (!job_) {
            if (needs_first_result_) start_rotation();
            else schedule();
        }
    }

    using Slots = std::array<bool, slot_count>;

    fs::path output_path(int slot, size_t monitor) const {
        return cache_ / (L"wall-" + std::to_wstring(slot) + L"-" + std::to_wstring(monitor) + L".jpg");
    }

    Slots prune(std::span<const fs::path> in_use) const {
        Slots occupied{};
        for (int slot = 0; slot < slot_count; ++slot) {
            for (int i = 0; i < roman::max_monitors; ++i) {
                const auto output = output_path(slot, i);
                if (std::ranges::any_of(in_use, [&](const fs::path& current) {
                    return same_path(current, output);
                })) occupied[slot] = true;
                else fs::remove(output);
            }
        }
        return occupied;
    }

    void schedule() const {
        KillTimer(window_, rotation_timer);
        if (!closing_ && !settings_.folder.empty())
            check_win(SetTimer(window_, rotation_timer, settings_.minutes * 60'000U, nullptr) != 0,
                      "Cannot schedule the next wallpaper rotation");
    }

    void queue_display_check() const {
        if (!closing_ && !settings_.folder.empty())
            check_win(SetTimer(window_, display_timer, 800, nullptr) != 0, "Cannot schedule a display check");
    }

    void invalidate() {
        ++revision_;
        if (job_) pending_ = true;
        else start_rotation();
    }

    void check_display_change() {
        if (!closing_ && !settings_.folder.empty() && monitors() != observed_) invalidate();
    }

    void start_rotation(bool startup = false) {
        if (!can_rotate()) return;
        KillTimer(window_, rotation_timer);
        try {
            job_ = std::make_unique<Job>();
            update_rotation_button();
            job_->revision = revision_;
            status(L"Finding and rendering a new crop...");
            observed_ = monitors();
            const auto occupied = prune(current_wallpapers(*desktop(), observed_));
            if (startup) needs_first_result_ = std::ranges::find(occupied, true) == occupied.end();
            std::vector<Rect> rects;
            for (const auto& screen : observed_) rects.push_back(screen.rect);
            auto layout = roman::Layout::from(rects);
            const auto source = settings_.folder / settings_.filename;
            if (!fs::is_regular_file(source))
                throw std::runtime_error("The selected JPEG is missing. Check your library folder in Settings.");
            if (fs::equivalent(settings_.folder, cache_))
                throw std::runtime_error("Choose a library outside the app's wallpaper cache.");
            const auto free_slot = std::ranges::find(occupied, false);
            if (free_slot == occupied.end())
                throw std::runtime_error("Windows is using all wallpaper slots. Change its wallpaper before retrying.");
            const int slot = static_cast<int>(free_slot - occupied.begin());
            std::vector<fs::path> paths;
            for (size_t i = 0; i < observed_.size(); ++i) paths.push_back(output_path(slot, i));
            if (closing_) {
                job_.reset();
                DestroyWindow(window_);
                return;
            }
            job_->screens = observed_;
            job_->layout = std::move(layout);
            job_->paths = std::move(paths);
            worker_ = std::jthread([this, source, job = job_.get(), window = window_] {
                SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
                try {
                    job->staged = pipeline_.stage(source, job->layout, job->paths);
                } catch (const std::exception& e) {
                    job->error = widen(e.what());
                }
                PostMessageW(window, job_done, 0, 0);
            });
        } catch (const std::exception& e) {
            job_.reset();
            update_rotation_button();
            status(L"Could not update wallpaper. " + widen(e.what()));
            if (closing_) DestroyWindow(window_);
            else schedule();
        }
    }

    void finish_rotation() {
        worker_.join();
        const auto& job = *job_;
        try {
            auto service = desktop();
            const auto screens = monitors();
            auto previous = current_wallpapers(*service, screens);
            if (!closing_ && job.revision == revision_) {
                if (screens != job.screens) pending_ = true;
                else if (!job.error.empty()) status(L"Could not render wallpaper. " + job.error);
                else if (!job.staged.origin)
                    status(L"No new crop fits every display without sensor gaps. Keeping the current wallpaper.");
                else {
                    apply_wallpapers(*service, screens, job.paths, previous);
                    pipeline_.remember(*job.staged.origin);
                    previous = job.paths;
                    std::wstring result = L"Wallpaper updated on " + std::to_wstring(screens.size()) +
                                          (screens.size() == 1 ? L" display." : L" displays.");
                    if (std::exchange(needs_first_result_, false))
                        result += std::wstring(L" You can close Settings; ") + app_name +
                                  L" keeps running in the notification area.";
                    status(std::move(result));
                }
            }
            prune(previous);
        } catch (const std::exception& e) {
            status(L"Could not update wallpaper. " + widen(e.what()));
        }
        job_.reset();
        if (closing_) DestroyWindow(window_);
        else if (std::exchange(pending_, false)) start_rotation();
        else {
            update_rotation_button();
            schedule();
        }
    }

    HINSTANCE instance_;
    fs::path state_, cache_;
    std::unique_ptr<void, CloseFile> lock_;
    Icon tray_icon_;
    HWND window_{}, dialog_{};
    UINT taskbar_created_{};
    Settings settings_;
    std::wstring status_ = L"Choose a JPEG library in Settings.";
    std::vector<Monitor> observed_;
    roman::Pipeline pipeline_;
    std::unique_ptr<Job> job_;
    std::jthread worker_;
    std::uint64_t revision_{};
    bool pending_{}, closing_{}, needs_first_result_{true};
};
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    try {
        check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE),
              "Cannot initialize Windows desktop services");
        const struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
        return App(instance).run();
    } catch (const std::exception& e) {
        MessageBoxW(nullptr, widen(e.what()).c_str(), app_name, MB_OK | MB_ICONERROR);
        return 1;
    }
}

