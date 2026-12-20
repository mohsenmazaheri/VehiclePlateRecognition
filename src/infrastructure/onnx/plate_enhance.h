#pragma once
// Greyscale image steps that some plate readers expect before reading: the same steps the reader was
// trained with, written without OpenCV so the project needs no extra library. Each step follows the
// OpenCV function named in its comment closely enough for the models, not bit for bit.
#include "domain/image.h"

#include <cstdint>
#include <vector>

namespace vpr::plate {

struct GrayImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> pixels;

    [[nodiscard]] std::uint8_t at(int x, int y) const { return pixels[static_cast<std::size_t>(y) * width + x]; }
};

// cv::cvtColor(RGB2GRAY).
[[nodiscard]] GrayImage toGray(const Image& image);
// cv::resize with INTER_CUBIC, for enlarging.
[[nodiscard]] GrayImage resizeCubic(const GrayImage& image, int width, int height);
// cv::resize with INTER_AREA: averages the covered source pixels when shrinking, bilinear when enlarging.
[[nodiscard]] GrayImage resizeArea(const GrayImage& image, int width, int height);
// cv::bilateralFilter: smooths noise and keeps the edges of the characters.
[[nodiscard]] GrayImage bilateralFilter(const GrayImage& image, int diameter, double sigmaColor, double sigmaSpace);
// cv::createCLAHE(clipLimit, tiles x tiles)->apply: local contrast for shadows and glare.
[[nodiscard]] GrayImage clahe(const GrayImage& image, double clipLimit, int tiles);
// cv::GaussianBlur(sigma) followed by cv::addWeighted(image, 1 + amount, blurred, -amount).
[[nodiscard]] GrayImage unsharpMask(const GrayImage& image, double sigma, double amount);

// The steps of the Platrix whole plate reader: enlarge short crops to 40 pixels, denoise, local
// contrast, sharpen, then shrink to the model input.
[[nodiscard]] GrayImage enhancePlate(const Image& plate, int width, int height);

} // namespace vpr::plate
