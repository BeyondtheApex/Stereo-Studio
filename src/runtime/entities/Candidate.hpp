#pragma once
#include "runtime/Cast.hpp"
#include "runtime/Behaviors.hpp"
#include <stop_token>
#include <thread>

namespace studio::entities {

// The worker receives only immutable CPU imports and path values. No borrowed
// Session pointers, mutable actors, device handles, or physics state.
struct ImportContext {
    struct Source {
        std::shared_ptr<const Model> model;
        Character::Imported imported;
    };
    struct Catalog {
        std::vector<Source> models;
        studio::assets::WatchList files;
        Program::Snapshot program;
    };
    std::filesystem::path app,avatar,working;
    std::shared_ptr<const Catalog> assets;
    std::thread::id owner=std::this_thread::get_id();
    // Only hosts consuming a package supply a CPU-only admission check.
    std::filesystem::path (*inspectPackage)(const std::filesystem::path&,const Program&){};
};

// The lead pointer in cast.members points inside this allocation. Transfer
// through unique_ptr only, then rebind that pointer once on successful install.
struct Candidate final {
    Character actor;
    Animation graph;
    Cast cast;
    Evaluation initial;
    std::unique_ptr<Scene> objects;
    std::unique_ptr<Behaviors> behaviors;
    std::shared_ptr<const ImportContext::Catalog> assets;
    // Only a completed background import can attest to this package.
    std::filesystem::path checkedPackage;
    const std::thread::id producer=std::this_thread::get_id();
    std::uint32_t loaded{},reused{};
    double milliseconds{};

    Candidate()=default;
    Candidate(const Candidate&)=delete;
    Candidate& operator=(const Candidate&)=delete;
    static std::unique_ptr<Candidate> build(const std::filesystem::path& ir,const Program&,
                                             const ImportContext&,std::stop_token={},const Sequence* =nullptr);
    bool sameUploads(const Cast& active) const;
};
} // namespace studio::entities
