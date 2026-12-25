#pragma once
#include "domain/ports.h"

#include <filesystem>
#include <memory>

namespace vpr {

// Type and colour of a vehicle with vehicle-attributes-recognition-barrier-0042 of the Intel Open Model
// Zoo (Apache-2.0), in its ONNX version. It was trained on vehicles seen from the front, as at a barrier.
class VehicleAttributesClassifier final : public IVehicleClassifier {
public:
    // Throws std::runtime_error when the model is missing or is another one.
    explicit VehicleAttributesClassifier(const std::filesystem::path& modelPath);
    ~VehicleAttributesClassifier() override;

    [[nodiscard]] VehicleLook classify(const Image& vehicle, double colourStrength) override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace vpr
