#pragma once
#include "domain/geometry.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace vpr {

struct SpeedConfig {
    // Horizontal view angle of the camera in degrees, from its lens or found by calibration. 0 turns the
    // speed off. Without it the distance of a plate, and so the speed, cannot be known.
    double cameraAngleDegrees = 0.0;
    double plateWidthMetres = 0.52;  // one line plates of Armenia and Iran
    // Detected boxes are this much wider than the plate itself, measured on plates of both countries.
    double boxMargin = 0.03;

    [[nodiscard]] bool enabled() const { return cameraAngleDegrees > 0.0; }
};

// Approximate speed of one vehicle, from its plate in successive frames. The plate is the ruler: its width
// in pixels gives its distance, and with its place in the picture that is a point in space. The speed is
// how fast this point moves. Assumes a level camera that does not move, and a vehicle that keeps its
// speed and direction for about a second.
class SpeedEstimator {
public:
    // The plate box in a picture of the given size. Boxes that cannot serve as a ruler are left out: cut
    // by the edge of the picture, or of a two line plate, which has another width.
    void add(std::int64_t timestampMs, const RectF& plateBox, int imageWidth, int imageHeight);

    // Nothing when there are too few views, or when they are too uneven for a useful answer.
    [[nodiscard]] std::optional<double> kilometresPerHour(const SpeedConfig& config) const;

private:
    struct Sample {
        double seconds = 0.0;
        double x = 0.0;  // plate centre from the picture centre, as a share of the picture width
        double y = 0.0;
        double width = 0.0;  // of the box, same unit
    };
    std::vector<Sample> m_samples;  // the newest ones, oldest first
};

} // namespace vpr
