#include "plate_models.h"

#include "onnx_session.h"
#include "plate_core.h"
#include "plate_enhance.h"

#include "domain/plate_format.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace vpr {

namespace {

constexpr int kDefaultInputSize = 640;
// How far beyond the plate box the character reader looks, as a share of the box size.
constexpr double kSideLook = 0.15;
constexpr double kHeightLook = 0.2;
constexpr float kCharacterScore = 0.25F;

std::string textOf(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("File not found: " + path.string());
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

std::string outputNameOf(Ort::Session& session, std::size_t output)
{
    Ort::AllocatorWithDefaultOptions allocator;
    return session.GetOutputNameAllocated(output, allocator).get();
}

std::string inputNameOf(Ort::Session& session)
{
    Ort::AllocatorWithDefaultOptions allocator;
    return session.GetInputNameAllocated(0, allocator).get();
}

} // namespace

struct YoloV9PlateDetector::Impl {
    Ort::Session session{nullptr};
    std::string inputName;
    std::string outputName;
    int inputWidth = kDefaultInputSize;
    int inputHeight = kDefaultInputSize;
    float scoreThreshold = 0.25F;
    std::vector<float> tensor;
};

YoloV9PlateDetector::YoloV9PlateDetector(const std::filesystem::path& modelPath, float scoreThreshold)
    : m_impl(std::make_unique<Impl>())
{
    Impl& d = *m_impl;
    d.scoreThreshold = scoreThreshold;
    d.session = onnx::openSession(modelPath);
    d.inputName = inputNameOf(d.session);
    d.outputName = outputNameOf(d.session, 0);

    const auto shape = d.session.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
    if (shape.size() != 4 || shape[1] != 3)
        throw std::runtime_error("Plate detector: expected an input of batch x 3 x height x width");
    if (shape[2] > 0)
        d.inputHeight = static_cast<int>(shape[2]);
    if (shape[3] > 0)
        d.inputWidth = static_cast<int>(shape[3]);
}

YoloV9PlateDetector::~YoloV9PlateDetector() = default;

std::vector<Detection> YoloV9PlateDetector::detect(const Image& vehicleCrop)
{
    if (vehicleCrop.empty())
        return {};

    Impl& d = *m_impl;
    const plate::Letterbox letterbox = plate::prepareDetectorInput(vehicleCrop, d.inputWidth, d.inputHeight, d.tensor);

    const std::array<std::int64_t, 4> shape{1, 3, d.inputHeight, d.inputWidth};
    const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const Ort::Value input = Ort::Value::CreateTensor<float>(memory, d.tensor.data(), d.tensor.size(),
                                                             shape.data(), shape.size());
    const char* inputNames[] = {d.inputName.c_str()};
    const char* outputNames[] = {d.outputName.c_str()};
    const auto outputs = d.session.Run(Ort::RunOptions{nullptr}, inputNames, &input, 1, outputNames, 1);

    const auto outputShape = outputs[0].GetTensorTypeAndShapeInfo().GetShape();
    if (outputShape.size() != 2)
        throw std::runtime_error("Plate detector output is not rows x columns");
    return plate::decodeDetections(outputs[0].GetTensorData<float>(), static_cast<std::size_t>(outputShape[0]),
                                   static_cast<std::size_t>(outputShape[1]), letterbox, vehicleCrop.width,
                                   vehicleCrop.height, d.scoreThreshold);
}

struct SlotPlateReader::Impl {
    Ort::Session session{nullptr};
    std::string inputName;
    std::string outputName;
    plate::ReaderConfig config;
    std::vector<std::uint8_t> tensor;
};

SlotPlateReader::SlotPlateReader(const std::filesystem::path& modelPath, const std::filesystem::path& configPath)
    : m_impl(std::make_unique<Impl>())
{
    Impl& d = *m_impl;
    std::ifstream file(configPath, std::ios::binary);
    if (!file)
        throw std::runtime_error("Plate config not found: " + configPath.string());
    std::ostringstream text;
    text << file.rdbuf();
    d.config = plate::parseReaderConfig(text.str());

    d.session = onnx::openSession(modelPath);
    d.inputName = inputNameOf(d.session);
    d.outputName = outputNameOf(d.session, 0);
    for (std::size_t i = 0; i < d.session.GetOutputCount(); ++i) {
        if (outputNameOf(d.session, i) == "plate")
            d.outputName = "plate";
    }

    // The shape info is a view into the type info, so the type info must outlive it. A temporary here
    // left a dangling view: it happened to work on Windows and read freed memory on Linux.
    const Ort::TypeInfo typeInfo = d.session.GetInputTypeInfo(0);
    const auto info = typeInfo.GetTensorTypeAndShapeInfo();
    const auto shape = info.GetShape();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8 || shape.size() != 4
        || (shape[3] != 3 && shape[3] != 1) || shape[1] != d.config.inputHeight || shape[2] != d.config.inputWidth) {
        throw std::runtime_error("Plate reader: the model input does not match its config");
    }
    d.config.channels = static_cast<int>(shape[3]);
}

SlotPlateReader::~SlotPlateReader() = default;

std::optional<PlateReading> SlotPlateReader::read(const Image& plateCrop)
{
    if (plateCrop.empty())
        return std::nullopt;

    Impl& d = *m_impl;
    plate::prepareReaderInput(plateCrop, d.config, d.tensor);

    const std::array<std::int64_t, 4> shape{1, d.config.inputHeight, d.config.inputWidth, d.config.channels};
    const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const Ort::Value input = Ort::Value::CreateTensor<std::uint8_t>(memory, d.tensor.data(), d.tensor.size(),
                                                                    shape.data(), shape.size());
    const char* inputNames[] = {d.inputName.c_str()};
    const char* outputNames[] = {d.outputName.c_str()};
    const auto outputs = d.session.Run(Ort::RunOptions{nullptr}, inputNames, &input, 1, outputNames, 1);

    return plate::decodeText(outputs[0].GetTensorData<float>(),
                             outputs[0].GetTensorTypeAndShapeInfo().GetElementCount(), d.config);
}

struct CtcPlateReader::Impl {
    Ort::Session session{nullptr};
    std::string inputName;
    std::string outputName;
    std::u32string labels;
    int inputWidth = 0;
    int inputHeight = 0;
    std::vector<float> tensor;
};

CtcPlateReader::CtcPlateReader(const std::filesystem::path& modelPath, const std::filesystem::path& labelsPath)
    : m_impl(std::make_unique<Impl>())
{
    Impl& d = *m_impl;
    std::ifstream file(labelsPath, std::ios::binary);
    if (!file)
        throw std::runtime_error("Plate labels not found: " + labelsPath.string());
    std::ostringstream text;
    text << file.rdbuf();
    d.labels = plate::parseLabelList(text.str());

    d.session = onnx::openSession(modelPath);
    d.inputName = inputNameOf(d.session);
    d.outputName = outputNameOf(d.session, 0);

    const Ort::TypeInfo typeInfo = d.session.GetInputTypeInfo(0);
    const auto info = typeInfo.GetTensorTypeAndShapeInfo();
    const auto shape = info.GetShape();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || shape.size() != 4 || shape[1] != 1
        || shape[2] <= 0 || shape[3] <= 0) {
        throw std::runtime_error("Plate reader: expected a greyscale input of 1 x 1 x height x width");
    }
    d.inputHeight = static_cast<int>(shape[2]);
    d.inputWidth = static_cast<int>(shape[3]);
}

CtcPlateReader::~CtcPlateReader() = default;

std::optional<PlateReading> CtcPlateReader::read(const Image& plateCrop)
{
    if (plateCrop.empty())
        return std::nullopt;

    Impl& d = *m_impl;
    const plate::GrayImage input = plate::enhancePlate(plateCrop, d.inputWidth, d.inputHeight);
    d.tensor.resize(input.pixels.size());
    for (std::size_t i = 0; i < input.pixels.size(); ++i)
        d.tensor[i] = input.pixels[i] / 255.0F;

    const std::array<std::int64_t, 4> shape{1, 1, d.inputHeight, d.inputWidth};
    const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const Ort::Value value = Ort::Value::CreateTensor<float>(memory, d.tensor.data(), d.tensor.size(), shape.data(),
                                                             shape.size());
    const char* inputNames[] = {d.inputName.c_str()};
    const char* outputNames[] = {d.outputName.c_str()};
    const auto outputs = d.session.Run(Ort::RunOptions{nullptr}, inputNames, &value, 1, outputNames, 1);

    const auto outputShape = outputs[0].GetTensorTypeAndShapeInfo().GetShape();
    if (outputShape.size() != 3)
        throw std::runtime_error("Plate reader output is not batch x steps x classes");
    return plate::decodeCtc(outputs[0].GetTensorData<float>(), static_cast<std::size_t>(outputShape[1]),
                            static_cast<std::size_t>(outputShape[2]), d.labels);
}

struct PersianCharacterReader::Impl {
    Ort::Session session{nullptr};
    std::string inputName;
    std::string outputName;
    std::u32string classes;
    int inputWidth = kDefaultInputSize;
    int inputHeight = kDefaultInputSize;
    std::vector<float> tensor;
};

PersianCharacterReader::PersianCharacterReader(const std::filesystem::path& modelPath,
                                               const std::filesystem::path& classesPath)
    : m_impl(std::make_unique<Impl>())
{
    Impl& d = *m_impl;
    d.classes = plate::parsePersianClassNames(textOf(classesPath));
    d.session = onnx::openSession(modelPath);
    d.inputName = inputNameOf(d.session);
    d.outputName = outputNameOf(d.session, 0);

    const Ort::TypeInfo typeInfo = d.session.GetInputTypeInfo(0);
    const auto info = typeInfo.GetTensorTypeAndShapeInfo();
    const auto shape = info.GetShape();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || shape.size() != 4 || shape[1] != 3)
        throw std::runtime_error("Character reader: expected an input of 1 x 3 x height x width");
    if (shape[2] > 0)
        d.inputHeight = static_cast<int>(shape[2]);
    if (shape[3] > 0)
        d.inputWidth = static_cast<int>(shape[3]);
}

PersianCharacterReader::~PersianCharacterReader() = default;

std::optional<PlateReading> PersianCharacterReader::read(const Image& plateCrop)
{
    return readAt(plateCrop, wholeOf(plateCrop)).reading;
}

PlateView PersianCharacterReader::readAt(const Image& surroundings, const RectF& box)
{
    const Image image = surroundings.crop(RectF{box.x - box.w * kSideLook, box.y - box.h * kHeightLook,
                                                box.w * (1.0 + 2.0 * kSideLook), box.h * (1.0 + 2.0 * kHeightLook)});
    if (image.empty())
        return {box, std::nullopt};

    Impl& d = *m_impl;
    const plate::Letterbox letterbox = plate::prepareDetectorInput(image, d.inputWidth, d.inputHeight, d.tensor);
    const std::array<std::int64_t, 4> shape{1, 3, d.inputHeight, d.inputWidth};
    const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const Ort::Value input = Ort::Value::CreateTensor<float>(memory, d.tensor.data(), d.tensor.size(),
                                                             shape.data(), shape.size());
    const char* inputNames[] = {d.inputName.c_str()};
    const char* outputNames[] = {d.outputName.c_str()};
    const auto outputs = d.session.Run(Ort::RunOptions{nullptr}, inputNames, &input, 1, outputNames, 1);

    const auto outputShape = outputs[0].GetTensorTypeAndShapeInfo().GetShape();
    if (outputShape.size() != 3 || outputShape[0] != 1)
        throw std::runtime_error("Character reader output is not batch x values x boxes");
    auto found = plate::decodeCharacters(outputs[0].GetTensorData<float>(), static_cast<std::size_t>(outputShape[1]),
                                         static_cast<std::size_t>(outputShape[2]), d.classes, letterbox, kCharacterScore);
    const double offsetX = image.originX - surroundings.originX;
    const double offsetY = image.originY - surroundings.originY;
    for (plate::FoundCharacter& c : found) {
        c.box.x += offsetX;
        c.box.y += offsetY;
    }
    found = plate::inPlateRow(std::move(found), box);
    if (found.empty())
        return {box, std::nullopt};

    PlateReading reading;
    reading.confidence = 1.0F;
    std::u32string text;
    for (const plate::FoundCharacter& c : found) {
        text.push_back(c.character);
        reading.characterConfidences.push_back(plate::characterConfidence(c.confidence));
        reading.confidence = std::min(reading.confidence, reading.characterConfidences.back());
    }
    reading.text = encodeUtf8(text);
    return {plate::aroundCharacters(found, box), std::move(reading)};
}

} // namespace vpr
