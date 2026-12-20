#include "plate_reader_set.h"

#include "plate_voter.h"

#include <algorithm>
#include <tuple>

#include <stdexcept>
#include <utility>

namespace vpr {

PlateReaderSet::PlateReaderSet(std::vector<std::shared_ptr<IPlateReader>> readers, PlateFormatRegistry formats,
                               float minCharacterConfidence)
    : m_readers(std::move(readers))
    , m_formats(std::move(formats))
    , m_minCharacterConfidence(minCharacterConfidence)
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
    // Rank: a sure fitting reading, then the fewest unknown characters in a format, then the confidence.
    using Rank = std::tuple<int, int, float>;
    const float minCharacter = m_minCharacterConfidence;
    std::optional<PlateReading> best;
    Rank bestRank{-1, 0, 0.0F};
    for (const auto& reader : m_readers) {
        auto reading = reader->read(plateCrop);
        if (!reading)
            continue;
        Rank rank{0, 0, reading->confidence};
        if (reading->confidence >= minCharacter && m_formats.classify(reading->text)) {
            rank = {2, 0, reading->confidence};
        } else if (const auto sure = keepSureCharacters(*reading, minCharacter, m_formats)) {
            const std::u32string text = decodeUtf8(sure->text);
            const auto unknown = static_cast<int>(std::count(text.begin(), text.end(), kUnknownCharacter));
            rank = {1, -unknown, sure->confidence};
        }
        if (rank > bestRank) {
            bestRank = rank;
            best = std::move(reading);
        }
    }
    return best;
}

} // namespace vpr
