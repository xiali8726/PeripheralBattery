#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>
#include <vector>

#include "providers.h"

// 托盘图标样式，可在菜单里切换并持久化。
enum class TrayIconStyle
{
    Rings = 0, // 同心圆环：外环=第1台，中环=第2台，内环=第3台
    Bars = 1,  // 简化进度条：纯白描边+纯白填充，无电池正极凸起
};

// 生成托盘图标，最多显示 3 个设备。
// 离线/未知显示灰色（环样式）或不画填充（条样式）。返回的 HICON 由调用方 DestroyIcon。
HICON CreateBatteryTrayIcon(const std::vector<DeviceReading>& devices, TrayIconStyle style);

// 诊断用：把图标效果存成 24 位 BMP（便于截图检查绘制结果）。
bool SaveIconPreview(const std::wstring& path, const std::vector<DeviceReading>& devices,
                     TrayIconStyle style);
