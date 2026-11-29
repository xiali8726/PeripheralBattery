#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>
#include <vector>

#include "providers.h"

// 生成托盘图标：两条电量条，第一条鼠标、第二条键盘；离线/未知显示灰色空条。
HICON CreateBatteryTrayIcon(const std::vector<DeviceReading>& devices);

// 诊断用：把 64x64 图标效果存成 24 位 BMP（便于截图检查绘制结果）。
bool SaveIconPreview(const std::wstring& path, const std::vector<DeviceReading>& devices);
