#pragma once
#include "../Compiled.hpp"
#include "Package.hpp"
#include <memory>

namespace studio::render::modules {
// All host paths, stable view identities and resource shapes are resolved
// before an executor starts recording. A Plan only holds manifest metadata.
struct ExternalPlan {
    std::filesystem::path directory;
    Metadata metadata;
};
using Manifests=std::map<std::string,detail::Package>;
std::shared_ptr<const ExternalPlan> validate(const wire::RenderExternal&,const wire::RendererIR&,
                                             const std::filesystem::path& root,Manifests&);
bool same(const Plan::Data& before,const Plan::Data& next);

class SubmitSet;
class PassSet {
    struct Node;
    std::vector<std::unique_ptr<Node>> nodes;
    std::vector<Node*> active;
    PassCosts stats{};
    std::unique_ptr<SubmitSet> queues;
public:
    SubmitSet* submitted()const{return queues.get();}
    PassSet(Device&,const Plan::Data&,uint32_t slots,const PassSet* prior);
    ~PassSet();
    PassSet(const PassSet&)=delete;
    bool ready(uint32_t slot,gpu::TimelinePoint retired)const;
    void resetAll()noexcept;
    void add(uint32_t index,gpu::Graph&,gpu::Resources&,std::span<const gpu::Id>,
             uint32_t slot,const Sample&);
    void complete(gpu::TimelinePoint)noexcept;
    void reset(std::string_view instance,std::string_view view);
    const PassCosts& costs()const{return stats;}
};
}
