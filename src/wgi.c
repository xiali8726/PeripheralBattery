#include "wgi.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winstring.h>
#include <roapi.h>
#include <windows.gaming.input.h>
#include <windows.devices.power.h>
#include <windows.system.power.h>
#include <wchar.h>

// 固定 IID（来自 Windows SDK / SDL 的 ABI 定义），避免依赖 INITGUID 链接符号。
static const GUID kIIDRawGameControllerStatics = {
    0xeb8d0792, 0xe95a, 0x4b19, {0xaf, 0xc7, 0x0a, 0x59, 0xf8, 0xbf, 0x75, 0x9e}};
static const GUID kIIDGameController = {
    0x1baf6522, 0x5f64, 0x42c5, {0x82, 0x67, 0xb9, 0xfe, 0x22, 0x15, 0xbf, 0xbd}};
static const GUID kIIDGameControllerBatteryInfo = {
    0xdcecc681, 0x3963, 0x4da6, {0x95, 0x5d, 0x55, 0x3f, 0x3b, 0x6f, 0x61, 0x61}};
static const GUID kIIDRawGameController2 = {
    0x43c0c035, 0xbb73, 0x4756, {0xa7, 0x87, 0x3e, 0xd6, 0xbe, 0xa6, 0x17, 0xbd}};

typedef HRESULT(WINAPI* RoInitializeFn)(RO_INIT_TYPE);
typedef HRESULT(WINAPI* RoGetActivationFactoryFn)(HSTRING, REFIID, void**);
typedef HRESULT(WINAPI* WindowsCreateStringReferenceFn)(PCWSTR, UINT32, HSTRING_HEADER*, HSTRING*);
typedef PCWSTR(WINAPI* WindowsGetStringRawBufferFn)(HSTRING, UINT32*);
typedef HRESULT(WINAPI* WindowsDeleteStringFn)(HSTRING);

// WinRT 的手柄列表是异步填充的：每这么多毫秒重新取一次容器。
static const DWORD kWgiPollIntervalMs = 200;
// 最多轮询这么多轮（防止调用方传超大 waitMs 时卡太久）。
static const int kWgiMaxRounds = 25;
// Windows 对不少手柄给 1000/1000 的占位容量，与"真的满电"无法区分。
static const UINT32 kWgiPlaceholderCapacity = 1000;

static RoInitializeFn g_roInitialize;
static RoGetActivationFactoryFn g_roGetActivationFactory;
static WindowsCreateStringReferenceFn g_createStringReference;
static WindowsGetStringRawBufferFn g_getStringRawBuffer;
static WindowsDeleteStringFn g_deleteString;

static int g_state; // 0 = 未尝试，1 = 可用，-1 = 不可用
static __x_ABI_CWindows_CGaming_CInput_CIRawGameControllerStatics* g_statics;

static int LoadWgi(void)
{
    HMODULE module;
    HRESULT hr;
    HSTRING_HEADER header;
    HSTRING className = NULL;
    void* factory = NULL;

    if (g_state != 0)
    {
        return g_state > 0;
    }

    module = LoadLibraryW(L"combase.dll");
    if (!module)
    {
        g_state = -1;
        return 0;
    }

    g_roInitialize = (RoInitializeFn)GetProcAddress(module, "RoInitialize");
    g_roGetActivationFactory =
        (RoGetActivationFactoryFn)GetProcAddress(module, "RoGetActivationFactory");
    g_createStringReference = (WindowsCreateStringReferenceFn)GetProcAddress(
        module, "WindowsCreateStringReference");
    g_getStringRawBuffer =
        (WindowsGetStringRawBufferFn)GetProcAddress(module, "WindowsGetStringRawBuffer");
    g_deleteString = (WindowsDeleteStringFn)GetProcAddress(module, "WindowsDeleteString");

    if (!g_roInitialize || !g_roGetActivationFactory || !g_createStringReference ||
        !g_getStringRawBuffer || !g_deleteString)
    {
        g_state = -1;
        return 0;
    }

    hr = g_roInitialize(RO_INIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
    {
        g_state = -1;
        return 0;
    }

    hr = g_createStringReference(L"Windows.Gaming.Input.RawGameController",
                                 (UINT32)wcslen(L"Windows.Gaming.Input.RawGameController"), &header,
                                 &className);
    if (SUCCEEDED(hr))
    {
        hr = g_roGetActivationFactory(className, &kIIDRawGameControllerStatics, &factory);
    }
    if (FAILED(hr) || !factory)
    {
        g_state = -1;
        return 0;
    }

    g_statics = (__x_ABI_CWindows_CGaming_CInput_CIRawGameControllerStatics*)factory;
    g_state = 1;
    return 1;
}

static void CopyName(wchar_t* destination, const wchar_t* source)
{
    size_t length = wcslen(source);
    if (length > 127)
    {
        length = 127;
    }
    wmemcpy(destination, source, length);
    destination[length] = 0;
}

static void CopyFallbackName(WgiDevice* device)
{
    const wchar_t* name = L"游戏手柄";
    if (device->vendorId == 0x045E)
    {
        name = L"Xbox 无线手柄";
    }
    else if (device->vendorId == 0x054C)
    {
        name = L"PlayStation 手柄";
    }
    CopyName(device->name, name);
}

int WgiReadBatteries(WgiDevice* out, int maxCount)
{
    return WgiReadBatteriesWait(out, maxCount, 5000);
}

int WgiReadBatteriesWait(WgiDevice* out, int maxCount, int waitMs)
{
    __FIVectorView_1_Windows__CGaming__CInput__CRawGameController* controllers = NULL;
    UINT32 count = 0;
    UINT32 index;
    int written = 0;
    int attempt;
    int rounds;

    if (!out || maxCount <= 0 || !LoadWgi())
    {
        return 0;
    }

    if (FAILED(g_statics->lpVtbl->get_RawGameControllers(g_statics, &controllers)) || !controllers)
    {
        return 0;
    }

    // WinRT 的手柄列表是异步填充的，而且**首次拿到的容器往往一直是空的**：实测
    // 同一个空容器反复 get_Size 几分钟都不变，必须重新调用
    // get_RawGameControllers 才能拿到填充后的新容器（这也是旧实现永远读到 0 条
    // 的原因）。这里每隔 kWgiPollIntervalMs 重新取一次，最多等 waitMs。
    //
    // 注意循环结尾必须再查一次 Size：最后一轮刚刚重新取到容器时，循环就结束了，
    // 若不补这一次检查，刚好在这一轮出现的设备会被整个丢掉——实测手柄从
    // 0x100A 切换成 0x1004 时就踩过这个坑。
    rounds = (int)(waitMs / (int)kWgiPollIntervalMs);
    if (rounds < 1)
    {
        rounds = 1;
    }
    if (rounds > kWgiMaxRounds)
    {
        rounds = kWgiMaxRounds;
    }
    for (attempt = 0; attempt < rounds; ++attempt)
    {
        if (controllers)
        {
            if (FAILED(controllers->lpVtbl->get_Size(controllers, &count)))
            {
                count = 0;
            }
            if (count > 0)
            {
                break;
            }
            controllers->lpVtbl->Release(controllers);
            controllers = NULL;
        }

        Sleep(kWgiPollIntervalMs);
        if (FAILED(g_statics->lpVtbl->get_RawGameControllers(g_statics, &controllers)) ||
            !controllers)
        {
            return 0;
        }
    }
    // 补最后一次检查（最后一轮刚取到容器就退出循环的情况）。
    if (controllers && count == 0)
    {
        if (FAILED(controllers->lpVtbl->get_Size(controllers, &count)))
        {
            count = 0;
        }
    }
    if (!controllers || count == 0)
    {
        if (controllers)
        {
            controllers->lpVtbl->Release(controllers);
        }
        return 0;
    }

    for (index = 0; index < count && written < maxCount; ++index)
    {
        __x_ABI_CWindows_CGaming_CInput_CIRawGameController* controller = NULL;
        __x_ABI_CWindows_CGaming_CInput_CIGameController* gameController = NULL;
        __x_ABI_CWindows_CGaming_CInput_CIGameControllerBatteryInfo* batteryInfo = NULL;
        __x_ABI_CWindows_CDevices_CPower_CIBatteryReport* report = NULL;
        WgiDevice device;
        UINT16 vendorId = 0;
        UINT16 productId = 0;
        boolean wireless = FALSE;
        INT32 full = 0;
        INT32 remaining = 0;
        int status = 0;
        int ok = 0;

        if (FAILED(controllers->lpVtbl->GetAt(controllers, index, &controller)) || !controller)
        {
            continue;
        }

        ZeroMemory(&device, sizeof(device));
        device.percent = -1;
        controller->lpVtbl->get_HardwareVendorId(controller, &vendorId);
        controller->lpVtbl->get_HardwareProductId(controller, &productId);

        // IsWireless 只用于识别有线占位；不能凭它直接丢弃（部分 2.4G 接收器会报有线）。
        if (SUCCEEDED(controller->lpVtbl->QueryInterface(
                controller, &kIIDGameController, (void**)&gameController)) &&
            gameController)
        {
            gameController->lpVtbl->get_IsWireless(gameController, &wireless);
            gameController->lpVtbl->Release(gameController);
        }

        if (SUCCEEDED(controller->lpVtbl->QueryInterface(
                controller, &kIIDGameControllerBatteryInfo, (void**)&batteryInfo)) &&
            batteryInfo)
        {
            if (SUCCEEDED(batteryInfo->lpVtbl->TryGetBatteryReport(batteryInfo, &report)) && report)
            {
                __FIReference_1_INT32* reference = NULL;
                if (SUCCEEDED(report->lpVtbl->get_FullChargeCapacityInMilliwattHours(report,
                                                                                     &reference)) &&
                    reference)
                {
                    reference->lpVtbl->get_Value(reference, &full);
                    reference->lpVtbl->Release(reference);
                    reference = NULL;
                }
                if (SUCCEEDED(report->lpVtbl->get_RemainingCapacityInMilliwattHours(report,
                                                                                    &reference)) &&
                    reference)
                {
                    reference->lpVtbl->get_Value(reference, &remaining);
                    reference->lpVtbl->Release(reference);
                    reference = NULL;
                }
                report->lpVtbl->get_Status(
                    report, (__x_ABI_CWindows_CSystem_CPower_CBatteryStatus*)&status);
                report->lpVtbl->Release(report);
                report = NULL;
            }
            batteryInfo->lpVtbl->Release(batteryInfo);
        }

        // 有线手柄常见的 1000/1000 占位没有参考价值，且无法和"真的满电"区分。
        // 与其显示一个大概错误的 100%，不如让它作为"电量未知"出现——设备列表里
        // 仍然能看到这台手柄，但不会给出假读数。
        if (full > 0 && remaining >= 0 && remaining <= full && status != 0)
        {
            device.vendorId = vendorId;
            device.productId = productId;
            device.fullCapacity = (int)full;
            CopyFallbackName(&device);
            ok = 1; // 先标记"设备存在"，电量下面再决定

            if (remaining == kWgiPlaceholderCapacity && full == kWgiPlaceholderCapacity)
            {
                device.percent = -1; // 占位值，不给数字
                device.charging = 0;
            }
            else
            {
                device.percent = (int)(((long long)remaining * 100 + full / 2) / full);
                device.charging = (status == 3);
            }
        }

        if (ok)
        {
            __x_ABI_CWindows_CGaming_CInput_CIRawGameController2* controller2 = NULL;
            device.vendorId = vendorId;
            device.productId = productId;

            // 优先用手柄自己的显示名；"HID-compliant ..." 这类系统通用名
            // 没有意义，改用厂商名。
            if (SUCCEEDED(controller->lpVtbl->QueryInterface(
                    controller, &kIIDRawGameController2, (void**)&controller2)) &&
                controller2)
            {
                HSTRING displayName = NULL;
                if (SUCCEEDED(controller2->lpVtbl->get_DisplayName(controller2, &displayName)) &&
                    displayName)
                {
                    const wchar_t* raw = g_getStringRawBuffer(displayName, NULL);
                    if (raw && raw[0] && !wcsstr(raw, L"HID"))
                    {
                        CopyName(device.name, raw);
                    }
                    g_deleteString(displayName);
                }
                controller2->lpVtbl->Release(controller2);
            }
            if (!device.name[0])
            {
                CopyFallbackName(&device);
            }

            out[written++] = device;
        }

        controller->lpVtbl->Release(controller);
    }

    controllers->lpVtbl->Release(controllers);
    return written;
}
