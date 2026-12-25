#include "vehicle_look.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numeric>
#include <optional>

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
constexpr std::size_t kFewestSamples = 50;

// The road cameras seen so far reach 10 and the phones start at 17.
constexpr double kPaleCamera = 15.0;

// CIE L*a*b*: lightness from 0 to 100, and a colour that is 0, 0 for gray.
struct Lab {
    float l = 0.0F;
    float a = 0.0F;
    float b = 0.0F;
};

Lab toLab(const std::array<float, 3>& rgb)
{
    std::array<double, 3> linear{};
    for (std::size_t c = 0; c < 3; ++c) {
        const double v = rgb[c] / 255.0;
        linear[c] = v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    }
    const auto curve = [](double t) { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0; };
    const double x = curve((0.412453 * linear[0] + 0.357580 * linear[1] + 0.180423 * linear[2]) / 0.950456);
    const double y = curve(0.212671 * linear[0] + 0.715160 * linear[1] + 0.072169 * linear[2]);
    const double z = curve((0.019334 * linear[0] + 0.119193 * linear[1] + 0.950227 * linear[2]) / 1.088754);
    return {static_cast<float>(116.0 * y - 16.0), static_cast<float>(500.0 * (x - y)), static_cast<float>(200.0 * (y - z))};
}

// The vehicle in Lab, made small so that noise and single sparkles vanish.
struct SmallPicture {
    int width = 0;
    int height = 0;
    std::vector<Lab> pixels;
};

SmallPicture smallPicture(const Image& vehicle)
{
    constexpr int kWidth = 96;
    SmallPicture small;
    small.width = std::min(kWidth, vehicle.width);
    small.height = std::max(1, static_cast<int>(static_cast<std::int64_t>(vehicle.height) * small.width / vehicle.width));
    small.pixels.reserve(static_cast<std::size_t>(small.width) * static_cast<std::size_t>(small.height));
    const auto from = [](int i, int size, int source) { return static_cast<int>(static_cast<std::int64_t>(i) * source / size); };
    for (int row = 0; row < small.height; ++row) {
        const int top = from(row, small.height, vehicle.height);
        const int bottom = std::max(top + 1, from(row + 1, small.height, vehicle.height));
        for (int column = 0; column < small.width; ++column) {
            const int left = from(column, small.width, vehicle.width);
            const int right = std::max(left + 1, from(column + 1, small.width, vehicle.width));
            std::array<float, 3> sum{};
            for (int y = top; y < bottom; ++y) {
                const std::uint8_t* p = vehicle.pixels->data()
                                        + (static_cast<std::size_t>(y) * static_cast<std::size_t>(vehicle.width) + static_cast<std::size_t>(left)) * 3;
                for (int x = left; x < right; ++x)
                    for (float& channel : sum)
                        channel += *p++;
            }
            for (float& channel : sum)
                channel /= static_cast<float>((bottom - top) * (right - left));
            small.pixels.push_back(toLab(sum));
        }
    }
    return small;
}

// The part of the vehicle between these shares of its height and width.
struct Part {
    double top = 0.0;
    double bottom = 1.0;
    double left = 0.0;
    double right = 1.0;
};

std::vector<Lab> cut(const SmallPicture& picture, const Part& part)
{
    std::vector<Lab> pixels;
    for (int y = static_cast<int>(picture.height * part.top); y < static_cast<int>(picture.height * part.bottom); ++y)
        for (int x = static_cast<int>(picture.width * part.left); x < static_cast<int>(picture.width * part.right); ++x)
            pixels.push_back(picture.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(picture.width) + static_cast<std::size_t>(x)]);
    return pixels;
}

// Below the windscreen, without the sides. And the upper part, which is the painted cab of a truck.
constexpr Part kBody{0.40, 0.86, 0.14, 0.86};
constexpr Part kUpperPart{0.0, 0.40, 0.10, 0.90};
constexpr double kUpperShare = 0.25;

// A pixel counts as coloured from this distance to gray on. White, gray and black vehicles of the pale
// cameras stay below it nearly everywhere.
constexpr float kColoured = 10.0F;

// Directions of the colours in degrees, and the share of the body that needs to have them. Yellow needs the
// most, because dust and beige paint are a little yellow too.
struct PaintRule {
    VehicleColour colour;
    double from;
    double to;
    double bodyShare;
};
constexpr std::array<PaintRule, 4> kPaintRules{{
    {VehicleColour::Red, -25.0, 62.0, 0.05},
    {VehicleColour::Yellow, 62.0, 118.0, 0.16},
    {VehicleColour::Green, 118.0, 238.0, 0.10},
    {VehicleColour::Blue, 238.0, 325.0, 0.11},
}};

double shareOf(const std::vector<Lab>& pixels, const PaintRule& rule)
{
    if (pixels.empty())
        return 0.0;
    const auto matches = std::count_if(pixels.begin(), pixels.end(), [&rule](const Lab& p) {
        if (std::hypot(p.a, p.b) <= kColoured)
            return false;
        double angle = std::atan2(p.b, p.a) * 180.0 / 3.14159265358979323846;
        if (angle < rule.from)
            angle += 360.0;
        return angle < rule.to;
    });
    return static_cast<double>(matches) / static_cast<double>(pixels.size());
}

std::optional<VehicleColour> paintOf(const std::vector<Lab>& body, const std::vector<Lab>& upperPart)
{
    std::optional<VehicleColour> best;
    double most = 1.0;
    for (const PaintRule& rule : kPaintRules) {
        const double evidence = std::max(shareOf(body, rule) / rule.bodyShare, shareOf(upperPart, rule) / kUpperShare);
        if (evidence >= most) {
            most = evidence;
            best = rule.colour;
        }
    }
    return best;
}

// The lightness that the brightest fifth of the body exceeds.
constexpr double kBrightPart = 0.8;
constexpr float kDarkestWhite = 55.0F;   // paint whose brightest part is darker than this is not white
constexpr float kBrightestGray = 97.0F;  // and gray does not reach the limit of the camera

float brightnessOf(std::vector<Lab> body)
{
    const auto at = body.begin() + static_cast<std::ptrdiff_t>(kBrightPart * static_cast<double>(body.size() - 1));
    std::nth_element(body.begin(), at, body.end(), [](const Lab& x, const Lab& y) { return x.l < y.l; });
    return at->l;
}

VehicleColour strongestOf(const std::array<float, kVehicleColours>& colours)
{
    const float whole = std::accumulate(colours.begin(), colours.end(), 0.0F);
    const auto strongest = std::max_element(colours.begin(), colours.end());
    if (whole <= 0.0F || *strongest < kLeastColourShare * whole)
        return VehicleColour::Undetermined;
    return static_cast<VehicleColour>(static_cast<int>(VehicleColour::White) + static_cast<int>(strongest - colours.begin()));
}

} // namespace

double colourStrength(const Image& frame, const std::vector<RectF>& leaveOut)
{
    if (frame.empty())
        return 0.0;
    std::array<std::size_t, 256> histogram{};
    std::size_t samples = 0;
    const std::uint8_t* pixels = frame.pixels->data();
    for (int y = 0; y < frame.height; y += kSampleStep) {
        for (int x = 0; x < frame.width; x += kSampleStep) {
            const bool out = std::any_of(leaveOut.begin(), leaveOut.end(), [x, y](const RectF& box) {
                return x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h;
            });
            if (out)
                continue;
            const std::uint8_t* p = pixels + (static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.width) + static_cast<std::size_t>(x)) * 3;
            const auto [low, high] = std::minmax({p[0], p[1], p[2]});
            ++histogram[static_cast<std::size_t>(high - low)];
            ++samples;
        }
    }
    if (samples < kFewestSamples && !leaveOut.empty())
        return colourStrength(frame);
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

VehicleColour vehicleColourOf(const VehicleLook& look, const Image& vehicle, double cameraColours)
{
    const bool told = std::any_of(look.colours.begin(), look.colours.end(), [](float share) { return share > 0.0F; });
    if (!told || vehicle.empty() || cameraColours >= kPaleCamera)
        return strongestOf(look.colours);

    const SmallPicture picture = smallPicture(vehicle);
    const std::vector<Lab> body = cut(picture, kBody);
    if (const auto paint = paintOf(body, cut(picture, kUpperPart)))
        return *paint;

    // No colour in the paint, whatever the model thinks.
    std::array<float, kVehicleColours> plain{};
    for (const VehicleColour colour : {VehicleColour::White, VehicleColour::Gray, VehicleColour::Black}) {
        const auto i = static_cast<std::size_t>(static_cast<int>(colour) - static_cast<int>(VehicleColour::White));
        plain[i] = look.colours[i];
    }
    const VehicleColour colour = strongestOf(plain);
    if (body.empty())
        return colour;
    const float brightness = brightnessOf(body);
    if (colour == VehicleColour::White && brightness < kDarkestWhite)
        return VehicleColour::Gray;
    if (colour == VehicleColour::Gray && brightness >= kBrightestGray)
        return VehicleColour::White;
    return colour;
}

} // namespace vpr
