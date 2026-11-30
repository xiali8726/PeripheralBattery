#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

// 一个 HID 接口（对应一个 collection），只保留定位和报告长度信息。
struct HidInterfaceInfo
{
    std::wstring path;
    uint16_t vid = 0;
    uint16_t pid = 0;
    uint16_t usagePage = 0;
    uint16_t usage = 0;
    int inputLen = 0;    // 含 Report ID 字节
    int outputLen = 0;   // 含 Report ID 字节
    int featureLen = 0;  // 含 Report ID 字节
    int interfaceNumber = -1;
};

std::vector<HidInterfaceInfo> EnumerateHidInterfaces();

// 打开接口（overlapped I/O）。只读设备可传 writeAccess=false。
// 失败返回 INVALID_HANDLE_VALUE。
HANDLE OpenHidInterface(const std::wstring& path, bool writeAccess = true);

// 读取接口的产品名（HidD_GetProductString）。失败返回空串。
std::wstring HidProductString(const std::wstring& path);

bool HidWrite(HANDLE hid, const void* data, int len, int timeoutMs = 300);
bool HidRead(HANDLE hid, void* data, int len, int timeoutMs, int* bytesRead = nullptr);

// 丢弃接口里积压的输入报告，避免读到上一次查询的残留响应。
void HidDrain(HANDLE hid, int reportLen);
