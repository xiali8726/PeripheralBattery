#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "providers.h"

constexpr UINT WM_APP_READINGS = WM_APP + 2;

// 单后台线程轮询：UI 线程只负责画图标，HID 读写（有手柄时最长约 7s）不会卡住消息循环。
class BatteryService
{
public:
    void Start(HWND notifyWindow);
    void Refresh();
    void Stop();

private:
    void Loop();

    HWND window_ = nullptr;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool pending_ = false;
    bool stop_ = false;
};
