#pragma once
#include "domain/plate_format.h"
#include "domain/ports.h"
#include "line_crossing.h"
#include "plate_voter.h"
#include "speed_estimator.h"

#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

namespace vpr {

struct PipelineConfig {
    CountingLine line;
    // Plate reading is the slow part. Reading too much starves the tracker, which then loses
    // vehicles, so these two bound its cost. They count processed frames, not source frames.
    int readEveryNFrames = 2;
    int maxPlateReadsPerFrame = 0;  // 0 means every vehicle
    int graceFrames = 5;            // keep reading after the crossing, the plate is often sharpest here
    // Report at the crossing itself when the plate is already read in a configured format, and wait
    // up to graceFrames only for vehicles that have no valid reading, or no speed when it is on. For live
    // displays.
    bool reportWhenRead = false;
    float minPlateConfidence = 0.25F;
    // A reading below this is not trusted as a whole. A blurred plate is often read as a different plate
    // that still fits the format, and "no plate read" is better than a wrong number. Its characters that
    // reach this confidence are still kept in their places (see keepSureCharacters), so one smudged
    // character does not throw away the rest. 0 keeps every reading.
    float minReadingConfidence = 0.0F;
    // Approximate speed from the movement of the plate, off by default. A fast vehicle is in view for a few
    // frames only, so with speed on its plate is searched, not read, in the frames between the reads too.
    SpeedConfig speed;
    int maxPlateSearchesPerFrame = 2;  // for the speed only, on top of the reads
};

struct PassageCounters {
    long crossed = 0;
    long read = 0;        // of every type
    long readPublic = 0;  // of these, public and taxi plates
    long readTaxi = 0;
    long unknownFormat = 0;
    long notVisible = 0;
    long partlyRead = 0;
};

// The use case: frame in, tracked vehicles, one passage event per vehicle at the line.
// Knows only ports, so cameras, models and storage can change without touching it (DIP, OCP).
class PassagePipeline {
public:
    struct Dependencies {
        std::shared_ptr<IVehicleDetector> vehicleDetector;
        std::shared_ptr<IPlateDetector> plateDetector;
        std::shared_ptr<IPlateReader> plateReader;
        std::shared_ptr<ITracker> tracker;
        std::shared_ptr<IPassageSink> sink;
        // Optional. Without it the type and colour of the vehicles stay undetermined.
        std::shared_ptr<IVehicleClassifier> vehicleClassifier = nullptr;
    };

    PassagePipeline(Dependencies deps, PlateFormatRegistry formats, PipelineConfig config = {});

    TrackUpdate process(const Frame& frame);
    void flush();  // emits vehicles that crossed and are still waiting, call at end of stream

    void setLine(const CountingLine& line) { m_crossing.setLine(line); }
    // Applies from the next plate read. Readings already voted on stay.
    void setMinReadingConfidence(float confidence) { m_config.minReadingConfidence = confidence; }
    // 0 turns the speed off. Applies from the next vehicle that is reported.
    void setCameraAngle(double degrees) { m_config.speed.cameraAngleDegrees = degrees; }
    [[nodiscard]] const CountingLine& line() const { return m_crossing.line(); }
    [[nodiscard]] const PassageCounters& counters() const { return m_counters; }

private:
    // 0 no plate yet, 1 cut by the edge of the picture, 2 fits no format, 3 fits one partly, 4 fits one.
    using PlateRank = std::pair<int, double>;

    struct VehicleState {
        explicit VehicleState(const PlateFormatRegistry* formats) : voter(formats) {}
        PlateVoter voter;
        Image vehicleImage;
        Image plateImage;
        // The best plate view so far: how complete it is first, then area x confidence.
        PlateRank plateRank{0, 0.0};
        double largestArea = 0.0;
        // For the type and colour: the largest view that shows the whole vehicle.
        Image wholeVehicle;
        double wholeVehicleColours = 0.0;  // colourStrength() of that frame
        double cameraColours = 0.0;        // the same without the vehicles in it
        std::pair<bool, double> wholeVehicleRank{false, 0.0};
        VehicleClassScores classes;  // summed over the frames
        std::int64_t lastReadFrame = -1;
        std::int64_t lastSearchFrame = -1;
        SpeedEstimator speed;
        bool crossed = false;
        bool emitted = false;
        int framesSinceCrossing = 0;
        std::int64_t crossingTimestampMs = 0;
        CrossingDirection direction = CrossingDirection::Forward;
    };

    // The vehicles whose turn it is, `most` of them (0 means all). `lastTurn` tells when each had its last one.
    [[nodiscard]] std::vector<const Track*> tracksInTurn(const std::vector<Track>& active, const Image& image, int most,
                                                         std::int64_t VehicleState::*lastTurn) const;
    // Finds the plate of a vehicle. Boxes are in frame coordinates.
    [[nodiscard]] std::optional<Detection> findPlate(const Image& frameImage, const RectF& area, const Track& track,
                                                     const std::vector<Track>& active) const;
    void readPlate(const Image& frameImage, const Track& track, const std::vector<Track>& active, VehicleState& state);
    void searchPlatesForSpeed(const Image& frameImage, const std::vector<Track>& active);
    void keepWholeVehicle(const Image& frameImage, const std::vector<Track>& active);
    void describeVehicle(const VehicleState& state, PassageEvent& event);
    void emitPassage(int trackId, VehicleState& state);

    Dependencies m_deps;
    PlateFormatRegistry m_formats;
    PipelineConfig m_config;
    LineCrossingDetector m_crossing;
    PassageCounters m_counters;
    std::int64_t m_processedFrames = 0;
    std::unordered_map<int, VehicleState> m_vehicles;
};

} // namespace vpr
