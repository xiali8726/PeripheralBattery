#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>
#include <vector>

#include "providers.h"

// 托盘图标上最多画几台设备（外环/第一行开始，电量最低的优先）。
// 菜单标题与悬停提示也引用这个数，改它三处一起变。
constexpr int kMaxIconDevices = 3;

// 托盘图标样式，可在菜单里切换并持久化。
enum class TrayIconStyle
{
    Rings = 0, // 同心圆环：外环=电量最低，依次向内
    Bars = 1,  // 胶囊条：无边框、无底色的圆头实心条，长度即电量
};

// 按电量从低到高排序（未知电量排在最后），同名时按名称稳定排序。
std::vector<DeviceReading> SortDevicesByBattery(const std::vector<DeviceReading>& devices);

// 托盘图标只画电量最低的 kMaxIconDevices 台设备；返回排序后的这一小组。
std::vector<DeviceReading> SelectTrayDevices(const std::vector<DeviceReading>& devices);

// 生成托盘图标（内部会先取电量最低的 kMaxIconDevices 台）。
// 离线/未知显示灰色（环样式）或不画填充（条样式）。返回的 HICON 由调用方 DestroyIcon。
HICON CreateBatteryTrayIcon(const std::vector<DeviceReading>& devices, TrayIconStyle style);

// 诊断用：把图标效果存成 24 位 BMP（便于截图检查绘制结果）。
bool SaveIconPreview(const std::wstring& path, const std::vector<DeviceReading>& devices,
                     TrayIconStyle style);
