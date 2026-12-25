#include "speed_estimator.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

namespace vpr {

namespace {

constexpr double kWindowSeconds = 1.5;   // older views are dropped, the vehicle may have braked since
constexpr double kShortestSeconds = 0.1;
constexpr std::size_t kFewestViews = 4;
constexpr double kLowestAspect = 2.5;    // a one line plate is wider than this even when seen at an angle
constexpr double kEdge = 4.0;            // pixels
// How far a view may lie from a steady movement. The place of a plate in the picture is known well, and this
// share of the picture width leaves room for a vehicle that brakes a little.
constexpr double kPlaceError = 0.005;
constexpr double kUsualWidthError = 0.02;  // share of the width, corrected by what the views show
constexpr double kWorstMisfit = 2.5;     // in units of the errors above
constexpr double kLargestError = 0.15;   // of the speed, one standard error
constexpr double kSmallError = 3.0;      // km/h, always good enough
constexpr double kMsToKmh = 3.6;
constexpr int kRounds = 12;

using Vector = std::array<double, 3>;
using Movement = std::array<double, 6>;  // place in the middle of the views, then velocity, in metres and seconds

struct View {
    double seconds = 0.0;
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;  // of the plate, not of the box
};

struct Fit {
    Movement movement{};
    double misfit = 0.0;      // typical distance of a view from the movement, in units of its error
    double speedError = 0.0;  // one standard error, metres per second
};

double length(const Vector& v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

double median(std::vector<double> values)
{
    const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    return *middle;
}

// How long the plate looks compared with one that faces the camera squarely. A plate stands across the
// direction of travel, so on a road that runs aside it is seen at an angle and looks shorter.
double foreshortening(const Vector& velocity, double tangentX)
{
    const double forward = std::hypot(velocity[1], velocity[2]);
    const double speed = length(velocity);
    if (speed < 0.3 || forward < 0.2 * speed)
        return 1.0;  // standing still, or crossing the picture sideways: the angle is not known
    // Across the road and level: velocity x up, where up has no sideways part because the camera is level.
    const double acrossX = forward / speed;
    const double acrossZ = -velocity[0] * velocity[2] / (forward * speed);
    return std::max(0.3, std::abs(acrossX - tangentX * acrossZ));
}

// Solves a x = b for a small symmetric matrix by elimination. False when it has no single answer.
bool solve(std::array<Movement, 6> a, Movement b, Movement& x)
{
    for (std::size_t column = 0; column < 6; ++column) {
        std::size_t best = column;
        for (std::size_t row = column + 1; row < 6; ++row) {
            if (std::abs(a[row][column]) > std::abs(a[best][column]))
                best = row;
        }
        if (!(std::abs(a[best][column]) > 1e-12))
            return false;
        std::swap(a[column], a[best]);
        std::swap(b[column], b[best]);
        for (std::size_t row = column + 1; row < 6; ++row) {
            const double factor = a[row][column] / a[column][column];
            for (std::size_t i = column; i < 6; ++i)
                a[row][i] -= factor * a[column][i];
            b[row] -= factor * b[column];
        }
    }
    for (std::size_t row = 6; row-- > 0;) {
        double sum = b[row];
        for (std::size_t i = row + 1; i < 6; ++i)
            sum -= a[row][i] * x[i];
        x[row] = sum / a[row][row];
    }
    return true;
}

// How uneven the widths are around a smooth change. Between 1% for a sharp picture and 3% for fast vehicles
// in compressed video. Few views say little, so they are mixed with the usual value.
double widthError(const std::vector<View>& views)
{
    // One over the width grows evenly with the distance.
    double meanTime = 0.0;
    double meanValue = 0.0;
    const double count = static_cast<double>(views.size());
    for (const View& v : views) {
        meanTime += v.seconds / count;
        meanValue += 1.0 / v.width / count;
    }
    double spread = 0.0;
    double shared = 0.0;
    for (const View& v : views) {
        spread += (v.seconds - meanTime) * (v.seconds - meanTime);
        shared += (v.seconds - meanTime) * (1.0 / v.width - meanValue);
    }
    const double slope = spread > 0.0 ? shared / spread : 0.0;
    double sum = 0.0;
    for (const View& v : views) {
        const double miss = 1.0 - v.width * (meanValue + slope * (v.seconds - meanTime));
        sum += miss * miss;
    }
    constexpr double kWeightOfUsual = 4.0;
    const double error = std::sqrt((sum + kWeightOfUsual * kUsualWidthError * kUsualWidthError)
                                   / (std::max(0.0, count - 2.0) + kWeightOfUsual));
    return std::clamp(error, 0.007, 0.04);
}

// The steady movement that explains all views best: where the plate is in the picture and how wide it looks,
// both at once. The width alone gives the distance but is uneven. The place is exact, and that it moves
// faster and faster down the picture tells how quickly the vehicle comes nearer.
std::optional<Fit> fitMovement(const std::vector<View>& views, double focal, double plateMetres)
{
    const double middle = (views.front().seconds + views.back().seconds) / 2.0;
    const double widthShare = widthError(views);
    using Misses = std::vector<double>;

    const auto missesOf = [&](const Movement& m) -> std::optional<Misses> {
        Misses misses;
        misses.reserve(views.size() * 3);
        const Vector velocity{m[3], m[4], m[5]};
        for (const View& v : views) {
            const double t = v.seconds - middle;
            const double depth = m[2] + m[5] * t;
            if (!(depth > 0.1))
                return std::nullopt;
            const double tangentX = (m[0] + m[3] * t) / depth;
            misses.push_back((v.x - focal * tangentX) / kPlaceError);
            misses.push_back((v.y - focal * (m[1] + m[4] * t) / depth) / kPlaceError);
            misses.push_back((v.width - focal * plateMetres * foreshortening(velocity, tangentX) / depth)
                             / (widthShare * v.width));
        }
        return misses;
    };
    const auto sumOf = [](const Misses& misses) {
        double sum = 0.0;
        for (const double miss : misses)
            sum += miss * miss;
        return sum;
    };

    // Start from the distances the widths give. The slope is the median over all pairs of views, which a few
    // wrong ones do not change (Theil-Sen).
    Movement movement{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const auto at = [&](const View& v) {
            const double depth = focal * plateMetres / v.width;
            return axis == 2 ? depth : (axis == 0 ? v.x : v.y) / focal * depth;
        };
        std::vector<double> slopes;
        for (std::size_t i = 0; i < views.size(); ++i) {
            for (std::size_t j = i + 1; j < views.size(); ++j)
                slopes.push_back((at(views[j]) - at(views[i])) / (views[j].seconds - views[i].seconds));
        }
        movement[axis + 3] = median(std::move(slopes));
        std::vector<double> places;
        for (const View& v : views)
            places.push_back(at(v) - movement[axis + 3] * (v.seconds - middle));
        movement[axis] = median(std::move(places));
    }

    auto misses = missesOf(movement);
    if (!misses)
        return std::nullopt;
    double damping = 1e-3;
    std::array<Movement, 6> normal{};
    for (int round = 0; round < kRounds; ++round) {
        constexpr double kStep = 1e-5;
        std::array<Misses, 6> change;
        for (std::size_t i = 0; i < 6; ++i) {
            Movement moved = movement;
            moved[i] += kStep;
            const auto other = missesOf(moved);
            if (!other)
                return std::nullopt;
            change[i].resize(misses->size());
            for (std::size_t k = 0; k < misses->size(); ++k)
                change[i][k] = ((*misses)[k] - (*other)[k]) / kStep;
        }
        Movement right{};
        for (std::size_t i = 0; i < 6; ++i) {
            for (std::size_t k = 0; k < misses->size(); ++k)
                right[i] += change[i][k] * (*misses)[k];
            for (std::size_t j = 0; j < 6; ++j) {
                normal[i][j] = 0.0;
                for (std::size_t k = 0; k < misses->size(); ++k)
                    normal[i][j] += change[i][k] * change[j][k];
            }
        }
        // Levenberg-Marquardt: shorter steps while a full one makes it worse.
        bool better = false;
        for (int attempt = 0; attempt < 8 && !better; ++attempt) {
            auto damped = normal;
            for (std::size_t i = 0; i < 6; ++i)
                damped[i][i] *= 1.0 + damping;
            Movement step{};
            if (!solve(damped, right, step))
                return std::nullopt;
            Movement moved = movement;
            for (std::size_t i = 0; i < 6; ++i)
                moved[i] += step[i];
            const auto next = missesOf(moved);
            if (next && sumOf(*next) < sumOf(*misses)) {
                movement = moved;
                misses = next;
                damping *= 0.1;
                better = true;
            } else {
                damping *= 10.0;
            }
        }
        if (!better)
            break;  // as good as it gets
    }

    Fit fit;
    fit.movement = movement;
    fit.misfit = std::sqrt(sumOf(*misses) / static_cast<double>(misses->size() - 6));
    // How exactly the speed is known: the error along the direction of travel.
    const Vector velocity{movement[3], movement[4], movement[5]};
    const double speed = length(velocity);
    Movement along{};
    for (std::size_t i = 0; i < 3; ++i)
        along[i + 3] = speed > 1e-6 ? velocity[i] / speed : (i == 2 ? 1.0 : 0.0);
    Movement spread{};
    if (!solve(normal, along, spread))
        return std::nullopt;
    double variance = 0.0;
    for (std::size_t i = 0; i < 6; ++i)
        variance += along[i] * spread[i];
    fit.speedError = std::sqrt(std::max(0.0, variance)) * std::max(1.0, fit.misfit);
    return fit;
}

} // namespace

void SpeedEstimator::add(std::int64_t timestampMs, const RectF& plateBox, int imageWidth, int imageHeight)
{
    if (imageWidth <= 0 || plateBox.h <= 0.0 || plateBox.w < kLowestAspect * plateBox.h)
        return;
    if (plateBox.x < kEdge || plateBox.y < kEdge || plateBox.x + plateBox.w > imageWidth - kEdge
        || plateBox.y + plateBox.h > imageHeight - kEdge)
        return;
    const double seconds = static_cast<double>(timestampMs) / 1000.0;
    if (!m_samples.empty() && seconds <= m_samples.back().seconds)
        return;
    std::erase_if(m_samples, [seconds](const Sample& s) { return s.seconds < seconds - kWindowSeconds; });
    const PointF centre = plateBox.centre();
    const double width = imageWidth;
    m_samples.push_back({seconds, centre.x / width - 0.5, (centre.y - imageHeight / 2.0) / width, plateBox.w / width});
}

std::optional<double> SpeedEstimator::kilometresPerHour(const SpeedConfig& config) const
{
    if (!config.enabled() || config.cameraAngleDegrees >= 180.0)
        return std::nullopt;
    // Focal length as a share of the picture width.
    const double focal = 0.5 / std::tan(config.cameraAngleDegrees * std::numbers::pi / 360.0);
    std::vector<View> views;
    for (const Sample& s : m_samples)
        views.push_back({s.seconds, s.x, s.y, s.width / (1.0 + config.boxMargin)});

    // Now and then the plate of another vehicle gets among the views. While they do not fit one movement, the
    // view without which the rest fits best is left out, but not more than a third of them.
    const std::size_t fewest = std::max(kFewestViews, (views.size() * 2 + 2) / 3);
    while (views.size() >= fewest && views.back().seconds - views.front().seconds >= kShortestSeconds) {
        const auto fit = fitMovement(views, focal, config.plateWidthMetres);
        if (fit && fit->misfit <= kWorstMisfit) {
            const double kmh = length({fit->movement[3], fit->movement[4], fit->movement[5]}) * kMsToKmh;
            if (fit->speedError * kMsToKmh > std::max(kSmallError, kLargestError * kmh))
                return std::nullopt;  // too uncertain to be useful
            return kmh;
        }
        if (views.size() == fewest)
            break;
        std::size_t worst = views.size();
        double best = 0.0;
        for (std::size_t i = 0; i < views.size(); ++i) {
            std::vector<View> rest = views;
            rest.erase(rest.begin() + static_cast<std::ptrdiff_t>(i));
            const auto without = fitMovement(rest, focal, config.plateWidthMetres);
            if (without && (worst == views.size() || without->misfit < best)) {
                worst = i;
                best = without->misfit;
            }
        }
        if (worst == views.size())
            break;
        views.erase(views.begin() + static_cast<std::ptrdiff_t>(worst));
    }
    return std::nullopt;
}

} // namespace vpr
