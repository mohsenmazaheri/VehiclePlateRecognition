#pragma once
#include "domain/ports.h"

#include <filesystem>
#include <memory>

namespace vpr {

// Finds plates with a YOLOv9 model exported with its own box filtering (the "end2end" files).
// Throws std::runtime_error when the model cannot be loaded.
class YoloV9PlateDetector final : public IPlateDetector {
public:
    explicit YoloV9PlateDetector(const std::filesystem::path& modelPath, float scoreThreshold = 0.25F);
    ~YoloV9PlateDetector() override;
    [[nodiscard]] std::vector<Detection> detect(const Image& vehicleCrop) override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Reads a plate crop with a fixed slot model, one classifier per character position, in the format
// of fast-plate-ocr. A self trained model with another alphabet only needs its own config file.
// Throws std::runtime_error when the model or its config cannot be loaded.
class SlotPlateReader final : public IPlateReader {
public:
    SlotPlateReader(const std::filesystem::path& modelPath, const std::filesystem::path& configPath);
    ~SlotPlateReader() override;
    [[nodiscard]] std::optional<PlateReading> read(const Image& plateCrop) override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Reads a whole plate at once with a CRNN trained with CTC, such as the Platrix reader for Iranian
// plates: greyscale input of 1 x 1 x height x width, output of steps x (characters + blank). The
// labels file is a JSON array with one character per class. The crop is cleaned up the way the model
// was trained (see plate_enhance.h). Throws std::runtime_error when the model or labels cannot be used.
class CtcPlateReader final : public IPlateReader {
public:
    CtcPlateReader(const std::filesystem::path& modelPath, const std::filesystem::path& labelsPath);
    ~CtcPlateReader() override;
    [[nodiscard]] std::optional<PlateReading> read(const Image& plateCrop) override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Reads an Iranian plate by finding its characters one by one with a YOLOv8 model: input of
// 1 x 3 x height x width, output of 1 x (4 + classes) x boxes without box filtering. The classes file
// is a JSON array of names (see plate::parsePersianClassNames). It looks a little beyond the given box,
// so it sees a character that the box cuts, and returns the wider box.
// Throws std::runtime_error when the model or its classes cannot be used.
class PersianCharacterReader final : public IPlateReader {
public:
    PersianCharacterReader(const std::filesystem::path& modelPath, const std::filesystem::path& classesPath);
    ~PersianCharacterReader() override;
    [[nodiscard]] std::optional<PlateReading> read(const Image& plateCrop) override;
    [[nodiscard]] PlateView readAt(const Image& surroundings, const RectF& box) override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace vpr
