#include "plate_reader_set.h"

#include "plate_voter.h"

#include <algorithm>
#include <tuple>

#include <stdexcept>
#include <utility>

namespace vpr {

namespace {

// Only readers that confirm each other get here, because combineReadings never takes one reader alone as
// more than 0.98 sure. The confidence of a reading is that of its least sure character.
constexpr float kCertain = 0.985F;
constexpr std::size_t kPlateLength = 5;

} // namespace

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
    return readAt(plateCrop, wholeOf(plateCrop)).reading;
}

PlateView PlateReaderSet::readAt(const Image& surroundings, const RectF& box)
{
    // Rank: a sure fitting reading, then the fewest unknown characters in a format, then the confidence.
    using Rank = std::tuple<int, int, float>;
    const float minCharacter = m_minCharacterConfidence;
    PlateView best{box, std::nullopt};
    Rank bestRank{-1, 0, 0.0F};
    for (const auto& reader : m_readers) {
        PlateView view = reader->readAt(surroundings, box);
        const auto& reading = view.reading;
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
        // Readers of one script that agree on every character have most likely read a plate of another type
        // or country. A less sure reading of the other script that happens to fit must not replace it.
        if (std::get<0>(rank) < 2 && reading->confidence >= kCertain && decodeUtf8(reading->text).size() >= kPlateLength)
            rank = {2, 0, reading->confidence};
        if (rank > bestRank) {
            bestRank = rank;
            best = std::move(view);
        }
    }
    return best;
}

} // namespace vpr
