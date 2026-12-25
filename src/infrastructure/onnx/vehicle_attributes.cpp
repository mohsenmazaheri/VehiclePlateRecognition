#include "vehicle_attributes.h"

#include "attributes_core.h"
#include "onnx_session.h"

#include <array>
#include <stdexcept>
#include <string>
#include <vector>

namespace vpr {

namespace {
constexpr double kAboveBody = 0.3;  // roof and windscreen, which mirror the sky
} // namespace

struct VehicleAttributesClassifier::Impl {
    Ort::Session session{nullptr};
    std::string inputName;
    std::string typeName;
    std::string colourName;
    std::vector<float> tensor;

    // Types first, then colours.
    std::vector<Ort::Value> run()
    {
        const std::array<std::int64_t, 4> shape{1, attributes::kInputSize, attributes::kInputSize, 3};
        const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const Ort::Value input = Ort::Value::CreateTensor<float>(memory, tensor.data(), tensor.size(), shape.data(),
                                                                 shape.size());
        const char* inputNames[] = {inputName.c_str()};
        const char* outputNames[] = {typeName.c_str(), colourName.c_str()};
        auto outputs = session.Run(Ort::RunOptions{nullptr}, inputNames, &input, 1, outputNames, 2);
        if (outputs[0].GetTensorTypeAndShapeInfo().GetElementCount() != attributes::kTypes
            || outputs[1].GetTensorTypeAndShapeInfo().GetElementCount() != kVehicleColours)
            throw std::runtime_error("Vehicle attributes model gives an unexpected output");
        return outputs;
    }
};

VehicleAttributesClassifier::VehicleAttributesClassifier(const std::filesystem::path& modelPath)
    : m_impl(std::make_unique<Impl>())
{
    Impl& d = *m_impl;
    d.session = onnx::openSession(modelPath);
    Ort::AllocatorWithDefaultOptions allocator;
    d.inputName = d.session.GetInputNameAllocated(0, allocator).get();
    const auto shape = d.session.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
    if (shape.size() != 4 || shape[1] != attributes::kInputSize || shape[2] != attributes::kInputSize || shape[3] != 3)
        throw std::runtime_error("Vehicle attributes model: expected an input of batch x 72 x 72 x 3");
    if (d.session.GetOutputCount() != 2)
        throw std::runtime_error("Vehicle attributes model: expected two outputs, type and colour");
    d.typeName = d.session.GetOutputNameAllocated(0, allocator).get();
    d.colourName = d.session.GetOutputNameAllocated(1, allocator).get();
}

VehicleAttributesClassifier::~VehicleAttributesClassifier() = default;

VehicleLook VehicleAttributesClassifier::classify(const Image& vehicle, double colourStrength)
{
    if (vehicle.empty())
        return {};
    Impl& d = *m_impl;
    const double saturation = attributes::saturationFor(colourStrength);
    attributes::prepareInput(vehicle, 0.0, saturation, d.tensor);
    const auto whole = d.run();
    attributes::prepareInput(vehicle, kAboveBody, saturation, d.tensor);
    const auto lower = d.run();
    return attributes::decode(whole[0].GetTensorData<float>(), whole[1].GetTensorData<float>(),
                              lower[1].GetTensorData<float>(), colourStrength);
}

} // namespace vpr
