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
    int percent;   // -1 表示没读到
    int charging;  // 1 = 正在充电
    wchar_t name[128];
} WgiDevice;

// 读取当前所有"无线且能给出电池报告"的手柄。返回写入 out 的条数（0 表示没有）。
// 内部自行加载 combase.dll 并初始化 WinRT，失败时静默返回 0。
int WgiReadBatteries(WgiDevice* out, int maxCount);

#ifdef __cplusplus
}
#endif