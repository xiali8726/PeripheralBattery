#include "icon.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
// 托盘图标在 16x16 下非常小：三环必须保留“暗轨道”，否则三段弧会连成螺纹。
constexpr uint32_t kGreen = 0xFF4CAF50;
constexpr uint32_t kAmber = 0xFFFFC107;
constexpr uint32_t kRed = 0xFFF44336;
constexpr uint32_t kCharging = 0xFF29B6F6;
constexpr uint32_t kOffline = 0xFF8A8A8A;

// 未填充部分的暗轨道（半透明，压深色任务栏背景）
constexpr uint32_t kTrack = 0x662E2E2E;

// 进度条样式统一用白色：内外一致，不随电量变色。
constexpr uint32_t kBarWhite = 0xFFFFFFFF;

constexpr int kMaxRings = 3;
constexpr int kSuperSample = 4; // 4x 超采样后盒式降采样，得到抗锯齿

struct Image
{
    int width = 0;
    int height = 0;
    std::vector<uint32_t> pixels; // 0xAARRGGBB

    Image(int w, int h) : width(w), height(h), pixels(static_cast<size_t>(w) * h, 0) {}

    static uint32_t Pack(int a, int r, int g, int b)
    {
        return (static_cast<uint32_t>(std::clamp(a, 0, 255)) << 24) |
               (static_cast<uint32_t>(std::clamp(r, 0, 255)) << 16) |
               (static_cast<uint32_t>(std::clamp(g, 0, 255)) << 8) |
               static_cast<uint32_t>(std::clamp(b, 0, 255));
    }

    // 源覆盖混合（非预乘 alpha）
    void Blend(int x, int y, uint32_t color)
    {
        if (x < 0 || y < 0 || x >= width || y >= height)
        {
            return;
        }
        const int sourceAlpha = (color >> 24) & 0xFF;
        if (sourceAlpha == 0)
        {
            return;
        }

        uint32_t& destination = pixels[static_cast<size_t>(y) * width + x];
        const int destAlpha = (destination >> 24) & 0xFF;

        const int sr = (color >> 16) & 0xFF;
        const int sg = (color >> 8) & 0xFF;
        const int sb = color & 0xFF;
        const int dr = (destination >> 16) & 0xFF;
        const int dg = (destination >> 8) & 0xFF;
        const int db = destination & 0xFF;

        const int outAlpha = sourceAlpha + destAlpha * (255 - sourceAlpha) / 255;
        if (outAlpha == 0)
        {
            destination = 0;
            return;
        }
        destination = Pack(outAlpha,
                           (sr * sourceAlpha + dr * destAlpha * (255 - sourceAlpha) / 255) / outAlpha,
                           (sg * sourceAlpha + dg * destAlpha * (255 - sourceAlpha) / 255) / outAlpha,
                           (sb * sourceAlpha + db * destAlpha * (255 - sourceAlpha) / 255) / outAlpha);
    }
};

uint32_t FillColorFor(const DeviceReading& device)
{
    if (!device.online || device.percent < 0)
    {
        return kOffline;
    }
    if (device.charging)
    {
        return kCharging;
    }
    if (device.percent < 20)
    {
        return kRed;
    }
    if (device.percent < 50)
    {
        return kAmber;
    }
    return kGreen;
}

struct RingSpec
{
    float outerRadius;
    float innerRadius;
};

// 三环 / 两环 / 单环三种几何，均基于 16x16 设计坐标。
// 三环：环宽约 2.2 / 1.8 / 1.8，间隙 0.6 / 0.6。
RingSpec RingGeometry(int count, int index)
{
    if (count >= 3)
    {
        static const RingSpec kThree[kMaxRings] = {
            {7.7f, 5.5f},
            {4.9f, 3.1f},
            {2.5f, 0.7f},
        };
        return kThree[std::clamp(index, 0, kMaxRings - 1)];
    }
    if (count == 2)
    {
        static const RingSpec kTwo[2] = {
            {7.7f, 4.9f},
            {4.1f, 1.3f},
        };
        return kTwo[std::clamp(index, 0, 1)];
    }
    // 单环：粗一点，填满图标
    static const RingSpec kOne[1] = {{7.7f, 2.6f}};
    return kOne[0];
}

// 画一环：从 12 点方向顺时针填充；未填充部分画暗轨道。
void DrawRing(Image& image, float centerX, float centerY, const RingSpec& geometry, uint32_t fill,
              float percent)
{
    const int left = static_cast<int>(std::floor(centerX - geometry.outerRadius - 1.0f));
    const int right = static_cast<int>(std::ceil(centerX + geometry.outerRadius + 1.0f));
    const int top = static_cast<int>(std::floor(centerY - geometry.outerRadius - 1.0f));
    const int bottom = static_cast<int>(std::ceil(centerY + geometry.outerRadius + 1.0f));

    for (int y = top; y <= bottom; ++y)
    {
        for (int x = left; x <= right; ++x)
        {
            const float dx = (static_cast<float>(x) + 0.5f) - centerX;
            const float dy = (static_cast<float>(y) + 0.5f) - centerY;
            const float distance = std::sqrt(dx * dx + dy * dy);

            // 环带内外各留 1px 软边，交给超采样的平均来抗锯齿
            const float coverage =
                std::min(std::min(distance - geometry.innerRadius, geometry.outerRadius - distance), 1.0f);
            if (coverage <= 0.0f)
            {
                continue;
            }

            // 角度：12 点方向为 0，顺时针归一化到 [0,1)
            float angle = std::atan2(dx, -dy) / 6.28318530718f;
            if (angle < 0.0f)
            {
                angle += 1.0f;
            }

            const uint32_t color = (angle <= percent) ? fill : kTrack;
            const int baseAlpha = (color >> 24) & 0xFF;
            const int alpha = static_cast<int>(static_cast<float>(baseAlpha) * std::min(coverage, 1.0f));
            image.Blend(x, y, (color & 0x00FFFFFFu) | (static_cast<uint32_t>(alpha) << 24));
        }
    }
}

Image Downsample(const Image& source, int size, int factor)
{
    Image output(size, size);
    for (int y = 0; y < size; ++y)
    {
        for (int x = 0; x < size; ++x)
        {
            int alphaSum = 0;
            int redSum = 0;
            int greenSum = 0;
            int blueSum = 0;
            for (int dy = 0; dy < factor; ++dy)
            {
                for (int dx = 0; dx < factor; ++dx)
                {
                    const uint32_t pixel =
                        source.pixels[static_cast<size_t>(y * factor + dy) * source.width +
                                      (x * factor + dx)];
                    const int alpha = (pixel >> 24) & 0xFF;
                    alphaSum += alpha;
                    redSum += ((pixel >> 16) & 0xFF) * alpha;
                    greenSum += ((pixel >> 8) & 0xFF) * alpha;
                    blueSum += (pixel & 0xFF) * alpha;
                }
            }

            const int samples = factor * factor;
            const int alpha = alphaSum / samples;
            if (alpha == 0)
            {
                continue;
            }
            output.pixels[static_cast<size_t>(y) * size + x] =
                Image::Pack(alpha,
                            alphaSum ? redSum / alphaSum : 0,
                            alphaSum ? greenSum / alphaSum : 0,
                            alphaSum ? blueSum / alphaSum : 0);
        }
    }
    return output;
}

// 进度条样式：统一白色，去掉电池式正极凸起。
// 描边与已填充部分都是纯白；未填充的内腔用半透明白，
// 这样既能表达百分比，又保持"内外统一白色"的观感。
void DrawBar(Image& image, float left, float top, float right, float bottom, float percent,
             uint32_t color)
{
    // 描边宽度：16 单位坐标下约 1px，缩放到实际尺寸后再取整
    const float stroke = std::max(1.0f, (right - left) / 11.0f);

    const int x0 = static_cast<int>(std::floor(left - 1.0f));
    const int x1 = static_cast<int>(std::ceil(right + 1.0f));
    const int y0 = static_cast<int>(std::floor(top - 1.0f));
    const int y1 = static_cast<int>(std::ceil(bottom + 1.0f));

    const float innerLeft = left + stroke;
    const float innerRight = right - stroke;
    const float innerTop = top + stroke;
    const float innerBottom = bottom - stroke;
    const float fillRight = innerLeft + (innerRight - innerLeft) * std::clamp(percent, 0.0f, 1.0f);

    const int baseAlpha = (color >> 24) & 0xFF;
    const int dimAlpha = baseAlpha * 55 / 100; // 未填充内腔：约 55% 不透明度

    for (int y = y0; y <= y1; ++y)
    {
        for (int x = x0; x <= x1; ++x)
        {
            const float px = static_cast<float>(x) + 0.5f;
            const float py = static_cast<float>(y) + 0.5f;

            // 框体覆盖：外缘软边 1px，交给超采样平均
            const float outerCoverage =
                std::min(std::min(px - left, right - px), std::min(py - top, bottom - py)) + 0.5f;

            // 内腔覆盖（用于挖空与底部）
            const float innerCoverage =
                std::min(std::min(px - innerLeft, innerRight - px),
                         std::min(py - innerTop, innerBottom - py)) + 0.5f;

            // 描边 = 外框 - 内腔
            const float borderCoverage =
                std::min(std::max(outerCoverage, 0.0f), 1.0f) -
                std::min(std::max(innerCoverage, 0.0f), 1.0f);

            // 内腔在填充宽度以内 = 实心
            const float inner = std::min(std::max(innerCoverage, 0.0f), 1.0f);
            const float filledCoverage = inner * std::min(std::max(fillRight - px + 0.5f, 0.0f), 1.0f);
            const float emptyCoverage = inner - filledCoverage;

            const float solidCoverage = std::max(borderCoverage, filledCoverage);
            if (solidCoverage > 0.0f)
            {
                const int alpha =
                    static_cast<int>(static_cast<float>(baseAlpha) * std::min(solidCoverage, 1.0f));
                image.Blend(x, y, (color & 0x00FFFFFFu) | (static_cast<uint32_t>(alpha) << 24));
            }
            if (emptyCoverage > 0.0f)
            {
                const int alpha =
                    static_cast<int>(static_cast<float>(dimAlpha) * std::min(emptyCoverage, 1.0f));
                image.Blend(x, y, (color & 0x00FFFFFFu) | (static_cast<uint32_t>(alpha) << 24));
            }
        }
    }
}

Image RenderBars(int size, const std::vector<DeviceReading>& devices)
{
    Image big(size * kSuperSample, size * kSuperSample);
    const float scale = static_cast<float>(size * kSuperSample) / 16.0f;

    const int count = std::min<int>(static_cast<int>(devices.size()), kMaxRings);
    if (count <= 0)
    {
        return Downsample(big, size, kSuperSample);
    }

    // 竖向排布：上 5 单位是第 1 台，下 5 单位是第 2 台，第 3 台再往下；
    // 三个时压缩到 4 单位高，仍留出 1 单位间隙。
    const float gap = (count >= 3) ? 1.0f : 2.0f;
    const float height = (16.0f - gap * (count - 1)) / static_cast<float>(count);
    const float left = 1.0f;
    const float right = 15.0f;

    for (int index = 0; index < count; ++index)
    {
        const DeviceReading& device = devices[index];
        const float top = index * (height + gap);
        const float bottom = top + height;

        const float percent =
            (device.online && device.percent >= 0) ? std::clamp(device.percent, 0, 100) / 100.0f : 0.0f;
        DrawBar(big, left * scale, top * scale, right * scale, bottom * scale, percent,
                kBarWhite);
    }

    return Downsample(big, size, kSuperSample);
}

Image Render(int size, const std::vector<DeviceReading>& devices, TrayIconStyle style)
{
    if (style == TrayIconStyle::Bars)
    {
        return RenderBars(size, devices);
    }

    Image big(size * kSuperSample, size * kSuperSample);
    const float scale = static_cast<float>(size * kSuperSample) / 16.0f;
    const float center = static_cast<float>(size * kSuperSample) / 2.0f;

    const int count = std::min<int>(static_cast<int>(devices.size()), kMaxRings);
    for (int index = 0; index < count; ++index)
    {
        const DeviceReading& device = devices[index];
        RingSpec geometry = RingGeometry(count, index);
        geometry.outerRadius *= scale;
        geometry.innerRadius *= scale;

        const float percent =
            (device.online && device.percent >= 0) ? std::clamp(device.percent, 0, 100) / 100.0f : 0.0f;
        DrawRing(big, center, center, geometry, FillColorFor(device), percent);
    }

    return Downsample(big, size, kSuperSample);
}

HICON MakeIcon(const Image& image)
{
    if (image.width <= 0 || image.height <= 0)
    {
        return nullptr;
    }

    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = image.width;
    info.bmiHeader.biHeight = -image.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!color || !bits)
    {
        return nullptr;
    }
    std::memcpy(bits, image.pixels.data(), image.pixels.size() * sizeof(uint32_t));

    const int maskStride = ((image.width + 15) / 16) * 2;
    std::vector<BYTE> mask(static_cast<size_t>(maskStride) * image.height, 0);
    HBITMAP maskBitmap = CreateBitmap(image.width, image.height, 1, 1, mask.data());

    ICONINFO iconInfo = {};
    iconInfo.fIcon = TRUE;
    iconInfo.hbmColor = color;
    iconInfo.hbmMask = maskBitmap;
    HICON icon = CreateIconIndirect(&iconInfo);

    DeleteObject(color);
    DeleteObject(maskBitmap);
    return icon;
}
} // namespace

HICON CreateBatteryTrayIcon(const std::vector<DeviceReading>& devices, TrayIconStyle style)
{
    int size = GetSystemMetrics(SM_CXSMICON);
    if (size <= 0)
    {
        size = 16;
    }
    return MakeIcon(Render(size, devices, style));
}

bool SaveIconPreview(const std::wstring& path, const std::vector<DeviceReading>& devices,
                     TrayIconStyle style)
{
    constexpr int kSize = 64;
    const Image image = Render(kSize, devices, style);

    const int stride = ((kSize * 3 + 3) / 4) * 4;
    BITMAPFILEHEADER fileHeader = {};
    BITMAPINFOHEADER infoHeader = {};
    fileHeader.bfType = 0x4D42;
    fileHeader.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    fileHeader.bfSize = fileHeader.bfOffBits + static_cast<DWORD>(stride) * kSize;

    infoHeader.biSize = sizeof(BITMAPINFOHEADER);
    infoHeader.biWidth = kSize;
    infoHeader.biHeight = -kSize;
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

    // 预览背景用深色，模拟任务栏观感
    constexpr int kBackgroundRed = 32;
    constexpr int kBackgroundGreen = 32;
    constexpr int kBackgroundBlue = 32;

    std::vector<char> row(static_cast<size_t>(stride), 0);
    for (int y = 0; y < kSize && ok; ++y)
    {
        for (int x = 0; x < kSize; ++x)
        {
            const uint32_t pixel = image.pixels[static_cast<size_t>(y) * kSize + x];
            const int alpha = (pixel >> 24) & 0xFF;
            const int red = (pixel >> 16) & 0xFF;
            const int green = (pixel >> 8) & 0xFF;
            const int blue = pixel & 0xFF;
            row[x * 3 + 0] = static_cast<char>((blue * alpha + kBackgroundBlue * (255 - alpha)) / 255);
            row[x * 3 + 1] = static_cast<char>((green * alpha + kBackgroundGreen * (255 - alpha)) / 255);
            row[x * 3 + 2] = static_cast<char>((red * alpha + kBackgroundRed * (255 - alpha)) / 255);
        }
        ok = fwrite(row.data(), row.size(), 1, file) == 1;
    }
    fclose(file);
    return ok;
}


