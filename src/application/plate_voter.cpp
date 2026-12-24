#include "plate_voter.h"

#include <algorithm>
#include <map>
#include <numeric>

namespace vpr {

namespace {

constexpr std::size_t kMisreadDistance = 2;
constexpr std::size_t kShortestPlate = 5;

std::size_t editDistance(const std::u32string& a, const std::u32string& b)
{
    std::vector<std::size_t> row(b.size() + 1);
    std::iota(row.begin(), row.end(), std::size_t{0});
    for (std::size_t i = 1; i <= a.size(); ++i) {
        std::size_t diagonal = row[0];
        row[0] = i;
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const std::size_t above = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, diagonal + (a[i - 1] == b[j - 1] ? 0 : 1)});
            diagonal = above;
        }
    }
    return row[b.size()];
}

bool hasUnknown(const std::u32string& text)
{
    return text.find(kUnknownCharacter) != std::u32string::npos;
}

} // namespace

std::optional<PlateReading> keepSureCharacters(const PlateReading& reading, float minConfidence,
                                               const PlateFormatRegistry& formats)
{
    std::u32string text = decodeUtf8(reading.text);
    if (text.empty() || reading.characterConfidences.size() != text.size())
        return std::nullopt;

    std::size_t sure = 0;
    float lowest = 1.0F;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (reading.characterConfidences[i] >= minConfidence) {
            ++sure;
            lowest = std::min(lowest, reading.characterConfidences[i]);
        } else {
            text[i] = kUnknownCharacter;
        }
    }
    if (sure * 2 < text.size())
        return std::nullopt;

    const std::string kept = encodeUtf8(text);
    if (sure == text.size() ? !formats.classify(kept) : !formats.classifyPartly(kept))
        return std::nullopt;
    std::vector<float> confidences = reading.characterConfidences;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == kUnknownCharacter)
            confidences[i] = 0.0F;
    }
    return PlateReading{kept, lowest, std::move(confidences)};
}

std::optional<PlateReading> markUnsureCharacter(const PlateReading& reading, float minConfidence)
{
    std::u32string text = decodeUtf8(reading.text);
    if (text.size() < kShortestPlate || reading.characterConfidences.size() != text.size())
        return std::nullopt;
    PlateReading marked{{}, 1.0F, reading.characterConfidences};
    int unsure = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (marked.characterConfidences[i] >= minConfidence) {
            marked.confidence = std::min(marked.confidence, marked.characterConfidences[i]);
            continue;
        }
        ++unsure;
        text[i] = kUnknownCharacter;
        marked.characterConfidences[i] = 0.0F;
    }
    if (unsure > 1)
        return std::nullopt;
    marked.text = encodeUtf8(text);
    return marked;
}

PlateVoter::PlateVoter(const PlateFormatRegistry* formats) : m_formats(formats) {}

void PlateVoter::add(const PlateReading& reading)
{
    std::u32string text = PlateFormatRegistry::normalize(reading.text);
    if (text.empty())
        return;
    // Each character votes with its own confidence, so one weak character does not weaken the rest.
    std::vector<float> scores;
    if (reading.characterConfidences.size() == text.size())
        scores = reading.characterConfidences;
    for (float& score : scores)
        score = std::max(score, 0.01F);
    m_readings.push_back({std::move(text), reading.confidence > 0.0F ? reading.confidence : 0.01F, std::move(scores)});
}

std::optional<VoteResult> PlateVoter::result() const
{
    // Whole readings decide when they give a plate in a format. Otherwise the sure characters of all
    // readings, partial ones included, vote position by position. Otherwise the text of the whole
    // readings is returned as an unknown format.
    const auto whole = wholeReadingsResult();
    if (whole && whole->valid)
        return whole;
    // Like the whole readings, the character vote only counts when most of the weight is behind
    // readings that fit a format, or a neighbouring vehicle's plate could win over a bus plate.
    float fitting = 0.0F;
    float total = 0.0F;
    for (const Entry& e : m_readings) {
        total += e.weight;
        const std::string text = encodeUtf8(e.text);
        if (m_formats->classify(text) || m_formats->classifyPartly(text))
            fitting += e.weight;
    }
    if (fitting >= total / 2.0F) {
        if (auto characters = characterResult())
            return characters;
    }
    return whole ? whole : unfittingResult();
}

// Only readings with an unknown character are left, and they fit no format: their text is still worth
// showing. Each position takes the most weighted sure character.
std::optional<VoteResult> PlateVoter::unfittingResult() const
{
    std::map<std::size_t, float> lengthWeight;
    for (const Entry& e : m_readings) {
        if (!m_formats->classifyPartly(encodeUtf8(e.text)))
            lengthWeight[e.text.size()] += e.weight;
    }
    if (lengthWeight.empty())
        return std::nullopt;
    const auto length = std::max_element(lengthWeight.begin(), lengthWeight.end(), [](const auto& a, const auto& b) {
                            return a.second < b.second;
                        })->first;

    std::u32string voted(length, kUnknownCharacter);
    float supported = 0.0F;
    float total = 0.0F;
    for (std::size_t i = 0; i < length; ++i) {
        std::map<char32_t, float> votes;
        for (const Entry& e : m_readings) {
            if (e.text.size() == length && e.text[i] != kUnknownCharacter) {
                votes[e.text[i]] += e.voteOf(i);
                total += e.voteOf(i);
            }
        }
        float bestVote = 0.0F;
        for (const auto& [c, weight] : votes) {
            if (weight > bestVote) {
                bestVote = weight;
                voted[i] = c;
            }
        }
        supported += bestVote;
    }
    VoteResult out;
    out.canonical = encodeUtf8(voted);
    out.display = out.canonical;
    out.confidence = total > 0.0F ? supported / total : 0.0F;
    return out;
}

// Character voting over the readings that fit a format fully or partly: each position takes the most
// weighted sure character, or stays unknown when no reading was sure of it.
std::optional<VoteResult> PlateVoter::characterResult() const
{
    std::vector<const Entry*> pool;
    std::map<std::size_t, float> lengthWeight;
    for (const Entry& e : m_readings) {
        const std::string text = encodeUtf8(e.text);
        if (m_formats->classify(text) || m_formats->classifyPartly(text)) {
            pool.push_back(&e);
            lengthWeight[e.text.size()] += e.weight;
        }
    }
    if (pool.empty())
        return std::nullopt;
    const auto length = std::max_element(lengthWeight.begin(), lengthWeight.end(), [](const auto& a, const auto& b) {
                            return a.second < b.second;
                        })->first;

    std::u32string voted(length, kUnknownCharacter);
    float supported = 0.0F;
    float total = 0.0F;
    for (std::size_t i = 0; i < length; ++i) {
        std::map<char32_t, float> votes;
        for (const Entry* e : pool) {
            if (e->text.size() == length && e->text[i] != kUnknownCharacter) {
                votes[e->text[i]] += e->voteOf(i);
                total += e->voteOf(i);
            }
        }
        float bestVote = 0.0F;
        for (const auto& [c, weight] : votes) {
            if (weight > bestVote) {
                bestVote = weight;
                voted[i] = c;
            }
        }
        supported += bestVote;
    }

    const std::string text = encodeUtf8(voted);
    const bool complete = !hasUnknown(voted);
    const auto match = complete ? m_formats->classify(text) : m_formats->classifyPartly(text);
    if (!match)
        return std::nullopt;
    VoteResult out;
    out.valid = complete;
    out.partial = !complete;
    out.canonical = match->canonical;
    out.display = match->display;
    out.countryCode = match->countryCode;
    out.kind = match->kind;
    out.confidence = total > 0.0F ? supported / total : 0.0F;
    return out;
}

std::optional<VoteResult> PlateVoter::wholeReadingsResult() const
{
    std::vector<Entry> readings;
    for (const Entry& e : m_readings) {
        if (!hasUnknown(e.text))
            readings.push_back(e);
    }
    if (readings.empty())
        return std::nullopt;

    // Readings that fit a format are trusted first. Others only count when nothing fits.
    std::vector<Entry> pool;
    float validWeight = 0.0F;
    float totalWeight = 0.0F;
    for (const Entry& e : readings) {
        totalWeight += e.weight;
        if (m_formats->classify(encodeUtf8(e.text))) {
            pool.push_back(e);
            validWeight += e.weight;
        }
    }

    // That trust only holds while the other readings look like misreads of the valid ones. When most
    // of the weight is on a clearly different text, such as a bus plate that fits no format, a few
    // valid readings probably came from a neighbouring vehicle and must not win.
    if (!pool.empty() && validWeight < totalWeight / 2.0F) {
        const Entry& strongest = *std::max_element(pool.begin(), pool.end(), [](const Entry& a, const Entry& b) {
            return a.weight < b.weight;
        });
        float related = validWeight;
        for (const Entry& e : readings) {
            if (!m_formats->classify(encodeUtf8(e.text)) && editDistance(e.text, strongest.text) <= kMisreadDistance)
                related += e.weight;
        }
        if (related < totalWeight / 2.0F)
            pool.clear();
    }

    const bool anyValid = !pool.empty();
    if (!anyValid)
        pool = readings;

    std::map<std::size_t, float> lengthWeight;
    for (const Entry& e : pool)
        lengthWeight[e.text.size()] += e.weight;
    std::size_t length = 0;
    float bestLength = -1.0F;
    for (const auto& [len, weight] : lengthWeight) {
        if (weight > bestLength) {
            bestLength = weight;
            length = len;
        }
    }

    std::u32string voted(length, U'?');
    float supported = 0.0F;
    float total = 0.0F;
    for (std::size_t i = 0; i < length; ++i) {
        std::map<char32_t, float> votes;
        float positionTotal = 0.0F;
        for (const Entry& e : pool) {
            if (e.text.size() == length) {
                votes[e.text[i]] += e.voteOf(i);
                positionTotal += e.voteOf(i);
            }
        }
        float bestVote = -1.0F;
        for (const auto& [c, weight] : votes) {
            if (weight > bestVote) {
                bestVote = weight;
                voted[i] = c;
            }
        }
        supported += bestVote;
        total += positionTotal;
    }

    VoteResult out;
    out.confidence = total > 0.0F ? supported / total : 0.0F;
    const auto fill = [&out](const PlateMatch& match) {
        out.valid = true;
        out.canonical = match.canonical;
        out.display = match.display;
        out.countryCode = match.countryCode;
        out.kind = match.kind;
    };

    if (const auto match = m_formats->classify(encodeUtf8(voted))) {
        fill(*match);
        return out;
    }

    // Character voting can mix two formats. Fall back to the strongest single valid reading.
    if (anyValid) {
        const Entry* best = nullptr;
        for (const Entry& e : pool) {
            if (!best || e.weight > best->weight)
                best = &e;
        }
        if (const auto match = m_formats->classify(encodeUtf8(best->text))) {
            fill(*match);
            return out;
        }
    }

    out.canonical = encodeUtf8(voted);
    out.display = out.canonical;
    return out;
}

} // namespace vpr
