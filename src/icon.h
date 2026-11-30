#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>
#include <vector>

#include "providers.h"

// 生成托盘图标：同心圆环显示最多 3 个设备电量。
// 外环 = 第 1 个设备，中环 = 第 2 个，内环 = 第 3 个；不足则只用需要的环。
// 离线/未知显示灰色（不画填充）。返回的 HICON 由调用方 DestroyIcon。
HICON CreateBatteryTrayIcon(const std::vector<DeviceReading>& devices);

// 诊断用：把图标效果存成 24 位 BMP（便于截图检查绘制结果）。
bool SaveIconPreview(const std::wstring& path, const std::vector<DeviceReading>& devices);
