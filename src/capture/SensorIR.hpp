#pragma once

#include "Sensor.hpp"
#include "contracts/generated/Outputs.hpp"
#include <stdexcept>
#include <string>

namespace studio {

// Capture itself remains independent of codecs. Stage the entire replacement
// before changing sensor state or the noise seed of the existing output.
inline void applySensorIR(const wire::SensorInput& node,CaptureOutputs& output){
    CaptureSensor selected{};
    if(node.response)selected.response=*node.response;
    auto parameter=[](double value,double minimum,const char* name){
        // Check the original double before tiny positive values become the
        // sentinel zero when narrowed to the device's float representation.
        if(value!=0&&value<minimum)throw std::invalid_argument(std::string("sequence.sensor.")+name+" out of range");
        return static_cast<float>(value);
    };
    if(node.fullWellElectrons)selected.fullWellElectrons=parameter(*node.fullWellElectrons,1.,"fullWellElectrons");
    if(node.shotNoise)selected.shotNoise=*node.shotNoise;
    if(node.iso)selected.iso=*node.iso;
    if(node.exposureSeconds)selected.exposureSeconds=*node.exposureSeconds;
    if(node.fNumber)selected.fNumber=parameter(*node.fNumber,.1,"fNumber");
    if(node.focalLengthMm)selected.focalLengthMm=parameter(*node.focalLengthMm,.1,"focalLengthMm");
    if(const auto issue=photo::sensorIssue(selected);!issue.empty())
        throw std::invalid_argument("sequence.sensor."+std::string(issue));
    output.sensor=selected;
    if(node.seed)output.seed=*node.seed;
}
} // namespace studio
