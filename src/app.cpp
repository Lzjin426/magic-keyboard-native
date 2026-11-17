#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <dbt.h>
#include <hidsdi.h>
#include <wtsapi32.h>
#include <string>
#include <vector>
#include <mutex>
#include <thread>
#include <map>
#include <sstream>
#include "resource.h"
#include "protocol.h"
#include "devices.h"
#include "actions.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

static constexpr wchar_t Title[] = L"妙控键盘助手";
static constexpr UINT StateMessage = WM_APP + 1;
static constexpr UINT TrayMessage = WM_APP + 2;
static constexpr UINT ShowMessage = WM_APP + 3;
static constexpr UINT QuitMessage = WM_APP + 4;
static constexpr wchar_t RunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static constexpr wchar_t RunName[] = L"MagicKeyboardNative";
static constexpr unsigned short Sources[] = {MKN_FN, 0x39, 0xe0, 0xe3, 0xe2, 0xe4, 0xe5, 0xe7, 0xe6, 0xe1};
struct MappingOption { const wchar_t* Label; unsigned short Usage; };
static constexpr MappingOption Options[] = {
    {L"Fn 功能层", MKN_FN}, {L"Caps Lock", 0x39}, {L"左 Ctrl", 0xe0},
    {L"右 Ctrl", 0xe4}, {L"左 Shift", 0xe1}, {L"右 Shift", 0xe5},
    {L"左 Win", 0xe3}, {L"右 Win", 0xe7}, {L"左 Alt", 0xe2},
    {L"右 Alt", 0xe6}, {L"Esc", 0x29}, {L"Delete", 0x4c}, {L"菜单键", 0x65}, {L"停用此键", 0}
};

struct Snapshot {
    Devices Hardware;
    MKN_STATUS Status{};
    DWORD DriverError = ERROR_FILE_NOT_FOUND;
    bool Ready = false;
    unsigned int FnDown = 0;
    unsigned int Mode = 1;
    std::wstring ActionFeedback;
};

static HINSTANCE g_Instance;
static HWND g_Window;
static HANDLE g_Stop, g_Configure, g_Refresh;
static HDEVNOTIFY g_Notification;
static std::thread g_Worker;
static std::mutex g_Mutex;
static MKN_CONFIG g_Config;
static Snapshot g_Snapshot;
static std::wstring g_ConfigPath;
static std::wstring g_InitialFeedback;
static HICON g_Icon;
static UINT g_TaskbarCreated;
static bool g_StartHidden = false;
static bool g_SettingsDirty = false;

static std::wstring ExecutablePath() {
    std::vector<wchar_t> path(32768);
    const DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    return std::wstring(path.data(), size);
}

static std::wstring ErrorText(DWORD error) {
    wchar_t* buffer = nullptr;
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, error, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring text = buffer ? buffer : L"未知错误";
    if (buffer) LocalFree(buffer);
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n')) text.pop_back();
    return text + L"（" + std::to_wstring(error) + L"）";
}

static bool SaveConfig(const MKN_CONFIG& config, DWORD& error) {
    const auto temporary = g_ConfigPath + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { error = GetLastError(); return false; }
    DWORD written = 0;
    bool ok = WriteFile(file, &config, sizeof(config), &written, nullptr) && written == sizeof(config);
    if (ok) ok = FlushFileBuffers(file) != FALSE;
    if (!ok) error = GetLastError();
    CloseHandle(file);
    if (ok) {
        ok = MoveFileExW(temporary.c_str(), g_ConfigPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
        if (!ok) error = GetLastError();
    }
    if (!ok) DeleteFileW(temporary.c_str());
    return ok;
}

static void LoadConfig() {
    MknDefaultConfig(&g_Config);
    HANDLE file = CreateFileW(g_ConfigPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) g_InitialFeedback = L"配置读取失败。" + ErrorText(error);
        return;
    }
    MKN_CONFIG candidate{};
    DWORD read = 0;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart == sizeof(candidate) &&
        ReadFile(file, &candidate, sizeof(candidate), &read, nullptr) && read == sizeof(candidate) && MknValidConfig(&candidate);
    CloseHandle(file);
    if (ok) g_Config = candidate;
    else g_InitialFeedback = L"配置文件无效，已载入默认设置。应用后会保存新配置。";
}

static bool StartupEnabled() {
    wchar_t value[32768]{};
    DWORD bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, RunKey, RunName, RRF_RT_REG_SZ, nullptr, value, &bytes) != ERROR_SUCCESS) return false;
    return std::wstring(value) == L"\"" + ExecutablePath() + L"\" --tray";
}

static DWORD SetStartup(bool enabled) {
    HKEY key;
    LSTATUS status = RegCreateKeyExW(HKEY_CURRENT_USER, RunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS) return status;
    if (enabled) {
        const auto command = L"\"" + ExecutablePath() + L"\" --tray";
        status = RegSetValueExW(key, RunName, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
            static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        status = RegDeleteValueW(key, RunName);
        if (status == ERROR_FILE_NOT_FOUND) status = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return status;
}

static bool DriverControl(HANDLE driver, DWORD code, void* input, DWORD inputLength,
    void* output, DWORD outputLength, DWORD& error) {
    OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!operation.hEvent) { error = GetLastError(); return false; }
    DWORD bytes = 0;
    bool ok = DeviceIoControl(driver, code, input, inputLength, output, outputLength, &bytes, &operation) != FALSE;
    if (!ok) {
        error = GetLastError();
        if (error == ERROR_IO_PENDING) {
            HANDLE waits[] = {g_Stop, operation.hEvent};
            const DWORD wait = WaitForMultipleObjects(2, waits, FALSE, 2000);
            if (wait == WAIT_OBJECT_0 + 1) {
                ok = GetOverlappedResult(driver, &operation, &bytes, FALSE) != FALSE;
                if (!ok) error = GetLastError();
            } else {
                CancelIoEx(driver, &operation);
                GetOverlappedResult(driver, &operation, &bytes, TRUE);
                error = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_OPERATION_ABORTED;
            }
        }
    }
    CloseHandle(operation.hEvent);
    if (ok && outputLength && bytes != outputLength) { error = ERROR_INVALID_DATA; return false; }
    if (ok) error = ERROR_SUCCESS;
    return ok;
}

static void Publish(const Snapshot& snapshot) {
    { std::lock_guard<std::mutex> lock(g_Mutex); g_Snapshot = snapshot; }
    PostMessageW(g_Window, StateMessage, 0, 0);
}

static void WorkerMain() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HANDLE driver = INVALID_HANDLE_VALUE;
    OVERLAPPED notification{};
    notification.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE repeat = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    MKN_EVENT event{};
    Snapshot snapshot;
    std::map<unsigned int, unsigned int> heldByDevice;
    bool pending = false;
    bool refresh = true;
    bool configure = true;
    unsigned int repeatMask = 0;
    unsigned int activeGeneration = 0;
    auto closeDriver = [&]() {
        if (driver != INVALID_HANDLE_VALUE) {
            CancelIoEx(driver, nullptr);
            if (pending) { DWORD bytes; GetOverlappedResult(driver, &notification, &bytes, TRUE); }
            CloseHandle(driver);
            driver = INVALID_HANDLE_VALUE;
        }
        pending = false;
        heldByDevice.clear();
        repeatMask = 0;
        CancelWaitableTimer(repeat);
        snapshot.Ready = false;
        snapshot.Status = {};
        snapshot.FnDown = 0;
    };
    auto dispatch = [&](unsigned int mask) {
        for (unsigned int action = 0; action < MKN_ACTION_COUNT; ++action) {
            if ((mask & (1u << action)) && !PerformAction(action)) {
                snapshot.ActionFeedback = action < 2 ? L"显示器未接受亮度调整，请检查 DDC/CI 或显示驱动。" : L"操作未完成，请检查前台程序权限和当前修饰键。";
                Publish(snapshot);
            }
        }
    };
    while (WaitForSingleObject(g_Stop, 0) != WAIT_OBJECT_0) {
        if (refresh) {
            snapshot.Hardware = DetectDevices();
            refresh = false;
            if (driver == INVALID_HANDLE_VALUE) {
                driver = CreateFileW(L"\\\\.\\MagicKeyboardNative", GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                    OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
                snapshot.DriverError = driver == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
                configure = true;
            }
            if (driver != INVALID_HANDLE_VALUE) {
                if (!DriverControl(driver, MKN_IOCTL_STATUS, nullptr, 0, &snapshot.Status, sizeof(snapshot.Status), snapshot.DriverError) ||
                    snapshot.Status.Version != MKN_VERSION) closeDriver();
            }
        }
        if (configure) {
            MKN_CONFIG desired;
            { std::lock_guard<std::mutex> lock(g_Mutex); desired = g_Config; }
            snapshot.Mode = desired.MediaDefault;
            if (snapshot.Hardware.OtherFilter) desired.Enabled = 0;
            if (driver != INVALID_HANDLE_VALUE) {
                if (!DriverControl(driver, MKN_IOCTL_CONFIG, &desired, sizeof(desired), &activeGeneration, sizeof(activeGeneration), snapshot.DriverError)) closeDriver();
                else snapshot.Status.Enabled = desired.Enabled;
            }
            heldByDevice.clear();
            repeatMask = 0;
            CancelWaitableTimer(repeat);
            configure = false;
        }
        snapshot.Ready = driver != INVALID_HANDLE_VALUE && snapshot.Status.Devices > 0 && !snapshot.Hardware.OtherFilter;
        Publish(snapshot);
        if (driver != INVALID_HANDLE_VALUE && !pending) {
            ResetEvent(notification.hEvent);
            DWORD bytes = 0;
            const BOOL ok = DeviceIoControl(driver, MKN_IOCTL_EVENT, nullptr, 0, &event, sizeof(event), &bytes, &notification);
            if (!ok && GetLastError() != ERROR_IO_PENDING) { snapshot.DriverError = GetLastError(); closeDriver(); Publish(snapshot); }
            else pending = true;
        }
        HANDLE waits[] = {g_Stop, g_Configure, g_Refresh, notification.hEvent, repeat};
        DWORD wait = WaitForMultipleObjects(5, waits, FALSE, INFINITE);
        if (wait == WAIT_OBJECT_0) break;
        if (wait == WAIT_OBJECT_0 + 1) { configure = true; continue; }
        if (wait == WAIT_OBJECT_0 + 2) { refresh = true; continue; }
        if (wait == WAIT_OBJECT_0 + 3) {
            DWORD bytes = 0;
            if (!pending || !GetOverlappedResult(driver, &notification, &bytes, FALSE) || bytes != sizeof(event)) {
                snapshot.DriverError = GetLastError();
                closeDriver();
                ResetEvent(notification.hEvent);
                continue;
            }
            pending = false;
            ResetEvent(notification.hEvent);
            if (event.Generation != activeGeneration) continue;
            if (snapshot.Status.Enabled && snapshot.Mode != event.MediaDefault) {
                std::lock_guard<std::mutex> lock(g_Mutex);
                MKN_CONFIG updated = g_Config;
                updated.MediaDefault = event.MediaDefault;
                DWORD error = 0;
                if (SaveConfig(updated, error)) g_Config = updated;
                else snapshot.ActionFeedback = L"Fn 模式已切换，保存失败。" + ErrorText(error);
            }
            snapshot.FnDown = event.FnDown;
            snapshot.Mode = event.MediaDefault;
            heldByDevice[event.DeviceId] = event.Held;
            unsigned int held = 0;
            for (const auto& device : heldByDevice) held |= device.second;
            const unsigned int nextRepeat = held & ((1u << 0) | (1u << 1) | (1u << 10) | (1u << 11));
            if (nextRepeat != repeatMask) {
                repeatMask = nextRepeat;
                if (repeatMask && snapshot.Status.Enabled) {
                    LARGE_INTEGER delay;
                    delay.QuadPart = -4000000; // 400 ms initial delay, 120 ms repeat
                    SetWaitableTimer(repeat, &delay, 120, nullptr, nullptr, FALSE);
                } else CancelWaitableTimer(repeat);
            }
            if (snapshot.Ready && snapshot.Status.Enabled) dispatch(event.Pressed);
        }
        if (wait == WAIT_OBJECT_0 + 4 && snapshot.Ready && snapshot.Status.Enabled) dispatch(repeatMask);
        if (wait == WAIT_FAILED) break;
    }
    closeDriver();
    CloseHandle(notification.hEvent);
    CloseHandle(repeat);
    CoUninitialize();
}

static HICON CreateTrayIcon() {
    HDC screen = GetDC(nullptr);
    HDC colorDC = CreateCompatibleDC(screen);
    HBITMAP color = CreateCompatibleBitmap(screen, 32, 32);
    HGDIOBJ oldBitmap = SelectObject(colorDC, color);
    HBRUSH brush = CreateSolidBrush(RGB(30, 89, 164));
    RECT rect{0, 0, 32, 32};
    FillRect(colorDC, &rect, brush);
    SetTextColor(colorDC, RGB(255, 255, 255));
    SetBkMode(colorDC, TRANSPARENT);
    HFONT font = CreateFontW(-22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(colorDC, font);
    DrawTextW(colorDC, L"fn", -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(colorDC, oldFont);
    SelectObject(colorDC, oldBitmap);
    HBITMAP mask = CreateBitmap(32, 32, 1, 1, nullptr);
    HDC maskDC = CreateCompatibleDC(screen);
    HGDIOBJ oldMask = SelectObject(maskDC, mask);
    PatBlt(maskDC, 0, 0, 32, 32, BLACKNESS);
    SelectObject(maskDC, oldMask);
    ICONINFO info{TRUE, 0, 0, mask, color};
    HICON icon = CreateIconIndirect(&info);
    DeleteDC(maskDC);
    DeleteObject(mask);
    DeleteObject(color);
    DeleteObject(font);
    DeleteObject(brush);
    DeleteDC(colorDC);
    ReleaseDC(nullptr, screen);
    return icon;
}

static void Tray(DWORD operation) {
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = g_Window;
    data.uID = 1;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    data.uCallbackMessage = TrayMessage;
    data.hIcon = g_Icon;
    std::wstring tooltip = Title;
    { std::lock_guard<std::mutex> lock(g_Mutex);
      tooltip += g_Snapshot.Ready ? (g_Snapshot.Status.Enabled ? L" · 适配已启用" : L" · 已暂停") : L" · 等待驱动"; }
    wcsncpy_s(data.szTip, tooltip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(operation, &data);
}

static void ShowSettings() {
    ShowWindow(g_Window, SW_SHOWNORMAL);
    SetForegroundWindow(g_Window);
    SetEvent(g_Refresh);
}

static void RefreshStatus() {
    Snapshot snapshot;
    { std::lock_guard<std::mutex> lock(g_Mutex); snapshot = g_Snapshot; }
    bool connected = false;
    for (const auto& device : snapshot.Hardware.Collections) connected |= device.UsagePage == 1 && device.Usage == 6;
    const auto description = connected ? L"Magic Keyboard 2024 · " + snapshot.Hardware.Transport + L" · 已连接" : L"未检测到受支持的妙控键盘";
    SetDlgItemTextW(g_Window, IDC_DEVICE, description.c_str());
    std::wstring status;
    if (snapshot.Hardware.OtherFilter) status = L"检测到现有键盘过滤驱动（" + snapshot.Hardware.Filters + L"）。\r\n完整替代需要切换到本程序的已签名驱动。";
    else if (!snapshot.Ready) status = L"原生程序已就绪，适配等待 MknFilter 驱动。\r\n当前构建的驱动尚待签名与实机验证。";
    else status = snapshot.Status.Enabled ? L"键盘适配已启用。Fn、功能键和修饰键由原生驱动处理。" : L"键盘适配已暂停。可在下方启用。";
    SetDlgItemTextW(g_Window, IDC_STATUS, status.c_str());
    auto detail = snapshot.Ready ? std::wstring(snapshot.FnDown ? L"Fn 按下" : L"Fn 松开") + L" · " + (snapshot.Mode ? L"图标优先" : L"F1–F12 优先") : L"Fn 独立输入待验证 · 电量接口待适配";
    SetDlgItemTextW(g_Window, IDC_FNSTATUS, detail.c_str());
    EnableWindow(GetDlgItem(g_Window, IDC_ENABLED), snapshot.Ready);
    if (!g_SettingsDirty) {
        std::lock_guard<std::mutex> lock(g_Mutex);
        CheckRadioButton(g_Window, IDC_MEDIA, IDC_STANDARD, g_Config.MediaDefault ? IDC_MEDIA : IDC_STANDARD);
    }
    if (!snapshot.ActionFeedback.empty()) SetDlgItemTextW(g_Window, IDC_FEEDBACK, snapshot.ActionFeedback.c_str());
    Tray(NIM_MODIFY);
}

static void PopulateSettings() {
    for (int index = 0; index < 10; ++index) {
        HWND combo = GetDlgItem(g_Window, IDC_MAP_FIRST + index);
        int selected = -1;
        for (int option = 0; option < static_cast<int>(_countof(Options)); ++option) {
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(Options[option].Label));
            if (Options[option].Usage == g_Config.Map[Sources[index]]) selected = option;
        }
        // Preserve a valid custom usage supplied in the configuration file.
        if (selected < 0) {
            const auto label = L"HID 键码 " + std::to_wstring(g_Config.Map[Sources[index]]);
            selected = static_cast<int>(SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str())));
        }
        SendMessageW(combo, CB_SETCURSEL, selected, 0);
    }
    HWND lock = GetDlgItem(g_Window, IDC_LOCK);
    for (const auto* option : {L"停用", L"锁定 Windows", L"Delete"}) SendMessageW(lock, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(option));
    SendMessageW(lock, CB_SETCURSEL, g_Config.LockAction, 0);
    CheckRadioButton(g_Window, IDC_MEDIA, IDC_STANDARD, g_Config.MediaDefault ? IDC_MEDIA : IDC_STANDARD);
    CheckDlgButton(g_Window, IDC_ENABLED, g_Config.Enabled ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_Window, IDC_EMOJI, g_Config.FnEmoji ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_Window, IDC_STARTUP, StartupEnabled() ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemTextW(g_Window, IDC_FEEDBACK, g_InitialFeedback.c_str());
}

static void ApplySettings() {
    MKN_CONFIG config;
    { std::lock_guard<std::mutex> lock(g_Mutex); config = g_Config; }
    config.MediaDefault = IsDlgButtonChecked(g_Window, IDC_MEDIA) == BST_CHECKED;
    config.FnEmoji = IsDlgButtonChecked(g_Window, IDC_EMOJI) == BST_CHECKED;
    config.LockAction = static_cast<unsigned int>(SendDlgItemMessageW(g_Window, IDC_LOCK, CB_GETCURSEL, 0, 0));
    if (IsWindowEnabled(GetDlgItem(g_Window, IDC_ENABLED))) config.Enabled = IsDlgButtonChecked(g_Window, IDC_ENABLED) == BST_CHECKED;
    for (int index = 0; index < 10; ++index) {
        const auto selected = SendDlgItemMessageW(g_Window, IDC_MAP_FIRST + index, CB_GETCURSEL, 0, 0);
        if (selected >= 0 && selected < _countof(Options)) config.Map[Sources[index]] = Options[selected].Usage;
    }
    DWORD error = 0;
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (!MknValidConfig(&config) || !SaveConfig(config, error)) {
            SetDlgItemTextW(g_Window, IDC_FEEDBACK, (L"保存失败。" + ErrorText(error ? error : ERROR_INVALID_DATA)).c_str());
            return;
        }
        g_Config = config;
        g_Snapshot.ActionFeedback.clear();
    }
    g_SettingsDirty = false;
    SetEvent(g_Configure);
    error = SetStartup(IsDlgButtonChecked(g_Window, IDC_STARTUP) == BST_CHECKED);
    SetDlgItemTextW(g_Window, IDC_FEEDBACK, error ? (L"键盘设置已保存，启动项设置失败。" + ErrorText(error)).c_str() : L"设置已保存。");
}

static void ExportDiagnostics() {
    wchar_t path[32768] = L"MagicKeyboardNative-diagnostics.txt";
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = g_Window;
    dialog.lpstrFilter = L"文本文件 (*.txt)\0*.txt\0\0";
    dialog.lpstrFile = path;
    dialog.nMaxFile = _countof(path);
    dialog.lpstrDefExt = L"txt";
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&dialog)) return;
    Snapshot snapshot;
    { std::lock_guard<std::mutex> lock(g_Mutex); snapshot = g_Snapshot; }
    auto report = DescribeDevices(snapshot.Hardware) + L"\r\nDriverOpenError=" + std::to_wstring(snapshot.DriverError)
        + L"\r\nBoundDevices=" + std::to_wstring(snapshot.Status.Devices)
        + L"\r\nReports=" + std::to_wstring(snapshot.Status.Reports) + L"\r\nFnReports=" + std::to_wstring(snapshot.Status.FnReports)
        + L"\r\nDropped=" + std::to_wstring(snapshot.Status.Dropped) + L"\r\n";
    DWORD error = 0;
    const bool ok = WriteUtf8File(path, report, &error);
    SetDlgItemTextW(g_Window, IDC_FEEDBACK, ok ? L"诊断已导出，包含设备接口和驱动状态。" : (L"导出失败。" + ErrorText(error)).c_str());
}

static void TrayMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 1, L"打开设置");
    Snapshot snapshot;
    { std::lock_guard<std::mutex> lock(g_Mutex); snapshot = g_Snapshot; }
    AppendMenuW(menu, MF_STRING | (snapshot.Ready ? 0 : MF_GRAYED), 2, snapshot.Status.Enabled ? L"暂停适配" : L"启用适配");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 3, L"退出");
    POINT cursor;
    GetCursorPos(&cursor);
    SetForegroundWindow(g_Window);
    UINT command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, cursor.x, cursor.y, 0, g_Window, nullptr);
    DestroyMenu(menu);
    PostMessageW(g_Window, WM_NULL, 0, 0);
    if (command == 1) ShowSettings();
    if (command == 2) {
        MKN_CONFIG config;
        { std::lock_guard<std::mutex> lock(g_Mutex); config = g_Config; }
        config.Enabled = !snapshot.Status.Enabled;
        DWORD error = 0;
        bool saved;
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            // Merge the tray toggle with the latest configuration and Fn mode.
            const auto previousEnabled = g_Config.Enabled;
            g_Config.Enabled = config.Enabled;
            saved = SaveConfig(g_Config, error);
            if (!saved) g_Config.Enabled = previousEnabled;
        }
        if (saved) {
            CheckDlgButton(g_Window, IDC_ENABLED, config.Enabled ? BST_CHECKED : BST_UNCHECKED);
            SetEvent(g_Configure);
        } else MessageBoxW(g_Window, ErrorText(error).c_str(), L"设置保存失败", MB_OK | MB_ICONERROR);
    }
    if (command == 3) EndDialog(g_Window, 0);
}

static INT_PTR CALLBACK DialogProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == g_TaskbarCreated && g_TaskbarCreated) { Tray(NIM_ADD); return TRUE; }
    switch (message) {
    case WM_INITDIALOG: {
        g_Window = window;
        g_Icon = CreateTrayIcon();
        SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(g_Icon));
        SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(g_Icon));
        g_TaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
        PopulateSettings();
        Tray(NIM_ADD);
        DEV_BROADCAST_DEVICEINTERFACE_W filter{};
        filter.dbcc_size = sizeof(filter);
        filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        HidD_GetHidGuid(&filter.dbcc_classguid);
        g_Notification = RegisterDeviceNotificationW(window, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
        WTSRegisterSessionNotification(window, NOTIFY_FOR_THIS_SESSION);
        g_Worker = std::thread(WorkerMain);
        if (g_StartHidden) PostMessageW(window, WM_CLOSE, 0, 0);
        return TRUE;
    }
    case WM_COMMAND:
        if (HIWORD(wparam) == CBN_SELCHANGE ||
            (HIWORD(wparam) == BN_CLICKED && (LOWORD(wparam) == IDC_MEDIA || LOWORD(wparam) == IDC_STANDARD ||
                LOWORD(wparam) == IDC_ENABLED || LOWORD(wparam) == IDC_EMOJI || LOWORD(wparam) == IDC_STARTUP))) g_SettingsDirty = true;
        switch (LOWORD(wparam)) {
        case IDC_APPLY: ApplySettings(); return TRUE;
        case IDC_REFRESH: SetEvent(g_Refresh); return TRUE;
        case IDC_DIAGNOSE: ExportDiagnostics(); return TRUE;
        case IDC_HIDE:
        case IDCANCEL: ShowWindow(window, SW_HIDE); return TRUE;
        }
        break;
    case StateMessage: RefreshStatus(); return TRUE;
    case ShowMessage: ShowSettings(); return TRUE;
    case QuitMessage: EndDialog(window, 0); return TRUE;
    case TrayMessage:
        if (lparam == WM_LBUTTONUP || lparam == WM_LBUTTONDBLCLK) ShowSettings();
        if (lparam == WM_RBUTTONUP || lparam == WM_CONTEXTMENU) TrayMenu();
        return TRUE;
    case WM_DEVICECHANGE:
        if (wparam == DBT_DEVICEARRIVAL || wparam == DBT_DEVICEREMOVECOMPLETE || wparam == DBT_DEVNODES_CHANGED) SetEvent(g_Refresh);
        return TRUE;
    case WM_POWERBROADCAST:
        if (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND) SetEvent(g_Refresh);
        return TRUE;
    case WM_WTSSESSION_CHANGE:
        SetEvent(g_Refresh);
        return TRUE;
    case WM_CLOSE: ShowWindow(window, SW_HIDE); return TRUE;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION:
        if (wparam) EndDialog(window, 0);
        return TRUE;
    case WM_DESTROY:
        SetEvent(g_Stop);
        if (g_Worker.joinable()) g_Worker.join();
        if (g_Notification) UnregisterDeviceNotification(g_Notification);
        WTSUnRegisterSessionNotification(window);
        Tray(NIM_DELETE);
        if (g_Icon) DestroyIcon(g_Icon);
        return TRUE;
    }
    return FALSE;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    g_Instance = instance;
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    std::wstring diagnosticPath;
    bool quit = false;
    for (int index = 1; index < count; ++index) {
        const std::wstring argument = arguments[index];
        if (argument == L"--tray") g_StartHidden = true;
        else if (argument == L"--quit") quit = true;
        else if (argument == L"--config" && index + 1 < count) g_ConfigPath = arguments[++index];
        else if (argument == L"--diagnose" && index + 1 < count) diagnosticPath = arguments[++index];
        else { LocalFree(arguments); return ERROR_BAD_ARGUMENTS; }
    }
    LocalFree(arguments);
    if (quit) {
        HWND window = FindWindowW(L"#32770", Title);
        if (window) PostMessageW(window, QuitMessage, 0, 0);
        return 0;
    }
    if (!diagnosticPath.empty()) return WriteUtf8File(diagnosticPath, DescribeDevices(DetectDevices())) ? 0 : 1;
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\MagicKeyboardNative.Settings");
    if (!mutex) return static_cast<int>(GetLastError());
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND window = FindWindowW(L"#32770", Title);
        if (window) PostMessageW(window, ShowMessage, 0, 0);
        CloseHandle(mutex);
        return 0;
    }
    if (g_ConfigPath.empty()) {
        PWSTR localAppData = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &localAppData))) { CloseHandle(mutex); return 1; }
        const std::wstring directory = std::wstring(localAppData) + L"\\MagicKeyboardNative";
        CoTaskMemFree(localAppData);
        CreateDirectoryW(directory.c_str(), nullptr);
        g_ConfigPath = directory + L"\\settings.bin";
    }
    LoadConfig();
    INITCOMMONCONTROLSEX common{sizeof(common), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&common);
    g_Stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_Configure = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_Refresh = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_Stop || !g_Configure || !g_Refresh) { CloseHandle(mutex); return 1; }
    const INT_PTR result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, DialogProc, 0);
    if (g_Worker.joinable()) { SetEvent(g_Stop); g_Worker.join(); }
    CloseHandle(g_Stop);
    CloseHandle(g_Configure);
    CloseHandle(g_Refresh);
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return result == -1 ? static_cast<int>(GetLastError()) : 0;
}
