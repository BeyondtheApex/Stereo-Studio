#pragma once
#include "gpu/Device.hpp"
#include <initializer_list>
struct SDL_Window;
namespace studio {
struct XrHost;
struct Present;
namespace host {
// The host owns each SDL window until its presentation and deferred owners
// have retired. A display can also join a WSI-enabled device after startup.
struct WindowAdapter;
DeviceBootstrap bootstrap(std::span<Present* const> windows,XrHost* xr=nullptr);
inline DeviceBootstrap bootstrap(std::initializer_list<Present*> windows,XrHost* xr=nullptr){
    return bootstrap(std::span(windows),xr);
}
}
namespace gpu {
constexpr bool presentEnqueued(VkResult result)noexcept{
    return result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR||result==VK_ERROR_OUT_OF_DATE_KHR||
           result==VK_ERROR_SURFACE_LOST_KHR||result==VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT||
           result==VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT;
}
}
struct Present {
    Device& vk;
    SDL_Window* const window;
    VkSurfaceKHR surface{};
    VkSwapchainKHR swap{};
    VkSemaphore acquisition{}; // waiting for the frame owner to submit
    VkExtent2D size{};
    VkFormat format{};
    VkPresentModeKHR negotiatedMode{};
    uint64_t submissions{},presentations{},replacements{};
    std::vector<Image> images;
    std::vector<VkSemaphore> ready;
    uint32_t imageId{};
    bool dirty{},vsync{true},suspended{},surfaceLost{};
    Present(Device&,SDL_Window*);
    Present(const Present&)=delete;
    ~Present();
    // SDL pixel-size events are notifications. Negotiation always queries
    // the current drawable size and surface limits before creating a chain.
    void changed(int width,int height){candidate.reset();dirty=true;suspended=width<=0||height<=0;}
    void invalidateSurface(){candidate.reset();dirty=true;surfaceLost=true;}
    // Optional never waits for a timeline, a presentation page or an image.
    // Submission and vkQueuePresentKHR remain driver calls, not time-bounded.
    enum class Wait {Required,Optional};
    bool resize(Wait mode=Wait::Required);
    bool acquire(VkSemaphore wait,Wait mode=Wait::Required);
    void submitted(gpu::TimelinePoint point)noexcept{last=point;acquisition={};++submissions;}
    VkResult abandon()noexcept;
    void show();
    void clear();
private:
    friend struct host::WindowAdapter;
    std::optional<VkSwapchainCreateInfoKHR> candidate;
    VkResult pollRetirement()noexcept;
    bool acquireFrame(uint32_t,Wait);
    struct Retained;
    std::unique_ptr<Retained> retained;
    bool available(VkResult,const char* operation);
    std::optional<VkSwapchainCreateInfoKHR> configuration();
    void reopen();
    bool replace(const VkSwapchainCreateInfoKHR&);
    gpu::TimelinePoint last{};
    VkFence reserved{};
    VkResult finishFrames()noexcept;
    void retire();
};
} // namespace studio
