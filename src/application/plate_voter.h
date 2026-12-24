#pragma once
#include "domain/plate_format.h"
#include "domain/types.h"

#include <optional>
#include <string>
#include <vector>

namespace vpr {

struct VoteResult {
    bool valid = false;         // true when the text fits a configured format
    bool partial = false;       // true when known characters fit a format and others are kUnknownCharacter
    std::string canonical;
    std::string display;
    std::string countryCode;
    PlateKind kind = PlateKind::Undetermined;
    float confidence = 0.0F;    // share of the vote weight that supports the winning characters
};

// Keeps the characters of an unsure reading that are at least `minConfidence` sure, and turns the
// others into kUnknownCharacter in their place. Gives nothing when the reader gave no per character
// scores, when fewer than half of the characters are sure, or when the sure characters do not fit a
// format in their positions, so a partial plate still says which country and slot each character is.
// The confidence of the result is the lowest confidence of its sure characters.
[[nodiscard]] std::optional<PlateReading> keepSureCharacters(const PlateReading& reading, float minConfidence,
                                                             const PlateFormatRegistry& formats);

// For a plate that fits no format, such as one of another type: the text with its one unsure character
// turned into kUnknownCharacter. Gives nothing when more than one character is unsure, or when the text is
// too short for a plate, because without a format nothing else tells a plate from other writing.
[[nodiscard]] std::optional<PlateReading> markUnsureCharacter(const PlateReading& reading, float minConfidence);

// Combines the readings of one vehicle across frames. One blurred frame must not decide the plate.
// Readings may be partial (see keepSureCharacters): their sure characters vote in their positions, so
// frames that each miss a different character can still give the whole plate together.
class PlateVoter {
public:
    explicit PlateVoter(const PlateFormatRegistry* formats);

    void add(const PlateReading& reading);
    [[nodiscard]] bool hasReadings() const { return !m_readings.empty(); }
    [[nodiscard]] std::optional<VoteResult> result() const;

private:
    struct Entry {
        std::u32string text;
        float weight = 0.0F;
        std::vector<float> scores;  // per character, empty when the reader gave none

        [[nodiscard]] float voteOf(std::size_t i) const { return scores.empty() ? weight : scores[i]; }
    };

    [[nodiscard]] std::optional<VoteResult> wholeReadingsResult() const;
    [[nodiscard]] std::optional<VoteResult> characterResult() const;
    [[nodiscard]] std::optional<VoteResult> unfittingResult() const;

    const PlateFormatRegistry* m_formats;
    std::vector<Entry> m_readings;
};

} // namespace vpr
