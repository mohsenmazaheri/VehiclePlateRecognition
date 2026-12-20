#pragma once
#include "domain/plate_format.h"
#include "domain/ports.h"

#include <memory>
#include <vector>

namespace vpr {

// Reads a plate with several readers, for example one for Latin letters and one for Persian letters,
// and keeps the reading that fits a configured plate format. Among fitting readings the most confident
// wins. When none fits, the most confident reading is returned, so the passage is still counted as an
// unknown format. Each reader only has to know its own alphabet (OCP): a country with another script
// adds a reader and a format, and nothing here changes.
class PlateReaderSet final : public IPlateReader {
public:
    PlateReaderSet(std::vector<std::shared_ptr<IPlateReader>> readers, PlateFormatRegistry formats);

    [[nodiscard]] std::optional<PlateReading> read(const Image& plateCrop) override;

private:
    std::vector<std::shared_ptr<IPlateReader>> m_readers;
    PlateFormatRegistry m_formats;
};

} // namespace vpr
