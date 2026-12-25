// Plate model input and output handling, checked with hand made tensors. No model runtime is needed.
#include "domain/plate_format.h"
#include "infrastructure/onnx/attributes_core.h"
#include "infrastructure/onnx/plate_core.h"
#include "infrastructure/onnx/plate_enhance.h"
#include "infrastructure/onnx/resize.h"

#include <QtTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <vector>

using namespace vpr;

namespace {

Image solid(int width, int height, std::uint8_t r, std::uint8_t g, std::uint8_t b)
{
    auto pixels = std::make_shared<std::vector<std::uint8_t>>();
    pixels->reserve(static_cast<std::size_t>(width) * height * 3);
    for (int i = 0; i < width * height; ++i) {
        pixels->push_back(r);
        pixels->push_back(g);
        pixels->push_back(b);
    }
    Image image;
    image.width = width;
    image.height = height;
    image.pixels = std::move(pixels);
    return image;
}

plate::GrayImage gray(int width, int height, std::vector<std::uint8_t> pixels)
{
    plate::GrayImage image;
    image.width = width;
    image.height = height;
    image.pixels = std::move(pixels);
    return image;
}

bool allEqual(const plate::GrayImage& image, int value)
{
    return std::all_of(image.pixels.begin(), image.pixels.end(), [value](std::uint8_t p) { return p == value; });
}

plate::ReaderConfig smallConfig()
{
    plate::ReaderConfig config;
    config.alphabet = U"AB1_";
    config.padChar = U'_';
    config.plateSlots = 3;
    config.inputWidth = 4;
    config.inputHeight = 2;
    return config;
}

} // namespace

class TestPlateCore : public QObject {
    Q_OBJECT

private slots:
    void attributesInputIsBgrAndTheMeanOfWhatEachPixelCovers()
    {
        // Rows alternate between two colours, so every pixel of the small picture is their mean.
        Image image;
        image.width = 144;
        image.height = 288;
        auto pixels = std::make_shared<std::vector<std::uint8_t>>();
        for (int y = 0; y < image.height; ++y) {
            for (int x = 0; x < image.width; ++x) {
                const std::uint8_t red = y < 144 ? 200 : (y % 2 == 0 ? 100 : 50);
                pixels->insert(pixels->end(), {red, 30, 0});
            }
        }
        image.pixels = pixels;
        std::vector<float> tensor;
        attributes::prepareInput(image, 0.0, 1.0, tensor);
        QCOMPARE(tensor.size(), std::size_t{72 * 72 * 3});
        QCOMPARE(tensor[0], 0.0F);   // blue
        QCOMPARE(tensor[1], 30.0F);  // green
        QCOMPARE(tensor[2], 200.0F); // red
        QCOMPARE(tensor.back(), 75.0F);
        attributes::prepareInput(image, 0.5, 1.0, tensor);  // the upper half is left out
        QCOMPARE(tensor[2], 75.0F);
        attributes::prepareInput(image, 0.5, 0.0, tensor);  // no colour kept: all three are the gray value
        QCOMPARE(tensor[0], 35.0F);
        QCOMPARE(tensor[2], 35.0F);

        // A vehicle far away is smaller than the input. It is stretched, without holes.
        Image tiny = image.crop({0, 0, 10, 7});
        attributes::prepareInput(tiny, 0.0, 1.0, tensor);
        QVERIFY(std::all_of(tensor.begin(), tensor.end(), [i = 0](float v) mutable { return std::abs(v - std::array{0.0F, 30.0F, 200.0F}[static_cast<std::size_t>(i++ % 3)]) < 0.01F; }));
    }

    void attributesColourFollowsTheCamera()
    {
        QCOMPARE(attributes::saturationFor(5.0), 1.0);   // a pale road camera
        QCOMPARE(attributes::saturationFor(30.0), 0.65); // a phone
        QVERIFY(attributes::saturationFor(16.0) > 0.65 && attributes::saturationFor(16.0) < 1.0);

        const float types[] = {0.1F, 0.1F, 0.5F, 0.3F};
        const float whole[] = {0.6F, 0.4F, 0, 0, 0, 0, 0};
        const float lower[] = {0.4F, 0.6F, 0, 0, 0, 0, 0};
        const VehicleLook look = attributes::decode(types, whole, lower, 5.0);
        QCOMPARE(look.heavy, 0.8F);
        QCOMPARE(look.colours[0], 0.25F);  // white counts half
        QCOMPARE(look.colours[1], 0.5F);
        const VehicleLook night = attributes::decode(types, whole, lower, 0.0);
        QCOMPARE(night.heavy, 0.8F);
        QCOMPARE(night.colours[1], 0.0F);  // no colour is claimed from a black and white picture
    }

    void aWideImageIsCentredWithGreyAboveAndBelow()
    {
        std::vector<float> tensor;
        const plate::Letterbox box = plate::prepareDetectorInput(solid(200, 100, 255, 0, 51), 100, 100, tensor);
        QCOMPARE(box.scale, 0.5);
        QCOMPARE(box.padX, 0);
        QCOMPARE(box.padY, 25);
        QCOMPARE(tensor.size(), std::size_t{30000});

        const float grey = 114 / 255.0F;
        QCOMPARE(tensor[0], grey);                    // red plane, top row is padding
        QCOMPARE(tensor[50 * 100 + 50], 1.0F);        // red plane, middle of the picture
        QCOMPARE(tensor[10000 + 50 * 100 + 50], 0.0F);  // green plane
        QCOMPARE(tensor[20000 + 50 * 100 + 50], 51 / 255.0F);  // blue plane, so the order is RGB
    }

    void boxesReturnToImageCoordinates()
    {
        const plate::Letterbox box{0.5, 0, 25};
        const std::vector<float> rows{0, 10, 35, 30, 45, 0, 0.9F};
        const auto detections = plate::decodeDetections(rows.data(), 1, 7, box, 200, 100, 0.25F);
        QCOMPARE(detections.size(), std::size_t{1});
        QCOMPARE(detections[0].box.x, 20.0);
        QCOMPARE(detections[0].box.y, 20.0);
        QCOMPARE(detections[0].box.w, 40.0);
        QCOMPARE(detections[0].box.h, 20.0);
        QCOMPARE(detections[0].confidence, 0.9F);
    }

    void weakBoxesAreDroppedAndBoxesStayInsideTheImage()
    {
        const plate::Letterbox box{1.0, 0, 0};
        const std::vector<float> rows{0, 1, 1, 5, 5, 0, 0.1F,    // too weak
                                      0, -9, -9, 500, 500, 0, 0.8F};
        const auto detections = plate::decodeDetections(rows.data(), 2, 7, box, 50, 40, 0.25F);
        QCOMPARE(detections.size(), std::size_t{1});
        QCOMPARE(detections[0].box.x, 0.0);
        QCOMPARE(detections[0].box.w, 50.0);
        QCOMPARE(detections[0].box.h, 40.0);
    }

    void aWrongDetectorOutputIsRefusedButEmptyIsFine()
    {
        const std::vector<float> rows(6, 0.0F);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 (void)plate::decodeDetections(rows.data(), 1, 6, {}, 10, 10, 0.25F));
        QVERIFY(plate::decodeDetections(nullptr, 0, 6, {}, 10, 10, 0.25F).empty());
    }

    void thePublishedConfigFormatIsRead()
    {
        const auto config = plate::parseReaderConfig(
            "# comment: ignored\nmax_plate_slots: 10\nalphabet: '0123_'\r\npad_char: '_'\n"
            "img_height: 64\nimg_width: 128\nplate_regions: [ 'A', 'B',\n                 'C: D' ]\n");
        QCOMPARE(config.plateSlots, 10);
        QVERIFY(config.alphabet == U"0123_");
        QVERIFY(config.padChar == U'_');
        QCOMPARE(config.inputWidth, 128);
        QCOMPARE(config.inputHeight, 64);
    }

    void aBadConfigIsRefused()
    {
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, (void)plate::parseReaderConfig("alphabet: 'AB_'\n"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 (void)plate::parseReaderConfig("max_plate_slots: 2\nalphabet: 'AB'\npad_char: '_'\n"
                                                                "img_height: 2\nimg_width: 2\n"));
    }

    void anAlphabetMayHoldPersianLetters()
    {
        const auto config = plate::parseReaderConfig(
            "max_plate_slots: 1\nalphabet: '1\xD8\xA8_'\npad_char: '_'\nimg_height: 2\nimg_width: 2\n");
        QCOMPARE(config.alphabet.size(), std::size_t{3});
        const std::vector<float> probabilities{0.1F, 0.8F, 0.1F};
        const auto reading = plate::decodeText(probabilities.data(), 3, config);
        QVERIFY(reading.has_value());
        QCOMPARE(reading->text, std::string("\xD8\xA8"));
    }

    void trailingPaddingIsRemovedAndTheLowestScoreIsKept()
    {
        const std::vector<float> probabilities{0.9F, 0.0F, 0.1F, 0.0F,   // A
                                               0.0F, 0.0F, 0.6F, 0.4F,   // 1
                                               0.0F, 0.0F, 0.0F, 1.0F};  // padding
        const auto reading = plate::decodeText(probabilities.data(), 12, smallConfig());
        QVERIFY(reading.has_value());
        QCOMPARE(reading->text, std::string("A1"));
        QCOMPARE(reading->confidence, 0.6F);
    }

    void onlyPaddingReadsAsNothing()
    {
        const std::vector<float> probabilities{0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1};
        QVERIFY(!plate::decodeText(probabilities.data(), 12, smallConfig()).has_value());
    }

    void aReaderOutputOfTheWrongSizeIsRefused()
    {
        const std::vector<float> probabilities(11, 0.0F);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, (void)plate::decodeText(probabilities.data(), 11, smallConfig()));
    }

    void thePlateIsStretchedToTheReaderInput()
    {
        std::vector<std::uint8_t> tensor;
        plate::prepareReaderInput(solid(10, 10, 7, 8, 9), smallConfig(), tensor);
        QCOMPARE(tensor.size(), std::size_t{24});
        QCOMPARE(int{tensor[0]}, 7);
        QCOMPARE(int{tensor[1]}, 8);
        QCOMPARE(int{tensor[23]}, 9);
    }

    // Whole plate (CTC) reader.

    void theLabelListIsRead()
    {
        QCOMPARE(plate::parseLabelList(R"( ["0", "1", "\u0628", "ی"] )"), std::u32string(U"01بی"));
        QCOMPARE(plate::parseLabelList("\xEF\xBB\xBF[\"A\",\"\\\"\"]"), std::u32string(U"A\""));
    }

    void aBadLabelListIsRefused()
    {
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, plate::parseLabelList(""));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, plate::parseLabelList("[]"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, plate::parseLabelList(R"(["AB"])"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, plate::parseLabelList(R"(["A" "B"])"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, plate::parseLabelList(R"(["A")"));
    }

    void ctcJoinsRepeatsAndDropsBlanks()
    {
        // Labels "1", "ب", blank last. Steps: 1 1 blank 1 ب ب blank: reads "11ب".
        const std::u32string labels = U"1ب";
        const std::vector<float> logits{5, 0, 0, 5, 0, 0, 0, 0, 5, 5, 0, 0, 0, 5, 0, 0, 5, 0, 0, 0, 5};
        const auto reading = plate::decodeCtc(logits.data(), 7, 3, labels);
        QVERIFY(reading);
        QCOMPARE(reading->text, encodeUtf8(U"11ب"));
        // Each kept step has probability e^5 / (e^5 + 2) = 0.9867.
        QVERIFY(std::abs(reading->confidence - 0.9867F) < 0.001F);
    }

    void ctcKeepsTheLowestCharacterScore()
    {
        const std::u32string labels = U"AB";
        const std::vector<float> logits{5, 0, 0, 0, 1, 0};  // A sure, B unsure
        const auto reading = plate::decodeCtc(logits.data(), 2, 3, labels);
        QVERIFY(reading);
        QCOMPARE(reading->text, std::string("AB"));
        QVERIFY(std::abs(reading->confidence - 0.5761F) < 0.001F);  // e / (e + 2)
    }

    void onlyBlanksReadAsNothing()
    {
        const std::vector<float> logits{0, 0, 9, 0, 0, 9};
        QVERIFY(!plate::decodeCtc(logits.data(), 2, 3, U"AB"));
    }

    void aCtcOutputThatDoesNotMatchTheLabelsIsRefused()
    {
        const std::vector<float> logits(8, 0.0F);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, plate::decodeCtc(logits.data(), 2, 4, U"AB"));
    }

    // Character finder.

    void theClassNamesOfTheCharacterFinderAreRead()
    {
        const std::string json = R"(["plate","0","1","2","3","4","5","6","7","8","9","be","ye","D"])";
        const std::u32string classes = plate::parsePersianClassNames(json);
        QCOMPARE(classes.size(), std::size_t{14});
        QVERIFY(classes[0] == U'\0');  // the plate itself is no character
        QVERIFY(classes[10] == U'9');
        QVERIFY(classes[11] == U'ب');
        QVERIFY(classes[12] == U'ی');
        QVERIFY(classes[13] == U'\0');
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, plate::parsePersianClassNames(""));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, plate::parsePersianClassNames(R"(["be","ye"])"));
    }

    void foundCharactersComeFromLeftToRightWithoutRepeats()
    {
        // Three classes: plate, "1", "2". Boxes: a 2 on the right, a 1 on the left, a weaker 2 on the
        // same spot as the 1, a very weak 1, and the plate.
        const std::u32string classes{U'\0', U'1', U'2'};
        const std::vector<float> output{60, 20, 21, 90, 50,  10, 10, 10, 10, 10,  10, 10, 10, 10, 90,  16, 16, 16, 16, 20,
                                        0, 0, 0, 0, 0.9F,  0, 0.8F, 0, 0.1F, 0,  0.7F, 0, 0.5F, 0, 0};
        const plate::Letterbox letterbox{2.0, 0, 0};
        const auto found = plate::decodeCharacters(output.data(), 7, 5, classes, letterbox, 0.25F);
        QCOMPARE(found.size(), std::size_t{2});
        QVERIFY(found[0].character == U'1');
        QVERIFY(found[1].character == U'2');
        QCOMPARE(found[1].box.x, 27.5);  // back in image coordinates
        QCOMPARE(found[1].box.w, 5.0);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, plate::decodeCharacters(output.data(), 6, 5, classes, letterbox, 0.25F));
    }

    void theBoxIsWidenedForACutCharacterOnly()
    {
        const RectF box{20, 10, 80, 20};
        const std::vector<plate::FoundCharacter> characters{{U'1', 0.7F, RectF{30, 12, 8, 16}},
                                                            {U'2', 0.7F, RectF{96, 12, 10, 16}},   // cut by the box
                                                            {U'3', 0.7F, RectF{60, 60, 10, 16}},   // below the plate
                                                            {U'4', 0.7F, RectF{160, 12, 10, 16}}};  // far away
        const auto row = plate::inPlateRow(characters, box);
        QCOMPARE(row.size(), std::size_t{2});
        const RectF wide = plate::aroundCharacters(row, box);
        QCOMPARE(wide.x, 20.0);
        QCOMPARE(wide.x + wide.w, 109.0);
        // A weak find does not widen the box.
        QCOMPARE(plate::aroundCharacters({{U'2', 0.3F, RectF{96, 12, 10, 16}}}, box).w, 80.0);
    }

    void aFinderScoreBecomesAConfidenceThatRisesWithIt()
    {
        float last = -1.0F;
        for (float score = 0.0F; score <= 1.0F; score += 0.05F) {
            const float confidence = plate::characterConfidence(score);
            QVERIFY(confidence > last);
            QVERIFY(confidence <= 1.0F);
            last = confidence;
        }
        QVERIFY(plate::characterConfidence(0.7F) > 0.95F);
        QVERIFY(plate::characterConfidence(0.3F) < 0.6F);
    }

    void aGreyscaleReaderGetsOneByteAPixel()
    {
        plate::ReaderConfig config = smallConfig();
        config.channels = 1;
        std::vector<std::uint8_t> tensor;
        plate::prepareReaderInput(solid(8, 4, 255, 0, 0), config, tensor);
        QCOMPARE(tensor.size(), std::size_t{8});
        QCOMPARE(static_cast<int>(tensor[0]), 76);  // the weight of red
    }

    // Plate clean up for the CTC reader. Values checked against OpenCV.

    void greyUsesTheOpenCvWeights()
    {
        const auto g = plate::toGray(solid(2, 1, 200, 100, 50));
        QCOMPARE(int{g.pixels[0]}, 124);  // 0.299 * 200 + 0.587 * 100 + 0.114 * 50
    }

    void aFlatPictureStaysFlatThroughEveryStep()
    {
        const plate::GrayImage flat = gray(20, 12, std::vector<std::uint8_t>(240, 90));
        QVERIFY(allEqual(plate::bilateralFilter(flat, 5, 45.0, 45.0), 90));
        QVERIFY(allEqual(plate::unsharpMask(flat, 1.0, 0.4), 90));
        QVERIFY(allEqual(plate::resizeArea(flat, 7, 5), 90));
        QVERIFY(allEqual(plate::resizeCubic(flat, 33, 40), 90));
    }

    void shrinkingAveragesTheCoveredPixels()
    {
        const auto small = plate::resizeArea(gray(4, 2, {0, 100, 200, 40, 0, 100, 200, 40}), 2, 1);
        QCOMPARE(small.width, 2);
        QCOMPARE(small.height, 1);
        QCOMPARE(int{small.pixels[0]}, 50);
        QCOMPARE(int{small.pixels[1]}, 120);
    }

    void denoisingKeepsAStrongEdge()
    {
        // A black to white step: the colour weight keeps each side from bleeding into the other.
        std::vector<std::uint8_t> pixels;
        for (int y = 0; y < 6; ++y)
            for (int x = 0; x < 10; ++x)
                pixels.push_back(x < 5 ? 0 : 255);
        const auto out = plate::bilateralFilter(gray(10, 6, pixels), 5, 45.0, 45.0);
        QCOMPARE(int{out.at(4, 3)}, 0);
        QCOMPARE(int{out.at(5, 3)}, 255);
    }

    void localContrastStretchesAFaintPattern()
    {
        std::vector<std::uint8_t> pixels;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x)
                pixels.push_back((x + y) % 2 ? 110 : 100);
        const auto out = plate::clahe(gray(16, 16, pixels), 2.0, 8);
        const auto [low, high] = std::minmax_element(out.pixels.begin(), out.pixels.end());
        QVERIFY(*high - *low > 10);
    }

    void thePlateIsCleanedToTheModelInputSize()
    {
        const auto out = plate::enhancePlate(solid(150, 30, 80, 80, 80), 128, 32);
        QCOMPARE(out.width, 128);
        QCOMPARE(out.height, 32);
        QCOMPARE(out.pixels.size(), std::size_t{128 * 32});
    }
};

QTEST_APPLESS_MAIN(TestPlateCore)
#include "test_plate_core.moc"
