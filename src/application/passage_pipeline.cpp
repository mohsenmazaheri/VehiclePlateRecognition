#include "passage_pipeline.h"

#include "vehicle_look.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace vpr {

namespace {

constexpr std::size_t kVehiclesTakingTurns = 3;  // per allowed read

constexpr float kCutWeight = 0.02F;
constexpr std::size_t kFewestCharacters = 4;
constexpr double kPhotoSideMargin = 0.06;    // on each side, as a share of the plate
constexpr double kPhotoHeightMargin = 0.15;

RectF grown(const RectF& box, double side, double height)
{
    return {box.x - box.w * side, box.y - box.h * height, box.w * (1.0 + 2.0 * side), box.h * (1.0 + 2.0 * height)};
}

bool touchesEdge(const RectF& box, const RectF& area)
{
    constexpr double kNear = 2.0;
    return box.x <= area.x + kNear || box.y <= area.y + kNear || box.x + box.w >= area.x + area.w - kNear
           || box.y + box.h >= area.y + area.h - kNear;
}

// Vehicle boxes overlap in traffic, so a crop often shows the plate of the vehicle behind or beside.
// A plate sits low on its vehicle, so it belongs to the box whose bottom edge it is relatively nearest.
bool belongsTo(const PointF& plateCentre, const Track& track, const std::vector<Track>& active)
{
    const auto heightAboveBottom = [&plateCentre](const RectF& box) {
        return (box.y + box.h - plateCentre.y) / box.h;
    };
    const double own = heightAboveBottom(track.box);
    for (const Track& other : active) {
        if (other.id == track.id || other.box.h <= 0.0)
            continue;
        const RectF& box = other.box;
        const bool inside = plateCentre.x >= box.x && plateCentre.x <= box.x + box.w && plateCentre.y >= box.y
                            && plateCentre.y <= box.y + box.h;
        if (inside && heightAboveBottom(box) < own)
            return false;
    }
    return true;
}

} // namespace

PassagePipeline::PassagePipeline(Dependencies deps, PlateFormatRegistry formats, PipelineConfig config)
    : m_deps(std::move(deps))
    , m_formats(std::move(formats))
    , m_config(config)
    , m_crossing(config.line)
{
    if (!m_deps.vehicleDetector || !m_deps.plateDetector || !m_deps.plateReader || !m_deps.tracker
        || !m_deps.sink) {
        throw std::invalid_argument("PassagePipeline: every dependency is required");
    }
    m_config.readEveryNFrames = std::max(1, m_config.readEveryNFrames);
}

TrackUpdate PassagePipeline::process(const Frame& frame)
{
    const Image& image = frame.image;
    TrackUpdate update = m_deps.tracker->update(m_deps.vehicleDetector->detect(image), image.timestampMs);

    for (const Track& track : update.active) {
        VehicleState& state = m_vehicles.try_emplace(track.id, &m_formats).first->second;
        // Until a plate is seen, the photo is the largest view of the vehicle so far.
        if (!state.emitted && state.plateRank.first == 0 && track.box.area() > state.largestArea) {
            state.largestArea = track.box.area();
            state.vehicleImage = image.crop(track.box);
        }
    }

    if (m_deps.vehicleClassifier)
        keepWholeVehicle(image, update.active);

    if (m_processedFrames++ % m_config.readEveryNFrames == 0) {
        for (const Track* track : tracksInTurn(update.active, image, m_config.maxPlateReadsPerFrame, &VehicleState::lastReadFrame))
            readPlate(image, *track, update.active, m_vehicles.at(track->id));
    }
    if (m_config.speed.enabled())
        searchPlatesForSpeed(image, update.active);

    for (const LineCrossing& crossing : m_crossing.update(update.active, image.width, image.height)) {
        VehicleState& state = m_vehicles.at(crossing.trackId);
        state.crossed = true;
        state.direction = crossing.direction;
        state.crossingTimestampMs = image.timestampMs;
        ++m_counters.crossed;
    }

    for (const Track& track : update.active) {
        VehicleState& state = m_vehicles.at(track.id);
        if (!state.crossed || state.emitted)
            continue;
        const auto vote = m_config.reportWhenRead && state.voter.hasReadings() ? state.voter.result() : std::nullopt;
        const bool readAlready = vote && vote->valid;
        // A fast vehicle often gives its last views just after the line, so its speed may need these frames.
        const bool complete = readAlready && (!m_config.speed.enabled() || state.speed.kilometresPerHour(m_config.speed));
        if (complete || state.framesSinceCrossing++ >= m_config.graceFrames)
            emitPassage(track.id, state);
    }

    for (const int id : update.removed) {
        const auto it = m_vehicles.find(id);
        if (it != m_vehicles.end()) {
            if (it->second.crossed && !it->second.emitted)
                emitPassage(id, it->second);
            m_vehicles.erase(it);
        }
        m_crossing.forget(id);
    }
    return update;
}

void PassagePipeline::flush()
{
    for (auto& [id, state] : m_vehicles) {
        if (state.crossed && !state.emitted)
            emitPassage(id, state);
    }
}

std::vector<const Track*> PassagePipeline::tracksInTurn(const std::vector<Track>& active, const Image& image, int most,
                                                        std::int64_t VehicleState::*lastTurn) const
{
    std::vector<const Track*> waiting;
    for (const Track& track : active) {
        if (!m_vehicles.at(track.id).emitted)
            waiting.push_back(&track);
    }
    const auto limit = static_cast<std::size_t>(most);
    if (limit == 0 || waiting.size() <= limit)
        return waiting;

    // Plates are largest near the line, and that is where the answer is due. The nearest vehicles
    // take turns, so that a queue standing at the line cannot keep one vehicle from being read.
    const CountingLine& line = m_crossing.line();
    const double ax = line.a.x * image.width;
    const double ay = line.a.y * image.height;
    const double dx = (line.b.x - line.a.x) * image.width;
    const double dy = (line.b.y - line.a.y) * image.height;
    const auto distance = [&](const Track* track) {
        const PointF p = track->box.bottomCentre();
        return std::abs(dx * (p.y - ay) - dy * (p.x - ax));
    };
    std::sort(waiting.begin(), waiting.end(),
              [&](const Track* a, const Track* b) { return distance(a) < distance(b); });

    const std::size_t nearest = std::min(waiting.size(), limit * kVehiclesTakingTurns);
    std::stable_sort(waiting.begin(), waiting.begin() + static_cast<std::ptrdiff_t>(nearest),
                     [this, lastTurn](const Track* a, const Track* b) {
                         return m_vehicles.at(a->id).*lastTurn < m_vehicles.at(b->id).*lastTurn;
                     });
    waiting.resize(limit);
    return waiting;
}

std::optional<Detection> PassagePipeline::findPlate(const Image& frameImage, const RectF& area, const Track& track,
                                                    const std::vector<Track>& active) const
{
    const Image vehicle = frameImage.crop(area);
    if (vehicle.empty())
        return std::nullopt;
    std::optional<Detection> best;
    for (Detection candidate : m_deps.plateDetector->detect(vehicle)) {
        if (candidate.confidence < m_config.minPlateConfidence)
            continue;
        candidate.box.x += vehicle.originX - frameImage.originX;
        candidate.box.y += vehicle.originY - frameImage.originY;
        if (belongsTo(candidate.box.centre(), track, active) && (!best || candidate.confidence > best->confidence))
            best = candidate;
    }
    return best;
}

void PassagePipeline::readPlate(const Image& frameImage, const Track& track, const std::vector<Track>& active,
                                VehicleState& state)
{
    state.lastReadFrame = m_processedFrames;
    std::optional<Detection> found = findPlate(frameImage, track.box, track, active);
    if (!found)
        return;
    // A plate that reaches the edge of the vehicle box can go on beyond it, so look again with more room.
    const RectF frame = wholeOf(frameImage);
    if (touchesEdge(found->box, track.box) && !touchesEdge(found->box, frame)) {
        if (const auto wider = findPlate(frameImage, grown(track.box, 0.15, 0.1), track, active))
            found = wider;
    }
    state.speed.add(frameImage.timestampMs, found->box, frameImage.width, frameImage.height);

    const Image surroundings = frameImage.crop(grown(found->box, 0.4, 0.6));
    const double offsetX = surroundings.originX - frameImage.originX;
    const double offsetY = surroundings.originY - frameImage.originY;
    const RectF& box = found->box;
    PlateView view = m_deps.plateReader->readAt(surroundings, {box.x - offsetX, box.y - offsetY, box.w, box.h});
    const RectF plateBox{view.box.x + offsetX, view.box.y + offsetY, view.box.w, view.box.h};

    std::optional<PlateReading> reading;
    if (view.reading && view.reading->confidence >= m_config.minReadingConfidence)
        reading = std::move(view.reading);
    else if (view.reading) {
        reading = keepSureCharacters(*view.reading, m_config.minReadingConfidence, m_formats);
        if (!reading && !m_formats.classify(view.reading->text))
            reading = markUnsureCharacter(*view.reading, m_config.minReadingConfidence);
    }
    // A letter or two found in dirt or on a bumper is not a plate.
    if (reading && decodeUtf8(reading->text).size() < kFewestCharacters)
        reading.reset();
    const bool fits = reading && m_formats.classify(reading->text);
    const bool fitsPartly = reading && !fits && m_formats.classifyPartly(reading->text);
    // Characters are missing from a plate that is partly out of the picture, however sure the reader is
    // of the rest. Such a text only counts when there is no other.
    const bool cut = !fits && touchesEdge(plateBox, frame);
    if (reading && cut) {
        reading->confidence *= kCutWeight;
        for (float& confidence : reading->characterConfidences)
            confidence *= kCutWeight;
    }

    // The photos come from the view that shows the most of the plate, then from the largest clear one.
    // A margin around the plate keeps its first and last character whole.
    const PlateRank rank{cut ? 1 : fits ? 4 : fitsPartly ? 3 : 2, plateBox.area() * found->confidence};
    if (rank > state.plateRank) {
        state.plateRank = rank;
        state.plateImage = frameImage.crop(grown(plateBox, kPhotoSideMargin, kPhotoHeightMargin));
        state.vehicleImage = frameImage.crop(track.box);
    }
    if (reading)
        state.voter.add(*reading);
}

void PassagePipeline::searchPlatesForSpeed(const Image& frameImage, const std::vector<Track>& active)
{
    for (const Track* track : tracksInTurn(active, frameImage, m_config.maxPlateSearchesPerFrame, &VehicleState::lastSearchFrame)) {
        VehicleState& state = m_vehicles.at(track->id);
        state.lastSearchFrame = m_processedFrames;
        if (state.lastReadFrame == m_processedFrames)
            continue;  // just found for reading
        if (const auto plate = findPlate(frameImage, track->box, *track, active))
            state.speed.add(frameImage.timestampMs, plate->box, frameImage.width, frameImage.height);
    }
}

void PassagePipeline::keepWholeVehicle(const Image& frameImage, const std::vector<Track>& active)
{
    // Both are the same for every vehicle of this frame.
    std::optional<double> colours;
    double cameraColours = 0.0;
    for (const Track& track : active) {
        VehicleState& state = m_vehicles.at(track.id);
        if (state.emitted)
            continue;
        state.classes.car += track.classes.car;
        state.classes.motorcycle += track.classes.motorcycle;
        state.classes.bus += track.classes.bus;
        state.classes.truck += track.classes.truck;
        const std::pair rank{!touchesEdge(track.box, wholeOf(frameImage)), track.box.area()};
        if (rank <= state.wholeVehicleRank)
            continue;
        if (!colours) {
            colours = colourStrength(frameImage);
            std::vector<RectF> vehicles;
            for (const Track& other : active)
                vehicles.push_back(other.box);
            cameraColours = std::min(*colours, colourStrength(frameImage, vehicles));
        }
        state.wholeVehicleRank = rank;
        state.wholeVehicle = frameImage.crop(track.box);
        state.wholeVehicleColours = *colours;
        state.cameraColours = cameraColours;
    }
}

void PassagePipeline::describeVehicle(const VehicleState& state, PassageEvent& event)
{
    if (!m_deps.vehicleClassifier || state.wholeVehicle.empty())
        return;
    const VehicleLook look = m_deps.vehicleClassifier->classify(state.wholeVehicle, state.wholeVehicleColours);
    event.vehicleType = vehicleTypeOf(look, state.classes, event.countryCode, event.kind);
    event.vehicleColour = vehicleColourOf(look, state.wholeVehicle, state.cameraColours);
}

void PassagePipeline::emitPassage(int trackId, VehicleState& state)
{
    state.emitted = true;

    PassageEvent event;
    event.timestampMs = state.crossingTimestampMs;
    event.trackId = trackId;
    event.direction = state.direction;
    event.vehicleImage = state.vehicleImage;
    event.plateImage = state.plateImage;
    event.speedKmh = state.speed.kilometresPerHour(m_config.speed);

    if (const auto vote = state.voter.result(); vote && vote->valid) {
        event.status = PassageStatus::Read;
        event.plateText = vote->canonical;
        event.displayText = vote->display;
        event.countryCode = vote->countryCode;
        event.kind = vote->kind;
        event.confidence = vote->confidence;
        ++m_counters.read;
        m_counters.readPublic += vote->kind == PlateKind::Public ? 1 : 0;
        m_counters.readTaxi += vote->kind == PlateKind::Taxi ? 1 : 0;
    } else if (vote && vote->partial) {
        event.status = PassageStatus::PartlyRead;
        event.plateText = vote->canonical;
        event.displayText = vote->display;
        event.countryCode = vote->countryCode;
        event.kind = vote->kind;
        event.confidence = vote->confidence;
        ++m_counters.partlyRead;
    } else if (vote) {
        event.status = PassageStatus::UnknownFormat;
        event.plateText = vote->canonical;
        event.displayText = vote->display;
        event.confidence = vote->confidence;
        ++m_counters.unknownFormat;
    } else {
        event.status = PassageStatus::NotVisible;
        ++m_counters.notVisible;
    }
    describeVehicle(state, event);  // after the plate, whose type tells something about the vehicle
    m_deps.sink->onPassage(event);
}

} // namespace vpr
