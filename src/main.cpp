#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "hid.h"
#include "icon.h"
#include "providers.h"
#include "service.h"
#include "wgi.h"

namespace
{
constexpr wchar_t kWindowClass[] = L"PeripheralBatteryTrayWnd";
constexpr wchar_t kMutexName[] = L"Local\\PeripheralBatteryTray_xiali8726";
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"PeripheralBattery";
constexpr wchar_t kSettingsKey[] = L"Software\\PeripheralBattery";
constexpr wchar_t kAutostartValue[] = L"Autostart";
constexpr wchar_t kStyleValue[] = L"IconStyle";

constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT_PTR kPollTimer = 1;
constexpr UINT_PTR kDebounceTimer = 2;
constexpr UINT_PTR kAddRetryTimer = 3;
constexpr UINT kPollIntervalMs = 60 * 1000;
// USB 拔插后等这么久再刷新：一次插拔会连发好几个 WM_DEVICECHANGE。
constexpr UINT kDebounceDelayMs = 800;
// Explorer 可能还没准备好接托盘图标；失败后每隔这么久重试一次，最多这么多次。
constexpr UINT kTrayAddRetryMs = 2000;
constexpr int kMaxTrayAddAttempts = 5;

// 诊断输出与菜单项的临时行缓冲长度。
constexpr size_t kDiagnosticLineChars = 512;
constexpr size_t kMenuTextChars = 256;

constexpr UINT kMenuRefresh = 1001;
constexpr UINT kMenuAutostart = 1002;
constexpr UINT kMenuExit = 1003;
constexpr UINT kMenuStyleRings = 1004;
constexpr UINT kMenuStyleBars = 1005;

HINSTANCE g_instance = nullptr;
HWND g_window = nullptr;
HICON g_icon = nullptr;
NOTIFYICONDATAW g_tray = {};
BatteryService g_service;
std::vector<DeviceReading> g_devices;
bool g_autostart = true;
TrayIconStyle g_style = TrayIconStyle::Rings;
UINT g_taskbarCreated = 0;
int g_addAttempts = 0;

// 托盘提示的长度上限：NOTIFYICONDATA.szTip 是 128 个 wchar，必须留终止符。
constexpr size_t kTooltipChars = std::size(g_tray.szTip) - 1;

std::wstring ExecutablePath()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

std::wstring FormatDevice(const DeviceReading& device, bool compact)
{
    std::wstring text = device.name;
    text += compact ? L" " : L"    ";
    if (device.percent >= 0)
    {
        if (device.atLeast)
        {
            // Windows 按 10% 一档取整，40 表示 40~49%，写成 >40% 比 40% 更准。
            text += L">";
        }
        else if (device.approximate)
        {
            text += compact ? L"≈" : L"";
        }
        text += std::to_wstring(device.percent);
        text += L"%";
        if (device.atLeast && !compact)
        {
            text += L"（10% 一档）";
        }
        else if (device.approximate && !compact)
        {
            text += L"（粗略估算）";
        }
        if (device.online)
        {
            if (device.charging)
            {
                text += compact ? L"(充电)" : L"（充电中）";
            }
            if (device.wired)
            {
                text += compact ? L"(有线)" : L"（有线连接）";
            }
        }
        else
        {
            // 设备休眠：数值是上一次读到的，标注清楚避免误读
            text += compact ? L"(休眠)" : L"（休眠，上次读数）";
        }
    }
    else if (device.online)
    {
        text += L"电量未知";
    }
    else
    {
        text += L"离线";
    }
    return text;
}

void BuildTooltip()
{
    // szTip 只有 127 个字符可用，一屏放不下时**在整行边界截断**并补省略号，
    // 免得把最后一台设备的名字切成半截。
    constexpr size_t kEllipsisChars = 1; // L"…"
    constexpr size_t kBudget = kTooltipChars - kEllipsisChars;

    std::wstring tip;
    bool hasMore = false;
    for (const auto& device : g_devices)
    {
        const std::wstring line = FormatDevice(device, true);
        const size_t separator = tip.empty() ? 0 : 1; // 行间换行符
        if (tip.size() + separator + line.size() > kBudget)
        {
            // 第一台就放不下时不再截断内容，直接交给最后的 wcsncpy 硬截。
            hasMore = !tip.empty();
            break;
        }
        if (separator != 0)
        {
            tip += L"\n";
        }
        tip += line;
    }

    if (tip.empty())
    {
        tip = L"未检测到外设";
    }
    else if (hasMore)
    {
        tip += L"…";
    }

    wcsncpy(g_tray.szTip, tip.c_str(), kTooltipChars);
    g_tray.szTip[kTooltipChars] = L'\0';
}

HMENU BuildTrayMenu()
{
    HMENU menu = CreatePopupMenu();
    if (!menu)
    {
        return nullptr;
    }

    if (g_devices.empty())
    {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"未检测到外设");
    }
    else
    {
        if (static_cast<int>(g_devices.size()) > kMaxIconDevices)
        {
            const std::wstring header = L"共 " + std::to_wstring(g_devices.size()) +
                                        L" 台设备（图标只显示电量最低的 " +
                                        std::to_wstring(kMaxIconDevices) + L" 台）";
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, header.c_str());
        }
        for (const auto& device : SortDevicesByBattery(g_devices))
        {
            const std::wstring text = FormatDevice(device, false);
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, text.c_str());
        }
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuRefresh, L"立即刷新");

    HMENU styleMenu = CreatePopupMenu();
    AppendMenuW(styleMenu, MF_STRING, kMenuStyleRings, L"同心圆环");
    AppendMenuW(styleMenu, MF_STRING, kMenuStyleBars, L"胶囊条");
    CheckMenuRadioItem(styleMenu, kMenuStyleRings, kMenuStyleBars,
                       g_style == TrayIconStyle::Bars ? kMenuStyleBars : kMenuStyleRings,
                       MF_BYCOMMAND);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(styleMenu), L"图标样式");

    AppendMenuW(menu, MF_STRING | (g_autostart ? MF_CHECKED : MF_UNCHECKED), kMenuAutostart,
                L"开机自启");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuExit, L"退出");
    return menu;
}

void RefreshTrayVisuals()
{
    HICON icon = CreateBatteryTrayIcon(g_devices, g_style);
    if (icon)
    {
        if (g_icon)
        {
            DestroyIcon(g_icon);
        }
        g_icon = icon;
    }
    BuildTooltip();
    g_tray.hIcon = g_icon;
    g_tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_tray);
}

void AddTrayIcon()
{
    g_tray.cbSize = sizeof(g_tray);
    g_tray.hWnd = g_window;
    g_tray.uID = 1;
    g_tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_tray.uCallbackMessage = kTrayMessage;

    if (!g_icon)
    {
        g_icon = CreateBatteryTrayIcon(g_devices, g_style);
    }
    g_tray.hIcon = g_icon;
    BuildTooltip();

    if (Shell_NotifyIconW(NIM_ADD, &g_tray))
    {
        g_addAttempts = 0;
        KillTimer(g_window, kAddRetryTimer);
        return;
    }

    // Explorer 可能尚未就绪（例如刚登录）；稍后重试，最多 5 次。
    if (g_addAttempts < kMaxTrayAddAttempts)
    {
        ++g_addAttempts;
        SetTimer(g_window, kAddRetryTimer, kTrayAddRetryMs, nullptr);
    }
}

void ShowTrayMenu()
{
    HMENU menu = BuildTrayMenu();
    if (!menu)
    {
        return;
    }

    POINT cursor = {};
    GetCursorPos(&cursor);
    ShowWindow(g_window, SW_SHOWNA);
    SetForegroundWindow(g_window);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, cursor.x, cursor.y, 0,
                   g_window, nullptr);
    PostMessageW(g_window, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

// 读一个 DWORD 类型的设置项；不存在或类型不符时返回 fallback。
DWORD ReadDwordSetting(const wchar_t* name, DWORD fallback)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, KEY_READ, &key) != ERROR_SUCCESS)
    {
        return fallback;
    }

    DWORD value = fallback;
    DWORD size = sizeof(value);
    DWORD type = 0;
    const LSTATUS status =
        RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(&value), &size);
    RegCloseKey(key);
    return (status == ERROR_SUCCESS && type == REG_DWORD) ? value : fallback;
}

void WriteDwordSetting(const wchar_t* name, DWORD value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS)
    {
        return;
    }
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
}

bool LoadAutostartSetting()
{
    return ReadDwordSetting(kAutostartValue, 1) != 0;
}

// 图标样式：0=同心圆环，1=胶囊条；默认圆环。
TrayIconStyle LoadStyleSetting()
{
    return ReadDwordSetting(kStyleValue, 0) == 1 ? TrayIconStyle::Bars : TrayIconStyle::Rings;
}

void SaveStyleSetting(TrayIconStyle style)
{
    WriteDwordSetting(kStyleValue, (style == TrayIconStyle::Bars) ? 1 : 0);
}

void ApplyAutostart(bool enabled)
{
    WriteDwordSetting(kAutostartValue, enabled ? 1 : 0);

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS)
    {
        return;
    }
    if (enabled)
    {
        const std::wstring command = L"\"" + ExecutablePath() + L"\"";
        RegSetValueExW(key, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                       static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    }
    else
    {
        RegDeleteValueW(key, kRunValue);
    }
    RegCloseKey(key);
}

void MergeReadings(std::vector<DeviceReading>&& incoming)
{
    // 超过这么多轮（× 60 秒）读不到，才认为设备真的不在了、放弃保留数值。
    constexpr int kKeepMissingPolls = 15;

    for (auto& device : g_devices)
    {
        const auto found =
            std::find_if(incoming.begin(), incoming.end(), [&device](const DeviceReading& item) {
                return item.id == device.id;
            });
        if (found != incoming.end())
        {
            device = *found;
            device.missingPolls = 0;
        }
        else
        {
            // 鼠标/键盘休眠时读不到，但电量不会突变：先保留上次数值并标注"休眠"，
            // 连续 15 轮都读不到才真正回落为离线。
            device.online = false;
            device.charging = false;
            ++device.missingPolls;
            if (device.missingPolls > kKeepMissingPolls)
            {
                device.percent = -1;
            }
        }
    }

    for (auto& device : incoming)
    {
        const auto exists =
            std::find_if(g_devices.begin(), g_devices.end(), [&device](const DeviceReading& item) {
                return item.id == device.id;
            });
        if (exists == g_devices.end())
        {
            device.missingPolls = 0;
            g_devices.push_back(device);
        }
    }

    // 拔走 / 换掉的设备在列表里待久了会越积越多（尤其多个接收器槽位），
    // 一小时（60 轮）都没再出现就彻底移除；休眠设备在 15 轮后已经回落为离线。
    constexpr int kForgetMissingPolls = 60;
    g_devices.erase(std::remove_if(g_devices.begin(), g_devices.end(),
                                   [](const DeviceReading& device) {
                                       return device.missingPolls > kForgetMissingPolls;
                                   }),
                    g_devices.end());
}

void WriteStdout(const std::wstring& line)
{
    const int size = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), static_cast<int>(line.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, line.c_str(), static_cast<int>(line.size()), utf8.data(), size,
                        nullptr, nullptr);
    utf8 += "\r\n";

    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (output == nullptr || output == INVALID_HANDLE_VALUE)
    {
        // 没有可用的 stdout（GUI 子系统 + 未重定向到文件）：退回直接写控制台。
        // AttachParentConsole() 成功时 stdin/stdout 会被 freopen 到 CONOUT$，
        // 这里再兜一次底，保证 fputs 也能到达屏幕。
        fwrite(utf8.data(), 1, utf8.size(), stdout);
        fflush(stdout);
        return;
    }
    DWORD written = 0;
    WriteFile(output, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
}

// 本程序是 GUI 子系统（-mwindows），从 PowerShell / cmd 里跑诊断命令时
// 不会自动获得控制台，stdout 句柄无效 → 命令看起来"什么都没输出"。
// 这里临时挂上父进程的控制台，并重定向 stdout/stderr 到它。
void AttachParentConsole()
{
    if (GetStdHandle(STD_OUTPUT_HANDLE) != nullptr &&
        GetStdHandle(STD_OUTPUT_HANDLE) != INVALID_HANDLE_VALUE)
    {
        return; // 已经有可用的 stdout（例如被重定向到文件）
    }
    if (!AttachConsole(ATTACH_PARENT_PROCESS))
    {
        return;
    }
    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    freopen_s(&stream, "CONOUT$", "w", stderr);
}

int RunProbe()
{
    const auto devices = ReadAllDevices();
    if (devices.empty())
    {
        WriteStdout(L"未检测到外设");
        return 1;
    }
    for (const auto& device : devices)
    {
        WriteStdout(FormatDevice(device, false));
    }
    return 0;
}

int RunDump()
{
    const auto interfaces = EnumerateHidInterfaces();
    WriteStdout(L"interfaces=" + std::to_wstring(interfaces.size()));
    for (const auto& iface : interfaces)
    {
        wchar_t line[kDiagnosticLineChars];
        swprintf(line, kDiagnosticLineChars, L"vid=%04X pid=%04X mi=%d up=%04X u=%04X in=%d out=%d f=%d",
                 iface.vid, iface.pid, iface.interfaceNumber, iface.usagePage, iface.usage,
                 iface.inputLen, iface.outputLen, iface.featureLen);
        WriteStdout(line);
    }

    // 顺带打印 Windows.Gaming.Input 看到的手柄，方便判断"Xbox 协议"这条路
    // 到底有没有拿到设备（它和 HID 枚举是两条完全不同的通道）。
    WgiDevice controllers[8] = {};
    const int count = WgiReadBatteries(controllers, 8);
    WriteStdout(L"wgi_controllers=" + std::to_wstring(count));
    for (int i = 0; i < count; ++i)
    {
        wchar_t line[kDiagnosticLineChars];
        swprintf(line, kDiagnosticLineChars, L"wgi vid=%04X pid=%04X pct=%d chg=%d full=%d name=%ls",
                 controllers[i].vendorId, controllers[i].productId, controllers[i].percent,
                 controllers[i].charging, controllers[i].fullCapacity, controllers[i].name);
        WriteStdout(line);
    }
    for (const auto& line : DumpXInputBattery())
    {
        WriteStdout(line);
    }
    return 0;
}


// 诊断：打印每个读到的设备的稳定 id（含接收器 PID 与槽位），
// 用于确认"读到的到底是不是预期那台设备"。
int RunDevices()
{
    const auto devices = ReadAllDevices();
    if (devices.empty())
    {
        WriteStdout(L"(no devices)");
        return 1;
    }
    for (const auto& device : devices)
    {
        wchar_t line[kDiagnosticLineChars];
        swprintf(line, kDiagnosticLineChars, L"id=%-34ls pct=%3d online=%d charging=%d name=%ls", device.id.c_str(),
                 device.percent, device.online ? 1 : 0, device.charging ? 1 : 0, device.name.c_str());
        WriteStdout(line);
    }
    return 0;
}

int RunMenuDump()
{
    g_devices = ReadAllDevices();
    HMENU menu = BuildTrayMenu();
    if (!menu)
    {
        return 1;
    }
    const int count = GetMenuItemCount(menu);
    for (int i = 0; i < count; ++i)
    {
        wchar_t text[kMenuTextChars] = {};
        GetMenuStringW(menu, i, text, kMenuTextChars, MF_BYPOSITION);
        WriteStdout(text);
    }
    DestroyMenu(menu);
    return 0;
}

// 诊断：打印实际生成的悬停提示（含长度），用于确认排版与截断是否符合预期。
int RunTooltipDump()
{
    g_devices = ReadAllDevices();
    BuildTooltip();
    const std::wstring tip = g_tray.szTip;
    WriteStdout(L"length=" + std::to_wstring(tip.size()));
    WriteStdout(tip);
    return 0;
}

// 命令行诊断子命令：只打印信息，不创建窗口。
struct DiagnosticCommand
{
    const wchar_t* name;
    int (*run)();
};

const DiagnosticCommand kDiagnosticCommands[] = {
    {L"--devices", RunDevices},
    {L"--dump", RunDump},
    {L"--probe", RunProbe},
    {L"--menu-dump", RunMenuDump},
    {L"--tooltip-dump", RunTooltipDump},
};

// 返回子命令的退出码；argv[1] 不是已知子命令时返回 -1，让程序按托盘程序启动。
int RunDiagnosticCommand(LPWSTR* argv, int argc)
{
    for (const auto& command : kDiagnosticCommands)
    {
        if (wcscmp(argv[1], command.name) == 0)
        {
            return command.run();
        }
    }

    if (argc >= 3 && wcscmp(argv[1], L"--preview") == 0)
    {
        // 可选第三个参数指定样式：rings / bars
        const TrayIconStyle style = (argc >= 4 && _wcsicmp(argv[3], L"bars") == 0)
                                        ? TrayIconStyle::Bars
                                        : TrayIconStyle::Rings;
        return SaveIconPreview(argv[2], ReadAllDevices(), style) ? 0 : 1;
    }
    return -1;
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == g_taskbarCreated && g_taskbarCreated != 0)
    {
        AddTrayIcon();
        RefreshTrayVisuals();
        return 0;
    }

    switch (message)
    {
    case kTrayMessage:
        switch (LOWORD(lParam))
        {
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
            ShowTrayMenu();
            break;
        case WM_LBUTTONDBLCLK:
            g_service.Refresh();
            break;
        default:
            break;
        }
        return 0;

    case WM_APP_READINGS:
    {
        std::unique_ptr<std::vector<DeviceReading>> incoming(
            reinterpret_cast<std::vector<DeviceReading>*>(lParam));
        if (incoming)
        {
            MergeReadings(std::move(*incoming));
            RefreshTrayVisuals();
        }
        return 0;
    }

    case WM_TIMER:
        if (wParam == kPollTimer)
        {
            g_service.Refresh();
        }
        else if (wParam == kDebounceTimer)
        {
            KillTimer(window, kDebounceTimer);
            g_service.Refresh();
        }
        else if (wParam == kAddRetryTimer)
        {
            KillTimer(window, kAddRetryTimer);
            AddTrayIcon();
        }
        return 0;

    case WM_DEVICECHANGE:
        SetTimer(window, kDebounceTimer, kDebounceDelayMs, nullptr);
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam))
        {
        case kMenuRefresh:
            g_service.Refresh();
            break;
        case kMenuAutostart:
            g_autostart = !g_autostart;
            ApplyAutostart(g_autostart);
            break;
        case kMenuStyleRings:
        case kMenuStyleBars:
        {
            const TrayIconStyle requested =
                (LOWORD(wParam) == kMenuStyleBars) ? TrayIconStyle::Bars : TrayIconStyle::Rings;
            if (requested != g_style)
            {
                g_style = requested;
                SaveStyleSetting(g_style);
                RefreshTrayVisuals();
            }
            break;
        }
        case kMenuExit:
            DestroyWindow(window);
            break;
        default:
            break;
        }
        return 0;

    case WM_CLOSE:
        DestroyWindow(window);
        return 0;

    case WM_DESTROY:
        KillTimer(window, kPollTimer);
        KillTimer(window, kDebounceTimer);
        KillTimer(window, kAddRetryTimer);
        g_service.Stop();
        Shell_NotifyIconW(NIM_DELETE, &g_tray);
        if (g_icon)
        {
            DestroyIcon(g_icon);
            g_icon = nullptr;
        }
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv)
    {
        if (argc >= 2)
        {
            // 诊断命令是从命令行跑的：本程序是 GUI 子系统，先挂上父控制台，
            // 否则看不到任何输出；控制台代码页也在这里统一设成 UTF-8。
            AttachParentConsole();
            SetConsoleOutputCP(CP_UTF8);

            const int code = RunDiagnosticCommand(argv, argc);
            if (code >= 0)
            {
                LocalFree(argv);
                return code;
            }
        }
        LocalFree(argv);
    }

    SetProcessDPIAware();

    HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS)
    {
        return 0;
    }

    g_instance = instance;
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW windowClass = {};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&windowClass))
    {
        return 1;
    }

    g_window = CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClass, L"PeripheralBattery", WS_POPUP, 0, 0,
                               0, 0, nullptr, nullptr, instance, nullptr);
    if (!g_window)
    {
        return 1;
    }

    g_autostart = LoadAutostartSetting();
    g_style = LoadStyleSetting();
    ApplyAutostart(g_autostart);

    AddTrayIcon();
    g_service.Start(g_window);
    g_service.Refresh();
    SetTimer(g_window, kPollTimer, kPollIntervalMs, nullptr);

    MSG message = {};
    while (GetMessageW(&message, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    CloseHandle(mutex);
    return static_cast<int>(message.wParam);
}
