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

    const ULONGLONG deadline = GetTickCount64() + 300;
    while (GetTickCount64() < deadline)
    {
        int bytes = 0;
        if (!HidRead(reader, response, 20, 90, &bytes) || bytes < 4)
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

// 0x1004 的离散档位（设备只报档位、或百分比明显失真时使用）。
// 返回 -1 表示该档位不在已知范围。
int PercentFromLevel(int level)
{
    switch (level)
    {
    case 8: return 90;
    case 4: return 50;
    case 2: return 20;
    case 1: return 5;
    default: return -1;
    }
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

// 读一次 0x1004 Unified Battery 的 GetStatus，解析成百分比。
bool ReadUnifiedBattery(HANDLE writer, HANDLE reader, uint8_t device, int feature, int& percent,
                        bool& charging)
{
    uint8_t request[7];
    BuildRequest(request, device, static_cast<uint8_t>(feature), 0x01);
    uint8_t response[20] = {};
    if (!LogiCommand(writer, reader, request, response))
    {
        return false;
    }

    int value = response[4];
    const int levelPercent = PercentFromLevel(response[5]);
    if (value == 0)
    {
        // 设备只上报档位、不上报百分比
        value = (levelPercent >= 0) ? levelPercent : 0;
    }
    else if (levelPercent >= 0 && std::abs(value - levelPercent) >= 40)
    {
        // 百分比与离散档位严重矛盾（如满电档 8 却报 15%），以档位为准
        value = levelPercent;
    }

    if (value < 0 || value > 100)
    {
        return false;
    }
    percent = value;
    charging = response[6] >= 1 && response[6] <= 4;
    return true;
}

bool ReadLogiBattery(HANDLE writer, HANDLE reader, uint8_t device, int& percent, bool& charging)
{
    // 优先 0x1004 Unified Battery（精确百分比），其次 0x1000 Battery Status，
    // 最后 0x1001 Battery Voltage（按锂电池曲线估算）。
    int feature = FindFeature(writer, reader, device, 0x1004);
    if (feature > 0)
    {
        // 设备休眠后前几次读到的百分比并不可信（实测 91% 的鼠标会报出 15 / 17 / 71）。
        // 连续读到两次接近的值才采用；否则本轮视为"设备未就绪"，交给上层显示离线。
        int previous = -1;
        for (int attempt = 0; attempt < 3; ++attempt)
        {
            int value = -1;
            bool isCharging = false;
            if (!ReadUnifiedBattery(writer, reader, device, feature, value, isCharging))
            {
                // 完全没响应：设备在睡，继续重试只会白等，直接放弃本轮。
                break;
            }
            if (previous >= 0 && std::abs(value - previous) <= 3)
            {
                percent = value;
                charging = isCharging;
                return true;
            }
            previous = value;
            Sleep(80);
        }
        return false;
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

        // 每轮都重新扫描 3 个槽位代价很高：设备休眠时每次查询都要等到超时。
        // 缓存"上次成功的槽位 + 设备名"，之后只探这一个；没有设备的接收器
        // 也缓存下来，每 3 轮才重新扫一次。
        struct ReceiverCache
        {
            uint8_t slot = 0;       // 0 表示还没成功过
            std::wstring name;
            int emptyScans = 0;     // 连续扫描无果的次数
            int trustedPercent = -1; // 最近一次通过校验的电量
            int pendingPercent = -1; // 存疑的大幅跳变，等下一轮复现才采信
        };
        static std::map<std::wstring, ReceiverCache> s_cache;
        ReceiverCache& cache = s_cache[paths.writer];

        const auto appendReading = [&](uint8_t device, const std::wstring& name, int percent,
                                       bool charging) {
            DeviceReading reading;
            reading.id = L"logi:" + std::to_wstring(pid) + L":" + std::to_wstring(device);
            reading.name = name.empty() ? L"罗技无线设备" : name;
            reading.percent = percent;
            reading.charging = charging;
            reading.online = true;
            out.push_back(std::move(reading));
        };

        // 决定本轮读数是否可信。电量在 60 秒内不可能突变 20% 以上，
        // 超过就当作唤醒瞬间的坏值：先不更新，等下一轮复现再采信。
        const auto acceptReading = [&cache](int value, int& accepted) {
            if (cache.trustedPercent < 0)
            {
                cache.trustedPercent = value;
                accepted = value;
                return true;
            }
            if (std::abs(value - cache.trustedPercent) <= 20)
            {
                cache.trustedPercent = value;
                cache.pendingPercent = -1;
                accepted = value;
                return true;
            }
            if (cache.pendingPercent >= 0 && std::abs(value - cache.pendingPercent) <= 3)
            {
                cache.trustedPercent = value;
                cache.pendingPercent = -1;
                accepted = value;
                return true;
            }
            cache.pendingPercent = value;
            return false;
        };

        int percent = -1;
        bool charging = false;
        int accepted = -1;

        if (cache.slot != 0)
        {
            // 已知槽位：仍然先查设备名。设备休眠时名字查不到，
            // 这一步会挡住唤醒瞬间返回的无效电量（实测出现过 57% 这种假值）。
            cache.name = QueryDeviceName(writer, reader, cache.slot);
            if (cache.name.empty())
            {
                CloseHandle(writer);
                CloseHandle(reader);
                continue; // 设备在睡：本轮无数据，上层沿用上次的有效读数
            }

            if (ReadLogiBattery(writer, reader, cache.slot, percent, charging) &&
                acceptReading(percent, accepted))
            {
                appendReading(cache.slot, cache.name, accepted, charging);
            }
            CloseHandle(writer);
            CloseHandle(reader);
            continue;
        }

        // 还没成功过：偶尔才全量扫描，避免空接收器每轮都拖慢刷新
        if (cache.emptyScans >= 3)
        {
            CloseHandle(writer);
            CloseHandle(reader);
            cache.emptyScans = 2; // 保持"每 3 轮扫一次"的节奏
            continue;
        }

        bool found = false;
        for (uint8_t device = 1; device <= 3 && !found; ++device)
        {
            // 设备名查询兼作"槽位上有没有设备"的探测：没有响应就跳过，
            // 不再对空槽位逐个尝试电量 Feature（每个都要等满超时）。
            cache.name = QueryDeviceName(writer, reader, device);
            if (cache.name.empty())
            {
                continue;
            }

            if (!ReadLogiBattery(writer, reader, device, percent, charging))
            {
                cache.name.clear();
                continue;
            }

            if (!acceptReading(percent, accepted))
            {
                cache.name.clear();
                continue;
            }

            cache.slot = device;
            cache.emptyScans = 0;
            appendReading(device, cache.name, accepted, charging);
            found = true;
        }

        if (!found)
        {
            ++cache.emptyScans;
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









