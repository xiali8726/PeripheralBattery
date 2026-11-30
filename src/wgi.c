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
    if (device->vendorId == 0x3537)
    {
        name = L"GameSir 手柄";
    }
    else if (device->vendorId == 0x045E)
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
    __FIVectorView_1_Windows__CGaming__CInput__CRawGameController* controllers = NULL;
    UINT32 count = 0;
    UINT32 index;
    int written = 0;

    if (!out || maxCount <= 0 || !LoadWgi())
    {
        return 0;
    }

    if (FAILED(g_statics->lpVtbl->get_RawGameControllers(g_statics, &controllers)) || !controllers)
    {
        return 0;
    }
    if (FAILED(controllers->lpVtbl->get_Size(controllers, &count)))
    {
        controllers->lpVtbl->Release(controllers);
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

        // 有线手柄的电池报告常见 1000/1000 占位，没有参考价值；有真实容量值的
        // （例如充电中的手柄）仍然采用。第三方 2.4G 接收器有时把无线手柄报成
        // 有线，所以不能只看 IsWireless 就丢掉整条读数。
        if (full > 0 && remaining >= 0 && remaining <= full && status != 0)
        {
            const int wiredPlaceholder = (!wireless && full == 1000 && remaining == 1000);
            // 少数 GameSir Nexus 型号（如 Nova 2 Lite）会报 1000/1000 的假满值。
            const int novaPlaceholder = (vendorId == 0x3537 && productId == 0x1098 &&
                                         remaining == 1000 && full == 1000 && status == 1);
            if (!wiredPlaceholder && !novaPlaceholder)
            {
                device.percent = (int)(((long long)remaining * 100 + full / 2) / full);
                device.charging = (status == 3);
                ok = 1;
            }
        }

        if (ok)
        {
            __x_ABI_CWindows_CGaming_CInput_CIRawGameController2* controller2 = NULL;
            device.vendorId = vendorId;
            device.productId = productId;

            // 优先用手柄自己的显示名（GameSir G7 Pro 8K 等）；"HID-compliant ..."
            // 这类系统通用名没有意义，改用厂商名。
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