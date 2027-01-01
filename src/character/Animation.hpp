#pragma once
#include "Character.hpp"
#include <nlohmann/json.hpp>
#include <optional>
#include <string_view>
#include <functional>

namespace studio {
namespace wire { struct SkeletonInput; }
namespace rig { struct Binding; }
namespace assets { class WatchList; }

// Compiled skeletal motion. Resolution, validation and hierarchy expansion
// happen once per successful hot reload. update() contains no script callbacks.
class Animation final {
public:
    static std::optional<std::string> asset(const wire::SkeletonInput*);
    static CharacterImportOptions importOptions(const wire::SkeletonInput*);
    static nlohmann::json inspect(const Character& character);
    // Mesh-space origin of an imported joint, in the order used by Skin.
    struct SkinSlot { std::string_view name; glm::vec3 pivot; };
    static SkinSlot skinSlot(const Character&,size_t index);
    using Resolve=std::function<std::filesystem::path(const std::filesystem::path&)>;
    static nlohmann::json inspectMotion(const std::filesystem::path& source);
    void compile(const wire::SkeletonInput*,double duration,const Character&,const Resolve&);
    // Reuse the compiled channels for another pose of this exact asset.
    // The new actor receives fresh sampler state without re-reading sources.
    [[nodiscard]] Animation bind(const Character& actor) const;
    void update(Character& character,const CharacterPose& pose) const;
    bool hasFingerTrack(bool left,size_t digit) const;
    nlohmann::json motionReport() const;
    void dependencies(assets::WatchList&) const;
    bool active() const noexcept { return bool(binding_); }
private:
    std::shared_ptr<const rig::Binding> binding_;
    // A score containing only unavailable optional channels has no binding.
    std::vector<std::string> missingExpressions_;
};
} // namespace studio
