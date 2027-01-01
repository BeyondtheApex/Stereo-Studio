#pragma once
#include "Window.hpp"
#include "contracts/generated/Outputs.hpp"
#include <memory>
#include <optional>
#include <string>
#include <span>
#include <vector>
namespace studio {
struct SceneRenderer;
namespace host {
// Match policy to logical target names before calling SDL, Vulkan, or a
// projection runtime. Device checks run later against actual capabilities.
void validateSurfaces(const wire::HostSurfaces&,const wire::OutputPlan*);

struct InputWindow {
    Present* display{};
    uint32_t id{};
    bool optional{},input{},closing{};
};

// SDL windows outlive both the presentation objects and the Vulkan device.
// No SDL window or service pointer is retained by a scene or simulation.
class Desktop final {
    std::vector<SDL_Window*> handles;
    bool initialized{};
    std::optional<std::string> previousQuitHint;
public:
    Desktop()=default;
    Desktop(const Desktop&)=delete;
    ~Desktop();
    void open(std::span<const wire::HostWindow>,bool visible);
    SDL_Window* at(size_t index)const{return handles.at(index);}
    void close(size_t index)noexcept;
};

class Displays final {
    Desktop& desktop;
    std::span<const wire::HostWindow> requests;
    std::vector<std::unique_ptr<Present>> outputs;
    std::vector<InputWindow> inputs;
    bool report{};
    void describe(uint32_t index,bool closing)const;
public:
    Displays(Desktop&,Device&,std::span<const wire::HostWindow>,bool report);
    DeviceBootstrap bootstrap(XrHost*)const;
    void attach(SceneRenderer&,XrHost*,std::string_view projectionName);
    std::span<InputWindow> events()noexcept{return inputs;}
    std::span<const wire::HostWindow> configuration()const{return requests;}
    // Returns true while any closing window still has outstanding work.
    bool retire(SceneRenderer&);
    void summarize()const;
};
} // namespace host
} // namespace studio
