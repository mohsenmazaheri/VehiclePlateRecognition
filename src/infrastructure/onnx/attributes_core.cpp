#include "attributes_core.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace vpr::attributes {

namespace {

constexpr double kPaleCamera = 12.0;    // up to here every bit of colour is kept
constexpr double kStrongCamera = 20.0;  // from here on only kStrongCameraKeeps
constexpr double kStrongCameraKeeps = 0.65;
constexpr double kNoColour = 1.5;  // a black and white picture, as at night with infrared light

// The model takes silver for white far more often than white for silver.
constexpr float kWhiteWeight = 0.5F;

struct Share {
    int source = 0;
    float weight = 0.0F;
};

// For every output position the source positions it covers, with weights that sum to 1.
std::vector<std::vector<Share>> areaShares(int outputSize, double begin, double end, int sourceSize)
{
    std::vector<std::vector<Share>> shares(static_cast<std::size_t>(outputSize));
    const double step = (end - begin) / outputSize;
    for (int i = 0; i < outputSize; ++i) {
        const double from = begin + i * step;
        const double to = from + step;
        for (int s = static_cast<int>(from); s < sourceSize && s < to; ++s) {
            const double covered = std::min(to, s + 1.0) - std::max(from, static_cast<double>(s));
            if (covered > 0.0)
                shares[static_cast<std::size_t>(i)].push_back({s, static_cast<float>(covered / step)});
        }
    }
    return shares;
}

} // namespace

double saturationFor(double colourStrength)
{
    const double strong = std::clamp((colourStrength - kPaleCamera) / (kStrongCamera - kPaleCamera), 0.0, 1.0);
    return 1.0 - strong * (1.0 - kStrongCameraKeeps);
}

void prepareInput(const Image& vehicle, double top, double saturation, std::vector<float>& tensor)
{
    if (vehicle.empty())
        throw std::invalid_argument("Vehicle attributes: empty image");
    const double firstRow = std::clamp(top, 0.0, 0.9) * vehicle.height;
    const auto rows = areaShares(kInputSize, firstRow, vehicle.height, vehicle.height);
    const auto columns = areaShares(kInputSize, 0.0, vehicle.width, vehicle.width);
    const std::uint8_t* pixels = vehicle.pixels->data();
    const auto stride = static_cast<std::size_t>(vehicle.width) * 3;
    const auto keep = static_cast<float>(saturation);

    tensor.resize(static_cast<std::size_t>(kInputSize) * kInputSize * 3);
    float* out = tensor.data();
    for (const auto& row : rows) {
        for (const auto& column : columns) {
            float rgb[3] = {};
            for (const Share& y : row) {
                const std::uint8_t* line = pixels + static_cast<std::size_t>(y.source) * stride;
                for (const Share& x : column) {
                    const std::uint8_t* p = line + static_cast<std::size_t>(x.source) * 3;
                    const float weight = y.weight * x.weight;
                    for (int c = 0; c < 3; ++c)
                        rgb[c] += weight * p[c];
                }
            }
            const float gray = (rgb[0] + rgb[1] + rgb[2]) / 3.0F;
            for (int c = 2; c >= 0; --c)
                *out++ = std::clamp(gray + (rgb[c] - gray) * keep, 0.0F, 255.0F);
        }
    }
}

VehicleLook decode(const float* types, const float* wholeColours, const float* lowerColours, double colourStrength)
{
    VehicleLook look;
    look.heavy = std::clamp(types[2] + types[3], 0.0F, 1.0F);
    if (colourStrength < kNoColour)
        return look;
    for (std::size_t i = 0; i < kVehicleColours; ++i)
        look.colours[i] = (wholeColours[i] + lowerColours[i]) / 2.0F;
    look.colours[0] *= kWhiteWeight;  // white is the first
    return look;
}

} // namespace vpr::attributes
