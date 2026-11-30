#pragma once
#include <string>
#include <vector>

struct DeviceReading
{
    std::wstring id;    // 稳定标识，用于跨轮次合并（离线时保留名称）
    std::wstring name;  // 显示名
    int percent = -1;   // -1 表示未知
    bool charging = false;
    bool online = false;
    bool approximate = false; // 电量是粗估（XInput 四档），不是精确百分比
    bool atLeast = false;     // 百分比是下界：Windows 按 10% 一档给（40 = 40~49%）
    bool wired = false;       // 通过数据线直连（而非接收器 / 蓝牙）
    int missingPolls = 0; // 连续多少轮没读到（0 表示本轮在线）
};

// 同步读取当前所有支持的外设；失败/休眠的设备不会出现在结果里。
std::vector<DeviceReading> ReadAllDevices();

// 诊断用：XInput 电池的原始字段（槽位 / 电池类型 / 档位字节），
// 用于判断某些手柄是否在 XInput 通道上给了比 WGI 更细的电量。
std::vector<std::wstring> DumpXInputBattery();
