#include "combined_plate_reader.h"

#include <algorithm>
#include <map>
#include <stdexcept>
#include <utility>

namespace vpr {

namespace {

constexpr float kOneReaderLimit = 0.98F;  // one reader alone is never quite certain, however sure it says it is
constexpr float kSure = 0.75F;        // above this, readers are believed even against the format
// Whole numbers, because the way back through the table compares sums for equality.
constexpr int kMismatchCost = 5;      // less than two gaps, so different characters share a place
constexpr int kGapCost = 3;
constexpr std::size_t kMaxExtra = 2;  // places that may be left out

struct Character {
    char32_t value = 0;
    float confidence = 0.0F;
};
using Line = std::vector<Character>;

// One place of the plate: how much the readers believe in each character there.
struct Place {
    std::map<char32_t, float> belief;
    int readers = 0;

    void add(const Character& c)
    {
        float& value = belief[c.value];
        value = 1.0F - (1.0F - value) * (1.0F - c.confidence);
        ++readers;
    }
    [[nodiscard]] char32_t strongest() const
    {
        return std::max_element(belief.begin(), belief.end(),
                                [](const auto& a, const auto& b) { return a.second < b.second; })->first;
    }
    // Not a character of the plate as far as the readers can tell: an edge or a screw seen as one.
    [[nodiscard]] bool doubtful() const
    {
        return (readers == 1 || belief.size() > 1) && confidence(strongest(), [](char32_t) { return true; }) < kSure;
    }
    // Probability of `value` when only characters accepted by `allowed` are possible.
    template <typename Allowed>
    [[nodiscard]] float confidence(char32_t value, Allowed allowed) const
    {
        const auto weight = [this](char32_t candidate) {
            float product = 1.0F;
            for (const auto& [c, p] : belief)
                product *= c == candidate ? p : 1.0F - p;
            return product;
        };
        float total = 0.0F;
        float none = 1.0F;
        for (const auto& [c, p] : belief) {
            none *= 1.0F - p;
            if (allowed(c))
                total += weight(c);
        }
        total += none;
        return total > 0.0F ? weight(value) / total : 0.0F;
    }
};

Line toLine(const PlateReading& reading)
{
    const std::u32string raw = decodeUtf8(reading.text);
    const bool scored = reading.characterConfidences.size() == raw.size();
    Line line;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const std::u32string c = PlateFormatRegistry::normalize(encodeUtf8(raw.substr(i, 1)));
        if (c.size() == 1) {
            const float score = scored ? reading.characterConfidences[i] : reading.confidence;
            line.push_back({c[0], std::clamp(score, 0.01F, kOneReaderLimit)});
        }
    }
    return line;
}

// Lines the characters up with the places found so far, with the fewest gaps and mismatches.
std::vector<Place> addLine(const std::vector<Place>& places, const Line& line)
{
    const std::size_t n = places.size();
    const std::size_t m = line.size();
    std::vector<std::vector<int>> cost(n + 1, std::vector<int>(m + 1, 0));
    for (std::size_t i = 1; i <= n; ++i)
        cost[i][0] = static_cast<int>(i) * kGapCost;
    for (std::size_t j = 1; j <= m; ++j)
        cost[0][j] = static_cast<int>(j) * kGapCost;
    const auto pairCost = [&](std::size_t i, std::size_t j) {
        return places[i - 1].belief.contains(line[j - 1].value) ? 0 : kMismatchCost;
    };
    for (std::size_t i = 1; i <= n; ++i) {
        for (std::size_t j = 1; j <= m; ++j) {
            cost[i][j] = std::min({cost[i - 1][j - 1] + pairCost(i, j), cost[i - 1][j] + kGapCost,
                                   cost[i][j - 1] + kGapCost});
        }
    }

    std::vector<Place> out;
    std::size_t i = n;
    std::size_t j = m;
    while (i > 0 || j > 0) {
        if (i > 0 && j > 0 && cost[i][j] == cost[i - 1][j - 1] + pairCost(i, j)) {
            out.push_back(places[--i]);
            out.back().add(line[--j]);
        } else if (i > 0 && cost[i][j] == cost[i - 1][j] + kGapCost) {
            out.push_back(places[--i]);
        } else {
            out.emplace_back();
            out.back().add(line[--j]);
        }
    }
    std::reverse(out.begin(), out.end());
    return out;
}

struct Fit {
    Line line;
    double score = -1.0;
    std::size_t agreed = 0;
};

// The best way to put the places into the format, leaving out at most kMaxExtra places that a single
// reader saw or that are doubtful. `from` and `slot` walk through both.
void fitPlaces(const std::vector<Place>& places, const IPlateFormat& format, std::size_t from, Fit current, Fit& best)
{
    const std::size_t slot = current.line.size();
    if (slot == format.length() && from == places.size()) {
        if (current.score > best.score)
            best = std::move(current);
        return;
    }
    if (from == places.size() || places.size() - from < format.length() - slot)
        return;

    const Place& place = places[from];
    const char32_t strongest = place.strongest();
    if (slot < format.length()) {
        const auto allowed = [&](char32_t c) { return format.accepts(slot, c); };
        const auto any = [](char32_t) { return true; };
        // A letter can be mistaken for a digit, and the slot settles that. Another letter that this
        // format does not use stays a real alternative, because plates of other types do use it.
        const bool digitSlot = format.accepts(slot, U'0');
        const auto possible = [&](char32_t c) { return allowed(c) || (c >= U'0' && c <= U'9') == digitSlot; };
        std::optional<Character> chosen;
        if (allowed(strongest) || place.confidence(strongest, any) < kSure) {
            for (const auto& [c, belief] : place.belief) {
                if (!allowed(c))
                    continue;
                const float confidence = place.confidence(c, possible);
                if (!chosen || confidence > chosen->confidence)
                    chosen = Character{c, confidence};
            }
        }
        if (chosen) {
            Fit next = current;
            next.line.push_back(*chosen);
            next.score += chosen->confidence;
            next.agreed += place.readers > 1 && place.belief.size() == 1 ? 1 : 0;
            fitPlaces(places, format, from + 1, std::move(next), best);
        }
    }
    if ((place.readers == 1 || place.doubtful()) && places.size() - from > format.length() - slot) {
        current.score -= place.belief.at(strongest);
        fitPlaces(places, format, from + 1, std::move(current), best);
    }
}

// The joint text of readings that fit no format together, such as a plate of another type. Doubtful
// places that only one reader saw, or that stand at an end of the plate, are left out. Empty when the readings share less than half.
Line jointText(const std::vector<Place>& places)
{
    Line line;
    std::size_t agreed = 0;
    for (std::size_t i = 0; i < places.size(); ++i) {
        const Place& place = places[i];
        const char32_t c = place.strongest();
        const float confidence = place.confidence(c, [](char32_t) { return true; });
        const bool atEnd = i == 0 || i + 1 == places.size();
        if (place.doubtful() && (place.readers == 1 || atEnd))
            continue;
        line.push_back({c, confidence});
        agreed += place.readers > 1 && place.belief.size() == 1 ? 1 : 0;
    }
    if (agreed * 2 < places.size())
        line.clear();
    return line;
}

PlateReading toReading(const Line& line)
{
    std::u32string text;
    std::vector<float> scores;
    for (const Character& c : line) {
        text.push_back(c.value);
        scores.push_back(c.confidence);
    }
    return {encodeUtf8(text), *std::min_element(scores.begin(), scores.end()), scores};
}

} // namespace

std::optional<PlateReading> combineReadings(const std::vector<PlateReading>& readings, const PlateFormatRegistry& formats)
{
    const PlateReading* single = nullptr;
    bool singleFits = false;
    std::vector<Place> places;
    std::size_t used = 0;
    for (const PlateReading& reading : readings) {
        const bool fits = formats.classify(reading.text).has_value();
        if (!single || std::pair(fits, reading.confidence) > std::pair(singleFits, single->confidence)) {
            single = &reading;
            singleFits = fits;
        }
        if (const Line line = toLine(reading); !line.empty()) {
            places = addLine(places, line);
            ++used;
        }
    }
    if (!single)
        return std::nullopt;
    const auto alone = [single] {
        PlateReading reading = *single;
        reading.confidence = std::min(reading.confidence, kOneReaderLimit);
        for (float& score : reading.characterConfidences)
            score = std::min(score, kOneReaderLimit);
        return reading;
    };
    if (used < 2)
        return alone();

    Fit best;
    for (const auto& format : formats.formats()) {
        if (places.size() < format->length() || places.size() > format->length() + kMaxExtra)
            continue;
        Fit fit;
        Fit start;
        start.score = static_cast<double>(kMaxExtra);  // keeps the score positive when places are left out
        fitPlaces(places, *format, 0, start, fit);
        // Readings that share less than half of the plate are not two views of the same text.
        if (fit.agreed * 2 >= format->length() && fit.score > best.score)
            best = std::move(fit);
    }
    if (!best.line.empty())
        return toReading(best.line);
    // Together they fit no format: a plate of another type, or readers of a different mind, which the
    // confidence of the joint text shows.
    const Line joint = jointText(places);
    return joint.empty() ? alone() : toReading(joint);
}

CombinedPlateReader::CombinedPlateReader(std::vector<std::shared_ptr<IPlateReader>> readers, PlateFormatRegistry formats)
    : m_readers(std::move(readers)), m_formats(std::move(formats))
{
    if (m_readers.empty())
        throw std::invalid_argument("CombinedPlateReader needs at least one reader");
    for (const auto& reader : m_readers) {
        if (!reader)
            throw std::invalid_argument("CombinedPlateReader: a reader is missing");
    }
}

std::optional<PlateReading> CombinedPlateReader::read(const Image& plateCrop)
{
    return readAt(plateCrop, wholeOf(plateCrop)).reading;
}

PlateView CombinedPlateReader::readAt(const Image& surroundings, const RectF& box)
{
    PlateView view{box, std::nullopt};
    std::vector<PlateReading> readings;
    for (const auto& reader : m_readers) {
        PlateView next = reader->readAt(surroundings, view.box);
        view.box = next.box;
        if (next.reading)
            readings.push_back(std::move(*next.reading));
    }
    view.reading = combineReadings(readings, m_formats);
    return view;
}

} // namespace vpr
