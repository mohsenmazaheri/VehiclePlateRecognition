#include "plate_enhance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace vpr::plate {

namespace {

std::uint8_t saturate(double value)
{
    return static_cast<std::uint8_t>(std::clamp(std::lround(value), 0L, 255L));
}

// Mirrors an index into 0..size-1 without repeating the edge pixel (OpenCV BORDER_REFLECT_101).
int reflect(int i, int size)
{
    if (size == 1)
        return 0;
    while (i < 0 || i >= size)
        i = i < 0 ? -i : 2 * size - 2 - i;
    return i;
}

GrayImage blankGray(int width, int height)
{
    if (width <= 0 || height <= 0)
        throw std::invalid_argument("Grey image: empty size");
    GrayImage out;
    out.width = width;
    out.height = height;
    out.pixels.assign(static_cast<std::size_t>(width) * height, 0);
    return out;
}

struct Tap {
    int index = 0;
    float weight = 0.0F;
};
using Taps = std::vector<std::vector<Tap>>;

// Source pixels and weights for each output position along one axis.
Taps areaTaps(int outputSize, int sourceSize)
{
    Taps taps(static_cast<std::size_t>(outputSize));
    const double step = static_cast<double>(sourceSize) / outputSize;
    if (step < 1.0) {
        // Enlarging: plain linear interpolation between the two nearest pixels.
        for (int i = 0; i < outputSize; ++i) {
            const double position = std::clamp((i + 0.5) * step - 0.5, 0.0, static_cast<double>(sourceSize - 1));
            const int low = static_cast<int>(position);
            const auto w = static_cast<float>(position - low);
            taps[static_cast<std::size_t>(i)] = {{low, 1.0F - w}, {std::min(low + 1, sourceSize - 1), w}};
        }
        return taps;
    }
    for (int i = 0; i < outputSize; ++i) {
        const double begin = i * step;
        const double end = std::min(begin + step, static_cast<double>(sourceSize));
        auto& list = taps[static_cast<std::size_t>(i)];
        for (int s = static_cast<int>(begin); s < end && s < sourceSize; ++s) {
            const double covered = std::min(end, s + 1.0) - std::max(begin, static_cast<double>(s));
            if (covered > 1e-9)
                list.push_back({s, static_cast<float>(covered / step)});
        }
    }
    return taps;
}

Taps cubicTaps(int outputSize, int sourceSize)
{
    constexpr double a = -0.75;
    Taps taps(static_cast<std::size_t>(outputSize));
    const double step = static_cast<double>(sourceSize) / outputSize;
    for (int i = 0; i < outputSize; ++i) {
        const double position = (i + 0.5) * step - 0.5;
        const int base = static_cast<int>(std::floor(position));
        const double t = position - base;
        const std::array<double, 4> w{((a * (t + 1) - 5 * a) * (t + 1) + 8 * a) * (t + 1) - 4 * a,
                                      ((a + 2) * t - (a + 3)) * t * t + 1,
                                      ((a + 2) * (1 - t) - (a + 3)) * (1 - t) * (1 - t) + 1, 0.0};
        auto& list = taps[static_cast<std::size_t>(i)];
        const double last = 1.0 - w[0] - w[1] - w[2];
        for (int k = 0; k < 4; ++k)
            list.push_back({std::clamp(base - 1 + k, 0, sourceSize - 1), static_cast<float>(k == 3 ? last : w[k])});
    }
    return taps;
}

GrayImage separable(const GrayImage& image, const Taps& columns, const Taps& rows)
{
    const int width = static_cast<int>(columns.size());
    const int height = static_cast<int>(rows.size());
    std::vector<float> horizontal(static_cast<std::size_t>(width) * image.height);
    for (int y = 0; y < image.height; ++y)
        for (int x = 0; x < width; ++x) {
            float sum = 0.0F;
            for (const Tap& tap : columns[static_cast<std::size_t>(x)])
                sum += tap.weight * image.at(tap.index, y);
            horizontal[static_cast<std::size_t>(y) * width + x] = sum;
        }
    GrayImage out = blankGray(width, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            float sum = 0.0F;
            for (const Tap& tap : rows[static_cast<std::size_t>(y)])
                sum += tap.weight * horizontal[static_cast<std::size_t>(tap.index) * width + x];
            out.pixels[static_cast<std::size_t>(y) * width + x] = saturate(sum);
        }
    return out;
}

} // namespace

GrayImage toGray(const Image& image)
{
    if (image.empty())
        throw std::invalid_argument("toGray: empty image");
    GrayImage out = blankGray(image.width, image.height);
    const std::uint8_t* rgb = image.pixels->data();
    for (std::size_t i = 0; i < out.pixels.size(); ++i, rgb += 3)
        out.pixels[i] = static_cast<std::uint8_t>((rgb[0] * 4899 + rgb[1] * 9617 + rgb[2] * 1868 + 8192) >> 14);
    return out;
}

GrayImage resizeCubic(const GrayImage& image, int width, int height)
{
    blankGray(width, height);  // checks the size
    return separable(image, cubicTaps(width, image.width), cubicTaps(height, image.height));
}

GrayImage resizeArea(const GrayImage& image, int width, int height)
{
    blankGray(width, height);
    return separable(image, areaTaps(width, image.width), areaTaps(height, image.height));
}

GrayImage bilateralFilter(const GrayImage& image, int diameter, double sigmaColor, double sigmaSpace)
{
    const int radius = diameter / 2;
    struct Offset {
        int dx;
        int dy;
        float weight;
    };
    std::vector<Offset> window;
    for (int dy = -radius; dy <= radius; ++dy)
        for (int dx = -radius; dx <= radius; ++dx) {
            const int distance = dx * dx + dy * dy;
            if (distance <= radius * radius)
                window.push_back({dx, dy, static_cast<float>(std::exp(-0.5 * distance / (sigmaSpace * sigmaSpace)))});
        }
    // Single precision like OpenCV: a far weight then vanishes beside a near one, which keeps a clean
    // edge at exactly its value.
    std::array<float, 256> colorWeight{};
    for (int d = 0; d < 256; ++d)
        colorWeight[static_cast<std::size_t>(d)] = static_cast<float>(std::exp(-0.5 * d * d / (sigmaColor * sigmaColor)));

    GrayImage out = blankGray(image.width, image.height);
    for (int y = 0; y < image.height; ++y)
        for (int x = 0; x < image.width; ++x) {
            const int centre = image.at(x, y);
            float sum = 0.0F;
            float total = 0.0F;
            for (const Offset& o : window) {
                const int value = image.at(reflect(x + o.dx, image.width), reflect(y + o.dy, image.height));
                const float w = o.weight * colorWeight[static_cast<std::size_t>(std::abs(value - centre))];
                sum += w * value;
                total += w;
            }
            // OpenCV cuts the fraction here instead of rounding, and the reader was trained on that.
            out.pixels[static_cast<std::size_t>(y) * image.width + x]
                = static_cast<std::uint8_t>(std::clamp(static_cast<int>(sum / total), 0, 255));
        }
    return out;
}

GrayImage clahe(const GrayImage& image, double clipLimit, int tiles)
{
    // Tiles cover an image padded by mirroring, as OpenCV does. OpenCV pads only when a side does not
    // divide by the tile count, but then pads both sides by tiles - (size % tiles), which is a whole
    // tile for the side that did divide. The model was trained on that, so it is copied here.
    const bool divides = image.width % tiles == 0 && image.height % tiles == 0;
    const int paddedWidth = divides ? image.width : image.width + tiles - image.width % tiles;
    const int paddedHeight = divides ? image.height : image.height + tiles - image.height % tiles;
    const int tileWidth = paddedWidth / tiles;
    const int tileHeight = paddedHeight / tiles;
    const int tileArea = tileWidth * tileHeight;
    const int limit = clipLimit > 0.0 ? std::max(static_cast<int>(clipLimit * tileArea / 256), 1) : 0;
    const double lutScale = 255.0 / tileArea;

    std::vector<std::array<std::uint8_t, 256>> luts(static_cast<std::size_t>(tiles) * tiles);
    for (int ty = 0; ty < tiles; ++ty)
        for (int tx = 0; tx < tiles; ++tx) {
            std::array<int, 256> histogram{};
            for (int y = ty * tileHeight; y < (ty + 1) * tileHeight; ++y)
                for (int x = tx * tileWidth; x < (tx + 1) * tileWidth; ++x)
                    ++histogram[image.at(reflect(x, image.width), reflect(y, image.height))];
            if (limit > 0) {
                int clipped = 0;
                for (int& count : histogram)
                    if (count > limit) {
                        clipped += count - limit;
                        count = limit;
                    }
                const int batch = clipped / 256;
                int residual = clipped - batch * 256;
                for (int& count : histogram)
                    count += batch;
                if (residual > 0) {
                    const int step = std::max(256 / residual, 1);
                    for (int i = 0; i < 256 && residual > 0; i += step, --residual)
                        ++histogram[static_cast<std::size_t>(i)];
                }
            }
            auto& lut = luts[static_cast<std::size_t>(ty) * tiles + tx];
            int sum = 0;
            for (std::size_t i = 0; i < 256; ++i) {
                sum += histogram[i];
                lut[i] = saturate(sum * lutScale);
            }
        }

    GrayImage out = blankGray(image.width, image.height);
    for (int y = 0; y < image.height; ++y) {
        const double tyf = static_cast<double>(y) / tileHeight - 0.5;
        const int ty1 = static_cast<int>(std::floor(tyf));
        const double ya = tyf - ty1;
        const int top = std::max(ty1, 0);
        const int bottom = std::min(ty1 + 1, tiles - 1);
        for (int x = 0; x < image.width; ++x) {
            const double txf = static_cast<double>(x) / tileWidth - 0.5;
            const int tx1 = static_cast<int>(std::floor(txf));
            const double xa = txf - tx1;
            const int left = std::max(tx1, 0);
            const int right = std::min(tx1 + 1, tiles - 1);
            const std::size_t v = image.at(x, y);
            auto lut = [&](int ty, int tx) { return static_cast<double>(luts[static_cast<std::size_t>(ty) * tiles + tx][v]); };
            const double value = (lut(top, left) * (1 - xa) + lut(top, right) * xa) * (1 - ya)
                + (lut(bottom, left) * (1 - xa) + lut(bottom, right) * xa) * ya;
            out.pixels[static_cast<std::size_t>(y) * image.width + x] = saturate(value);
        }
    }
    return out;
}

GrayImage unsharpMask(const GrayImage& image, double sigma, double amount)
{
    const int radius = std::max(1, static_cast<int>(std::lround(sigma * 3.0)));
    std::vector<double> kernel(static_cast<std::size_t>(2 * radius + 1));
    double total = 0.0;
    for (int i = -radius; i <= radius; ++i)
        total += kernel[static_cast<std::size_t>(i + radius)] = std::exp(-0.5 * i * i / (sigma * sigma));
    for (double& k : kernel)
        k /= total;

    std::vector<double> horizontal(image.pixels.size());
    for (int y = 0; y < image.height; ++y)
        for (int x = 0; x < image.width; ++x) {
            double sum = 0.0;
            for (int i = -radius; i <= radius; ++i)
                sum += kernel[static_cast<std::size_t>(i + radius)] * image.at(reflect(x + i, image.width), y);
            horizontal[static_cast<std::size_t>(y) * image.width + x] = sum;
        }
    GrayImage out = blankGray(image.width, image.height);
    for (int y = 0; y < image.height; ++y)
        for (int x = 0; x < image.width; ++x) {
            double blurred = 0.0;
            for (int i = -radius; i <= radius; ++i)
                blurred += kernel[static_cast<std::size_t>(i + radius)]
                    * horizontal[static_cast<std::size_t>(reflect(y + i, image.height)) * image.width + x];
            // The blur is rounded to whole grey levels first, as the OpenCV steps do.
            blurred = std::round(blurred);
            const std::size_t at = static_cast<std::size_t>(y) * image.width + x;
            out.pixels[at] = saturate((1.0 + amount) * image.pixels[at] - amount * blurred);
        }
    return out;
}

GrayImage enhancePlate(const Image& plate, int width, int height)
{
    constexpr int kMinHeight = 40;
    GrayImage gray = toGray(plate);
    if (gray.height < kMinHeight) {
        const double scale = static_cast<double>(kMinHeight) / gray.height;
        gray = resizeCubic(gray, std::max(static_cast<int>(gray.width * scale), 1), kMinHeight);
    }
    gray = bilateralFilter(gray, 5, 45.0, 45.0);
    gray = clahe(gray, 2.0, 8);
    gray = unsharpMask(gray, 1.0, 0.4);
    return resizeArea(gray, width, height);
}

} // namespace vpr::plate
