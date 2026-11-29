#include "providers.h"
#include "hid.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace
{
constexpr uint16_t kLogitechVid = 0x046D;
constexpr uint16_t kAtkVid = 0x320F;

// ---------------------------------------------------------------- Logitech HID++

struct LogiPaths
{
    std::wstring writer;
    std::wstring reader;
};

bool LogiCommand(HANDLE writer, HANDLE reader, const uint8_t request[7], uint8_t response[20])
{
    HidDrain(reader, 20);
    if (!HidWrite(writer, request, 7, 250))
    {
        return false;
    }

    const ULONGLONG deadline = GetTickCount64() + 700;
    while (GetTickCount64() < deadline)
    {
        int bytes = 0;
        if (!HidRead(reader, response, 20, 120, &bytes) || bytes < 4)
        {
            continue;
        }

        // 只接受与本请求匹配的响应（Software ID、设备槽位、Feature、函数均一致）。
        if ((response[0] == 0x10 || response[0] == 0x11) && response[1] == request[1] &&
            response[2] == request[2] && response[3] == request[3])
        {
            return true;
        }
        if (bytes >= 5 && response[0] == 0x8F && response[1] == request[1] &&
            response[2] == request[2] && response[3] == request[3])
        {
            return false;
        }
    }
    return false;
}

void BuildRequest(uint8_t request[7], uint8_t device, uint8_t feature, uint8_t function,
                  uint8_t p0 = 0, uint8_t p1 = 0, uint8_t p2 = 0)
{
    request[0] = 0x10;
    request[1] = device;
    request[2] = feature;
    request[3] = static_cast<uint8_t>((function << 4) | 0x07);
    request[4] = p0;
    request[5] = p1;
    request[6] = p2;
}

// 返回 feature index（1..255）；0 表示设备不支持该 feature。
int FindFeature(HANDLE writer, HANDLE reader, uint8_t device, uint16_t featureId)
{
    uint8_t request[7];
    BuildRequest(request, device, 0x00, 0x00, static_cast<uint8_t>(featureId >> 8),
                 static_cast<uint8_t>(featureId & 0xFF));
    uint8_t response[20] = {};
    if (!LogiCommand(writer, reader, request, response))
    {
        return 0;
    }
    return response[4];
}

std::wstring QueryDeviceName(HANDLE writer, HANDLE reader, uint8_t device)
{
    const int feature = FindFeature(writer, reader, device, 0x0005);
    if (feature <= 0)
    {
        return {};
    }

    uint8_t request[7];
    BuildRequest(request, device, static_cast<uint8_t>(feature), 0x00);
    uint8_t response[20] = {};
    if (!LogiCommand(writer, reader, request, response) || response[4] == 0)
    {
        return {};
    }

    const size_t length = std::min<size_t>(response[4], 64);
    std::wstring name;
    while (name.size() < length)
    {
        BuildRequest(request, device, static_cast<uint8_t>(feature), 0x01,
                     static_cast<uint8_t>(name.size()));
        if (!LogiCommand(writer, reader, request, response))
        {
            break;
        }
        size_t added = 0;
        for (size_t i = 0; i < 16 && name.size() < length; ++i)
        {
            const char c = static_cast<char>(response[4 + i]);
            if (c == '\0')
            {
                break;
            }
            name.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
            ++added;
        }
        if (added == 0)
        {
            break;
        }
    }
    return name;
}

int PercentFromVoltage(int millivolts)
{
    struct Point
    {
        int mv;
        int pct;
    };
    static const Point kCurve[] = {
        {4180, 100}, {4000, 80}, {3800, 50}, {3700, 20}, {3500, 0},
    };
    if (millivolts >= kCurve[0].mv)
    {
        return 100;
    }
    if (millivolts <= kCurve[4].mv)
    {
        return 0;
    }
    for (int i = 0; i + 1 < static_cast<int>(std::size(kCurve)); ++i)
    {
        const Point high = kCurve[i];
        const Point low = kCurve[i + 1];
        if (millivolts <= high.mv && millivolts >= low.mv)
        {
            return low.pct + (millivolts - low.mv) * (high.pct - low.pct) / (high.mv - low.mv);
        }
    }
    return 0;
}

bool ReadLogiBattery(HANDLE writer, HANDLE reader, uint8_t device, int& percent, bool& charging)
{
    // 优先 0x1004 Unified Battery（精确百分比），其次 0x1000 Battery Status，
    // 最后 0x1001 Battery Voltage（按锂电池曲线估算）。
    int feature = FindFeature(writer, reader, device, 0x1004);
    if (feature > 0)
    {
        uint8_t request[7];
        BuildRequest(request, device, static_cast<uint8_t>(feature), 0x01);
        uint8_t response[20] = {};
        if (LogiCommand(writer, reader, request, response))
        {
            int value = response[4];
            if (value == 0)
            {
                switch (response[5])
                {
                case 8: value = 90; break;
                case 4: value = 50; break;
                case 2: value = 20; break;
                case 1: value = 5; break;
                default: value = 0; break;
                }
            }
            if (value >= 0 && value <= 100)
            {
                percent = value;
                charging = response[6] >= 1 && response[6] <= 4;
                return true;
            }
        }
    }

    feature = FindFeature(writer, reader, device, 0x1000);
    if (feature > 0)
    {
        uint8_t request[7];
        BuildRequest(request, device, static_cast<uint8_t>(feature), 0x00);
        uint8_t response[20] = {};
        if (LogiCommand(writer, reader, request, response) && response[4] <= 100)
        {
            percent = response[4];
            charging = response[6] >= 1 && response[6] <= 4;
            return true;
        }
    }

    feature = FindFeature(writer, reader, device, 0x1001);
    if (feature > 0)
    {
        uint8_t request[7];
        BuildRequest(request, device, static_cast<uint8_t>(feature), 0x00);
        uint8_t response[20] = {};
        if (LogiCommand(writer, reader, request, response))
        {
            const int millivolts = (response[4] << 8) | response[5];
            if (millivolts >= 2500 && millivolts <= 5000)
            {
                percent = PercentFromVoltage(millivolts);
                charging = (response[6] & 0x80) != 0;
                return true;
            }
        }
    }

    return false;
}

void ReadLogitech(std::vector<DeviceReading>& out)
{
    const auto interfaces = EnumerateHidInterfaces();

    // HID++ 接收器暴露两个 vendor collection：7 字节短报文（写）与 20 字节长报文（读响应）。
    std::map<uint32_t, LogiPaths> receivers; // key = pid<<8 | mi
    for (const auto& iface : interfaces)
    {
        if (iface.vid != kLogitechVid || iface.usagePage != 0xFF00)
        {
            continue;
        }
        const uint32_t key = (static_cast<uint32_t>(iface.pid) << 8) |
                             static_cast<uint32_t>(iface.interfaceNumber & 0xFF);
        if (iface.usage == 0x0001 && iface.outputLen == 7)
        {
            receivers[key].writer = iface.path;
        }
        if (iface.usage == 0x0002 && iface.inputLen == 20)
        {
            receivers[key].reader = iface.path;
        }
    }

    for (const auto& entry : receivers)
    {
        const uint16_t pid = static_cast<uint16_t>(entry.first >> 8);
        LogiPaths paths = entry.second;
        if (paths.writer.empty())
        {
            continue;
        }

        HANDLE writer = OpenHidInterface(paths.writer);
        HANDLE reader = OpenHidInterface(paths.reader.empty() ? paths.writer : paths.reader);
        if (writer == INVALID_HANDLE_VALUE || reader == INVALID_HANDLE_VALUE)
        {
            if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
            if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
            continue;
        }

        for (uint8_t device = 1; device <= 3; ++device)
        {
            int percent = -1;
            bool charging = false;
            if (!ReadLogiBattery(writer, reader, device, percent, charging))
            {
                continue;
            }

            DeviceReading reading;
            reading.id = L"logi:" + std::to_wstring(pid) + L":" + std::to_wstring(device);
            reading.name = QueryDeviceName(writer, reader, device);
            if (reading.name.empty())
            {
                reading.name = L"罗技无线设备";
            }
            reading.percent = percent;
            reading.charging = charging;
            reading.online = true;
            out.push_back(std::move(reading));
            break; // 一个接收器只对应一只鼠标
        }

        CloseHandle(writer);
        CloseHandle(reader);
    }
}

// ---------------------------------------------------------------- ATK / VGN

bool ReadAtkOnPath(const HidInterfaceInfo& iface, int& percent, bool& charging)
{
    HANDLE hid = OpenHidInterface(iface.path);
    if (hid == INVALID_HANDLE_VALUE)
    {
        return false;
    }

    const int reportLength = std::max(iface.outputLen, 8);
    std::vector<uint8_t> request(static_cast<size_t>(reportLength), 0);
    request[0] = 0x04;
    request[3] = 0x1A;
    request[4] = 0x06;

    std::vector<uint8_t> response(static_cast<size_t>(std::max(iface.inputLen, 16)), 0);
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; ++attempt)
    {
        HidDrain(hid, iface.inputLen);
        if (!HidWrite(hid, request.data(), reportLength, 250))
        {
            break;
        }

        int bytes = 0;
        if (!HidRead(hid, response.data(), static_cast<int>(response.size()), 450, &bytes))
        {
            continue;
        }

        const int base = (bytes > 0 && response[0] == 0x04) ? 1 : 0;
        if (bytes >= base + 9 && response[base + 2] == 0x1A)
        {
            const int value = response[base + 7];
            if (value >= 0 && value <= 100)
            {
                percent = value;
                charging = response[base + 8] != 0;
                ok = true;
            }
        }
    }

    CloseHandle(hid);
    return ok;
}

void ReadAtk(std::vector<DeviceReading>& out)
{
    const auto interfaces = EnumerateHidInterfaces();

    // 优先 2.4G 接收器（5088）；未读到再尝试有线（5055），避免两者同时插入时重复显示。
    struct Target
    {
        uint16_t pid;
        const wchar_t* name;
    };
    const Target targets[] = {
        {0x5088, L"ATK V75X"},
        {0x5055, L"ATK V75X（有线）"},
    };

    for (const auto& target : targets)
    {
        std::vector<HidInterfaceInfo> candidates;
        for (const auto& iface : interfaces)
        {
            if (iface.vid != kAtkVid || iface.pid != target.pid)
            {
                continue;
            }
            if (iface.outputLen < 8 || iface.inputLen < 8)
            {
                continue;
            }
            candidates.push_back(iface);
        }

        // 厂商自定义接口通常是 usagePage=0x0092 / usage=0xFF1C；把它排在首位。
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const HidInterfaceInfo& a, const HidInterfaceInfo& b) {
                             const bool aVendor = a.usage == 0x0092;
                             const bool bVendor = b.usage == 0x0092;
                             return aVendor && !bVendor;
                         });

        for (const auto& iface : candidates)
        {
            if (iface.usagePage == 0x0000)
            {
                continue; // 该接口会拒绝写入
            }
            int percent = -1;
            bool charging = false;
            if (!ReadAtkOnPath(iface, percent, charging))
            {
                continue;
            }

            DeviceReading reading;
            reading.id = L"atk:" + std::to_wstring(target.pid);
            reading.name = target.name;
            reading.percent = percent;
            reading.charging = charging;
            reading.online = true;
            out.push_back(std::move(reading));
            break;
        }

        if (!out.empty() && out.back().id.rfind(L"atk:", 0) == 0)
        {
            break; // 已从 2.4G 接收器读到，不再查有线
        }
    }
}
} // namespace

std::vector<DeviceReading> ReadAllDevices()
{
    std::vector<DeviceReading> devices;
    ReadLogitech(devices);
    ReadAtk(devices);
    return devices;
}





