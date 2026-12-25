#pragma once
// From what the models say about one vehicle to the type and colour that are reported.
#include "domain/ports.h"

#include <vector>

namespace vpr {

// How colourful the picture of a camera is: the difference between the strongest and the weakest of the
// three colours of a pixel, 0 to 255, that a quarter of the pixels exceed. About 0 for a black and white
// picture, 2 to 9 for the pale road cameras seen so far and 22 to 44 for a phone. Pixels inside `leaveOut` do
// not count, unless they fill nearly the whole picture: one red truck near the camera must not change what is
// thought of the camera.
[[nodiscard]] double colourStrength(const Image& frame, const std::vector<RectF>& leaveOut = {});

// Light or heavy, from three signs that are often wrong alone: the look of the vehicle, the classes the
// detector gave it over its frames, and in Iran the type of its plate, since trucks and buses carry the
// public one (letter ع) and private cars never do. Undetermined when they do not settle it.
[[nodiscard]] VehicleType vehicleTypeOf(const VehicleLook& look, const VehicleClassScores& classes,
                                        const std::string& countryCode, PlateKind plate);

// The strongest colour of the look, when it has at least half of the whole.
//
// A pale camera is another matter. The model has seen only strong colours in its training and takes many blue,
// yellow and red vehicles of such a camera for white or gray. Their paint still differs clearly from the gray
// road, so there the pixels of `vehicle` tell whether it is yellow, red, green or blue, and the look only
// chooses between white, gray and black. `cameraColours` is colourStrength() without the vehicles.
[[nodiscard]] VehicleColour vehicleColourOf(const VehicleLook& look, const Image& vehicle, double cameraColours);

} // namespace vpr
