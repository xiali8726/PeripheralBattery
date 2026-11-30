#pragma once

#include <wchar.h>

// Windows.Gaming.Input 电量读取（Xbox 协议 / GameSir Nexus 系列手柄）。
// 该实现用 C 编译：MinGW 的 WinRT ABI 头在 C++ 模式下有 IReference 重复定义问题。

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WgiDevice
{
    unsigned short vendorId;
    unsigned short productId;
    int percent;       // -1 表示设备在、但拿不到可信电量
    int charging;      // 1 = 正在充电
    int fullCapacity;  // 满电容量（mWh）；Windows 常用 1000 作占位，此时百分比是粗粒度
    wchar_t name[128];
} WgiDevice;

// 读取当前能给出电池报告的手柄。返回写入 out 的条数（0 表示没有）。
// 内部自行加载 combase.dll 并初始化 WinRT，失败时静默返回 0。
//
// waitMs：等待手柄列表填充的最长时间。WinRT 的列表是异步填充的，刚调用时
// 常常是空的，需要等几百毫秒到几秒。没有 Xbox 类设备在场时应传一个小值
// （如 300），避免每次轮询都白等。
int WgiReadBatteries(WgiDevice* out, int maxCount);
int WgiReadBatteriesWait(WgiDevice* out, int maxCount, int waitMs);

#ifdef __cplusplus
}
#endif