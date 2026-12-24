#pragma once
#include "types.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vpr {

// Stands for a character that could not be read surely. It keeps its position in the plate.
inline constexpr char32_t kUnknownCharacter = U'?';

// UTF-8 helpers. Plates mix ASCII digits and Persian letters, so voting works on code points.
[[nodiscard]] std::u32string decodeUtf8(std::string_view text);
[[nodiscard]] std::string encodeUtf8(std::u32string_view text);

class IPlateFormat {
public:
    virtual ~IPlateFormat() = default;
    [[nodiscard]] virtual std::string countryCode() const = 0;
    [[nodiscard]] virtual PlateKind kind() const { return PlateKind::Private; }
    [[nodiscard]] virtual std::size_t length() const = 0;
    // True when this character can stand in this place, counted from 0.
    [[nodiscard]] virtual bool accepts(std::size_t position, char32_t character) const = 0;
    [[nodiscard]] virtual bool matches(std::u32string_view canonical) const = 0;
    // True when the text has the length of the format, every known character fits its position, and
    // at least one character is kUnknownCharacter.
    [[nodiscard]] virtual bool matchesPartly(std::u32string_view canonical) const = 0;
    [[nodiscard]] virtual std::string display(std::u32string_view canonical) const = 0;
};

// Data driven format, so a new country needs a new definition and no change to the core (OCP).
// pattern: 'D' = digit, 'L' = one of letters. displayTemplate: '#' takes the next character.
class PatternPlateFormat final : public IPlateFormat {
public:
    PatternPlateFormat(std::string countryCode, std::string pattern, std::u32string letters,
                       std::string displayTemplate, PlateKind kind = PlateKind::Private);

    [[nodiscard]] std::string countryCode() const override { return m_country; }
    [[nodiscard]] PlateKind kind() const override { return m_kind; }
    [[nodiscard]] std::size_t length() const override { return m_pattern.size(); }
    [[nodiscard]] bool accepts(std::size_t position, char32_t character) const override;
    [[nodiscard]] bool matches(std::u32string_view canonical) const override;
    [[nodiscard]] bool matchesPartly(std::u32string_view canonical) const override;
    [[nodiscard]] std::string display(std::u32string_view canonical) const override;

private:
    [[nodiscard]] bool fits(std::u32string_view canonical, bool allowUnknown) const;

    std::string m_country;
    std::string m_pattern;
    std::u32string m_letters;
    std::string m_template;
    PlateKind m_kind;
};

struct PlateMatch {
    std::string countryCode;
    std::string canonical;
    std::string display;
    PlateKind kind = PlateKind::Undetermined;
};

class PlateFormatRegistry {
public:
    void add(std::shared_ptr<const IPlateFormat> format);
    [[nodiscard]] const std::vector<std::shared_ptr<const IPlateFormat>>& formats() const { return m_formats; }
    [[nodiscard]] std::optional<PlateMatch> classify(std::string_view rawText) const;
    // For a text with unknown characters: the first format it fits partly. The kind is only given when
    // every format it fits agrees on it, because the unknown character may be the one that tells.
    [[nodiscard]] std::optional<PlateMatch> classifyPartly(std::string_view rawText) const;
    [[nodiscard]] static std::u32string normalize(std::string_view rawText);

private:
    std::vector<std::shared_ptr<const IPlateFormat>> m_formats;
};

// Plates of the two target countries: private ones, and the public and taxi plates of Iran.
[[nodiscard]] std::shared_ptr<const IPlateFormat> armeniaPrivateFormat();
[[nodiscard]] std::shared_ptr<const IPlateFormat> armeniaPrivateThreeDigitFormat();
[[nodiscard]] std::shared_ptr<const IPlateFormat> iranPrivateFormat();
[[nodiscard]] std::shared_ptr<const IPlateFormat> iranPublicFormat();
[[nodiscard]] std::shared_ptr<const IPlateFormat> iranTaxiFormat();
[[nodiscard]] PlateFormatRegistry armeniaPlateFormats();
[[nodiscard]] PlateFormatRegistry iranPlateFormats();
[[nodiscard]] PlateFormatRegistry defaultPlateFormats();  // both countries

} // namespace vpr
