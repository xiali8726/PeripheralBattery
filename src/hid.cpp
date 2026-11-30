#include "hid.h"

#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>

#include <algorithm>
#include <cwchar>
#include <vector>

namespace
{
bool OverlappedIo(HANDLE hid, void* buffer, DWORD length, bool write, int timeoutMs, DWORD* transferred)
{
    OVERLAPPED ov = {};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent)
    {
        return false;
    }

    DWORD bytes = 0;
    BOOL ok = write ? WriteFile(hid, buffer, length, &bytes, &ov)
                    : ReadFile(hid, buffer, length, &bytes, &ov);

    if (!ok)
    {
        const DWORD error = GetLastError();
        if (error != ERROR_IO_PENDING)
        {
            CloseHandle(ov.hEvent);
            return false;
        }

        const DWORD wait = WaitForSingleObject(ov.hEvent, static_cast<DWORD>(timeoutMs));
        if (wait != WAIT_OBJECT_0)
        {
            CancelIoEx(hid, &ov);
            DWORD ignored = 0;
            GetOverlappedResult(hid, &ov, &ignored, TRUE);
            CloseHandle(ov.hEvent);
            return false;
        }

        if (!GetOverlappedResult(hid, &ov, &bytes, FALSE))
        {
            CloseHandle(ov.hEvent);
            return false;
        }
    }

    CloseHandle(ov.hEvent);
    if (transferred)
    {
        *transferred = bytes;
    }
    return true;
}

int ParseInterfaceNumber(const std::wstring& path)
{
    std::wstring lower = path;
    std::transform(lower.begin(), lower.end(), lower.begin(), towlower);
    const size_t pos = lower.find(L"&mi_");
    if (pos == std::wstring::npos || pos + 6 > lower.size())
    {
        return -1;
    }
    wchar_t digits[3] = { lower[pos + 4], lower[pos + 5], 0 };
    return static_cast<int>(wcstoul(digits, nullptr, 16));
}
} // namespace

std::vector<HidInterfaceInfo> EnumerateHidInterfaces()
{
    std::vector<HidInterfaceInfo> result;

    GUID hidGuid = {};
    HidD_GetHidGuid(&hidGuid);

    HDEVINFO set = SetupDiGetClassDevsW(&hidGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
    {
        return result;
    }

    for (DWORD index = 0;; ++index)
    {
        SP_DEVICE_INTERFACE_DATA did = {};
        did.cbSize = sizeof(did);
        if (!SetupDiEnumDeviceInterfaces(set, nullptr, &hidGuid, index, &did))
        {
            break;
        }

        DWORD required = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &did, nullptr, 0, &required, nullptr);
        if (required == 0)
        {
            continue;
        }

        std::vector<BYTE> buffer(required);
        auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(buffer.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &did, detail, required, &required, nullptr))
        {
            continue;
        }

        const std::wstring path = detail->DevicePath;
        HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE)
        {
            continue;
        }

        HIDD_ATTRIBUTES attr = {};
        attr.Size = sizeof(attr);
        if (!HidD_GetAttributes(h, &attr))
        {
            CloseHandle(h);
            continue;
        }

        PHIDP_PREPARSED_DATA preparsed = nullptr;
        if (!HidD_GetPreparsedData(h, &preparsed) || !preparsed)
        {
            CloseHandle(h);
            continue;
        }

        HIDP_CAPS caps = {};
        const NTSTATUS status = HidP_GetCaps(preparsed, &caps);
        HidD_FreePreparsedData(preparsed);
        CloseHandle(h);

        if (status != HIDP_STATUS_SUCCESS)
        {
            continue;
        }

        HidInterfaceInfo info;
        info.path = path;
        info.vid = attr.VendorID;
        info.pid = attr.ProductID;
        info.usagePage = caps.UsagePage;
        info.usage = caps.Usage;
        info.inputLen = caps.InputReportByteLength;
        info.outputLen = caps.OutputReportByteLength;
        info.featureLen = caps.FeatureReportByteLength;
        info.interfaceNumber = ParseInterfaceNumber(path);
        result.push_back(std::move(info));
    }

    SetupDiDestroyDeviceInfoList(set);
    return result;
}

HANDLE OpenHidInterface(const std::wstring& path, bool writeAccess)
{
    return CreateFileW(path.c_str(), writeAccess ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                       FILE_FLAG_OVERLAPPED, nullptr);
}

std::wstring HidProductString(const std::wstring& path)
{
    HANDLE hid = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, 0, nullptr);
    if (hid == INVALID_HANDLE_VALUE)
    {
        return {};
    }
    wchar_t buffer[256] = {};
    std::wstring name;
    if (HidD_GetProductString(hid, buffer, sizeof(buffer)))
    {
        name = buffer;
    }
    CloseHandle(hid);
    while (!name.empty() && (name.back() == L' ' || name.back() == L'\t'))
    {
        name.pop_back();
    }
    return name;
}

bool HidWrite(HANDLE hid, const void* data, int len, int timeoutMs)
{
    if (!hid || hid == INVALID_HANDLE_VALUE || len <= 0)
    {
        return false;
    }
    DWORD written = 0;
    return OverlappedIo(hid, const_cast<void*>(data), static_cast<DWORD>(len), true, timeoutMs, &written) &&
           written > 0;
}

bool HidRead(HANDLE hid, void* data, int len, int timeoutMs, int* bytesRead)
{
    if (!hid || hid == INVALID_HANDLE_VALUE || len <= 0)
    {
        return false;
    }
    DWORD read = 0;
    if (!OverlappedIo(hid, data, static_cast<DWORD>(len), false, timeoutMs, &read) || read == 0)
    {
        return false;
    }
    if (bytesRead)
    {
        *bytesRead = static_cast<int>(read);
    }
    return true;
}

void HidDrain(HANDLE hid, int reportLen)
{
    if (!hid || hid == INVALID_HANDLE_VALUE)
    {
        return;
    }
    std::vector<BYTE> buffer(static_cast<size_t>(std::max(reportLen, 1)));
    for (int i = 0; i < 64; ++i)
    {
        if (!HidRead(hid, buffer.data(), static_cast<int>(buffer.size()), 1, nullptr))
        {
            break;
        }
    }
}
