#include <windows.h>
#include <hidsdi.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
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
        if (device.approximate)
        {
            text += compact ? L"≈" : L"";
        }
        text += std::to_wstring(device.percent);
        text += L"%";
        if (device.approximate && !compact)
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
    const std::vector<DeviceReading> shown = SelectTrayDevices(g_devices);
    std::wstring tip;
    for (const auto& device : shown)
    {
        if (!tip.empty())
        {
            tip += L"  |  ";
        }
        tip += FormatDevice(device, true);
    }
    if (tip.empty())
    {
        tip = L"未检测到外设";
    }

    // 图标只画最低 3 台；还有更多设备时在提示里说明，避免误以为只有这些。
    const size_t hidden = g_devices.size() > shown.size() ? g_devices.size() - shown.size() : 0;
    if (hidden > 0)
    {
        const std::wstring suffix = L"  |  另 " + std::to_wstring(hidden) + L" 台";
        if (tip.size() + suffix.size() < 120)
        {
            tip += suffix;
        }
    }

    wcsncpy(g_tray.szTip, tip.c_str(), 127);
    g_tray.szTip[127] = L'\0';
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
        if (g_devices.size() > 3)
        {
            const std::wstring header = L"共 " + std::to_wstring(g_devices.size()) +
                                        L" 台设备（图标只显示电量最低的 3 台）";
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
    if (g_addAttempts < 5)
    {
        ++g_addAttempts;
        SetTimer(g_window, kAddRetryTimer, 2000, nullptr);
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

bool LoadAutostartSetting()
{
    DWORD value = 1;
    DWORD size = sizeof(value);
    DWORD type = 0;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, KEY_READ, &key) == ERROR_SUCCESS)
    {
        RegQueryValueExW(key, kAutostartValue, nullptr, &type, reinterpret_cast<LPBYTE>(&value), &size);
        RegCloseKey(key);
    }
    return value != 0;
}

// 图标样式：0=同心圆环，1=胶囊条；默认圆环。
TrayIconStyle LoadStyleSetting()
{
    DWORD value = 0;
    DWORD size = sizeof(value);
    DWORD type = 0;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, KEY_READ, &key) == ERROR_SUCCESS)
    {
        if (RegQueryValueExW(key, kStyleValue, nullptr, &type, reinterpret_cast<LPBYTE>(&value),
                             &size) == ERROR_SUCCESS &&
            type == REG_DWORD && value == 1)
        {
            RegCloseKey(key);
            return TrayIconStyle::Bars;
        }
        RegCloseKey(key);
    }
    return TrayIconStyle::Rings;
}

void SaveStyleSetting(TrayIconStyle style)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS)
    {
        return;
    }
    DWORD value = (style == TrayIconStyle::Bars) ? 1 : 0;
    RegSetValueExW(key, kStyleValue, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value),
                   sizeof(value));
    RegCloseKey(key);
}

void ApplyAutostart(bool enabled)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSettingsKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                        nullptr) == ERROR_SUCCESS)
    {
        DWORD value = enabled ? 1 : 0;
        RegSetValueExW(key, kAutostartValue, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value),
                       sizeof(value));
        RegCloseKey(key);
    }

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
    SetConsoleOutputCP(CP_UTF8);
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
    SetConsoleOutputCP(CP_UTF8);
    const auto interfaces = EnumerateHidInterfaces();
    WriteStdout(L"interfaces=" + std::to_wstring(interfaces.size()));
    for (const auto& iface : interfaces)
    {
        wchar_t line[512];
        swprintf(line, 512, L"vid=%04X pid=%04X mi=%d up=%04X u=%04X in=%d out=%d f=%d",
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
        wchar_t line[512];
        swprintf(line, 512, L"wgi vid=%04X pid=%04X pct=%d chg=%d full=%d name=%ls",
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

// 诊断：在 GameSir 的厂商 collection（fff0:0040）上试几种请求写法，
// 打印原始响应，用来确认"厂商通道到底回不回帧、回的什么"。
int RunGameSirRaw()
{
    SetConsoleOutputCP(CP_UTF8);
    const auto interfaces = EnumerateHidInterfaces();

    int found = 0;
    for (const auto& iface : interfaces)
    {
        if (iface.vid != 0x3537 || iface.usagePage != 0xFFF0 || iface.usage != 0x0040)
        {
            continue;
        }
        ++found;

        wchar_t head[300];
        swprintf(head, 300, L"iface pid=%04X mi=%d in=%d out=%d f=%d", iface.pid,
                 iface.interfaceNumber, iface.inputLen, iface.outputLen, iface.featureLen);
        WriteStdout(head);

        HANDLE hid = OpenHidInterface(iface.path);
        if (hid == INVALID_HANDLE_VALUE)
        {
            WriteStdout(L"  open failed");
            continue;
        }

        const auto dumpFrame = [&](const wchar_t* tag, int waitMs) {
            std::vector<uint8_t> buffer(
                static_cast<size_t>(iface.inputLen > 0 ? iface.inputLen : 65), 0);
            int bytes = 0;
            if (!HidRead(hid, buffer.data(), static_cast<int>(buffer.size()), waitMs, &bytes))
            {
                WriteStdout(std::wstring(L"  ") + tag + L" 超时");
                return;
            }
            std::wstring hex;
            wchar_t byte[8] = {};
            for (int i = 0; i < bytes && i < 48; ++i)
            {
                swprintf(byte, 8, L"%02X ", buffer[static_cast<size_t>(i)]);
                hex += byte;
            }
            WriteStdout(std::wstring(L"  ") + tag + L" len=" + std::to_wstring(bytes) + L"  " +
                        hex);
        };

        dumpFrame(L"被动等待", 200);

        // 变体 1：整帧写入（report ID 0x0F + 命令 0x0B + 补零）
        std::vector<uint8_t> request(
            static_cast<size_t>(iface.outputLen > 0 ? iface.outputLen : 64), 0);
        request[0] = 0x0F;
        request[1] = 0x0B;
        WriteStdout(HidWrite(hid, request.data(), static_cast<int>(request.size()), 300)
                        ? L"  写入 0F 0B 整帧：成功"
                        : L"  写入 0F 0B 整帧：失败");
        dumpFrame(L"整帧后", 600);

        // 变体 2：只写两个字节（参考实现就是这么发的）
        WriteStdout(HidWrite(hid, request.data(), 2, 300) ? L"  写入 0F 0B 两字节：成功"
                                                          : L"  写入 0F 0B 两字节：失败");
        dumpFrame(L"两字节后", 600);

        // 变体 3：HidD_SetOutputReport（不带 overlapped 写入路径）
        WriteStdout(HidD_SetOutputReport(hid, request.data() + 1,
                                         static_cast<ULONG>(request.size() - 1))
                        ? L"  SetOutputReport(0B)：成功"
                        : L"  SetOutputReport(0B)：失败");
        dumpFrame(L"SetOutputReport 后", 600);

        CloseHandle(hid);
    }

    if (found == 0)
    {
        WriteStdout(L"未找到 fff0:0040 collection");
    }
    return found > 0 ? 0 : 1;
}

// 诊断：打印每个读到的设备的稳定 id（含接收器 PID 与槽位），
// 用于确认"读到的到底是不是预期那台设备"。
int RunDevices()
{
    SetConsoleOutputCP(CP_UTF8);
    const auto devices = ReadAllDevices();
    if (devices.empty())
    {
        WriteStdout(L"(no devices)");
        return 1;
    }
    for (const auto& device : devices)
    {
        wchar_t line[512];
        swprintf(line, 512, L"id=%-34ls pct=%3d online=%d charging=%d name=%ls", device.id.c_str(),
                 device.percent, device.online ? 1 : 0, device.charging ? 1 : 0, device.name.c_str());
        WriteStdout(line);
    }
    return 0;
}

int RunMenuDump()
{
    SetConsoleOutputCP(CP_UTF8);
    g_devices = ReadAllDevices();
    HMENU menu = BuildTrayMenu();
    if (!menu)
    {
        return 1;
    }
    const int count = GetMenuItemCount(menu);
    for (int i = 0; i < count; ++i)
    {
        wchar_t text[256] = {};
        GetMenuStringW(menu, i, text, 256, MF_BYPOSITION);
        WriteStdout(text);
    }
    DestroyMenu(menu);
    return 0;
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
        SetTimer(window, kDebounceTimer, 800, nullptr);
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
        // 诊断命令是从命令行跑的：先挂上父控制台，否则看不到任何输出。
        if (argc >= 2)
        {
            AttachParentConsole();
        }
        if (argc >= 2 && wcscmp(argv[1], L"--devices") == 0)
        {
            const int code = RunDevices();
            LocalFree(argv);
            return code;
        }
        if (argc >= 2 && wcscmp(argv[1], L"--dump") == 0)
        {
            const int code = RunDump();
            LocalFree(argv);
            return code;
        }
        if (argc >= 2 && wcscmp(argv[1], L"--probe") == 0)
        {
            const int code = RunProbe();
            LocalFree(argv);
            return code;
        }
        if (argc >= 2 && wcscmp(argv[1], L"--menu-dump") == 0)
        {
            const int code = RunMenuDump();
            LocalFree(argv);
            return code;
        }
        if (argc >= 2 && wcscmp(argv[1], L"--gamesir-raw") == 0)
        {
            const int code = RunGameSirRaw();
            LocalFree(argv);
            return code;
        }
        if (argc >= 3 && wcscmp(argv[1], L"--preview") == 0)
        {
            // 可选第三个参数指定样式：rings / bars
            const TrayIconStyle style =
                (argc >= 4 && _wcsicmp(argv[3], L"bars") == 0) ? TrayIconStyle::Bars
                                                               : TrayIconStyle::Rings;
            const auto devices = ReadAllDevices();
            const bool ok = SaveIconPreview(argv[2], devices, style);
            LocalFree(argv);
            return ok ? 0 : 1;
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






