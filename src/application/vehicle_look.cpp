#include "vehicle_look.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numeric>

namespace vpr {

namespace {

// Weights of the signs in the log odds of "heavy", fitted on 855 vehicles of 10 videos from Yerevan and
// three roads in Iran whose type was judged by eye. The look counts half, because the model is more
// certain of itself than it is right.
constexpr double kBase = -1.7;
constexpr double kLook = 0.5;
constexpr double kDetector = 2.0;
constexpr double kPublicPlate = 2.4;
constexpr double kPrivatePlate = -3.0;
constexpr double kSure = 0.7;  // chance from which the type is reported
constexpr double kLeastChance = 0.001;

constexpr float kLeastColourShare = 0.5F;
constexpr int kSampleStep = 8;  // every 8th pixel of every 8th row tells enough

} // namespace

double colourStrength(const Image& frame)
{
    if (frame.empty())
        return 0.0;
    std::array<std::size_t, 256> histogram{};
    std::size_t samples = 0;
    const std::uint8_t* pixels = frame.pixels->data();
    for (int y = 0; y < frame.height; y += kSampleStep) {
        for (int x = 0; x < frame.width; x += kSampleStep) {
            const std::uint8_t* p = pixels + (static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width) + static_cast<std::size_t>(x)) * 3;
            const auto [low, high] = std::minmax({p[0], p[1], p[2]});
            ++histogram[static_cast<std::size_t>(high - low)];
            ++samples;
        }
    }
    std::size_t above = 0;
    for (std::size_t value = histogram.size(); value-- > 0;) {
        above += histogram[value];
        if (above * 4 >= samples)
            return static_cast<double>(value);
    }
    return 0.0;
}

VehicleType vehicleTypeOf(const VehicleLook& look, const VehicleClassScores& classes, const std::string& countryCode,
                          PlateKind plate)
{
    const float heavyClass = std::max(classes.bus, classes.truck);
    const float strongest = std::max({heavyClass, classes.car, classes.motorcycle});
    // The look model knows no motorcycles and takes them for trucks. The detector tells them well.
    if (strongest > 0.0F && classes.motorcycle >= strongest)
        return VehicleType::Light;

    const double chance = std::clamp(static_cast<double>(look.heavy), kLeastChance, 1.0 - kLeastChance);
    double odds = kBase + kLook * std::log(chance / (1.0 - chance));
    odds += kDetector * (strongest > 0.0F ? heavyClass / strongest : 0.5);
    if (countryCode == "IR") {
        if (plate == PlateKind::Public)
            odds += kPublicPlate;
        else if (plate == PlateKind::Private || plate == PlateKind::Taxi)
            odds += kPrivatePlate;
    }
    const double heavy = 1.0 / (1.0 + std::exp(-odds));
    if (heavy >= kSure)
        return VehicleType::Heavy;
    return heavy <= 1.0 - kSure ? VehicleType::Light : VehicleType::Undetermined;
}

VehicleColour vehicleColourOf(const VehicleLook& look)
{
    const float whole = std::accumulate(look.colours.begin(), look.colours.end(), 0.0F);
    const auto strongest = std::max_element(look.colours.begin(), look.colours.end());
    if (whole <= 0.0F || *strongest < kLeastColourShare * whole)
        return VehicleColour::Undetermined;
    return static_cast<VehicleColour>(static_cast<int>(VehicleColour::White) + static_cast<int>(strongest - look.colours.begin()));
}

} // namespace vpr
