#include "service.h"

#include <memory>

void BatteryService::Start(HWND notifyWindow)
{
    window_ = notifyWindow;
    thread_ = std::thread(&BatteryService::Loop, this);
}

void BatteryService::Refresh()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_ = true;
    }
    cv_.notify_one();
}

void BatteryService::Stop()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    cv_.notify_one();
    if (thread_.joinable())
    {
        thread_.join();
    }
}

void BatteryService::Loop()
{
    for (;;)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return stop_ || pending_; });
        if (stop_)
        {
            return;
        }
        pending_ = false;
        lock.unlock();

        auto readings = std::make_unique<std::vector<DeviceReading>>(ReadAllDevices());
        if (window_)
        {
            PostMessageW(window_, WM_APP_READINGS, 0,
                         reinterpret_cast<LPARAM>(readings.release()));
        }
    }
}
