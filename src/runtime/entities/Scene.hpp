#pragma once
#include "Handle.hpp"
#include "assets/Inputs.hpp"
#include "character/Character.hpp"
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>

namespace studio {
struct World;
namespace entities {
class Registry;

// Scene components bridge authored identities to private, dense backend lanes.
// Handles and leases can survive a frame. Lane numbers are local to one layout.
struct BodyBinding {
    enum class Source:std::uint8_t {Configured,Prop,Hand};
    Source source{};
    std::uint32_t id{},config=UINT32_MAX,pose{},drive=UINT32_MAX;
};
struct DrawBinding {
    std::uint32_t instance{},pose{};
    bool relative{};
};
struct ActorBinding { std::uint32_t slot{},source{}; };

struct Model {
    using Revision=assets::FileState;
    std::filesystem::path path;
    CharacterImportOptions options;
    Revision mesh;
    std::optional<Revision> expressions;
    bool operator==(const Model&) const=default;
    static Model describe(const std::filesystem::path&,CharacterImportOptions);
};

class Scene final {
    struct Data;
    std::unique_ptr<Data> data;
    friend struct Candidate;
    // Only a completed CPU candidate can hand over its registry. The
    // producer no longer accesses it after transfer and before publication.
    void handover(std::thread::id owner);
    void attach(Handle,Character::Imported);
    Handle addActor(std::string_view,std::uint32_t,std::shared_ptr<const Model>);
public:
    explicit Scene(std::shared_ptr<const World> layout);
    ~Scene();
    Scene(const Scene&)=delete;
    Scene& operator=(const Scene&)=delete;

    // Only the owner changes the registry and emits a new set of bindings.
    // Frame sampling and recording use the compiled arrays, never this index.
    Registry& registry();
    const Registry& registry() const;
    void reset();
    std::uint64_t world() const;
    bool alive(Handle) const;

    Handle stage() const;
    const World& layout() const;
    Handle object(std::string_view name) const;
    Handle physical(std::uint32_t solverId) const;
    Handle poseOwner(std::uint32_t slot) const;
    std::optional<BodyBinding> body(Handle) const;
    std::optional<DrawBinding> draw(Handle) const;

    Handle bindActor(std::string_view name,Model model);
    Handle bindActor(std::string_view name,const std::filesystem::path& path,CharacterImportOptions);
    std::uint32_t actorCount() const;
    Handle actor(std::string_view name) const;
    Handle performer(std::uint32_t slot) const;
    std::optional<ActorBinding> member(Handle) const;
    std::shared_ptr<const Model> model(Handle) const;
    Character::Imported imported(Handle) const;
};
} // namespace entities
} // namespace studio
