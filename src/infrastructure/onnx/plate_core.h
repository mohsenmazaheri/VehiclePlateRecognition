#pragma once
// Input and output handling of the plate models. No model runtime here, so it can be tested with
// hand made tensors.
#include "domain/types.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vpr::plate {

struct Letterbox {
    double scale = 1.0;
    int padX = 0;
    int padY = 0;
};

// Fills `tensor` with 3 x height x width floats: RGB, 0 to 1, centred and padded with grey 114.
Letterbox prepareDetectorInput(const Image& image, int inputWidth, int inputHeight, std::vector<float>& tensor);

// `rows` holds count x 7 floats: batch index, x1, y1, x2, y2, class, score, in model input pixels.
// Boxes come back in image coordinates.
[[nodiscard]] std::vector<Detection> decodeDetections(const float* rows, std::size_t count, std::size_t columns,
                                                      const Letterbox& letterbox, int imageWidth, int imageHeight,
                                                      float scoreThreshold);

struct ReaderConfig {
    std::u32string alphabet;
    char32_t padChar = U'_';
    int plateSlots = 0;
    int inputWidth = 0;
    int inputHeight = 0;
    int channels = 3;  // 3 for RGB, 1 for greyscale: taken from the model, not from the config
};

// Reads the plate config published with a reader model. Throws std::runtime_error if a value is missing.
[[nodiscard]] ReaderConfig parseReaderConfig(std::string_view yaml);

// Fills `tensor` with height x width x channels bytes, RGB or greyscale. The plate is stretched to the input size.
void prepareReaderInput(const Image& plate, const ReaderConfig& config, std::vector<std::uint8_t>& tensor);

// `probabilities` holds slots x alphabet floats. Trailing padding is removed. The confidence is the
// lowest score of a kept character, because one unsure character makes the whole plate unsure.
[[nodiscard]] std::optional<PlateReading> decodeText(const float* probabilities, std::size_t values,
                                                     const ReaderConfig& config);

// Reads the character list of a whole plate reader: a JSON array of strings, one character each,
// index i being class i. Throws std::runtime_error if it is not such an array.
[[nodiscard]] std::u32string parseLabelList(std::string_view json);

// `logits` holds steps x classes raw scores of a reader trained with CTC, the last class being the
// blank. Takes the best class of each step, joins repeats and drops blanks. The confidence is the
// lowest probability of a kept character, as in decodeText.
[[nodiscard]] std::optional<PlateReading> decodeCtc(const float* logits, std::size_t steps, std::size_t classes,
                                                    std::u32string_view labels);

// One character found on its own, with its place in the image the model was given.
struct FoundCharacter {
    char32_t character = 0;
    float confidence = 0.0F;
    RectF box;
};

// Reads the class names of a model that finds the characters of an Iranian plate one by one: a JSON
// array of names such as "3", "be" or "sin". Classes that are not a character of the plate, such as
// "plate", become 0. Throws std::runtime_error if it is not such an array or holds no digits.
[[nodiscard]] std::u32string parsePersianClassNames(std::string_view json);

// `output` holds (4 + classes) x count floats: centre x, centre y, width and height in model input
// pixels, then one score per class. Keeps the best class of each box and drops weaker boxes on the same
// spot. The characters come back from left to right, in image coordinates.
[[nodiscard]] std::vector<FoundCharacter> decodeCharacters(const float* output, std::size_t rows, std::size_t count,
                                                           std::u32string_view classes, const Letterbox& letterbox,
                                                           float scoreThreshold);

// Keeps the characters that stand in one row with `plateBox`: other text near the plate, such as a
// sticker, is left out.
[[nodiscard]] std::vector<FoundCharacter> inPlateRow(std::vector<FoundCharacter> characters, const RectF& plateBox);

// `plateBox` made wide enough for the characters that a tight or shifted box cuts.
[[nodiscard]] RectF aroundCharacters(const std::vector<FoundCharacter>& characters, const RectF& plateBox);

// Turns the score of a character finder into the chance that the character is right. Such a score also
// measures how well the box fits and stays near 0.75 for a perfect character, so it cannot be compared
// with the confidence of the other readers as it is.
[[nodiscard]] float characterConfidence(float detectionScore);

} // namespace vpr::plate
