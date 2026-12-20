#include "plate_reader_set.h"

#include <stdexcept>
#include <utility>

namespace vpr {

PlateReaderSet::PlateReaderSet(std::vector<std::shared_ptr<IPlateReader>> readers, PlateFormatRegistry formats)
    : m_readers(std::move(readers))
    , m_formats(std::move(formats))
{
    if (m_readers.empty())
        throw std::invalid_argument("PlateReaderSet needs at least one reader");
    for (const auto& reader : m_readers) {
        if (!reader)
            throw std::invalid_argument("PlateReaderSet: a reader is missing");
    }
}

std::optional<PlateReading> PlateReaderSet::read(const Image& plateCrop)
{
    std::optional<PlateReading> bestFitting;
    std::optional<PlateReading> bestAny;
    for (const auto& reader : m_readers) {
        auto reading = reader->read(plateCrop);
        if (!reading)
            continue;
        if (m_formats.classify(reading->text) && (!bestFitting || reading->confidence > bestFitting->confidence))
            bestFitting = reading;
        if (!bestAny || reading->confidence > bestAny->confidence)
            bestAny = std::move(reading);
    }
    return bestFitting ? bestFitting : bestAny;
}

} // namespace vpr
