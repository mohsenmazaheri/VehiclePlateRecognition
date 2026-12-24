#pragma once
#include "domain/plate_format.h"
#include "domain/ports.h"

#include <memory>
#include <optional>
#include <vector>

namespace vpr {

// Joins several readings of the same plate picture, made by readers of the same script, character by
// character. The readings are lined up first, so one that missed a character still helps with the
// others. In each place the characters of the readers are weighed by their confidence: agreeing readers
// strengthen each other, and when they disagree the surer one wins but loses confidence, so a real
// doubt ends below the reading threshold and stays unknown. A character that cannot stand in its place
// of the format, such as a B among digits, gives way to one that can, unless the readers are sure of
// it: then the plate is of another type and is not bent into this format.
//
// Readings that fit no format together give their joint text, for example a plate of another type. When
// they have too little in common, the best single reading is returned. Gives nothing only when there
// are no readings.
[[nodiscard]] std::optional<PlateReading> combineReadings(const std::vector<PlateReading>& readings,
                                                          const PlateFormatRegistry& formats);

// Runs several readers of one script on a plate and combines what they read. A reader that finds the
// characters one by one goes first: the box it corrects is the one the next readers get.
class CombinedPlateReader final : public IPlateReader {
public:
    CombinedPlateReader(std::vector<std::shared_ptr<IPlateReader>> readers, PlateFormatRegistry formats);

    [[nodiscard]] std::optional<PlateReading> read(const Image& plateCrop) override;
    [[nodiscard]] PlateView readAt(const Image& surroundings, const RectF& box) override;

private:
    std::vector<std::shared_ptr<IPlateReader>> m_readers;
    PlateFormatRegistry m_formats;
};

} // namespace vpr
