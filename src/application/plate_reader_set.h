#pragma once
#include "domain/plate_format.h"
#include "domain/ports.h"

#include <atomic>
#include <memory>
#include <vector>

namespace vpr {

// Reads a plate with several readers, for example one for Latin letters and one for Persian letters,
// and keeps the reading that fits a configured plate format. Among fitting readings the most confident
// wins. With a minimum character confidence set, a fitting reading below it counts like a partial one:
// then the reading whose sure characters fit a format with the fewest unknown places wins (see keepSureCharacters).
// A reading that fits no format, but is certain in every character, competes with the fitting ones by its
// confidence: it is a plate of another type or country. When nothing fits, the most confident reading is returned, so the passage is still counted as an
// unknown format. Each reader only has to know its own alphabet (OCP): a country with another script
// adds a reader and a format, and nothing here changes.
class PlateReaderSet final : public IPlateReader {
public:
    PlateReaderSet(std::vector<std::shared_ptr<IPlateReader>> readers, PlateFormatRegistry formats,
                   float minCharacterConfidence = 0.0F);

    [[nodiscard]] std::optional<PlateReading> read(const Image& plateCrop) override;
    [[nodiscard]] PlateView readAt(const Image& surroundings, const RectF& box) override;
    // Thread safe, so a user interface can change it while another thread reads.
    void setMinCharacterConfidence(float confidence) { m_minCharacterConfidence = confidence; }

private:
    std::vector<std::shared_ptr<IPlateReader>> m_readers;
    PlateFormatRegistry m_formats;
    std::atomic<float> m_minCharacterConfidence;
};

} // namespace vpr
