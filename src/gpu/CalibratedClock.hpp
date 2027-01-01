#pragma once
#include <vulkan/vulkan.h>
#include <cstring>
#include <span>

namespace studio {
// Timestamp writes from distinct submissions only share a device-wide
// domain when one of these extensions is actually enabled.
struct Calibration {
    uint64_t ticks{},host{},hz{},deviation{},startNs{},endNs{};
};
enum class CalibratedClock { None, KHR, EXT };
constexpr const char* calibratedClockExtension(CalibratedClock clock)noexcept{
    switch(clock){
    case CalibratedClock::KHR:return VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
    case CalibratedClock::EXT:return VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
    case CalibratedClock::None:return nullptr;
    }
    return nullptr;
}
inline CalibratedClock chooseCalibratedClock(std::span<const VkExtensionProperties> available)noexcept{
    auto best=CalibratedClock::None;
    for(const auto& property:available){
        if(!std::strcmp(property.extensionName,calibratedClockExtension(CalibratedClock::KHR)))return CalibratedClock::KHR;
        if(!std::strcmp(property.extensionName,calibratedClockExtension(CalibratedClock::EXT)))best=CalibratedClock::EXT;
    }
    return best;
}
} // namespace studio
