#pragma once
// Input and output handling of the vehicle attributes model. No model runtime here.
#include "domain/ports.h"

#include <cstddef>
#include <vector>

namespace vpr::attributes {

inline constexpr int kInputSize = 72;
inline constexpr std::size_t kTypes = 4;  // car, van, truck, bus

// How much of the colour is kept before the model sees the vehicle. With a strong camera, blue sky mirrored
// in dark paint makes black cars blue, and less colour prevents most of it. A pale camera needs all it has.
[[nodiscard]] double saturationFor(double colourStrength);

// Fills `tensor` with height x width x 3 floats, BGR, 0 to 255. Every pixel is the mean of the area it
// covers. `top` leaves out that share of the picture from above.
void prepareInput(const Image& vehicle, double top, double saturation, std::vector<float>& tensor);

// types: from the whole vehicle. colours: from the whole vehicle and from the part below the windscreen,
// kVehicleColours values each.
[[nodiscard]] VehicleLook decode(const float* types, const float* wholeColours, const float* lowerColours,
                                 double colourStrength);

} // namespace vpr::attributes
