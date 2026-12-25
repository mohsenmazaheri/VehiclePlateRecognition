#pragma once
// Ports: the only way the application layer reaches the outside world.
// Each interface has one job (ISP), and the core depends on these, never on an adapter (DIP).
#include "types.h"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace vpr {

class IVehicleDetector {
public:
    virtual ~IVehicleDetector() = default;
    [[nodiscard]] virtual std::vector<Detection> detect(const Image& frame) = 0;
};

class IPlateDetector {
public:
    virtual ~IPlateDetector() = default;
    // Boxes are relative to the given vehicle crop.
    [[nodiscard]] virtual std::vector<Detection> detect(const Image& vehicleCrop) = 0;
};

inline constexpr std::size_t kVehicleColours = 7;

// What a model makes of the picture of one vehicle.
struct VehicleLook {
    float heavy = 0.5F;  // chance that it is a truck or a bus
    // Share of each colour, in the order of VehicleColour from White on. All 0 when no colour can be told.
    // For a pale camera vehicleColourOf() looks at the pixels too.
    std::array<float, kVehicleColours> colours{};
};

class IVehicleClassifier {
public:
    virtual ~IVehicleClassifier() = default;
    // colourStrength: of the whole camera picture, see colourStrength() in application/vehicle_look.h.
    // The same paint looks far paler through one camera than through another.
    [[nodiscard]] virtual VehicleLook classify(const Image& vehicle, double colourStrength) = 0;
};

// Where the plate is, and what it says.
struct PlateView {
    RectF box;
    std::optional<PlateReading> reading;
};

class IPlateReader {
public:
    virtual ~IPlateReader() = default;
    [[nodiscard]] virtual std::optional<PlateReading> read(const Image& plateCrop) = 0;
    // Reads the plate at `box` of a larger picture. A detected box can cut the first or last character.
    // A reader that sees the characters outside it returns the corrected box; the others return `box`.
    [[nodiscard]] virtual PlateView readAt(const Image& surroundings, const RectF& box)
    {
        return {box, read(surroundings.crop(box))};
    }
};

class ITracker {
public:
    virtual ~ITracker() = default;
    [[nodiscard]] virtual TrackUpdate update(const std::vector<Detection>& detections,
                                             std::int64_t timestampMs) = 0;
};

// Any camera or video: file, webcam, RTSP, vendor SDK. Implement this to add a new one.
class IFrameSource {
public:
    using FrameHandler = std::function<void(const Frame&)>;
    using ErrorHandler = std::function<void(const std::string&)>;
    using FinishedHandler = std::function<void()>;

    virtual ~IFrameSource() = default;
    // onFrame may run on any thread. onFinished runs when a finite source (a file) ends.
    virtual void start(FrameHandler onFrame, ErrorHandler onError, FinishedHandler onFinished) = 0;
    virtual void stop() = 0;
    // A file can wait while its frames are worked on, so none has to be skipped. A live camera cannot.
    [[nodiscard]] virtual bool canWait() const { return false; }
    virtual void setWaiting(bool /*waiting*/) {}
};

class IPassageSink {
public:
    virtual ~IPassageSink() = default;
    virtual void onPassage(const PassageEvent& event) = 0;
};

struct PassageQuery {
    std::string plateContains;
    int limit = 200;
};

struct StoredPassage {
    std::int64_t id = 0;
    std::int64_t timestampMs = 0;
    PassageStatus status = PassageStatus::NotVisible;
    std::string plateText;
    std::string displayText;
    std::string countryCode;
    PlateKind kind = PlateKind::Undetermined;
    float confidence = 0.0F;
    std::optional<double> speedKmh;
    VehicleType vehicleType = VehicleType::Undetermined;
    VehicleColour vehicleColour = VehicleColour::Undetermined;
    std::string vehicleImagePath;
};

class IPassageRepository {
public:
    virtual ~IPassageRepository() = default;
    [[nodiscard]] virtual std::vector<StoredPassage> search(const PassageQuery& query) = 0;
    // Plates are personal data: retention is a first class operation. Returns rows removed.
    virtual int purgeOlderThan(std::int64_t timestampMs) = 0;
};

} // namespace vpr
