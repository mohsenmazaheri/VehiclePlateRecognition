#pragma once
#include "geometry.h"
#include "image.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vpr {

struct Frame {
    Image image;
    std::int64_t index = 0;
};

struct Detection {
    RectF box;
    float confidence = 0.0F;
};

struct Track {
    int id = 0;
    RectF box;
    float confidence = 0.0F;
    // Bottom centre of the very first box. A track is reported only after a few detections, and a fast
    // vehicle can pass the line before that, so the crossing is measured from here.
    std::optional<PointF> start = std::nullopt;
};

struct TrackUpdate {
    std::vector<Track> active;  // confirmed tracks matched in this frame
    std::vector<int> removed;   // tracks that ended in this frame
};

struct PlateReading {
    PlateReading() = default;
    PlateReading(std::string readText, float readConfidence, std::vector<float> perCharacter = {})
        : text(std::move(readText)), confidence(readConfidence), characterConfidences(std::move(perCharacter)) {}

    std::string text;           // UTF-8, as produced by the reader
    float confidence = 0.0F;    // of the whole plate: the lowest character confidence
    // One per character of text, so unsure characters can be set aside while the sure ones are kept.
    // Empty when the reader gives no per character scores.
    std::vector<float> characterConfidences;
};

enum class PassageStatus {
    Read,           // plate read and valid for a configured country format
    UnknownFormat,  // something was read, but it fits no configured format
    NotVisible,     // the vehicle crossed the line and no plate text was obtained
    PartlyRead      // some characters read, each in its place of a country format, the rest shown as '?'
};

enum class CrossingDirection { Forward, Backward };

struct PassageEvent {
    std::int64_t timestampMs = 0;
    int trackId = 0;
    PassageStatus status = PassageStatus::NotVisible;
    CrossingDirection direction = CrossingDirection::Forward;
    std::string plateText;      // canonical text, without separators
    std::string displayText;    // for people, for example "12 AB 345"
    std::string countryCode;    // "AM", "IR" or empty
    float confidence = 0.0F;
    Image vehicleImage;
    Image plateImage;
};

} // namespace vpr
