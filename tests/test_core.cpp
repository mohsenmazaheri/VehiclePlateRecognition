#include "application/combined_plate_reader.h"
#include "application/line_crossing.h"
#include "application/passage_pipeline.h"
#include "application/plate_voter.h"
#include "application/speed_estimator.h"
#include "application/vehicle_look.h"
#include "domain/plate_format.h"
#include "infrastructure/tracking/byte_tracker.h"
#include "simulation/synthetic_scene.h"

#include <QtTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numbers>
#include <optional>

using namespace vpr;

namespace {

class CollectingSink final : public IPassageSink {
public:
    void onPassage(const PassageEvent& event) override { events.push_back(event); }
    std::vector<PassageEvent> events;
};

std::shared_ptr<CollectingSink> runScene(const std::shared_ptr<sim::SyntheticScene>& scene, double errorRate,
                                         PassageCounters* counters = nullptr)
{
    auto sink = std::make_shared<CollectingSink>();
    PassagePipeline::Dependencies deps{
        std::make_shared<sim::SimVehicleDetector>(scene),
        std::make_shared<sim::SimPlateDetector>(scene),
        std::make_shared<sim::SimPlateReader>(scene, errorRate),
        std::make_shared<ByteTracker>(),
        sink};
    PassagePipeline pipeline(std::move(deps), defaultPlateFormats());
    std::int64_t index = 0;
    for (std::int64_t ms = 0; ms <= scene->durationMs() + 1500; ms += 40)
        pipeline.process(Frame{blankImage(scene->width(), scene->height(), ms), index++});
    pipeline.flush();
    if (counters)
        *counters = pipeline.counters();
    return sink;
}

Track trackAt(int id, double y)
{
    return Track{id, RectF{100, y, 100, 100}, 0.9F};
}

class FixedVehicles final : public IVehicleDetector {
public:
    explicit FixedVehicles(std::vector<Detection> found) : detections(std::move(found)) {}
    std::vector<Detection> detect(const Image&) override { return detections; }
    std::vector<Detection> detections;
};

// Every detection becomes a track at once, numbered by its position in the list.
class PassThroughTracker final : public ITracker {
public:
    TrackUpdate update(const std::vector<Detection>& detections, std::int64_t) override
    {
        TrackUpdate update;
        int id = 0;
        for (const Detection& detection : detections)
            update.active.push_back(Track{++id, detection.box, detection.confidence, std::nullopt, detection.classes});
        return update;
    }
};

class ScriptedPlates final : public IPlateDetector {
public:
    std::vector<Detection> detect(const Image& crop) override
    {
        originYs.push_back(crop.originY);
        if (onlyWhenWidthBelow > 0 && crop.width >= onlyWhenWidthBelow)
            return {};
        return boxes;
    }
    std::vector<Detection> boxes;
    std::vector<int> originYs;
    int onlyWhenWidthBelow = 0;
};

// Remembers what it was shown.
class ScriptedClassifier final : public IVehicleClassifier {
public:
    VehicleLook classify(const Image& vehicle, double colourStrength) override
    {
        seen.push_back(vehicle);
        strengths.push_back(colourStrength);
        return look;
    }
    VehicleLook look;
    std::vector<Image> seen;
    std::vector<double> strengths;
};

Image paintedImage(int width, int height, std::array<std::uint8_t, 3> rgb)
{
    auto pixels = std::make_shared<std::vector<std::uint8_t>>();
    for (int i = 0; i < width * height; ++i)
        pixels->insert(pixels->end(), rgb.begin(), rgb.end());
    Image image;
    image.width = width;
    image.height = height;
    image.pixels = std::move(pixels);
    return image;
}

class FixedReader final : public IPlateReader {
public:
    std::optional<PlateReading> read(const Image&) override
    {
        ++reads;
        return PlateReading{"21QA308", 0.9F};
    }
    int reads = 0;
};

// Answers with one set reading, or with nothing.
class AnswerReader final : public IPlateReader {
public:
    explicit AnswerReader(std::optional<PlateReading> answer) : m_answer(std::move(answer)) {}
    std::optional<PlateReading> read(const Image&) override { return m_answer; }

private:
    std::optional<PlateReading> m_answer;
};

// Reads the same text everywhere, and widens the box it is given to `widened` when that is set.
class WideningReader final : public IPlateReader {
public:
    std::optional<PlateReading> read(const Image&) override { return PlateReading{"21QA308", 0.9F}; }
    PlateView readAt(const Image& surroundings, const RectF& box) override
    {
        seen = box;
        surroundingsWidth = surroundings.width;
        return {widened.w > 0.0 ? widened : box, read(surroundings)};
    }
    RectF widened;
    RectF seen;
    int surroundingsWidth = 0;
};

// A camera above a straight road, and a plate that comes towards it. Gives the box the plate has in the picture.
struct RoadCamera {
    double angle = 36.0;       // horizontal view
    double tilt = 20.0;        // down
    double yaw = 0.0;          // of the road against the camera
    double height = 6.0;       // above the plate
    int width = 1920;
    int pictureHeight = 1080;

    // `ahead` metres along the road from the foot of the camera.
    [[nodiscard]] RectF plateBox(double ahead, double aside = 0.0) const
    {
        const double rad = std::numbers::pi / 180.0;
        const double focal = width / 2.0 / std::tan(angle / 2.0 * rad);
        const auto project = [&](double across, double up) {
            const double sideways = (aside + across) * std::cos(yaw * rad) + ahead * std::sin(yaw * rad);
            const double forward = ahead * std::cos(yaw * rad) - (aside + across) * std::sin(yaw * rad);
            const double down = height - up;
            const double depth = forward * std::cos(tilt * rad) + down * std::sin(tilt * rad);
            const double low = down * std::cos(tilt * rad) - forward * std::sin(tilt * rad);
            return PointF{width / 2.0 + focal * sideways / depth, pictureHeight / 2.0 + focal * low / depth};
        };
        const PointF corners[] = {project(-0.26, 0.055), project(0.26, 0.055), project(-0.26, -0.055), project(0.26, -0.055)};
        double left = 1e9, right = -1e9, top = 1e9, bottom = -1e9;
        for (const PointF& p : corners) {
            left = std::min(left, p.x);
            right = std::max(right, p.x);
            top = std::min(top, p.y);
            bottom = std::max(bottom, p.y);
        }
        return {left, top, right - left, bottom - top};
    }

    // Views of a vehicle at `kmh`, one per `stepMs`. `noise` changes the width of the boxes by turns.
    [[nodiscard]] SpeedEstimator watch(double kmh, double from, int frames, int stepMs, double noise = 0.0) const
    {
        SpeedEstimator speed;
        for (int i = 0; i < frames; ++i) {
            RectF box = plateBox(from - kmh / 3.6 * i * stepMs / 1000.0);
            box.w *= 1.0 + noise * ((i * 7) % 5 - 2) / 2.0;
            speed.add(i * stepMs, box, width, pictureHeight);
        }
        return speed;
    }

    [[nodiscard]] SpeedConfig config() const
    {
        SpeedConfig config;
        config.cameraAngleDegrees = angle;
        config.boxMargin = 0.0;  // these boxes fit exactly
        return config;
    }
};

PlateReading perCharacter(const std::u32string& text, std::vector<float> scores)
{
    const float lowest = *std::min_element(scores.begin(), scores.end());
    return {encodeUtf8(text), lowest, std::move(scores)};
}

// A reading whose characters all score `sure`, except the positions in `unsure`, which score 0.4.
PlateReading scored(const std::u32string& text, std::vector<std::size_t> unsure, float sure = 0.95F)
{
    std::vector<float> scores(text.size(), sure);
    for (std::size_t i : unsure)
        scores[i] = 0.4F;
    return PlateReading{encodeUtf8(text), *std::min_element(scores.begin(), scores.end()), scores};
}

} // namespace

class TestCore : public QObject {
    Q_OBJECT

private slots:
    void armenianPrivatePlateIsAccepted()
    {
        const auto match = defaultPlateFormats().classify("34 ab-567");
        QVERIFY(match.has_value());
        QCOMPARE(match->countryCode, std::string("AM"));
        QCOMPARE(match->canonical, std::string("34AB567"));
        QCOMPARE(match->display, std::string("34 AB 567"));
    }

    void armenianThreeDigitPrivatePlateIsAccepted()
    {
        const auto match = defaultPlateFormats().classify("123AB45");
        QVERIFY(match.has_value());
        QCOMPARE(match->countryCode, std::string("AM"));
        QCOMPARE(match->display, std::string("123 AB 45"));
    }

    void iranianPlateWithPersianDigitsIsNormalized()
    {
        const std::string raw = encodeUtf8(U"۱۲ ب ۳۴۵ ۶۷");
        const auto match = defaultPlateFormats().classify(raw);
        QVERIFY(match.has_value());
        QCOMPARE(match->countryCode, std::string("IR"));
        QCOMPARE(match->canonical, encodeUtf8(U"12ب34567"));
        QCOMPARE(match->display, encodeUtf8(U"12 ‎ب‎ 345 67"));
    }

    void otherPlateTypesAreNotAccepted()
    {
        const auto formats = defaultPlateFormats();
        QVERIFY(!formats.classify("1234Z").has_value());                // Armenian public transport, yellow
        QVERIFY(!formats.classify(encodeUtf8(U"12ش34567")).has_value()); // Iranian military letter
        QVERIFY(!formats.classify("").has_value());
    }

    void newCountryNeedsOnlyADefinition()
    {
        PlateFormatRegistry formats = defaultPlateFormats();
        formats.add(std::make_shared<PatternPlateFormat>("GE", "LLDDDLL", U"ABCDEFGHIJKLMNOPQRSTUVWXYZ", "##-###-##"));
        const auto match = formats.classify("AB123CD");
        QVERIFY(match.has_value());
        QCOMPARE(match->countryCode, std::string("GE"));
        QCOMPARE(match->display, std::string("AB-123-CD"));
    }

    void voterFixesSingleCharacterErrors()
    {
        const PlateFormatRegistry formats = defaultPlateFormats();
        PlateVoter voter(&formats);
        voter.add({"34AB567", 0.8F});
        voter.add({"34AB561", 0.8F});
        voter.add({"31AB567", 0.8F});
        const auto result = voter.result();
        QVERIFY(result && result->valid);
        QCOMPARE(result->canonical, std::string("34AB567"));
    }

    void voterIgnoresInvalidReadingsWhenAValidOneExists()
    {
        const PlateFormatRegistry formats = defaultPlateFormats();
        PlateVoter voter(&formats);
        voter.add({"34A8567X", 0.9F});
        voter.add({"34A8567X", 0.9F});
        voter.add({"34AB567", 0.5F});
        const auto result = voter.result();
        QVERIFY(result && result->valid);
        QCOMPARE(result->canonical, std::string("34AB567"));
    }

    void aFewValidReadingsOfAnotherPlateDoNotWin()
    {
        // Seen on road video: a bus with a plate of no configured format, and once the plate of the car beside it.
        const PlateFormatRegistry formats = defaultPlateFormats();
        PlateVoter voter(&formats);
        for (int i = 0; i < 4; ++i)
            voter.add({"1234Z", 0.9F});
        voter.add({"56CD789", 0.9F});
        const auto result = voter.result();
        QVERIFY(result.has_value());
        QVERIFY(!result->valid);
        QCOMPARE(result->canonical, std::string("1234Z"));
    }

    void unsureReadingsAreDropped()
    {
        auto plates = std::make_shared<ScriptedPlates>();
        plates->boxes = {{RectF{10, 80, 40, 10}, 0.9F}};
        auto reader = std::make_shared<FixedReader>();  // always 0.9
        auto sink = std::make_shared<CollectingSink>();
        PipelineConfig config;
        config.line = CountingLine{{0.0, 0.9}, {1.0, 0.9}};
        config.readEveryNFrames = 1;
        config.line = CountingLine{{0.0, 0.3}, {1.0, 0.3}};
        config.minReadingConfidence = 0.95F;
        auto vehicles = std::make_shared<FixedVehicles>(std::vector<Detection>{{RectF{100, 100, 100, 100}, 0.9F}});
        PassagePipeline pipeline({vehicles, plates, reader, std::make_shared<PassThroughTracker>(), sink},
                                 defaultPlateFormats(), config);
        pipeline.process(Frame{blankImage(1000, 1000, 0), 0});
        vehicles->detections = {{RectF{100, 250, 100, 100}, 0.9F}};  // the bottom passes y = 300
        pipeline.process(Frame{blankImage(1000, 1000, 40), 1});
        pipeline.flush();

        QCOMPARE(reader->reads, 2);
        QCOMPARE(sink->events.size(), std::size_t{1});
        QCOMPARE(sink->events[0].status, PassageStatus::NotVisible);
    }

    void voterReportsUnknownFormat()
    {
        const PlateFormatRegistry formats = defaultPlateFormats();
        PlateVoter voter(&formats);
        voter.add({"1234Z", 0.9F});
        const auto result = voter.result();
        QVERIFY(result.has_value());
        QVERIFY(!result->valid);
        QCOMPARE(result->canonical, std::string("1234Z"));
    }

    void voterWithoutReadingsHasNoResult()
    {
        const PlateFormatRegistry formats = defaultPlateFormats();
        QVERIFY(!PlateVoter(&formats).result().has_value());
    }

    void lineCrossingFiresOncePerTrack()
    {
        LineCrossingDetector line({{0.0, 0.5}, {1.0, 0.5}});
        QVERIFY(line.update({trackAt(1, 100)}, 1000, 1000).empty());
        const auto first = line.update({trackAt(1, 450)}, 1000, 1000);
        QCOMPARE(first.size(), std::size_t(1));
        QCOMPARE(first[0].direction, CrossingDirection::Forward);
        // Box jitter around the line must not produce another event.
        QVERIFY(line.update({trackAt(1, 390)}, 1000, 1000).empty());
        QVERIFY(line.update({trackAt(1, 450)}, 1000, 1000).empty());
    }

    void lineCrossingSeesDirection()
    {
        LineCrossingDetector line({{0.0, 0.5}, {1.0, 0.5}});
        QVERIFY(line.update({trackAt(1, 800)}, 1000, 1000).empty());
        const auto crossing = line.update({trackAt(1, 100)}, 1000, 1000);
        QCOMPARE(crossing.size(), std::size_t(1));
        QCOMPARE(crossing[0].direction, CrossingDirection::Backward);
    }

    void lineCrossingIgnoresVehiclesPastTheSegmentEnd()
    {
        LineCrossingDetector line({{0.5, 0.5}, {1.0, 0.5}});  // right half only
        QVERIFY(line.update({trackAt(1, 100)}, 1000, 1000).empty());
        QVERIFY(line.update({trackAt(1, 450)}, 1000, 1000).empty());  // x = 150, left of the segment
    }

    void aVehicleConfirmedPastTheLineIsStillCounted()
    {
        // Fast vehicles pass the line before the tracker has seen them often enough to report them.
        ByteTracker tracker;
        LineCrossingDetector line({{0.0, 0.5}, {1.0, 0.5}});
        std::size_t crossings = 0;
        const double tops[] = {150, 300, 450, 600};  // the bottom passes 500 at the third frame
        for (int i = 0; i < 4; ++i) {
            const auto update = tracker.update({{RectF{100, tops[i], 200, 300}, 0.9F}}, i * 67);
            crossings += line.update(update.active, 1000, 1000).size();
        }
        QCOMPARE(crossings, std::size_t{1});

        // One that was first seen past the line did not cross it.
        ByteTracker other;
        LineCrossingDetector again({{0.0, 0.5}, {1.0, 0.5}});
        for (int i = 0; i < 4; ++i)
            QVERIFY(again.update(other.update({{RectF{100, 300.0 + i * 50, 200, 300}, 0.9F}}, i * 67).active, 1000, 1000).empty());
    }

    void movingTheLineDoesNotRepeatAnEvent()
    {
        LineCrossingDetector line({{0.0, 0.5}, {1.0, 0.5}});
        QVERIFY(line.update({trackAt(1, 100)}, 1000, 1000).empty());
        QCOMPARE(line.update({trackAt(1, 450)}, 1000, 1000).size(), std::size_t(1));
        line.setLine({{0.0, 0.7}, {1.0, 0.7}});
        QVERIFY(line.update({trackAt(1, 500)}, 1000, 1000).empty());
        QVERIFY(line.update({trackAt(1, 700)}, 1000, 1000).empty());
    }

    void trackerNeedsConfirmationAndKeepsIdentity()
    {
        ByteTracker tracker;
        const auto at = [](double y) { return std::vector<Detection>{{RectF{100, y, 100, 100}, 0.9F}}; };
        QVERIFY(tracker.update(at(100), 0).active.empty());  // a one frame false positive stays hidden
        QVERIFY(tracker.update(at(110), 40).active.empty());
        const auto confirmed = tracker.update(at(120), 80);
        QCOMPARE(confirmed.active.size(), std::size_t(1));
        const int id = confirmed.active[0].id;
        QCOMPARE(tracker.update(at(130), 120).active[0].id, id);
    }

    void trackerSurvivesDroppedFrames()
    {
        ByteTracker tracker;
        const auto at = [](double y) { return std::vector<Detection>{{RectF{100, y, 100, 100}, 0.9F}}; };
        int id = 0;
        for (int i = 0; i < 5; ++i) {
            const auto update = tracker.update(at(100 + i * 20.0), i * 40);
            if (!update.active.empty())
                id = update.active[0].id;
        }
        // 400 ms gap, moved 200 px: no overlap with the old box, only the prediction can match it.
        const auto after = tracker.update(at(100 + 4 * 20.0 + 200), 4 * 40 + 400);
        QCOMPARE(after.active.size(), std::size_t(1));
        QCOMPARE(after.active[0].id, id);
    }

    void trackerKeepsTrackWithLowConfidenceButDoesNotStartOne()
    {
        ByteTracker tracker;
        const RectF box{100, 100, 100, 100};
        QVERIFY(tracker.update({{box, 0.3F}}, 0).active.empty());
        QVERIFY(tracker.update({{box, 0.3F}}, 40).active.empty());
        QVERIFY(tracker.update({{box, 0.3F}}, 80).active.empty());

        ByteTracker other;
        (void)other.update({{box, 0.9F}}, 0);
        (void)other.update({{box, 0.9F}}, 40);
        const int id = other.update({{box, 0.9F}}, 80).active.at(0).id;
        QCOMPARE(other.update({{box, 0.3F}}, 120).active.at(0).id, id);
    }

    void trackerReportsRemovedTracks()
    {
        ByteTracker tracker;
        const RectF box{100, 100, 100, 100};
        (void)tracker.update({{box, 0.9F}}, 0);
        (void)tracker.update({{box, 0.9F}}, 40);
        const int id = tracker.update({{box, 0.9F}}, 80).active.at(0).id;
        QVERIFY(tracker.update({}, 500).removed.empty());
        const auto gone = tracker.update({}, 1200).removed;
        QCOMPARE(gone.size(), std::size_t(1));
        QCOMPARE(gone[0], id);
    }

    void cropKeepsOriginAndClampsToImage()
    {
        const Image image = blankImage(100, 50, 7);
        const Image crop = image.crop({90, 40, 50, 50});
        QCOMPARE(crop.width, 10);
        QCOMPARE(crop.height, 10);
        QCOMPARE(crop.originX, 90);
        QCOMPARE(crop.originY, 40);
        QCOMPARE(crop.timestampMs, std::int64_t(7));
        QVERIFY(image.crop({200, 200, 10, 10}).empty());
    }

    void pipelineRequiresEveryDependency()
    {
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument,
                                 PassagePipeline(PassagePipeline::Dependencies{}, defaultPlateFormats()));
    }

    void pipelineEmitsOneEventPerVehicle()
    {
        const auto scene = sim::SyntheticScene::demo();
        PassageCounters counters;
        const auto sink = runScene(scene, 0.0, &counters);

        QCOMPARE(sink->events.size(), scene->vehicles().size());
        QCOMPARE(counters.crossed, long(5));
        QCOMPARE(counters.read, long(4));
        QCOMPARE(counters.notVisible, long(1));
        QCOMPARE(counters.unknownFormat, long(0));

        std::map<std::string, std::string> countries;
        for (const PassageEvent& event : sink->events) {
            QVERIFY(!event.vehicleImage.empty());
            if (event.status == PassageStatus::Read)
                countries[event.plateText] = event.countryCode;
        }
        QCOMPARE(countries.at("34AB567"), std::string("AM"));
        QCOMPARE(countries.at("70XY123"), std::string("AM"));
        QCOMPARE(countries.at(encodeUtf8(U"12ب34567")), std::string("IR"));
        QCOMPARE(countries.at(encodeUtf8(U"77م12313")), std::string("IR"));
    }

    void pipelineVotesOutNoisyReadings()
    {
        const auto scene = sim::SyntheticScene::demo();
        const auto sink = runScene(scene, 0.3);
        std::vector<std::string> plates;
        for (const PassageEvent& event : sink->events) {
            if (event.status == PassageStatus::Read)
                plates.push_back(event.plateText);
        }
        std::sort(plates.begin(), plates.end());
        std::vector<std::string> expected{"34AB567", "70XY123", encodeUtf8(U"12ب34567"),
                                          encodeUtf8(U"77م12313")};
        std::sort(expected.begin(), expected.end());
        QCOMPARE(plates, expected);
    }

    void movingTheLineAtRuntimeIsHonoured()
    {
        const auto scene = sim::SyntheticScene::demo();
        auto sink = std::make_shared<CollectingSink>();
        PassagePipeline pipeline({std::make_shared<sim::SimVehicleDetector>(scene),
                                  std::make_shared<sim::SimPlateDetector>(scene),
                                  std::make_shared<sim::SimPlateReader>(scene),
                                  std::make_shared<ByteTracker>(), sink},
                                 defaultPlateFormats());
        // A line outside the picture: nothing can cross it.
        pipeline.setLine({{0.0, 2.0}, {1.0, 2.0}});
        std::int64_t index = 0;
        for (std::int64_t ms = 0; ms <= scene->durationMs() + 1500; ms += 40)
            pipeline.process(Frame{blankImage(scene->width(), scene->height(), ms), index++});
        pipeline.flush();
        QVERIFY(sink->events.empty());
    }

    void readsStayWithinTheBudgetAndStartNearTheLine()
    {
        auto plates = std::make_shared<ScriptedPlates>();
        auto reader = std::make_shared<FixedReader>();
        PipelineConfig config;
        config.line = CountingLine{{0.0, 0.9}, {1.0, 0.9}};
        config.readEveryNFrames = 1;
        config.maxPlateReadsPerFrame = 1;
        PassagePipeline pipeline({std::make_shared<FixedVehicles>(std::vector<Detection>{{RectF{0, 0, 100, 100}, 0.9F},
                                                                                         {RectF{200, 200, 100, 100}, 0.9F},
                                                                                         {RectF{400, 400, 100, 100}, 0.9F},
                                                                                         {RectF{600, 600, 100, 100}, 0.9F},
                                                                                         {RectF{800, 700, 100, 100}, 0.9F}}),
                                  plates, reader, std::make_shared<PassThroughTracker>(),
                                  std::make_shared<CollectingSink>()},
                                 defaultPlateFormats(), config);

        const int frames = 6;
        for (int i = 0; i < frames; ++i)
            pipeline.process(Frame{blankImage(1000, 1000, i * 40), i});

        QCOMPARE(plates->originYs.size(), std::size_t{frames});  // one read per frame
        // The three vehicles nearest the line take turns, the two far ones wait.
        QCOMPARE(plates->originYs[0], 700);
        for (const int y : plates->originYs)
            QVERIFY(y >= 400);
        QCOMPARE(static_cast<int>(std::count(plates->originYs.begin(), plates->originYs.end(), 400)), 2);
        QCOMPARE(static_cast<int>(std::count(plates->originYs.begin(), plates->originYs.end(), 600)), 2);
        QCOMPARE(static_cast<int>(std::count(plates->originYs.begin(), plates->originYs.end(), 700)), 2);
    }

    void aPlateOfTheVehicleBehindIsNotTaken()
    {
        // The nearer vehicle (id 2) overlaps the one behind it (id 1). The plate of the one behind
        // shows at the top of the nearer vehicle's crop.
        auto plates = std::make_shared<ScriptedPlates>();
        plates->boxes = {{RectF{40, 5, 20, 8}, 0.9F}};
        auto reader = std::make_shared<FixedReader>();
        PipelineConfig config;
        config.line = CountingLine{{0.0, 0.9}, {1.0, 0.9}};
        config.readEveryNFrames = 1;
        PassagePipeline pipeline({std::make_shared<FixedVehicles>(std::vector<Detection>{{RectF{100, 0, 100, 110}, 0.9F},
                                                                                         {RectF{100, 100, 100, 100}, 0.9F}}),
                                  plates, reader, std::make_shared<PassThroughTracker>(),
                                  std::make_shared<CollectingSink>()},
                                 defaultPlateFormats(), config);

        pipeline.process(Frame{blankImage(500, 500, 0), 0});

        // Both crops were searched and the same spot was returned for each. For the one behind that spot
        // is the only candidate, so it is read. For the nearer one the spot lies near the bottom of the
        // box behind, so it belongs there and is not read a second time.
        QCOMPARE(plates->originYs.size(), std::size_t{2});
        QCOMPARE(reader->reads, 1);
    }

    void thePhotoShowsThePlateEvenIfALargerViewCameLater()
    {
        auto plates = std::make_shared<ScriptedPlates>();
        plates->boxes = {{RectF{10, 80, 40, 10}, 0.9F}};
        plates->onlyWhenWidthBelow = 150;  // later the plate has left the bottom of the picture
        auto reader = std::make_shared<FixedReader>();
        auto sink = std::make_shared<CollectingSink>();
        auto vehicles = std::make_shared<FixedVehicles>(std::vector<Detection>{{RectF{100, 100, 100, 100}, 0.9F}});
        PipelineConfig config;
        config.line = CountingLine{{0.0, 0.9}, {1.0, 0.9}};
        config.readEveryNFrames = 1;
        PassagePipeline pipeline({vehicles, plates, reader, std::make_shared<PassThroughTracker>(), sink},
                                 defaultPlateFormats(), config);

        pipeline.process(Frame{blankImage(1000, 1000, 0), 0});
        vehicles->detections = {{RectF{100, 800, 300, 200}, 0.9F}};
        pipeline.process(Frame{blankImage(1000, 1000, 40), 1});
        pipeline.flush();

        QCOMPARE(sink->events.size(), std::size_t{1});
        QCOMPARE(sink->events[0].vehicleImage.width, 100);  // not the larger, 300 wide view
        QCOMPARE(sink->events[0].plateText, std::string("21QA308"));
    }

    void aReadPlateIsReportedAtTheCrossing()
    {
        for (const bool reportWhenRead : {false, true}) {
            auto plates = std::make_shared<ScriptedPlates>();
            plates->boxes = {{RectF{10, 80, 40, 10}, 0.9F}};
            auto sink = std::make_shared<CollectingSink>();
            auto vehicles = std::make_shared<FixedVehicles>(std::vector<Detection>{{RectF{100, 100, 100, 100}, 0.9F}});
            PipelineConfig config;
            config.line = CountingLine{{0.0, 0.9}, {1.0, 0.9}};
            config.readEveryNFrames = 1;
            config.reportWhenRead = reportWhenRead;
            PassagePipeline pipeline({vehicles, plates, std::make_shared<FixedReader>(),
                                      std::make_shared<PassThroughTracker>(), sink},
                                     defaultPlateFormats(), config);

            pipeline.process(Frame{blankImage(1000, 1000, 0), 0});
            vehicles->detections = {{RectF{100, 850, 100, 100}, 0.9F}};
            pipeline.process(Frame{blankImage(1000, 1000, 40), 1});

            // Without the option the pipeline keeps reading for graceFrames after the crossing.
            QCOMPARE(sink->events.size(), std::size_t{reportWhenRead ? 1U : 0U});
            if (reportWhenRead) {
                QCOMPARE(sink->events[0].plateText, std::string("21QA308"));
                QVERIFY(!sink->events[0].plateImage.empty());
            }
        }
    }

    void aVehicleWithoutReadPlateStillWaitsForIt()
    {
        auto plates = std::make_shared<ScriptedPlates>();  // finds no plate
        auto sink = std::make_shared<CollectingSink>();
        auto vehicles = std::make_shared<FixedVehicles>(std::vector<Detection>{{RectF{100, 100, 100, 100}, 0.9F}});
        PipelineConfig config;
        config.line = CountingLine{{0.0, 0.9}, {1.0, 0.9}};
        config.readEveryNFrames = 1;
        config.graceFrames = 3;
        config.reportWhenRead = true;
        PassagePipeline pipeline({vehicles, plates, std::make_shared<FixedReader>(),
                                  std::make_shared<PassThroughTracker>(), sink},
                                 defaultPlateFormats(), config);

        pipeline.process(Frame{blankImage(1000, 1000, 0), 0});
        vehicles->detections = {{RectF{100, 850, 100, 100}, 0.9F}};
        for (int i = 1; i <= 3; ++i) {
            pipeline.process(Frame{blankImage(1000, 1000, i * 40), i});
            QVERIFY(sink->events.empty());
        }
        pipeline.process(Frame{blankImage(1000, 1000, 160), 4});
        QCOMPARE(sink->events.size(), std::size_t{1});
        QCOMPARE(sink->events[0].status, PassageStatus::NotVisible);
    }

    // Several readers, one per script.

    void sureCharactersStayInTheirPlaces()
    {
        const auto kept = keepSureCharacters(scored(U"34AB567", {2}), 0.75F, defaultPlateFormats());
        QVERIFY(kept.has_value());
        QCOMPARE(kept->text, std::string("34?B567"));
        QCOMPARE(kept->confidence, 0.95F);
        QCOMPARE(kept->characterConfidences[2], 0.0F);
    }

    void anIranianPlateKeepsItsDigitsWhenTheLetterIsUnsure()
    {
        const auto kept = keepSureCharacters(scored(U"12ب34567", {2}), 0.75F, defaultPlateFormats());
        QVERIFY(kept.has_value());
        QCOMPARE(kept->text, std::string("12?34567"));
        const auto match = defaultPlateFormats().classifyPartly(kept->text);
        QVERIFY(match.has_value());
        QCOMPARE(match->countryCode, std::string("IR"));
    }

    void tooFewSureCharactersGiveNothing()
    {
        // 4 of 7 sure is enough, 3 of 7 is not.
        QVERIFY(keepSureCharacters(scored(U"34AB567", {0, 2, 4}), 0.75F, defaultPlateFormats()).has_value());
        QVERIFY(!keepSureCharacters(scored(U"34AB567", {0, 2, 4, 6}), 0.75F, defaultPlateFormats()).has_value());
    }

    void sureCharactersInTheWrongSlotGiveNothing()
    {
        // A sure letter where the formats want a digit: the reading is not a plate we know.
        QVERIFY(!keepSureCharacters(scored(U"3XAB567", {2}), 0.75F, defaultPlateFormats()).has_value());
        // Without per character scores nothing can be kept.
        QVERIFY(!keepSureCharacters(PlateReading{"34AB567", 0.5F}, 0.75F, defaultPlateFormats()).has_value());
    }

    void aPartialTextOnlyFitsPartly()
    {
        const PlateFormatRegistry formats = defaultPlateFormats();
        QVERIFY(!formats.classify("34?B567").has_value());
        QVERIFY(!formats.classifyPartly("34AB567").has_value());  // nothing unknown: a whole plate
        QVERIFY(!formats.classifyPartly("34?B56").has_value());   // wrong length
        const auto match = formats.classifyPartly("34?B567");
        QVERIFY(match.has_value());
        QCOMPARE(match->display, std::string("34 ?B 567"));
    }

    void framesMissingDifferentCharactersGiveTheWholePlate()
    {
        const PlateFormatRegistry formats = defaultPlateFormats();
        PlateVoter voter(&formats);
        voter.add(*keepSureCharacters(scored(U"34AB567", {2}), 0.75F, formats));
        voter.add(*keepSureCharacters(scored(U"34AB567", {5}), 0.75F, formats));
        const auto result = voter.result();
        QVERIFY(result.has_value());
        QVERIFY(result->valid);
        QVERIFY(!result->partial);
        QCOMPARE(result->canonical, std::string("34AB567"));
    }

    void aCharacterNoFrameWasSureOfStaysUnknown()
    {
        const PlateFormatRegistry formats = defaultPlateFormats();
        PlateVoter voter(&formats);
        voter.add(*keepSureCharacters(scored(U"34AB567", {2}), 0.75F, formats));
        voter.add(*keepSureCharacters(scored(U"34AB567", {2, 6}), 0.75F, formats));
        const auto result = voter.result();
        QVERIFY(result.has_value());
        QVERIFY(!result->valid);
        QVERIFY(result->partial);
        QCOMPARE(result->canonical, std::string("34?B567"));
        QCOMPARE(result->countryCode, std::string("AM"));
    }

    void aWholeReadingWinsOverPartialOnes()
    {
        const PlateFormatRegistry formats = defaultPlateFormats();
        PlateVoter voter(&formats);
        voter.add(*keepSureCharacters(scored(U"34AB567", {2}), 0.75F, formats));
        voter.add({"34AB567", 0.9F});
        const auto result = voter.result();
        QVERIFY(result.has_value());
        QVERIFY(result->valid);
        QCOMPARE(result->canonical, std::string("34AB567"));
    }

    void aPipelineReportsAPartlyReadPlate()
    {
        auto plates = std::make_shared<ScriptedPlates>();
        plates->boxes = {{RectF{10, 80, 40, 10}, 0.9F}};
        auto reader = std::make_shared<AnswerReader>(scored(U"34AB567", {3}));
        auto sink = std::make_shared<CollectingSink>();
        PipelineConfig config;
        config.readEveryNFrames = 1;
        config.line = CountingLine{{0.0, 0.3}, {1.0, 0.3}};
        config.minReadingConfidence = 0.75F;
        auto vehicles = std::make_shared<FixedVehicles>(std::vector<Detection>{{RectF{100, 100, 100, 100}, 0.9F}});
        PassagePipeline pipeline({vehicles, plates, reader, std::make_shared<PassThroughTracker>(), sink},
                                 defaultPlateFormats(), config);
        pipeline.process(Frame{blankImage(1000, 1000, 0), 0});
        vehicles->detections = {{RectF{100, 250, 100, 100}, 0.9F}};
        pipeline.process(Frame{blankImage(1000, 1000, 40), 1});
        pipeline.flush();

        QCOMPARE(sink->events.size(), std::size_t{1});
        QCOMPARE(sink->events[0].status, PassageStatus::PartlyRead);
        QCOMPARE(sink->events[0].plateText, std::string("34A?567"));
        QCOMPARE(sink->events[0].countryCode, std::string("AM"));
        QCOMPARE(pipeline.counters().partlyRead, 1L);
    }

    void theThresholdCanChangeWhileRunning()
    {
        auto plates = std::make_shared<ScriptedPlates>();
        plates->boxes = {{RectF{10, 80, 40, 10}, 0.9F}};
        auto reader = std::make_shared<AnswerReader>(scored(U"34AB567", {3}, 0.95F));  // one character at 0.4
        auto sink = std::make_shared<CollectingSink>();
        PipelineConfig config;
        config.readEveryNFrames = 1;
        config.line = CountingLine{{0.0, 0.3}, {1.0, 0.3}};
        config.minReadingConfidence = 0.75F;
        auto vehicles = std::make_shared<FixedVehicles>(std::vector<Detection>{{RectF{100, 100, 100, 100}, 0.9F}});
        PassagePipeline pipeline({vehicles, plates, reader, std::make_shared<PassThroughTracker>(), sink},
                                 defaultPlateFormats(), config);
        pipeline.setMinReadingConfidence(0.3F);  // now even the unsure character counts
        pipeline.process(Frame{blankImage(1000, 1000, 0), 0});
        vehicles->detections = {{RectF{100, 250, 100, 100}, 0.9F}};
        pipeline.process(Frame{blankImage(1000, 1000, 40), 1});
        pipeline.flush();

        QCOMPARE(sink->events.size(), std::size_t{1});
        QCOMPARE(sink->events[0].status, PassageStatus::Read);
        QCOMPARE(sink->events[0].plateText, std::string("34AB567"));
    }

    void publicAndTaxiPlatesOfIranAreTypesOfTheirOwn()
    {
        const PlateFormatRegistry formats = defaultPlateFormats();
        const auto kindOf = [&](const std::u32string& text) { return formats.classify(encodeUtf8(text))->kind; };
        QVERIFY(kindOf(U"12ب34567") == PlateKind::Private);
        QVERIFY(kindOf(U"12ع34567") == PlateKind::Public);
        QVERIFY(kindOf(U"12ت34567") == PlateKind::Taxi);
        QVERIFY(kindOf(U"34AB567") == PlateKind::Private);
        QCOMPARE(formats.classify(encodeUtf8(U"12ع34567"))->countryCode, std::string("IR"));
        // The letter tells the type, so without it the type is not known.
        QVERIFY(formats.classifyPartly(encodeUtf8(U"12?34567"))->kind == PlateKind::Undetermined);
        QVERIFY(formats.classifyPartly(encodeUtf8(U"12ت34?67"))->kind == PlateKind::Taxi);
        QVERIFY(formats.classifyPartly("34?B567")->kind == PlateKind::Private);
    }

    void eachCountryHasItsOwnFormats()
    {
        QVERIFY(armeniaPlateFormats().classify("34AB567"));
        QVERIFY(!armeniaPlateFormats().classify(encodeUtf8(U"12ع34567")));
        QVERIFY(iranPlateFormats().classify(encodeUtf8(U"12ع34567")));
        QVERIFY(!iranPlateFormats().classify("34AB567"));
    }

    void thePlateTypeReachesTheEventAndTheCounters()
    {
        PassageCounters counters;
        const auto sink = runScene(sim::SyntheticScene::demoOf("IR"), 0.0, &counters);
        QCOMPARE(counters.read, long(4));
        QCOMPARE(counters.readPublic, long(1));
        QCOMPARE(counters.readTaxi, long(1));
        QCOMPARE(counters.unknownFormat, long(0));
        std::map<std::string, PlateKind> kinds;
        for (const PassageEvent& event : sink->events)
            kinds[event.plateText] = event.kind;
        QVERIFY(kinds.at(encodeUtf8(U"12ب34567")) == PlateKind::Private);
        QVERIFY(kinds.at(encodeUtf8(U"77ع12313")) == PlateKind::Public);
        QVERIFY(kinds.at(encodeUtf8(U"12ت34567")) == PlateKind::Taxi);
        QVERIFY(kinds.at("") == PlateKind::Undetermined);  // the vehicle without a visible plate
    }

    void aPlateOfAnotherTypeKeepsItsTextWhenOneCharacterIsUnsure()
    {
        const PlateFormatRegistry formats = defaultPlateFormats();
        const std::u32string text = U"12ش34567";  // a military plate, which no format covers
        const auto marked = markUnsureCharacter(scored(text, {5}), 0.75F);
        QVERIFY(marked);
        QCOMPARE(marked->text, encodeUtf8(U"12ش34?67"));
        QVERIFY(!markUnsureCharacter(scored(text, {4, 5}), 0.75F));
        QVERIFY(!markUnsureCharacter(scored(U"12ش", {1}), 0.75F));

        PlateVoter voter(&formats);
        voter.add(*marked);
        auto result = voter.result();
        QVERIFY(result);
        QVERIFY(!result->valid && !result->partial);
        QCOMPARE(result->canonical, encodeUtf8(U"12ش34?67"));
        // Another frame knows the missing character.
        voter.add(*markUnsureCharacter(scored(text, {0}), 0.75F));
        result = voter.result();
        QCOMPARE(result->canonical, encodeUtf8(text));
        QVERIFY(!result->valid);
    }

    // Two readers of the same script, joined character by character.

    void eachReaderGivesTheCharactersItIsSurerOf()
    {
        const auto joined = combineReadings({perCharacter(U"34AB561", {0.9F, 0.9F, 0.9F, 0.9F, 0.9F, 0.9F, 0.3F}),
                                             perCharacter(U"84AB567", {0.2F, 0.9F, 0.9F, 0.9F, 0.9F, 0.9F, 0.95F})},
                                            defaultPlateFormats());
        QVERIFY(joined);
        QCOMPARE(joined->text, std::string("34AB567"));
        QCOMPARE(joined->characterConfidences.size(), std::size_t{7});
        QVERIFY(joined->characterConfidences[1] > 0.98F);  // agreement makes both surer
        QVERIFY(joined->characterConfidences[0] < 0.9F);   // disagreement makes the winner less sure
    }

    void equallySureReadersThatDisagreeLeaveTheCharacterUnknown()
    {
        const auto joined = combineReadings({scored(U"34AB567", {}, 0.9F), scored(U"34AB561", {}, 0.9F)}, defaultPlateFormats());
        QVERIFY(joined);
        const auto sure = keepSureCharacters(*joined, 0.75F, defaultPlateFormats());
        QVERIFY(sure);
        QCOMPARE(sure->text, std::string("34AB56?"));
    }

    void aCharacterOneReaderMissedIsKept()
    {
        // The first reader lost the last digit, or one in the middle.
        for (const std::u32string& cut : {std::u32string(U"12ب3456"), std::u32string(U"12ب3467")}) {
            const auto joined = combineReadings({scored(cut, {}), scored(U"12ب34567", {}, 0.9F)}, defaultPlateFormats());
            QVERIFY(joined);
            QCOMPARE(joined->text, encodeUtf8(U"12ب34567"));
        }
    }

    void readingsOfEveryLengthLineUp()
    {
        const std::u32string text = U"12ب34567";
        for (std::size_t from = 0; from < text.size(); ++from) {
            for (std::size_t count = 1; from + count <= text.size(); ++count) {
                QVERIFY(combineReadings({scored(text, {}), scored(text.substr(from, count), {})}, defaultPlateFormats()));
                QVERIFY(combineReadings({scored(text.substr(from, count), {}), scored(text, {})}, defaultPlateFormats()));
            }
        }
    }

    void anExtraWeakCharacterIsLeftOut()
    {
        const auto joined = combineReadings({perCharacter(U"I34AB567", {0.4F, 0.9F, 0.9F, 0.9F, 0.9F, 0.9F, 0.9F, 0.9F}),
                                             scored(U"34AB567", {})},
                                            defaultPlateFormats());
        QVERIFY(joined);
        QCOMPARE(joined->text, std::string("34AB567"));
    }

    void theFormatSettlesALetterReadAsADigit()
    {
        const auto joined = combineReadings({perCharacter(U"34AB56B", {0.9F, 0.9F, 0.9F, 0.9F, 0.9F, 0.9F, 0.7F}),
                                             perCharacter(U"34AB568", {0.9F, 0.9F, 0.9F, 0.9F, 0.9F, 0.9F, 0.6F})},
                                            defaultPlateFormats());
        QVERIFY(joined);
        QCOMPARE(joined->text, std::string("34AB568"));
    }

    void aPlateOfAnotherTypeIsNotBentIntoAFormat()
    {
        // Both readers are sure of a letter that no format uses.
        const auto joined = combineReadings({scored(U"12ش34567", {}), scored(U"12ش34567", {}, 0.9F)}, defaultPlateFormats());
        QVERIFY(joined);
        QCOMPARE(joined->text, encodeUtf8(U"12ش34567"));
        QVERIFY(joined->confidence > 0.9F);
        QVERIFY(!defaultPlateFormats().classify(joined->text));
    }

    void anotherLetterStaysADoubt()
    {
        // One reader sees a private letter, the other one a letter of another plate type.
        const auto joined = combineReadings({scored(U"12ج34567", {}, 0.8F), scored(U"12ع34567", {}, 0.7F)}, defaultPlateFormats());
        QVERIFY(joined);
        const auto sure = keepSureCharacters(*joined, 0.75F, defaultPlateFormats());
        QVERIFY(sure);
        QCOMPARE(sure->text, encodeUtf8(U"12?34567"));
    }

    void readingsWithLittleInCommonAreNotMixed()
    {
        const auto joined = combineReadings({scored(U"34AB567", {}), scored(U"98XY1", {}, 0.5F)}, defaultPlateFormats());
        QVERIFY(joined);
        QCOMPARE(joined->text, std::string("34AB567"));
        QVERIFY(!combineReadings({}, defaultPlateFormats()));
    }

    void theNextReaderGetsTheWiderBox()
    {
        auto first = std::make_shared<WideningReader>();
        first->widened = RectF{10, 5, 80, 20};
        auto second = std::make_shared<WideningReader>();
        CombinedPlateReader reader({first, second}, defaultPlateFormats());
        const PlateView view = reader.readAt(blankImage(100, 30), RectF{20, 5, 60, 20});
        QCOMPARE(second->seen.w, 80.0);
        QCOMPARE(view.box.x, 10.0);
        QCOMPARE(view.reading->text, std::string("21QA308"));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, CombinedPlateReader({}, defaultPlateFormats()));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, CombinedPlateReader({nullptr}, defaultPlateFormats()));
    }

    // The plate picture.

    void thePlatePictureShowsTheWidenedPlateWithAMargin()
    {
        auto plates = std::make_shared<ScriptedPlates>();
        plates->boxes = {{RectF{40, 80, 40, 10}, 0.9F}};  // in the frame: x 140 to 180, y 180 to 190
        auto reader = std::make_shared<WideningReader>();
        reader->widened = RectF{16, 6, 50, 10};  // the surroundings start at x 124, so this ends at 190
        auto sink = std::make_shared<CollectingSink>();
        PipelineConfig config;
        config.line = CountingLine{{0.0, 0.9}, {1.0, 0.9}};
        config.readEveryNFrames = 1;
        auto vehicles = std::make_shared<FixedVehicles>(std::vector<Detection>{{RectF{100, 100, 100, 100}, 0.9F}});
        PassagePipeline pipeline({vehicles, plates, reader, std::make_shared<PassThroughTracker>(), sink},
                                 defaultPlateFormats(), config);
        pipeline.process(Frame{blankImage(1000, 1000, 0), 0});
        plates->boxes.clear();
        vehicles->detections = {{RectF{100, 850, 100, 100}, 0.9F}};
        pipeline.process(Frame{blankImage(1000, 1000, 40), 1});
        pipeline.flush();

        QCOMPARE(sink->events.size(), std::size_t{1});
        QCOMPARE(reader->seen.x, 16.0);
        QCOMPARE(reader->surroundingsWidth, 72);  // 40 wide with 40 percent on each side
        const Image& picture = sink->events[0].plateImage;
        QVERIFY(picture.originX < 140);
        QVERIFY(picture.originX + picture.width > 190);
    }

    void aPlateCutByThePictureEdgeDoesNotReplaceAWholeOne()
    {
        // First a whole small plate, then a larger one that the bottom of the picture cuts. The reader
        // is sure of what is left of it.
        class CutReader final : public IPlateReader {
        public:
            std::optional<PlateReading> read(const Image&) override { return PlateReading{++reads == 1 ? "34AB567" : "34AB", 0.99F}; }
            int reads = 0;
        };
        auto plates = std::make_shared<ScriptedPlates>();
        plates->boxes = {{RectF{40, 80, 40, 10}, 0.8F}};
        auto sink = std::make_shared<CollectingSink>();
        PipelineConfig config;
        config.line = CountingLine{{0.0, 0.9}, {1.0, 0.9}};
        config.readEveryNFrames = 1;
        auto vehicles = std::make_shared<FixedVehicles>(std::vector<Detection>{{RectF{100, 100, 100, 100}, 0.9F}});
        PassagePipeline pipeline({vehicles, plates, std::make_shared<CutReader>(), std::make_shared<PassThroughTracker>(), sink},
                                 defaultPlateFormats(), config);
        pipeline.process(Frame{blankImage(1000, 1000, 0), 0});
        vehicles->detections = {{RectF{100, 800, 200, 200}, 0.9F}};
        plates->boxes = {{RectF{40, 170, 100, 30}, 0.9F}};
        for (int i = 1; i < 4; ++i)
            pipeline.process(Frame{blankImage(1000, 1000, i * 40), i});
        pipeline.flush();

        QCOMPARE(sink->events.size(), std::size_t{1});
        QCOMPARE(sink->events[0].plateText, std::string("34AB567"));
        QVERIFY(sink->events[0].plateImage.width < 60);  // the picture of the small, whole plate
    }

    void speedFollowsFromThePlateAsRuler()
    {
        for (const double kmh : {15.0, 50.0, 110.0}) {
            const RoadCamera phone;
            const int frames = kmh < 20.0 ? 15 : 6;  // a slow vehicle must be watched longer
            const auto speed = phone.watch(kmh, 22.0, frames, 40).kilometresPerHour(phone.config());
            QVERIFY(speed);
            QVERIFY2(std::abs(*speed - kmh) < 0.02 * kmh, qPrintable(QString::number(*speed)));
        }
        RoadCamera road;  // a long lens, as road cameras have
        road.angle = 10.0;
        road.tilt = 16.0;
        const auto speed = road.watch(90.0, 23.0, 5, 40).kilometresPerHour(road.config());
        QVERIFY(speed);
        QVERIFY2(std::abs(*speed - 90.0) < 2.0, qPrintable(QString::number(*speed)));
    }

    void aRoadThatRunsAsideKeepsItsSpeed()
    {
        RoadCamera camera;
        camera.yaw = -18.0;
        const auto speed = camera.watch(40.0, 20.0, 10, 33).kilometresPerHour(camera.config());
        QVERIFY(speed);
        QVERIFY2(std::abs(*speed - 40.0) < 2.0, qPrintable(QString::number(*speed)));
    }

    void aStandingVehicleHasNoSpeed()
    {
        const RoadCamera camera;
        const auto speed = camera.watch(0.0, 18.0, 20, 40, 0.01).kilometresPerHour(camera.config());
        QVERIFY(speed);
        QVERIFY2(*speed < 2.0, qPrintable(QString::number(*speed)));
    }

    void oneWrongPlateDoesNotSpoilTheSpeed()
    {
        const RoadCamera camera;
        SpeedEstimator speed;
        for (int i = 0; i < 15; ++i) {
            RectF box = camera.plateBox(24.0 - 10.0 * i * 0.04);
            if (i == 6)
                box = {300.0, 200.0, 60.0, 14.0};  // the plate of another vehicle
            speed.add(i * 40, box, camera.width, camera.pictureHeight);
        }
        const auto result = speed.kilometresPerHour(camera.config());
        QVERIFY(result);
        QVERIFY2(std::abs(*result - 36.0) < 1.5, qPrintable(QString::number(*result)));
    }

    void unevenBoxesOfALongLensStillGiveTheSpeed()
    {
        // Five views 1/15 second apart whose widths differ by up to 3%, as on real road cameras. The widths
        // alone would be far off, the place of the plate in the picture holds the answer steady.
        RoadCamera road;
        road.angle = 10.0;
        road.tilt = 16.0;
        const auto speed = road.watch(75.0, 23.5, 5, 67, 0.03).kilometresPerHour(road.config());
        QVERIFY(speed);
        QVERIFY2(std::abs(*speed - 75.0) < 8.0, qPrintable(QString::number(*speed)));
    }

    void speedIsLeftOutWhenItCannotBeKnown()
    {
        const RoadCamera camera;
        const SpeedConfig on = camera.config();
        QVERIFY(!camera.watch(50.0, 22.0, 6, 40).kilometresPerHour(SpeedConfig{}));  // no camera angle
        QVERIFY(!camera.watch(50.0, 22.0, 3, 80).kilometresPerHour(on));             // too few views
        QVERIFY(!camera.watch(15.0, 22.0, 6, 40).kilometresPerHour(on));             // too little movement
        QVERIFY(!camera.watch(50.0, 22.0, 4, 40, 0.25).kilometresPerHour(on));       // too uneven

        SpeedEstimator twoLines;  // a square plate has another width
        SpeedEstimator cut;       // and a cut one shows only part of it
        for (int i = 0; i < 6; ++i) {
            twoLines.add(i * 40, {500.0, 300.0 + 20 * i, 90.0, 55.0}, 1920, 1080);
            cut.add(i * 40, {0.0, 300.0 + 20 * i, 90.0, 22.0}, 1920, 1080);
        }
        QVERIFY(!twoLines.kilometresPerHour(on));
        QVERIFY(!cut.kilometresPerHour(on));
    }

    void thePipelineReportsSpeedOnlyWhenAsked()
    {
        const RoadCamera camera;
        for (const double angle : {0.0, 36.0}) {
            auto vehicles = std::make_shared<FixedVehicles>(std::vector<Detection>{});
            auto plates = std::make_shared<ScriptedPlates>();
            auto sink = std::make_shared<CollectingSink>();
            PipelineConfig config;
            config.maxPlateReadsPerFrame = 1;
            config.line = CountingLine{{0.0, 0.8}, {1.0, 0.8}};
            config.speed = camera.config();
            config.speed.cameraAngleDegrees = 0.0;
            PassagePipeline pipeline({vehicles, plates, std::make_shared<FixedReader>(), std::make_shared<PassThroughTracker>(), sink},
                                     defaultPlateFormats(), config);
            pipeline.setCameraAngle(angle);
            const Image road = blankImage(camera.width, camera.pictureHeight);
            for (int i = 0; i < 40; ++i) {
                const RectF plate = camera.plateBox(24.0 - 10.0 * i * 0.04);
                const RectF car{plate.x - 100.0, plate.y - 200.0, plate.w + 200.0, plate.h + 230.0};
                vehicles->detections = {{car, 0.9F}};
                plates->boxes = {{RectF{plate.x - std::floor(car.x), plate.y - std::floor(car.y), plate.w, plate.h}, 0.9F}};
                Image image = road;
                image.timestampMs = i * 40;
                pipeline.process(Frame{image, i});
            }
            QCOMPARE(sink->events.size(), std::size_t(1));
            QCOMPARE(sink->events[0].speedKmh.has_value(), angle > 0.0);
            if (angle > 0.0)
                QVERIFY2(std::abs(*sink->events[0].speedKmh - 36.0) < 2.0, qPrintable(QString::number(*sink->events[0].speedKmh)));
        }
    }

    void colourStrengthTellsAPaleCameraFromAStrongOne()
    {
        QCOMPARE(colourStrength(Image{}), 0.0);
        QCOMPARE(colourStrength(paintedImage(80, 80, {90, 90, 90})), 0.0);
        QCOMPARE(colourStrength(paintedImage(80, 80, {100, 130, 160})), 60.0);
        // One bright vehicle in a gray picture, here a tenth of it, does not make the camera a strong one.
        Image road = paintedImage(80, 80, {90, 90, 90});
        auto pixels = std::make_shared<std::vector<std::uint8_t>>(*road.pixels);
        for (std::size_t i = 0; i < pixels->size() / 10; i += 3)
            (*pixels)[i] = 250;
        road.pixels = pixels;
        QCOMPARE(colourStrength(road), 0.0);
        // A vehicle that fills half of the picture does, unless it is left out.
        for (std::size_t i = 0; i < pixels->size() / 2; i += 3)
            (*pixels)[i] = 250;
        QCOMPARE(colourStrength(road), 160.0);
        QCOMPARE(colourStrength(road, {RectF{0, 0, 80, 40}}), 0.0);
        QCOMPARE(colourStrength(road, {RectF{0, 0, 80, 80}}), 160.0);  // nothing else is left to look at
    }

    void lightAndHeavyNeedSignsThatAgree()
    {
        const VehicleClassScores car{0.9F};
        const VehicleClassScores truck{0.1F, 0.0F, 0.0F, 0.9F};
        const VehicleClassScores bus{0.0F, 0.0F, 0.8F, 0.3F};
        const VehicleLook looksHeavy{0.98F, {}};
        const VehicleLook looksLight{0.02F, {}};
        const auto type = [](const VehicleLook& look, const VehicleClassScores& classes, const char* country = "",
                             PlateKind plate = PlateKind::Undetermined) { return vehicleTypeOf(look, classes, country, plate); };
        QCOMPARE(type(looksHeavy, truck), VehicleType::Heavy);
        QCOMPARE(type(looksHeavy, bus), VehicleType::Heavy);
        QCOMPARE(type(looksLight, car), VehicleType::Light);
        QCOMPARE(type(looksHeavy, car), VehicleType::Undetermined);

        // A pickup with a private Iranian plate often looks like a truck to both models.
        QCOMPARE(type({0.9F, {}}, truck, "IR", PlateKind::Private), VehicleType::Light);
        QCOMPARE(type(looksHeavy, truck, "IR", PlateKind::Public), VehicleType::Heavy);
        // The plate alone does not make a car heavy, and Armenian plates say nothing about the vehicle.
        QVERIFY(type(looksLight, car, "IR", PlateKind::Public) != VehicleType::Heavy);
        QCOMPARE(type(looksHeavy, truck, "AM", PlateKind::Private), VehicleType::Heavy);
        // The look model takes motorcycles for trucks.
        QCOMPARE(type(looksHeavy, {0.0F, 0.8F, 0.0F, 0.1F}), VehicleType::Light);
    }

    void aColourNeedsHalfOfTheWhole()
    {
        VehicleLook look;
        QCOMPARE(vehicleColourOf(look, Image{}, 30.0), VehicleColour::Undetermined);  // nothing was told
        look.colours = {0.1F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.4F};    // white was given less weight
        QCOMPARE(vehicleColourOf(look, Image{}, 30.0), VehicleColour::Black);
        look.colours = {0.6F, 0.2F, 0.0F, 0.0F, 0.0F, 0.0F, 0.1F};
        QCOMPARE(vehicleColourOf(look, Image{}, 30.0), VehicleColour::White);
        look.colours = {0.4F, 0.35F, 0.0F, 0.0F, 0.0F, 0.0F, 0.25F};
        QCOMPARE(vehicleColourOf(look, Image{}, 30.0), VehicleColour::Undetermined);
    }

    void aPaleCameraShowsThePaintInItsPixels()
    {
        const auto colourOf = [](std::array<std::uint8_t, 3> paint, int believes, double camera = 5.0) {
            VehicleLook look;
            look.colours[static_cast<std::size_t>(believes)] = 1.0F;
            return vehicleColourOf(look, paintedImage(200, 220, paint), camera);
        };
        constexpr int kWhite = 0;
        constexpr int kGray = 1;
        constexpr int kBlue = 5;
        constexpr int kBlack = 6;
        // The model takes all of these for white or gray, as it does with the Iranian road cameras.
        QCOMPARE(colourOf({90, 105, 170}, kWhite), VehicleColour::Blue);
        QCOMPARE(colourOf({225, 205, 150}, kWhite), VehicleColour::Yellow);
        QCOMPARE(colourOf({190, 130, 115}, kGray), VehicleColour::Red);
        QCOMPARE(colourOf({110, 160, 140}, kGray), VehicleColour::Green);
        // Without colour in the paint the model chooses, but not a colour that is not there.
        QCOMPARE(colourOf({200, 202, 206}, kWhite), VehicleColour::White);
        QCOMPARE(colourOf({40, 41, 44}, kBlack), VehicleColour::Black);
        QCOMPARE(colourOf({40, 41, 44}, kBlue), VehicleColour::Undetermined);
        // Dark paint is not white, and paint at the limit of the camera is not gray.
        QCOMPARE(colourOf({100, 101, 104}, kWhite), VehicleColour::Gray);
        QCOMPARE(colourOf({252, 253, 253}, kGray), VehicleColour::White);
        // A strong camera mirrors blue sky in every paint, so there the model decides alone.
        QCOMPARE(colourOf({90, 105, 170}, kBlack, 30.0), VehicleColour::Black);
        // Nothing told, as in a black and white picture at night: no colour.
        QCOMPARE(vehicleColourOf(VehicleLook{}, paintedImage(200, 220, {90, 105, 170}), 5.0), VehicleColour::Undetermined);
        // A picture of a few pixels is no reason to fail.
        QCOMPARE(vehicleColourOf(VehicleLook{0.5F, {1.0F}}, paintedImage(1, 1, {200, 200, 200}), 5.0), VehicleColour::White);
    }

    void theLargestWholeViewIsClassifiedOnce()
    {
        for (const bool withClassifier : {true, false}) {
            auto vehicles = std::make_shared<FixedVehicles>(std::vector<Detection>{});
            auto classifier = std::make_shared<ScriptedClassifier>();
            classifier->look.heavy = 0.99F;
            classifier->look.colours[3] = 1.0F;
            auto sink = std::make_shared<CollectingSink>();
            PassagePipeline::Dependencies deps{vehicles, std::make_shared<ScriptedPlates>(), std::make_shared<FixedReader>(),
                                               std::make_shared<PassThroughTracker>(), sink};
            if (withClassifier)
                deps.vehicleClassifier = classifier;
            PipelineConfig config;
            config.line = CountingLine{{0.0, 0.8}, {1.0, 0.8}};
            PassagePipeline pipeline(std::move(deps), defaultPlateFormats(), config);
            // It comes closer and leaves the picture at the bottom, where its box is the largest but cut.
            const Image road = paintedImage(1000, 1000, {100, 110, 130});
            int index = 0;
            for (const RectF& box : {RectF{100, 100, 100, 100}, RectF{100, 400, 200, 200}, RectF{100, 600, 300, 300},
                                     RectF{100, 700, 400, 300}, RectF{100, 750, 500, 250}}) {
                vehicles->detections = {Detection{box, 0.9F, VehicleClassScores{0.1F, 0.0F, 0.0F, 0.8F}}};
                Image image = road;
                image.timestampMs = index * 40;
                pipeline.process(Frame{image, index++});
            }
            pipeline.flush();
            QCOMPARE(sink->events.size(), std::size_t(1));
            const PassageEvent& event = sink->events[0];
            QCOMPARE(event.vehicleType, withClassifier ? VehicleType::Heavy : VehicleType::Undetermined);
            QCOMPARE(event.vehicleColour, withClassifier ? VehicleColour::Red : VehicleColour::Undetermined);
            if (withClassifier) {
                QCOMPARE(classifier->seen.size(), std::size_t(1));
                QCOMPARE(classifier->seen[0].width, 300);
                QCOMPARE(classifier->seen[0].originY, 600);
                QCOMPARE(classifier->strengths[0], 30.0);
            }
        }
    }

    void theDemoShowsBothTypesOfVehicle()
    {
        for (const std::string country : {"AM", "IR"}) {
            const auto scene = sim::SyntheticScene::demoOf(country);
            auto sink = std::make_shared<CollectingSink>();
            PassagePipeline pipeline({std::make_shared<sim::SimVehicleDetector>(scene), std::make_shared<sim::SimPlateDetector>(scene),
                                      std::make_shared<sim::SimPlateReader>(scene), std::make_shared<ByteTracker>(), sink,
                                      std::make_shared<sim::SimVehicleClassifier>(scene)}, defaultPlateFormats());
            const Image road = paintedImage(scene->width(), scene->height(), {100, 110, 130});  // strong colours, nothing drawn
            std::int64_t index = 0;
            for (std::int64_t ms = 0; ms <= scene->durationMs() + 1500; ms += 40)
                {
                Image image = road;
                image.timestampMs = ms;
                pipeline.process(Frame{image, index++});
            }
            pipeline.flush();
            QCOMPARE(sink->events.size(), std::size_t(5));
            QCOMPARE(static_cast<int>(std::count_if(sink->events.begin(), sink->events.end(), [](const PassageEvent& e) { return e.vehicleType == VehicleType::Heavy; })), 1);
            QCOMPARE(static_cast<int>(std::count_if(sink->events.begin(), sink->events.end(), [](const PassageEvent& e) { return e.vehicleType == VehicleType::Light; })), 4);
            for (const PassageEvent& event : sink->events) {
                QVERIFY(event.vehicleColour != VehicleColour::Undetermined);
                if (country == "IR" && event.vehicleType == VehicleType::Heavy)
                    QCOMPARE(event.kind, PlateKind::Public);
            }
        }
    }

    void theTrackerHandsOnTheVehicleClasses()
    {
        ByteTracker tracker;
        TrackUpdate update;
        for (int i = 0; i < 4; ++i)
            update = tracker.update({{RectF{100.0, 100.0 + i, 100, 100}, 0.9F, VehicleClassScores{0.0F, 0.1F * static_cast<float>(i), 0.0F, 0.0F}}}, i * 40);
        QCOMPARE(update.active.size(), std::size_t(1));
        QCOMPARE(update.active[0].classes.motorcycle, 0.1F * 3.0F);
    }

    void aLetterOrTwoIsNotAPlate()
    {
        class FixedReader final : public IPlateReader {
        public:
            explicit FixedReader(std::string text) : m_text(std::move(text)) {}
            std::optional<PlateReading> read(const Image&) override { return PlateReading{m_text, 0.99F}; }

        private:
            std::string m_text;
        };
        for (const auto& [text, status] : {std::pair{"34A", PassageStatus::NotVisible}, {"34AB", PassageStatus::UnknownFormat}}) {
            auto plates = std::make_shared<ScriptedPlates>();
            plates->boxes = {{RectF{40, 80, 40, 10}, 0.8F}};
            auto sink = std::make_shared<CollectingSink>();
            PipelineConfig config;
            config.line = CountingLine{{0.0, 0.9}, {1.0, 0.9}};
            config.readEveryNFrames = 1;
            auto vehicles = std::make_shared<FixedVehicles>(std::vector<Detection>{{RectF{100, 100, 100, 100}, 0.9F}});
            PassagePipeline pipeline({vehicles, plates, std::make_shared<FixedReader>(text), std::make_shared<PassThroughTracker>(), sink},
                                     defaultPlateFormats(), config);
            pipeline.process(Frame{blankImage(1000, 1000, 0), 0});
            vehicles->detections = {{RectF{100, 780, 200, 200}, 0.9F}};
            for (int i = 1; i < 4; ++i)
                pipeline.process(Frame{blankImage(1000, 1000, i * 40), i});
            pipeline.flush();
            QCOMPARE(sink->events.size(), std::size_t{1});
            QVERIFY(sink->events[0].status == status);
        }
    }

};

QTEST_APPLESS_MAIN(TestCore)
#include "test_core.moc"
