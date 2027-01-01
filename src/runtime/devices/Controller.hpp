#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <cstdint>

namespace studio {

enum class ControllerSide : std::uint8_t { Left, Right };
enum class HapticResult : std::uint8_t {
    Submitted, Stopped, Unavailable, Unfocused, Untracked, Invalid, Limited, Failed
};

// Device-independent grip-space sample. Position and orientation are already transformed
// into the engine's world. Unknown timestamps are zero. No OpenXR handles survive a sample.
struct ControllerReading {
    glm::vec3 position{};
    glm::quat orientation{1,0,0,0};
    bool focused{},poseValid{},tracked{},gripActive{},gripChanged{};
    float gripValue{};
    std::int64_t gripChangeNs{},predictedDisplayNs{}; // XrTime for XR, never steady_clock nanoseconds.
    double syncSeconds{};                           // Host observation clock, not sensor acquisition.
    std::uint64_t source{};                         // Change on device/owner, recenter or timeline seek.
};

struct ControllerSample : ControllerReading {
    ControllerSide side{ControllerSide::Right};
    bool grip{},pressed{},released{},armed{};
    std::uint64_t revision{},sequence{};
    bool cancelled{}; // Forced release, never a throw gesture or a physical button-up event.
};

// Own one per hand. Feed every reading in order, including a neutral reading on source loss.
// Only derived grip/pressed/released may drive an interaction. A held button on acquisition
// or recovery remains inhibited until a valid low sample has armed it.
class ControllerState {
    ControllerSample last_{};
public:
    explicit ControllerState(ControllerSide side=ControllerSide::Right) {last_.side=side;}
    const ControllerSample& sample() const noexcept {return last_;}

    ControllerSample update(ControllerReading input) noexcept {
        const auto& p=input.position;
        const float norm=glm::dot(input.orientation,input.orientation);
        input.poseValid=input.poseValid && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
                        std::isfinite(norm) && norm>1.e-8f;
        input.tracked=input.focused && input.poseValid && input.tracked;
        if(input.poseValid) input.orientation=glm::normalize(input.orientation);
        else {
            input.position={};
            input.orientation={1,0,0,0};
        }
        if(!std::isfinite(input.syncSeconds)) input.syncSeconds=0.;
        input.gripActive=input.focused && input.gripActive && input.gripValue>=0.f && input.gripValue<=1.f;
        if(!input.gripActive) {
            input.gripChanged=false;
            input.gripValue=0.f;
            input.gripChangeNs=0;
        }
        const bool boundary=input.source!=last_.source || input.tracked!=last_.tracked ||
                            input.gripActive!=last_.gripActive || input.focused!=last_.focused;
        ControllerSample result;
        static_cast<ControllerReading&>(result)=input;
        result.side=last_.side;
        result.sequence=last_.sequence+1;
        result.revision=last_.revision+boundary;
        if(input.tracked && input.gripActive) {
            result.armed=(!boundary && last_.armed) || input.gripValue<=.38f;
            result.grip=result.armed && input.gripValue>(last_.grip?.38f:.62f);
        }
        result.pressed=result.grip && !last_.grip;
        result.released=!result.grip && last_.grip;
        result.cancelled=result.released && boundary;
        last_=result;
        return result;
    }
};

} // namespace studio
