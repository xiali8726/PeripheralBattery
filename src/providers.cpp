#include "providers.h"
#include "hid.h"
#include "wgi.h"

#include <setupapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace
{
// 各厂商的 USB VID。
constexpr uint16_t kLogitechVid = 0x046D;
constexpr uint16_t kAtkVid = 0x320F;
constexpr uint16_t kValveVid = 0x28DE;
constexpr uint16_t kMicrosoftVid = 0x045E;

// 电池百分比的合法上限。
constexpr int kMaxBatteryPercent = 100;
constexpr uint16_t kSonyVid = 0x054C;

// ---------------------------------------------------------------- Logitech HID++

// HID++ 接收器有两个 vendor collection：7 字节短报文（写请求）、20 字节长报文（读响应）。
constexpr uint16_t kLogiVendorUsagePage = 0xFF00;
constexpr uint16_t kLogiWriteCollectionUsage = 0x0001; // 7 字节短报文（写）
constexpr uint16_t kLogiReadCollectionUsage = 0x0002;  // 20 字节长报文（读）
constexpr int kLogiShortReportLen = 7;
constexpr int kLogiLongReportLen = 20;
constexpr UINT kLogiWriteTimeoutMs = 250;
constexpr UINT kLogiReadPollMs = 90;
constexpr UINT kLogiDefaultTimeoutMs = 300;

// Feature ID（HID++ 2.0）。
constexpr uint16_t kLogiFeatureName = 0x0005;
constexpr uint16_t kLogiFeatureUnifiedBattery = 0x1004;
constexpr uint16_t kLogiFeatureBatteryStatus = 0x1000;
constexpr uint16_t kLogiFeatureBatteryVoltage = 0x1001;

// 设备名是分块读的：每块最多 16 字节，总长上限 64。
constexpr size_t kLogiNameChunkLen = 16;
constexpr size_t kLogiNameMaxLen = 64;

// 设备休眠刚唤醒时的读数是脏的（实测 91% 的鼠标会报 15 / 17 / 71）：
// 连续读到的值相差不超过 kLogiStableTolerance 才采信，最多试 kLogiStableReads 次。
constexpr int kLogiStableReads = 3;
constexpr int kLogiStableTolerance = 3;
constexpr UINT kLogiRetrySleepMs = 80;

// 百分比与离散档位相差这么多就认为百分比失真，以档位为准。
constexpr int kLogiLevelConflictDelta = 40;

// 0x1001 报的是毫伏，超出这个区间视为无效读数。
constexpr int kLogiMinMillivolts = 2500;
constexpr int kLogiMaxMillivolts = 5000;

constexpr int kLogiMaxSlots = 6;          // 一个接收器最多带 6 台设备
constexpr int kLogiEmptySlotMissLimit = 30; // 连续这么多轮探不到就丢掉槽位缓存
constexpr UINT kLogiEmptySlotTimeoutMs = 250;

// 轮询间隔内电量不可能突变这么多；超过就当唤醒瞬间的坏值，等下一轮复现。
constexpr int kLogiTrustedDriftLimit = 20;
constexpr int kLogiPendingTolerance = 3;

struct LogiPaths
{
    std::wstring writer;
    std::wstring reader;
};

bool LogiCommand(HANDLE writer, HANDLE reader, const uint8_t request[kLogiShortReportLen],
                 uint8_t response[kLogiLongReportLen], int timeoutMs = kLogiDefaultTimeoutMs)
{
    HidDrain(reader, kLogiLongReportLen);
    if (!HidWrite(writer, request, kLogiShortReportLen, kLogiWriteTimeoutMs))
    {
        return false;
    }

    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(timeoutMs);
    while (GetTickCount64() < deadline)
    {
        int bytes = 0;
        if (!HidRead(reader, response, kLogiLongReportLen, kLogiReadPollMs, &bytes) || bytes < 4)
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

void BuildRequest(uint8_t request[kLogiShortReportLen], uint8_t device, uint8_t feature,
                  uint8_t function, uint8_t p0 = 0, uint8_t p1 = 0, uint8_t p2 = 0)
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
int FindFeature(HANDLE writer, HANDLE reader, uint8_t device, uint16_t featureId,
                int timeoutMs = kLogiDefaultTimeoutMs)
{
    uint8_t request[kLogiShortReportLen];
    BuildRequest(request, device, 0x00, 0x00, static_cast<uint8_t>(featureId >> 8),
                 static_cast<uint8_t>(featureId & 0xFF));
    uint8_t response[kLogiLongReportLen] = {};
    if (!LogiCommand(writer, reader, request, response, timeoutMs))
    {
        return 0;
    }
    return response[4];
}

std::wstring QueryDeviceName(HANDLE writer, HANDLE reader, uint8_t device,
                             int timeoutMs = kLogiDefaultTimeoutMs)
{
    const int feature = FindFeature(writer, reader, device, kLogiFeatureName, timeoutMs);
    if (feature <= 0)
    {
        return {};
    }

    uint8_t request[kLogiShortReportLen];
    BuildRequest(request, device, static_cast<uint8_t>(feature), 0x00);
    uint8_t response[kLogiLongReportLen] = {};
    if (!LogiCommand(writer, reader, request, response, timeoutMs) || response[4] == 0)
    {
        return {};
    }

    const size_t length = std::min<size_t>(response[4], kLogiNameMaxLen);
    std::wstring name;
    while (name.size() < length)
    {
        BuildRequest(request, device, static_cast<uint8_t>(feature), 0x01,
                     static_cast<uint8_t>(name.size()));
        if (!LogiCommand(writer, reader, request, response, timeoutMs))
        {
            break;
        }
        size_t added = 0;
        for (size_t i = 0; i < kLogiNameChunkLen && name.size() < length; ++i)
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

// 0x1004 上报的离散档位 → 百分比。设备只报档位、或百分比明显失真时使用。
struct LevelPercent
{
    int level;
    int percent;
};
constexpr LevelPercent kLevelPercents[] = {
    {8, 90}, {4, 50}, {2, 20}, {1, 5},
};

// 返回 -1 表示该档位不在已知范围。
int PercentFromLevel(int level)
{
    for (const auto& entry : kLevelPercents)
    {
        if (entry.level == level)
        {
            return entry.percent;
        }
    }
    return -1;
}

// 0x1001 的电压 → 百分比（单节锂电池放电曲线，取整到相邻两点之间线性插值）。
struct VoltagePoint
{
    int millivolts;
    int percent;
};
constexpr VoltagePoint kVoltageCurve[] = {
    {4180, 100}, {4000, 80}, {3800, 50}, {3700, 20}, {3500, 0},
};

int PercentFromVoltage(int millivolts)
{
    const size_t count = std::size(kVoltageCurve);
    if (millivolts >= kVoltageCurve[0].millivolts)
    {
        return 100;
    }
    if (millivolts <= kVoltageCurve[count - 1].millivolts)
    {
        return 0;
    }
    for (size_t i = 0; i + 1 < count; ++i)
    {
        const VoltagePoint high = kVoltageCurve[i];
        const VoltagePoint low = kVoltageCurve[i + 1];
        if (millivolts <= high.millivolts && millivolts >= low.millivolts)
        {
            return low.percent + (millivolts - low.millivolts) * (high.percent - low.percent) /
                                     (high.millivolts - low.millivolts);
        }
    }
    return 0;
}

// 读一次 0x1004 Unified Battery 的 GetStatus，解析成百分比。
bool ReadUnifiedBattery(HANDLE writer, HANDLE reader, uint8_t device, int feature, int& percent,
                        bool& charging)
{
    uint8_t request[kLogiShortReportLen];
    BuildRequest(request, device, static_cast<uint8_t>(feature), 0x01);
    uint8_t response[kLogiLongReportLen] = {};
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
    else if (levelPercent >= 0 && std::abs(value - levelPercent) >= kLogiLevelConflictDelta)
    {
        // 百分比与离散档位严重矛盾（如满电档 8 却报 15%），以档位为准
        value = levelPercent;
    }

    if (value < 0 || value > kMaxBatteryPercent)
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
    int feature = FindFeature(writer, reader, device, kLogiFeatureUnifiedBattery);
    if (feature > 0)
    {
        // 设备休眠刚醒时前几次读到的百分比并不可信（实测 91% 的鼠标会报出 15 / 17 / 71）。
        // 连续读到接近的值才采用；否则本轮视为"设备未就绪"，交给上层显示离线。
        int previous = -1;
        for (int attempt = 0; attempt < kLogiStableReads; ++attempt)
        {
            int value = -1;
            bool isCharging = false;
            if (!ReadUnifiedBattery(writer, reader, device, feature, value, isCharging))
            {
                // 完全没响应：设备在睡，继续重试只会白等，直接放弃本轮。
                break;
            }
            if (previous >= 0 && std::abs(value - previous) <= kLogiStableTolerance)
            {
                percent = value;
                charging = isCharging;
                return true;
            }
            previous = value;
            Sleep(kLogiRetrySleepMs);
        }
        return false;
    }

    feature = FindFeature(writer, reader, device, kLogiFeatureBatteryStatus);
    if (feature > 0)
    {
        uint8_t request[kLogiShortReportLen];
        BuildRequest(request, device, static_cast<uint8_t>(feature), 0x00);
        uint8_t response[kLogiLongReportLen] = {};
        if (LogiCommand(writer, reader, request, response) && response[4] <= kMaxBatteryPercent)
        {
            percent = response[4];
            charging = response[6] >= 1 && response[6] <= 4;
            return true;
        }
    }

    feature = FindFeature(writer, reader, device, kLogiFeatureBatteryVoltage);
    if (feature > 0)
    {
        uint8_t request[kLogiShortReportLen];
        BuildRequest(request, device, static_cast<uint8_t>(feature), 0x00);
        uint8_t response[kLogiLongReportLen] = {};
        if (LogiCommand(writer, reader, request, response))
        {
            const int millivolts = (response[4] << 8) | response[5];
            if (millivolts >= kLogiMinMillivolts && millivolts <= kLogiMaxMillivolts)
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
        if (iface.vid != kLogitechVid || iface.usagePage != kLogiVendorUsagePage)
        {
            continue;
        }
        const uint32_t key = (static_cast<uint32_t>(iface.pid) << 8) |
                             static_cast<uint32_t>(iface.interfaceNumber & 0xFF);
        if (iface.usage == kLogiWriteCollectionUsage && iface.outputLen == kLogiShortReportLen)
        {
            receivers[key].writer = iface.path;
        }
        if (iface.usage == kLogiReadCollectionUsage && iface.inputLen == kLogiLongReportLen)
        {
            receivers[key].reader = iface.path;
        }
    }

    // HID++ 设备的槽位号（device index）是 1..6：一个接收器可以同时带多台设备
    // （鼠标 + 键盘 + 小键盘）。旧实现只记一个槽位，因此一个接收器只能显示一台。

    struct SlotCache
    {
        std::wstring name;
        int trustedPercent = -1; // 最近一次通过校验的电量
        int pendingPercent = -1; // 存疑的大幅跳变，等下一轮复现才采信
        int misses = 0;          // 连续多少轮没探测到（休眠 / 已移除）
    };

    struct ReceiverCache
    {
        std::map<uint8_t, SlotCache> slots;
    };

    static std::map<std::wstring, ReceiverCache> s_cache;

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

        ReceiverCache& cache = s_cache[paths.writer];

        const auto appendReading = [&](uint8_t slot, const std::wstring& name, int percent,
                                       bool charging) {
            DeviceReading reading;
            reading.id = L"logi:" + std::to_wstring(pid) + L":" + std::to_wstring(slot);
            reading.name = name.empty() ? L"罗技无线设备" : name;
            reading.percent = percent;
            reading.charging = charging;
            reading.online = true;
            out.push_back(std::move(reading));
        };

        // 决定本轮读数是否可信。电量在 60 秒内不可能突变 20% 以上，
        // 超过就当作唤醒瞬间的坏值：先不更新，等下一轮复现再采信。
        const auto acceptReading = [](SlotCache& slot, int value, int& accepted) {
            if (slot.trustedPercent < 0)
            {
                slot.trustedPercent = value;
                accepted = value;
                return true;
            }
            if (std::abs(value - slot.trustedPercent) <= kLogiTrustedDriftLimit)
            {
                slot.trustedPercent = value;
                slot.pendingPercent = -1;
                accepted = value;
                return true;
            }
            if (slot.pendingPercent >= 0 && std::abs(value - slot.pendingPercent) <= kLogiPendingTolerance)
            {
                slot.trustedPercent = value;
                slot.pendingPercent = -1;
                accepted = value;
                return true;
            }
            slot.pendingPercent = value;
            return false;
        };

        // 读取单个已知槽位；成功才写进结果。设备名查询兼作"设备在不在"的探测：
        // 休眠时查不到名字，这一步会挡住唤醒瞬间返回的无效电量。
        const auto readSlot = [&](uint8_t slot, SlotCache& state) {
            state.name = QueryDeviceName(writer, reader, slot);
            if (state.name.empty())
            {
                ++state.misses;
                return false;
            }
            state.misses = 0;

            int percent = -1;
            bool charging = false;
            int accepted = -1;
            if (!ReadLogiBattery(writer, reader, slot, percent, charging) ||
                !acceptReading(state, percent, accepted))
            {
                return false;
            }
            appendReading(slot, state.name, accepted, charging);
            return true;
        };

        // 已发现的槽位每轮都读。长期探不到（超过 30 轮 ≈ 半小时）才丢掉槽位缓存，
        // 避免设备已拔走时每轮都白等超时。
        for (auto it = cache.slots.begin(); it != cache.slots.end();)
        {
            readSlot(it->first, it->second);
            if (it->second.misses > kLogiEmptySlotMissLimit)
            {
                it = cache.slots.erase(it);
            }
            else
            {
                ++it;
            }
        }

        // 新槽位：每轮扫一遍。空槽位每次要等满超时（6 个槽位约 1.5 秒），
        // 但轮询间隔是 60 秒，这点开销换来"设备醒来 / 新配对后最多一分钟就出现"。
        for (uint8_t slot = 1; slot <= kLogiMaxSlots; ++slot)
        {
            if (cache.slots.count(slot) != 0)
            {
                continue;
            }
            std::wstring name = QueryDeviceName(writer, reader, slot, kLogiEmptySlotTimeoutMs);
            if (name.empty())
            {
                continue;
            }
            int percent = -1;
            bool charging = false;
            int accepted = -1;
            SlotCache fresh;
            if (!ReadLogiBattery(writer, reader, slot, percent, charging) ||
                !acceptReading(fresh, percent, accepted))
            {
                continue;
            }
            fresh.name = name;
            cache.slots.emplace(slot, std::move(fresh));
            appendReading(slot, name, accepted, charging);
        }

        CloseHandle(writer);
        CloseHandle(reader);
    }
}

// ---------------------------------------------------------------- ATK / VGN

// ---------------------------------------------------------------- ATK / VGN

// 厂商自定义集合上的固定请求：report 0x04、命令字节 0x1A、子命令 0x06。
// 回复里 base+2 是命令回显、base+7 是电量百分比、base+8 是充电标志。
constexpr uint8_t kAtkReportId = 0x04;
constexpr uint8_t kAtkCommand = 0x1A;
constexpr uint8_t kAtkSubCommand = 0x06;
constexpr int kAtkMinReportLen = 8;
constexpr int kAtkMinResponseLen = 16;
constexpr int kAtkLevelOffset = 7;
constexpr int kAtkChargeOffset = 8;
constexpr uint16_t kAtkVendorUsage = 0x0092; // 厂商自定义 collection 的 usage
constexpr int kAtkAttempts = 3;
constexpr UINT kAtkWriteTimeoutMs = 250;
constexpr UINT kAtkReadTimeoutMs = 450;

// 同一型号的两个 USB 身份：2.4G 接收器 / 数据线。
constexpr uint16_t kAtkWirelessPid = 0x5088;
constexpr uint16_t kAtkWiredPid = 0x5055;

bool ReadAtkOnPath(const HidInterfaceInfo& iface, int& percent, bool& charging)
{
    HANDLE hid = OpenHidInterface(iface.path);
    if (hid == INVALID_HANDLE_VALUE)
    {
        return false;
    }

    const int reportLength = std::max(iface.outputLen, kAtkMinReportLen);
    std::vector<uint8_t> request(static_cast<size_t>(reportLength), 0);
    request[0] = kAtkReportId;
    request[3] = kAtkCommand;
    request[4] = kAtkSubCommand;

    std::vector<uint8_t> response(static_cast<size_t>(std::max(iface.inputLen, kAtkMinResponseLen)),
                                  0);
    bool ok = false;
    for (int attempt = 0; attempt < kAtkAttempts && !ok; ++attempt)
    {
        HidDrain(hid, iface.inputLen);
        if (!HidWrite(hid, request.data(), reportLength, kAtkWriteTimeoutMs))
        {
            break;
        }

        int bytes = 0;
        if (!HidRead(hid, response.data(), static_cast<int>(response.size()), kAtkReadTimeoutMs,
                     &bytes))
        {
            continue;
        }

        const int base = (bytes > 0 && response[0] == kAtkReportId) ? 1 : 0;
        if (bytes >= base + 9 && response[base + 2] == kAtkCommand)
        {
            const int value = response[base + kAtkLevelOffset];
            if (value >= 0 && value <= kMaxBatteryPercent)
            {
                percent = value;
                charging = response[base + kAtkChargeOffset] != 0;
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
        bool wired;
    };
    const Target targets[] = {
        {kAtkWirelessPid, L"ATK V75X", false},
        {kAtkWiredPid, L"ATK V75X", true}, // 有线身份：连接方式由 wired 标记统一显示，不写进名字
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
            if (iface.outputLen < kAtkMinReportLen || iface.inputLen < kAtkMinReportLen)
            {
                continue;
            }
            candidates.push_back(iface);
        }

        // 厂商自定义接口通常是 usagePage=0x0092 / usage=0xFF1C；把它排在首位。
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const HidInterfaceInfo& a, const HidInterfaceInfo& b) {
                             const bool aVendor = a.usage == kAtkVendorUsage;
                             const bool bVendor = b.usage == kAtkVendorUsage;
                             return aVendor && !bVendor;
                         });

        bool found = false;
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
            reading.wired = target.wired;
            out.push_back(std::move(reading));
            found = true;
            break;
        }

        if (found)
        {
            break; // 已从 2.4G 接收器读到，不再查有线
        }
    }
}

// ---------------------------------------------------------------- Windows.Gaming.Input（Xbox 协议手柄）

constexpr uint16_t kGamepadUsagePage = 0x0001;
constexpr uint16_t kGamepadUsage = 0x0005;
constexpr int kMaxWgiControllers = 8;
// 没有 Xbox 类设备时只等这么久确认一下，避免白等 WinRT 填充列表。
constexpr UINT kXboxShortWaitMs = 400;
// Windows 对不少手柄给的是占位满容量：剩余容量按 10% 一档，读数只有下界意义。
constexpr int kPlaceholderFullCapacity = 1000;

// 系统里是否存在 Xbox 类设备（XboxComposite）。
// 原生 XGIP 身份的手柄不会暴露 0001:0005 的 HID gamepad 集合，只能靠 PnP 判断。
bool HasXboxClassDevice()
{
    // GUID {05f5cfe2-4733-4950-a6bb-07aad01a3a84} 是 XboxComposite 的类 GUID。
    static const GUID kXboxClass = {
        0x05f5cfe2, 0x4733, 0x4950, {0xa6, 0xbb, 0x07, 0xaa, 0xd0, 0x1a, 0x3a, 0x84}};

    HDEVINFO set = SetupDiGetClassDevsW(nullptr, nullptr, nullptr,
                                        DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE)
    {
        return false;
    }

    bool found = false;
    SP_DEVINFO_DATA data = {};
    data.cbSize = sizeof(data);
    for (DWORD index = 0; SetupDiEnumDeviceInfo(set, index, &data); ++index)
    {
        if (IsEqualGUID(data.ClassGuid, kXboxClass))
        {
            found = true;
            break;
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}
// 手柄显示名：Windows 对微软自家手柄只报英文通用名，换成中文；
// 其它品牌的显示名原样用。
std::wstring WgiDisplayName(const WgiDevice& device)
{
    std::wstring name = device.name[0] ? device.name : L"游戏手柄";
    if (device.vendorId != kMicrosoftVid)
    {
        return name;
    }

    std::wstring lowered = name;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(), towlower);
    if (lowered.find(L"xbox") != std::wstring::npos ||
        lowered.find(L"手柄") != std::wstring::npos)
    {
        return L"Xbox 无线手柄";
    }
    return name;
}

void ReadWindowsGamingInput(std::vector<DeviceReading>& out, bool steamSeen)
{
    // WinRT 只认 Xbox 协议手柄。没有 Xbox 类设备时不必等它填充列表（那要
    // 白等好几秒），给个短窗口快速确认一下即可。
    //
    // 注意：手柄走原生 XGIP 身份时，系统里**没有** 0001:0005 的 HID gamepad
    // 集合，不能只靠 HID 枚举判断。这里同时检查 XboxComposite 类设备，
    // 否则会把真手柄误判成"没有"而错过读数。
    const auto interfaces = EnumerateHidInterfaces();
    bool xboxLike = std::any_of(
        interfaces.begin(), interfaces.end(), [](const HidInterfaceInfo& iface) {
            return iface.usagePage == kGamepadUsagePage && iface.usage == kGamepadUsage; // 标准 gamepad 集合
        });

    if (!xboxLike)
    {
        // 退一步看 PnP：有没有 XboxComposite 类设备。
        xboxLike = HasXboxClassDevice();
    }

    WgiDevice readings[kMaxWgiControllers] = {};
    const int count =
        xboxLike ? WgiReadBatteries(readings, kMaxWgiControllers)
                 : WgiReadBatteriesWait(readings, kMaxWgiControllers, kXboxShortWaitMs);
    if (count <= 0)
    {
        return;
    }

    // 同一台手柄切换模式时会同时出现两条同名记录：一条来自旧模式的快照
    // （拿不到电量），一条是真读数。先按"厂商 + 显示名"合并，**优先保留读到
    // 电量、且不是粗估的那条**，避免快照把真读数挤掉。
    struct Merged
    {
        uint16_t vendorId = 0;
        std::wstring name;
        int percent = -1;
        bool charging = false;
        bool atLeast = false;
    };

    std::vector<Merged> merged;
    for (int index = 0; index < count; ++index)
    {
        const WgiDevice& device = readings[index];
        // Steam 手柄由 Steam 协议单独读取，避免同一台出现两条。
        if (steamSeen && (device.vendorId == kValveVid ||
                          std::wstring(device.name).find(L"Steam") != std::wstring::npos))
        {
            continue;
        }

        std::wstring name = WgiDisplayName(device);

        // 容量值恰好是 1000 时，Windows 给的是占位满容量，剩余容量按 10% 一档
        // 取整（400 = 40~49%），所以这个百分比是下界，不是精确值。
        const bool atLeast = (device.fullCapacity == kPlaceholderFullCapacity);

        auto same = std::find_if(merged.begin(), merged.end(), [&](const Merged& entry) {
            return entry.vendorId == device.vendorId && entry.name == name;
        });
        if (same == merged.end())
        {
            Merged entry;
            entry.vendorId = device.vendorId;
            entry.name = std::move(name);
            entry.percent = device.percent;
            entry.charging = device.charging != 0;
            entry.atLeast = atLeast;
            merged.push_back(std::move(entry));
            continue;
        }

        // 能读到电量 > 读不到；精确值 > 下界。
        const bool better = (same->percent < 0 && device.percent >= 0) ||
                            (same->atLeast && !atLeast && device.percent >= 0);
        if (better)
        {
            same->percent = device.percent;
            same->charging = device.charging != 0;
            same->atLeast = atLeast;
        }
        else if (device.charging)
        {
            same->charging = true; // 任一帧说是充电中就是充电中
        }
    }

    // id 只按厂商 + 同厂商内序号，**不含 productId**：同一台手柄会在几种
    // USB 身份之间切换，编进 productId 会让列表里多出一条同名记录。
    std::map<uint16_t, int> vendorSequence;
    for (const auto& entry : merged)
    {
        const int sequenceIndex = vendorSequence[entry.vendorId]++;

        DeviceReading reading;
        reading.id = L"wgi:" + std::to_wstring(entry.vendorId) + L":" +
                     std::to_wstring(sequenceIndex);
        reading.name = entry.name;
        reading.percent = entry.percent; // -1 = 设备在，但拿不到可信电量
        reading.charging = entry.charging;
        reading.online = true;
        reading.atLeast = entry.atLeast;
        out.push_back(std::move(reading));
    }
}

// ---------------------------------------------------------------- Steam Controller

// 2025 款：有线 1302，接收器 1304 / 1305；2015 款：有线 1102，接收器 1142。
constexpr uint16_t kSteamWiredPid = 0x1302;
constexpr uint16_t kSteamPuckPid = 0x1304;
constexpr uint16_t kSteamPuckPidAlt = 0x1305;
constexpr uint16_t kSteamLegacyWiredPid = 0x1102;
constexpr uint16_t kSteamLegacyPuckPid = 0x1142;

// 一个接收器最多带 4 台手柄，按接口号分槽。
constexpr int kSteamPuckInterfaceFirst = 2;
constexpr int kSteamPuckInterfaceLast = 5;
constexpr uint16_t kSteamVendorUsagePage = 0xFF00;
constexpr uint16_t kSteamVendorCollectionUsage = 0x0001;
constexpr int kSteamDefaultInputLen = 65;

// 2015 款的 64 字节报文：01 00 <类型> ...，类型 0x04 是电池帧。
constexpr uint8_t kSteamLegacyReportId = 0x01;
constexpr uint8_t kSteamLegacyBatteryType = 0x04;
constexpr int kSteamLegacyLevelOffset = 14;

// 每轮 / 每槽的监听预算：0x43 约 2.5 秒一帧，槽位窗口不能短于 3 秒。
constexpr UINT kSteamOverallBudgetMs = 6000;
constexpr UINT kSteamSlotBudgetMs = 3000;
constexpr UINT kSteamReportTimeoutMs = 60;
constexpr int kSteamMaxReports = 4096; // 防病态情况下无限读取（正常约 266 Hz）
constexpr int kSteamKeepMissingPolls = 15;

// 0x43 电池帧：状态字节最高位是接收器转发标志，取低 7 位后按 SDL 的 EChargeState 解释。
constexpr uint8_t kSteamBatteryReportId = 0x43;
constexpr uint8_t kSteamChargeStateMask = 0x7F;
constexpr int kSteamChargeCharging = 2;
constexpr int kSteamChargeSourceValidate = 3;
constexpr int kSteamChargeFull = 4;
// 输入电压比电池电压高出这么多，就认为插着外部电源（状态位在 1/3 之间跳时兜底）。
constexpr int kSteamExternalPowerDeltaMv = 200;
// 0x43 帧至少要有这么多字节才谈得上读电压。
constexpr int kSteamBatteryFrameMinBytes = 15;

struct SteamTarget
{
    std::wstring path;
    std::wstring id;
    int inputLen = kSteamDefaultInputLen;
    bool legacy = false; // 2015 款
    bool wired = false;
};

bool IsSteamPuck(uint16_t pid)
{
    return pid == kSteamPuckPid || pid == kSteamPuckPidAlt;
}

// 从 HID 设备路径里取 USB 端口实例段（...&mi_02#7&38fcd40&0&0000#...），
// 用作稳定 id；同一台设备重插到同一端口时不变。
std::wstring UsbInstanceKey(const std::wstring& path)
{
    const size_t first = path.find(L'#');
    if (first == std::wstring::npos)
    {
        return path;
    }
    const size_t second = path.find(L'#', first + 1);
    if (second == std::wstring::npos)
    {
        return path;
    }
    const size_t third = path.find(L'#', second + 1);
    return path.substr(second + 1,
                       (third == std::wstring::npos ? path.size() : third) - second - 1);
}

std::vector<SteamTarget> FindSteamTargets(const std::vector<HidInterfaceInfo>& interfaces)
{
    std::vector<SteamTarget> targets;

    // 2025 款有线身份：只认 ff00:0001 这个 vendor collection。
    for (const auto& iface : interfaces)
    {
        if (iface.vid == kValveVid && iface.pid == kSteamWiredPid &&
            iface.usagePage == kSteamVendorUsagePage && iface.usage == kSteamVendorCollectionUsage)
        {
            targets.push_back(
                {iface.path,
                 L"steam:wired:" + std::to_wstring(iface.pid) + L":" + UsbInstanceKey(iface.path),
                 iface.inputLen, false, true});
        }
    }

    // 2025 款接收器：每个手柄占一个接口（2..5），同一接口上可能有多个 collection。
    // 选择顺序与 SDL 一致：ff00:0001 → 任意 vendor page → gamepad 0001:0005。
    std::map<std::pair<uint16_t, int>, std::vector<HidInterfaceInfo>> slots;
    for (const auto& iface : interfaces)
    {
        if (iface.vid == kValveVid && IsSteamPuck(iface.pid) && iface.interfaceNumber >= kSteamPuckInterfaceFirst &&
            iface.interfaceNumber <= kSteamPuckInterfaceLast)
        {
            slots[{iface.pid, iface.interfaceNumber}].push_back(iface);
        }
    }
    for (const auto& entry : slots)
    {
        const HidInterfaceInfo* pick = nullptr;
        for (const auto& iface : entry.second)
        {
            if (iface.usagePage == kSteamVendorUsagePage && iface.usage == kSteamVendorCollectionUsage)
            {
                pick = &iface;
                break;
            }
        }
        if (!pick)
        {
            for (const auto& iface : entry.second)
            {
                if (iface.usagePage >= kSteamVendorUsagePage)
                {
                    pick = &iface;
                    break;
                }
            }
        }
        if (!pick)
        {
            for (const auto& iface : entry.second)
            {
                if (iface.usagePage == kGamepadUsagePage && iface.usage == kGamepadUsage)
                {
                    pick = &iface;
                    break;
                }
            }
        }
        if (!pick)
        {
            continue;
        }
        targets.push_back({pick->path,
                           L"steam:puck:" + std::to_wstring(entry.first.first) + L":" +
                               std::to_wstring(entry.first.second) + L":" +
                               UsbInstanceKey(pick->path),
                           pick->inputLen, false, false});
    }

    // 2015 款：只被动监听 64 字节的 01 00 <类型> 报文，绝不写入。
    // 同一台设备可能暴露多个 vendor collection，选 input 报告最长的那一个。
    std::map<uint16_t, const HidInterfaceInfo*> legacy;
    for (const auto& iface : interfaces)
    {
        if (iface.vid != kValveVid || (iface.pid != kSteamLegacyWiredPid && iface.pid != kSteamLegacyPuckPid) ||
            iface.usagePage < kSteamVendorUsagePage || iface.inputLen < kSteamBatteryFrameMinBytes)
        {
            continue;
        }
        const auto it = legacy.find(iface.pid);
        if (it == legacy.end() || iface.inputLen > it->second->inputLen)
        {
            legacy[iface.pid] = &iface;
        }
    }
    for (const auto& entry : legacy)
    {
        targets.push_back({entry.second->path,
                           L"steam:legacy:" + std::to_wstring(entry.first) + L":" +
                               UsbInstanceKey(entry.second->path),
                           entry.second->inputLen, true, entry.first == kSteamLegacyWiredPid});
    }

    // 同一台手柄可能同时以"有线"和"接收器"两种身份出现在系统里（接收器还
    // 插在电脑上、手柄改插了数据线）。那是同一台设备，只保留一条：
    // 有线身份更明确（不需要靠接收器转发），优先它。
    const bool hasWired = std::any_of(targets.begin(), targets.end(),
                                      [](const SteamTarget& target) { return target.wired; });
    if (hasWired)
    {
        targets.erase(std::remove_if(targets.begin(), targets.end(),
                                     [](const SteamTarget& target) { return !target.wired; }),
                      targets.end());
    }

    return targets;
}

void ReadSteam(std::vector<DeviceReading>& out)
{
    const auto interfaces = EnumerateHidInterfaces();
    const auto targets = FindSteamTargets(interfaces);
    if (targets.empty())
    {
        return;
    }

    struct Cache
    {
        int percent = -1;
        bool charging = false;
        int misses = 0;
        ULONGLONG lastSeen = 0;
    };
    static std::map<std::wstring, Cache> s_cache;

    const ULONGLONG overallDeadline = GetTickCount64() + kSteamOverallBudgetMs;
    std::vector<std::wstring> present;

    for (const auto& target : targets)
    {
        present.push_back(target.id);
        const auto cached = s_cache.find(target.id);
        const bool known = cached != s_cache.end();

        if (GetTickCount64() >= overallDeadline)
        {
            // 本轮预算用完：已见过的槽位沿用上次读数（灰色），下一轮再读。
            if (known && cached->second.percent >= 0)
            {
                DeviceReading reading;
                reading.id = target.id;
                reading.name = target.legacy ? L"Steam Controller（2015）" : L"Steam Controller";
                reading.percent = cached->second.percent;
                reading.online = false;
                out.push_back(std::move(reading));
            }
            continue;
        }

        // 有线身份只有一个槽位，可以一直听到整轮预算用完（0x43 约 2.5 秒一帧，
        // 3 秒窗口偶尔刚好错过 → 第一次显示"电量未知"）。接收器有多槽位，
        // 每槽 3 秒即可。
        const ULONGLONG start = GetTickCount64();
        ULONGLONG slotDeadline = target.wired ? overallDeadline : start + kSteamSlotBudgetMs;
        if (slotDeadline > overallDeadline)
        {
            slotDeadline = overallDeadline;
        }

        HANDLE hid = OpenHidInterface(target.path, false);
        if (hid == INVALID_HANDLE_VALUE)
        {
            continue;
        }

        bool active = false;
        bool disconnected = false;
        bool haveBattery = false;
        int percent = -1;
        bool charging = false;
        int reports = 0; // 防止病态情况下无限读取（正常约 266 Hz）

        while (GetTickCount64() < slotDeadline)
        {
            if (++reports > kSteamMaxReports)
            {
                break;
            }
            std::vector<uint8_t> report(static_cast<size_t>(std::max(target.inputLen, kSteamDefaultInputLen)), 0);
            int bytes = 0;
            if (!HidRead(hid, report.data(), static_cast<int>(report.size()), kSteamReportTimeoutMs, &bytes) ||
                bytes < 2)
            {
                continue;
            }
            const uint8_t reportId = report[0];

            if (target.legacy)
            {
                // 64 字节报文：01 00 <type> <长度> ...
                // type 0x04 = 电池状态，偏移 12-13 为电压、14 为电量。
                if (reportId != kSteamLegacyReportId || report[1] != 0x00)
                {
                    continue;
                }
                active = true;
                if (report[2] == kSteamLegacyBatteryType && bytes >= kSteamBatteryFrameMinBytes)
                {
                    const int level = report[kSteamLegacyLevelOffset];
                    if (level <= kMaxBatteryPercent)
                    {
                        percent = level;
                        charging = false; // 2015 款电池帧不带充电状态
                        haveBattery = true;
                        break;
                    }
                }
                continue;
            }

            switch (reportId)
            {
            case kSteamBatteryReportId: // 电池状态：载荷第 0 字节充电状态、第 1 字节电量
                if (bytes >= kSteamBatteryFrameMinBytes)
                {
                    // 最高位是接收器转发标志，真正有意义的是低 7 位
                    // （实测同一台手柄交替报 0x81 / 0x83）。低 7 位按 SDL 的
                    // EChargeState 解释：1 放电、2 充电、3 电源校验、4 充满。
                    const int state = report[1] & kSteamChargeStateMask;
                    const int level = report[2];
                    // 输入电压与电池电压，用来判断"到底有没有接外部电源"。
                    // SDL 把 3（电源校验）当作 unknown，但实测插着线时状态就在
                    // 1 和 3 之间跳、且输入电压明显高于电池电压 —— 只看状态位
                    // 会永远显示"未充电"。这里用电压差兜底。
                    const int batteryMv = report[3] | (report[4] << 8);
                    const int inputMv = report[7] | (report[8] << 8);
                    const bool externalPower = inputMv > batteryMv + kSteamExternalPowerDeltaMv;

                    if (level <= kMaxBatteryPercent)
                    {
                        percent = level;
                        charging = (state == kSteamChargeCharging || state == kSteamChargeFull ||
                                    state == kSteamChargeSourceValidate || externalPower);
                        haveBattery = true;
                        active = true;
                    }
                }
                break;
            case 0x46: // 接收器无线状态
            case 0x79:
                if (bytes >= 2)
                {
                    if (report[1] == 1)
                    {
                        disconnected = true;
                    }
                    else if (report[1] == 2)
                    {
                        active = true;
                    }
                }
                break;
            case 0x42: // 手柄状态帧：只用来确认这个槽位上有手柄
            case 0x45:
            case 0x47:
                active = true;
                break;
            default:
                break;
            }

            if (disconnected || haveBattery)
            {
                break;
            }
            // 先看到状态帧、说明这个槽位上有醒着的手柄，再把窗口延长到 3 秒
            // 等电池帧（0x43 约 2.5 秒一帧）。没动静的槽位不会被延长。
            if (active)
            {
                const ULONGLONG extended = start + kSteamSlotBudgetMs;
                if (extended > slotDeadline)
                {
                    slotDeadline = extended > overallDeadline ? overallDeadline : extended;
                }
            }
        }
        CloseHandle(hid);

        if (disconnected)
        {
            s_cache.erase(target.id);
            continue;
        }

        const std::wstring name = target.legacy ? L"Steam Controller（2015）" : L"Steam Controller";
        if (haveBattery)
        {
            Cache& entry = s_cache[target.id];
            entry.percent = percent;
            entry.charging = charging;
            entry.misses = 0;
            entry.lastSeen = GetTickCount64();

            DeviceReading reading;
            reading.id = target.id;
            reading.name = name;
            reading.percent = percent;
            reading.charging = charging;
            reading.online = true;
            reading.wired = target.wired;
            out.push_back(std::move(reading));
        }
        else if (active)
        {
            Cache& entry = s_cache[target.id];
            entry.misses = 0;
            entry.lastSeen = GetTickCount64();

            DeviceReading reading;
            reading.id = target.id;
            reading.name = name;
            reading.percent = entry.percent;
            reading.charging = entry.charging;
            reading.online = true;
            reading.wired = target.wired;
            out.push_back(std::move(reading));
        }
        else if (known)
        {
            Cache& entry = cached->second;
            if (++entry.misses <= kSteamKeepMissingPolls)
            {
                // 接收器还在、手柄暂时没动静：沿用上次读数并标为休眠（灰色）。
                DeviceReading reading;
                reading.id = target.id;
                reading.name = name;
                reading.percent = entry.percent;
                reading.charging = false;
                reading.online = false;
                out.push_back(std::move(reading));
            }
            else
            {
                s_cache.erase(cached);
            }
        }
    }

    // 接收器 / 手柄已经拔掉：清掉缓存，免得下次插回时先显示旧值。
    for (auto it = s_cache.begin(); it != s_cache.end();)
    {
        if (std::find(present.begin(), present.end(), it->first) == present.end())
        {
            it = s_cache.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

// ---------------------------------------------------------------- XInput 兜底（Xbox 协议手柄）

// XInput 的槽位固定 4 个；电池只有空 / 低 / 中 / 满四档。
constexpr DWORD kXInputSlots = 4;
constexpr BYTE kMaxXInputLevel = 3;
constexpr BYTE kXInputBatteryAlkaline = 2; // BATTERY_TYPE_ALKALINE
constexpr BYTE kXInputBatteryNiMh = 3;     // BATTERY_TYPE_NIMH
// 档位 → 百分比（XInput 的 BATTERY_LEVEL_* 没有更细的值）。
constexpr int kXInputLevelPercent[] = {5, 20, 55, 100};
constexpr size_t kDiagnosticTextChars = 256;

struct XInputBatteryInformation
{
    BYTE type;
    BYTE level;
};

// XInput 电池查询的动态加载（xinput1_4 → xinput1_3）。
// ReadXInput 与 --dump 诊断共用，避免两处各写一遍加载逻辑。
class XInputApi
{
public:
    XInputApi() = default;
    XInputApi(const XInputApi&) = delete;
    XInputApi& operator=(const XInputApi&) = delete;

    ~XInputApi()
    {
        if (module_)
        {
            FreeLibrary(module_);
        }
    }

    bool Load()
    {
        module_ = LoadLibraryW(L"xinput1_4.dll");
        if (!module_)
        {
            module_ = LoadLibraryW(L"xinput1_3.dll");
        }
        if (!module_)
        {
            return false;
        }
        getBattery_ = reinterpret_cast<GetBatteryFn>(
            GetProcAddress(module_, "XInputGetBatteryInformation"));
        return getBattery_ != nullptr;
    }

    // 查询某个槽位的电池信息；槽位没有手柄 / 查询失败都返回 false。
    bool Query(DWORD slot, XInputBatteryInformation& info) const
    {
        info = {};
        return getBattery_ != nullptr &&
               getBattery_(slot, 0 /* BATTERY_DEVTYPE_GAMEPAD */, &info) == ERROR_SUCCESS;
    }

private:
    using GetBatteryFn = DWORD(WINAPI*)(DWORD, BYTE, XInputBatteryInformation*);

    HMODULE module_ = nullptr;
    GetBatteryFn getBattery_ = nullptr;
};

// WGI 也拿不到电池报告时的最后兜底：XInput 只有四档
// （空 / 低 / 中 / 满），因此标记为近似值。
void ReadXInput(std::vector<DeviceReading>& out)
{
    XInputApi api;
    if (!api.Load())
    {
        return;
    }

    for (DWORD slot = 0; slot < kXInputSlots; ++slot)
    {
        XInputBatteryInformation info;
        if (!api.Query(slot, info))
        {
            continue;
        }
        // 只有无线手柄（碱性 / NiMH）才有档位；有线手柄读不到电量。
        if ((info.type != kXInputBatteryAlkaline && info.type != kXInputBatteryNiMh) ||
            info.level > kMaxXInputLevel)
        {
            continue;
        }

        DeviceReading reading;
        reading.id = L"xinput:" + std::to_wstring(slot);
        reading.name = L"Xbox 无线手柄";
        reading.percent = kXInputLevelPercent[info.level];
        reading.charging = false;
        reading.online = true;
        reading.approximate = true;
        out.push_back(std::move(reading));
    }
}
} // namespace

std::vector<std::wstring> DumpXInputBattery()
{
    std::vector<std::wstring> lines;

    XInputApi api;
    if (!api.Load())
    {
        return lines;
    }

    for (DWORD slot = 0; slot < kXInputSlots; ++slot)
    {
        XInputBatteryInformation info;
        if (!api.Query(slot, info))
        {
            continue;
        }
        wchar_t line[kDiagnosticTextChars];
        swprintf(line, kDiagnosticTextChars, L"xinput slot=%u type=%u level=%u", static_cast<unsigned>(slot),
                 static_cast<unsigned>(info.type), static_cast<unsigned>(info.level));
        lines.push_back(line);
    }

    return lines;
}

std::vector<DeviceReading> ReadAllDevices()
{
    std::vector<DeviceReading> devices;
    ReadLogitech(devices);
    ReadAtk(devices);
    ReadSteam(devices);

    const auto hasIdPrefix = [&devices](const wchar_t* prefix) {
        return std::any_of(devices.begin(), devices.end(), [prefix](const DeviceReading& device) {
            return device.id.rfind(prefix, 0) == 0;
        });
    };
    const bool steamSeen = hasIdPrefix(L"steam:");

    ReadWindowsGamingInput(devices, steamSeen);

    // WGI 的百分比是精确值，有时就不再需要 XInput 的四档兜底；
    // WGI 不可用（旧系统 / 手柄不给电池报告）时仍保留 XInput。
    if (!hasIdPrefix(L"wgi:"))
    {
        ReadXInput(devices);
    }
    return devices;
}
