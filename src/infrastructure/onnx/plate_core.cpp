#include "plate_core.h"

#include "domain/plate_format.h"
#include "resize.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <map>
#include <stdexcept>

namespace vpr::plate {

namespace {

// Class names of the characters of Iranian plates, as published models spell them.
const std::map<std::string, char32_t, std::less<>> kPersianNames = {
    {"alef", U'ا'}, {"be", U'ب'}, {"pe", U'پ'}, {"te", U'ت'}, {"se", U'ث'}, {"jim", U'ج'}, {"dal", U'د'},
    {"ze", U'ز'}, {"sin", U'س'}, {"shin", U'ش'}, {"sad", U'ص'}, {"ta", U'ط'}, {"za", U'ظ'}, {"ein", U'ع'},
    {"fe", U'ف'}, {"ghaf", U'ق'}, {"kaf", U'ک'}, {"gaf", U'گ'}, {"lam", U'ل'}, {"mim", U'م'}, {"noon", U'ن'},
    {"vav", U'و'}, {"he", U'ه'}, {"ye", U'ی'}, {"taxi", U'ت'}, {"disabled", U'ژ'}, {"police", U'پ'}};

constexpr float kWideningScore = 0.4F;  // a weaker find must not widen the plate box
constexpr double kSameSpot = 0.45;  // share of the smaller box that two boxes of one character cover together

constexpr int kPadding = 114;
constexpr std::size_t kColumns = 7;

std::string_view trimmed(std::string_view text)
{
    const auto first = text.find_first_not_of(" \t\r");
    if (first == std::string_view::npos)
        return {};
    const auto last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}

std::string_view unquoted(std::string_view text)
{
    if (text.size() >= 2 && (text.front() == '\'' || text.front() == '"') && text.back() == text.front())
        return text.substr(1, text.size() - 2);
    return text;
}

} // namespace

Letterbox prepareDetectorInput(const Image& image, int inputWidth, int inputHeight, std::vector<float>& tensor)
{
    if (image.empty())
        throw std::invalid_argument("prepareDetectorInput: empty image");

    const double scale = std::min(static_cast<double>(inputWidth) / image.width,
                                  static_cast<double>(inputHeight) / image.height);
    const int width = std::clamp(static_cast<int>(std::lround(image.width * scale)), 1, inputWidth);
    const int height = std::clamp(static_cast<int>(std::lround(image.height * scale)), 1, inputHeight);
    const int padX = (inputWidth - width) / 2;
    const int padY = (inputHeight - height) / 2;

    std::vector<std::uint8_t> resized(static_cast<std::size_t>(width) * height * 3);
    onnx::resizeRgb(image, width, height, resized.data());

    const auto planeSize = static_cast<std::size_t>(inputWidth) * inputHeight;
    tensor.assign(planeSize * 3, kPadding / 255.0F);
    for (int y = 0; y < height; ++y) {
        const std::size_t target = static_cast<std::size_t>(y + padY) * inputWidth + padX;
        const std::uint8_t* source = resized.data() + static_cast<std::size_t>(y) * width * 3;
        for (int x = 0; x < width; ++x, source += 3) {
            for (std::size_t c = 0; c < 3; ++c)
                tensor[c * planeSize + target + static_cast<std::size_t>(x)] = source[c] / 255.0F;
        }
    }
    return {scale, padX, padY};
}

std::vector<Detection> decodeDetections(const float* rows, std::size_t count, std::size_t columns,
                                        const Letterbox& letterbox, int imageWidth, int imageHeight,
                                        float scoreThreshold)
{
    if (count > 0 && columns != kColumns)
        throw std::runtime_error("Plate detector output must have 7 columns");

    const auto toImage = [&letterbox](float value, int pad, int limit) {
        return std::clamp((value - pad) / letterbox.scale, 0.0, static_cast<double>(limit));
    };

    std::vector<Detection> detections;
    for (std::size_t i = 0; i < count; ++i) {
        const float* row = rows + i * kColumns;
        const float score = row[6];
        if (score < scoreThreshold)
            continue;
        const double left = toImage(row[1], letterbox.padX, imageWidth);
        const double top = toImage(row[2], letterbox.padY, imageHeight);
        const double right = toImage(row[3], letterbox.padX, imageWidth);
        const double bottom = toImage(row[4], letterbox.padY, imageHeight);
        if (right > left && bottom > top)
            detections.push_back({RectF{left, top, right - left, bottom - top}, score});
    }
    return detections;
}

ReaderConfig parseReaderConfig(std::string_view yaml)
{
    std::map<std::string, std::string, std::less<>> values;
    while (!yaml.empty()) {
        const auto end = yaml.find('\n');
        const std::string_view line = yaml.substr(0, end);
        yaml = end == std::string_view::npos ? std::string_view{} : yaml.substr(end + 1);
        const auto colon = line.find(':');
        if (colon == std::string_view::npos || line.empty() || line.front() == '#' || line.front() == ' ')
            continue;
        values.emplace(std::string(trimmed(line.substr(0, colon))),
                       std::string(unquoted(trimmed(line.substr(colon + 1)))));
    }

    const auto text = [&values](const char* key) -> const std::string& {
        const auto it = values.find(key);
        if (it == values.end() || it->second.empty())
            throw std::runtime_error(std::string("Plate config has no ") + key);
        return it->second;
    };
    const auto number = [&text](const char* key) {
        const int parsed = std::atoi(text(key).c_str());
        if (parsed <= 0)
            throw std::runtime_error(std::string("Plate config has a bad ") + key);
        return parsed;
    };

    ReaderConfig config;
    config.alphabet = decodeUtf8(text("alphabet"));
    const std::u32string pad = decodeUtf8(text("pad_char"));
    if (pad.size() != 1 || config.alphabet.find(pad[0]) == std::u32string::npos)
        throw std::runtime_error("Plate config pad_char must be one character of the alphabet");
    config.padChar = pad[0];
    config.plateSlots = number("max_plate_slots");
    config.inputWidth = number("img_width");
    config.inputHeight = number("img_height");
    return config;
}

void prepareReaderInput(const Image& plate, const ReaderConfig& config, std::vector<std::uint8_t>& tensor)
{
    const std::size_t pixels = static_cast<std::size_t>(config.inputWidth) * config.inputHeight;
    tensor.resize(pixels * 3);
    onnx::resizeRgb(plate, config.inputWidth, config.inputHeight, tensor.data());
    if (config.channels == 1) {
        for (std::size_t i = 0; i < pixels; ++i) {
            const std::uint8_t* rgb = tensor.data() + i * 3;
            tensor[i] = static_cast<std::uint8_t>(0.299F * rgb[0] + 0.587F * rgb[1] + 0.114F * rgb[2] + 0.5F);
        }
        tensor.resize(pixels);
    }
}

std::optional<PlateReading> decodeText(const float* probabilities, std::size_t values, const ReaderConfig& config)
{
    const std::size_t letters = config.alphabet.size();
    if (values != static_cast<std::size_t>(config.plateSlots) * letters)
        throw std::runtime_error("Plate reader output does not match its config");

    std::u32string text;
    std::vector<float> scores;
    for (int slot = 0; slot < config.plateSlots; ++slot) {
        const float* row = probabilities + static_cast<std::size_t>(slot) * letters;
        const auto best = std::max_element(row, row + letters);
        text.push_back(config.alphabet[static_cast<std::size_t>(best - row)]);
        scores.push_back(*best);
    }
    while (!text.empty() && text.back() == config.padChar) {
        text.pop_back();
        scores.pop_back();
    }
    if (text.empty())
        return std::nullopt;
    const float lowest = *std::min_element(scores.begin(), scores.end());
    return PlateReading{encodeUtf8(text), lowest, std::move(scores)};
}

std::u32string parseLabelList(std::string_view json)
{
    const auto fail = [] { throw std::runtime_error("Plate labels: expected a JSON array of one character strings"); };
    std::u32string labels;
    std::size_t i = 0;
    const auto skipSpace = [&] {
        while (i < json.size() && (json[i] == ' ' || json[i] == '\n' || json[i] == '\r' || json[i] == '\t'))
            ++i;
    };
    skipSpace();
    if (i < json.size() && json.compare(i, 3, "\xEF\xBB\xBF") == 0)  // byte order mark
        i += 3;
    skipSpace();
    if (i >= json.size() || json[i++] != '[')
        fail();
    skipSpace();
    if (i < json.size() && json[i] == ']')
        fail();
    while (true) {
        skipSpace();
        if (i >= json.size() || json[i++] != '"')
            fail();
        std::string item;
        while (i < json.size() && json[i] != '"') {
            if (json[i] == '\\') {
                if (++i >= json.size())
                    fail();
                const char e = json[i++];
                if (e == 'u') {
                    if (i + 4 > json.size())
                        fail();
                    const auto code = static_cast<char32_t>(std::stoul(std::string(json.substr(i, 4)), nullptr, 16));
                    i += 4;
                    item += encodeUtf8(std::u32string(1, code));
                } else {
                    item.push_back(e);
                }
            } else {
                item.push_back(json[i++]);
            }
        }
        if (i >= json.size())
            fail();
        ++i;  // closing quote
        const std::u32string character = decodeUtf8(item);
        if (character.size() != 1)
            fail();
        labels += character;
        skipSpace();
        if (i < json.size() && json[i] == ',') {
            ++i;
            continue;
        }
        if (i < json.size() && json[i] == ']')
            return labels;
        fail();
    }
}

std::optional<PlateReading> decodeCtc(const float* logits, std::size_t steps, std::size_t classes,
                                      std::u32string_view labels)
{
    if (classes != labels.size() + 1)
        throw std::runtime_error("Plate reader output does not match its labels");
    const std::size_t blank = classes - 1;

    std::u32string text;
    std::vector<float> scores;
    std::size_t previous = blank;
    for (std::size_t step = 0; step < steps; ++step) {
        const float* row = logits + step * classes;
        const auto best = static_cast<std::size_t>(std::max_element(row, row + classes) - row);
        if (best != blank && best != previous) {
            double total = 0.0;
            for (std::size_t c = 0; c < classes; ++c)
                total += std::exp(static_cast<double>(row[c]) - row[best]);
            text.push_back(labels[best]);
            scores.push_back(static_cast<float>(1.0 / total));
        }
        previous = best;
    }
    if (text.empty())
        return std::nullopt;
    const float lowest = *std::min_element(scores.begin(), scores.end());
    return PlateReading{encodeUtf8(text), lowest, std::move(scores)};
}

std::u32string parsePersianClassNames(std::string_view json)
{
    const auto fail = [] { throw std::runtime_error("Plate classes: expected a JSON array of names"); };
    json = trimmed(json);
    const auto open = json.find('[');
    const auto close = json.rfind(']');
    if (open == std::string_view::npos || close == std::string_view::npos || close < open)
        fail();
    std::u32string classes;
    int digits = 0;
    std::size_t at = open + 1;
    while (true) {
        const auto first = json.find('"', at);
        if (first == std::string_view::npos || first > close)
            break;
        const auto last = json.find('"', first + 1);
        if (last == std::string_view::npos)
            fail();
        const std::string_view name = json.substr(first + 1, last - first - 1);
        at = last + 1;
        if (name.size() == 1 && name[0] >= '0' && name[0] <= '9') {
            classes.push_back(static_cast<char32_t>(name[0]));
            ++digits;
        } else {
            const auto it = kPersianNames.find(name);
            classes.push_back(it == kPersianNames.end() ? U'\0' : it->second);
        }
    }
    if (digits != 10)
        fail();
    return classes;
}

std::vector<FoundCharacter> decodeCharacters(const float* output, std::size_t rows, std::size_t count,
                                             std::u32string_view classes, const Letterbox& letterbox,
                                             float scoreThreshold)
{
    if (rows != classes.size() + 4)
        throw std::runtime_error("Character model output does not match its class names");

    std::vector<FoundCharacter> found;
    for (std::size_t i = 0; i < count; ++i) {
        std::size_t best = 0;
        float score = -1.0F;
        for (std::size_t c = 0; c < classes.size(); ++c) {
            const float value = output[(4 + c) * count + i];
            if (classes[c] != 0 && value > score) {
                score = value;
                best = c;
            }
        }
        if (score < scoreThreshold)
            continue;
        const double w = output[2 * count + i] / letterbox.scale;
        const double h = output[3 * count + i] / letterbox.scale;
        const double x = (output[i] - letterbox.padX) / letterbox.scale - w / 2.0;
        const double y = (output[count + i] - letterbox.padY) / letterbox.scale - h / 2.0;
        found.push_back({classes[best], score, RectF{x, y, w, h}});
    }
    std::sort(found.begin(), found.end(),
              [](const FoundCharacter& a, const FoundCharacter& b) { return a.confidence > b.confidence; });

    std::vector<FoundCharacter> kept;
    for (const FoundCharacter& candidate : found) {
        const bool taken = std::any_of(kept.begin(), kept.end(), [&candidate](const FoundCharacter& other) {
            const RectF& a = candidate.box;
            const RectF& b = other.box;
            const double w = std::min(a.x + a.w, b.x + b.w) - std::max(a.x, b.x);
            const double h = std::min(a.y + a.h, b.y + b.h) - std::max(a.y, b.y);
            return w > 0.0 && h > 0.0 && w * h > kSameSpot * std::min(a.area(), b.area());
        });
        if (!taken)
            kept.push_back(candidate);
    }
    std::sort(kept.begin(), kept.end(),
              [](const FoundCharacter& a, const FoundCharacter& b) { return a.box.centre().x < b.box.centre().x; });
    return kept;
}

std::vector<FoundCharacter> inPlateRow(std::vector<FoundCharacter> characters, const RectF& plateBox)
{
    // A plate can be cut at its ends, so a character may stand outside the box, but not far from it.
    const double reach = plateBox.h * 1.2;
    std::erase_if(characters, [&](const FoundCharacter& c) {
        const PointF centre = c.box.centre();
        return centre.y < plateBox.y || centre.y > plateBox.y + plateBox.h || centre.x < plateBox.x - reach
               || centre.x > plateBox.x + plateBox.w + reach || c.box.h > plateBox.h * 1.4 || c.box.h < plateBox.h * 0.2;
    });
    return characters;
}

RectF aroundCharacters(const std::vector<FoundCharacter>& characters, const RectF& plateBox)
{
    double left = plateBox.x;
    double right = plateBox.x + plateBox.w;
    for (const FoundCharacter& c : characters) {
        if (c.confidence < kWideningScore)
            continue;
        const double space = c.box.w * 0.3;
        left = std::min(left, c.box.x - space);
        right = std::max(right, c.box.x + c.box.w + space);
    }
    return {left, plateBox.y, right - left, plateBox.h};
}

float characterConfidence(float detectionScore)
{
    // Straight lines between points (score, share of right characters).
    constexpr std::pair<float, float> kPoints[] = {{0.0F, 0.0F}, {0.25F, 0.40F}, {0.45F, 0.75F}, {0.60F, 0.93F}, {0.75F, 0.98F}, {1.0F, 0.99F}};
    for (std::size_t i = 1; i < std::size(kPoints); ++i) {
        const auto [x0, y0] = kPoints[i - 1];
        const auto [x1, y1] = kPoints[i];
        if (detectionScore <= x1)
            return y0 + (std::max(detectionScore, x0) - x0) / (x1 - x0) * (y1 - y0);
    }
    return kPoints[std::size(kPoints) - 1].second;
}

} // namespace vpr::plate
