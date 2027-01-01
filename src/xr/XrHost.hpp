#pragma once
#include "gpu/Device.hpp"
#include "runtime/devices/Controller.hpp"
#include "runtime/Views.hpp"
#include <glm/gtc/quaternion.hpp>
#include <memory>
namespace studio {
struct XrHost {
    struct Impl;
    std::unique_ptr<Impl> impl;
private:
    std::unique_ptr<gpu::Backup<std::unique_ptr<Impl>>> retained;
    VkResult close()noexcept;
public:
    XrHost();
    ~XrHost();
    void init();
    void createVkInstance(VkInstanceCreateInfo&,VkInstance&);
    VkPhysicalDevice physicalDevice(VkInstance);
    void createVkDevice(VkPhysicalDevice,VkDeviceCreateInfo&,VkDevice&);
    void attach(Device&);
    void detach();
    bool begin(StereoView&);
    bool closing()const;
    bool running()const;
    ControllerSample controller(ControllerSide side)const;
    HapticResult pulse(ControllerSide side,float amplitude,float durationSeconds,float frequencyHz=0.f);
    HapticResult stopPulse(ControllerSide side);
    bool input(glm::vec3& position,bool& grip)const;
    bool input(glm::vec3& position,glm::quat& orientation,bool& grip)const;
    // The center of the first valid view pair maps to headAtZero in world metres.
    void setOrigin(glm::vec3 headAtZero,float yawRadians=0.f);
    std::uint64_t trackingRevision()const;
    std::int64_t predictedTimeNs()const;
    std::int64_t predictedPeriodNs()const;
    // Borrowed from begin until end. Queue work through this host's Device
    // before end. Outside submissions must have retired before release.
    Image& output();
    const StereoView& views()const;
    void submitted(gpu::TimelinePoint)noexcept;
    void end(bool drew);
    VkFormat format()const;
    VkExtent2D extent()const;
};
} // namespace studio
