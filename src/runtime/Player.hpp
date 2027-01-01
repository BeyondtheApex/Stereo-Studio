#pragma once
#include <filesystem>
#include <chrono>
#include <span>
#include <string_view>

namespace studio {
namespace host {class RenderBinding;}
namespace wire {struct HostSurfaces;struct LaunchEvents;}
class PhysicsProvider;
// Structured hosts tag each argv token once. An untagged CLI keeps its
// original parsing rules, including how values that resemble flags are read.
enum class Argument {Value,Project,CommandLine};
// Environment capabilities are supplied by the native host, before loading
// the authored runtime. No extra production command line switches.
struct PlayerHost {
    bool visible=true;
    bool allowPeer=true;
    std::span<const std::filesystem::path> modules{};
    std::span<const Argument> arguments{};
    const wire::HostSurfaces* surfaces{};
    std::chrono::steady_clock::time_point entry{};
    // Trusted cold binding. The default remains the configured provider.
    const PhysicsProvider* solver{};
    const wire::LaunchEvents* events{};
    const host::RenderBinding* rendererSources{};
    // Only a prepared request pins the optional journal read by the player.
    std::string_view commandReplaySha256{};
};
// Run the same argument and document admission as run(), without creating
// a window or device, activating native systems, or starting a frame.
void checkLaunch(int argc,char** argv,PlayerHost host);
int run(int argc,char** argv,PlayerHost host);
} // namespace studio
