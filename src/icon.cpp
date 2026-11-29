#include "icon.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <vector>

namespace
{
constexpr uint32_t kOutline = 0xFFB4B4B4;
constexpr uint32_t kBody = 0xFF2A2A2A;
constexpr uint32_t kOffline = 0xFF8A8A8A;
constexpr uint32_t kGreen = 0xFF4CAF50;
constexpr uint32_t kAmber = 0xFFFFC107;
constexpr uint32_t kRed = 0xFFF44336;
constexpr uint32_t kCharging = 0xFF29B6F6;

struct Canvas
{
    int width = 0;
    int height = 0;
    std::vector<uint32_t> pixels;

    Canvas(int w, int h) : width(w), height(h), pixels(static_cast<size_t>(w) * h, 0) {}

    void Fill(int x0, int y0, int x1, int y1, uint32_t color)
    {
        x0 = std::max(0, x0);
        y0 = std::max(0, y0);
        x1 = std::min(width, x1);
        y1 = std::min(height, y1);
        for (int y = y0; y < y1; ++y)
        {
            for (int x = x0; x < x1; ++x)
            {
                pixels[static_cast<size_t>(y) * width + x] = color;
            }
        }
    }
};

uint32_t FillColorFor(const DeviceReading* device)
{
    if (!device || !device->online || device->percent < 0)
    {
        return kOffline;
    }
    if (device->charging)
    {
        return kCharging;
    }
    if (device->percent < 20)
    {
        return kRed;
    }
    if (device->percent < 50)
    {
        return kAmber;
    }
    return kGreen;
}

// 在 16x16 的设计坐标里画一条电量条，scale 负责放大到实际图标尺寸。
void DrawBatteryRow(Canvas& canvas, float scale, int topUnit, const DeviceReading* device)
{
    const auto S = [scale](float value) { return static_cast<int>(std::lround(value * scale)); };

    const int left = S(1.0f);
    const int right = S(13.0f);
    const int top = S(static_cast<float>(topUnit));
    const int bottom = S(static_cast<float>(topUnit + 6));
    const int border = std::max(1, static_cast<int>(std::lround(scale)));

    uint32_t fill = FillColorFor(device);
    int percent = (device && device->online && device->percent >= 0) ? device->percent : 0;
    percent = std::clamp(percent, 0, 100);

    // 正极触点
    canvas.Fill(right, top + border * 2, right + border * 2, bottom - border * 2, kOutline);
    // 壳体
    canvas.Fill(left, top, right, bottom, kOutline);
    // 内部底色
    canvas.Fill(left + border, top + border, right - border, bottom - border, kBody);

    const int innerLeft = left + border;
    const int innerRight = right - border;
    const int innerWidth = innerRight - innerLeft;
    int fillWidth = static_cast<int>(std::lround(innerWidth * (percent / 100.0)));
    if (percent > 0 && fillWidth < border)
    {
        fillWidth = border;
    }
    canvas.Fill(innerLeft, top + border, innerLeft + fillWidth, bottom - border, fill);
}

Canvas Render(int size, const std::vector<DeviceReading>& devices, uint32_t background)
{
    Canvas canvas(size, size);
    if ((background >> 24) != 0)
    {
        canvas.Fill(0, 0, size, size, background);
    }

    const float scale = static_cast<float>(size) / 16.0f;
    const DeviceReading* first = devices.size() > 0 ? &devices[0] : nullptr;
    const DeviceReading* second = devices.size() > 1 ? &devices[1] : nullptr;
    DrawBatteryRow(canvas, scale, 1, first);
    DrawBatteryRow(canvas, scale, 9, second);
    return canvas;
}

HICON MakeIcon(const Canvas& canvas)
{
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = canvas.width;
    bmi.bmiHeader.biHeight = -canvas.height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!color || !bits)
    {
        return nullptr;
    }
    std::memcpy(bits, canvas.pixels.data(), canvas.pixels.size() * sizeof(uint32_t));

    const int maskStride = ((canvas.width + 15) / 16) * 2;
    std::vector<BYTE> mask(static_cast<size_t>(maskStride) * canvas.height, 0);
    HBITMAP maskBitmap = CreateBitmap(canvas.width, canvas.height, 1, 1, mask.data());

    ICONINFO info = {};
    info.fIcon = TRUE;
    info.hbmColor = color;
    info.hbmMask = maskBitmap;
    HICON icon = CreateIconIndirect(&info);

    DeleteObject(color);
    DeleteObject(maskBitmap);
    return icon;
}
} // namespace

HICON CreateBatteryTrayIcon(const std::vector<DeviceReading>& devices)
{
    int size = GetSystemMetrics(SM_CXSMICON);
    if (size <= 0)
    {
        size = 16;
    }
    return MakeIcon(Render(size, devices, 0));
}

bool SaveIconPreview(const std::wstring& path, const std::vector<DeviceReading>& devices)
{
    constexpr int kSize = 64;
    const Canvas canvas = Render(kSize, devices, 0xFF202020);

    const int stride = ((kSize * 3 + 3) / 4) * 4;
    BITMAPFILEHEADER fileHeader = {};
    BITMAPINFOHEADER infoHeader = {};
    fileHeader.bfType = 0x4D42;
    fileHeader.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    fileHeader.bfSize = fileHeader.bfOffBits + static_cast<DWORD>(stride) * kSize;

    infoHeader.biSize = sizeof(BITMAPINFOHEADER);
    infoHeader.biWidth = kSize;
    infoHeader.biHeight = -kSize; // 自上而下
    infoHeader.biPlanes = 1;
    infoHeader.biBitCount = 24;
    infoHeader.biCompression = BI_RGB;
    infoHeader.biSizeImage = static_cast<DWORD>(stride) * kSize;

    FILE* file = _wfopen(path.c_str(), L"wb");
    if (!file)
    {
        return false;
    }
    bool ok = fwrite(&fileHeader, sizeof(fileHeader), 1, file) == 1 &&
              fwrite(&infoHeader, sizeof(infoHeader), 1, file) == 1;

    std::vector<char> row(static_cast<size_t>(stride), 0);
    for (int y = 0; y < kSize && ok; ++y)
    {
        for (int x = 0; x < kSize; ++x)
        {
            const uint32_t color = canvas.pixels[static_cast<size_t>(y) * kSize + x];
            row[x * 3 + 0] = static_cast<char>((color >> 0) & 0xFF);
            row[x * 3 + 1] = static_cast<char>((color >> 8) & 0xFF);
            row[x * 3 + 2] = static_cast<char>((color >> 16) & 0xFF);
        }
        ok = fwrite(row.data(), row.size(), 1, file) == 1;
    }
    fclose(file);
    return ok;
}

