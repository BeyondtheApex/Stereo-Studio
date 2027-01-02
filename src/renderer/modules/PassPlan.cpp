#include "PassSet.hpp"
#include "gpu/ImageFormats.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

namespace studio::render::modules {
using namespace wire;

namespace {
bool identifier(std::string_view s){
    return !s.empty()&&!(s.front()>='0'&&s.front()<='9')&&s.front()!='.'&&s.front()!='-'&&
           s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")==s.npos;
}
}

std::shared_ptr<const ExternalPlan> validate(const RenderExternal& step,const RendererIR& ir,
                                             const std::filesystem::path& root,Manifests& manifests){
    const auto& e=step.extension;
    auto require=[&](bool valid,const std::string& message){
        if(!valid)throw std::invalid_argument("Extension "+e.name+" / "+step.instance+" / "+message);
    };
    const bool independent=e.views.mode==RenderPassMode::Independent;
    const bool submitted=e.execution==RenderExecution::Submitted;
    require(identifier(step.instance),"invalid instance name");
    require(step.batchWidth&&step.batchWidth<=e.views.maxBatch&&(e.views.mode==RenderPassMode::Batch||e.views.maxBatch==1),
            "invalid batch width");
    require(!independent||step.bindings.size()==1,"a view-independent step runs once");
    std::set<std::string> ids;
    const auto& prototype=step.bindings.front().ports;
    struct Allocation {
        uint32_t batch{};
        std::vector<const RenderPassPort*> ports;
    };
    std::map<uint32_t,Allocation> queues;
    for(uint32_t index=0;index<step.bindings.size();++index){
        const auto& binding=step.bindings[index];
        require(independent?!binding.id:binding.id&&identifier(*binding.id)&&ids.insert(*binding.id).second,
                "missing or repeated view id");
        const auto at=binding.id.value_or("independent");
        require(binding.ports.size()==prototype.size(),at+" / missing view ports");
        std::set<std::string> names;
        bool output=false;
        for(size_t i=0;i<binding.ports.size();++i){
            const auto& port=binding.ports[i];
            const auto& s=port.view;
            const auto& first=prototype[i];
            const auto name=at+" / "+port.name;
            require(identifier(port.name)&&names.insert(port.name).second&&port.name==first.name&&
                    port.access==first.access,name+" port signature");
            require(s.index<ir.resources.size(),name+" unknown resource");
            const auto& r=ir.resources[s.index];
            const auto& base=ir.resources[first.view.index];
            require(r.format==base.format&&r.samples==base.samples,name+" inconsistent view type");
            if(submitted)require(!r.external&&r.mips==1&&r.samples==1&&r.semantic!=RenderSemantic::Depth,
                                 name+" external submission needs a dedicated local resource");
            const bool buffer=r.format==RenderFormat::Buffer;
            const auto limit=buffer?r.width:r.layers;
            require(s.first<limit&&s.count<=limit-s.first&&s.mip<r.mips,name+" port range");
            if(submitted){
                auto& entry=queues[s.index];
                auto batch=index/step.batchWidth;
                require(entry.ports.empty()||entry.batch==batch,name+" resource spans independent queue batches");
                entry.batch=batch;
                entry.ports.push_back(&port);
            }
            const auto u=accessOf(port.access);
            if(buffer){
                require(!port.rect&&u!=gpu::Use::Sample,name+" invalid buffer use");
            }else{
                // ABI 1 exposes one 2D view. An external texture is borrowed whole.
                require(!r.depth&&!r.cube.value_or(false)&&!r.streamMips.value_or(false)&&!s.levels&&
                        (!r.external||(!s.mip&&!s.first&&s.count==r.layers)),name+" invalid pass image shape");
                require(u==gpu::Use::Sample||
                       (u!=gpu::Use::Uniform&&!r.external&&r.samples==1&&!gpu::blockTexture(formatOf(r.format))&&
                        r.format!=RenderFormat::Depth32&&r.format!=RenderFormat::SRGB8),
                        name+" invalid image use");
                require(independent||s.count==1,name+" one layer required per logical view");
                if(const auto& rect=port.rect){
                    auto w=std::max(1u,r.width>>s.mip),h=std::max(1u,r.height>>s.mip);
                    require(rect->x<w&&rect->width<=w-rect->x&&rect->y<h&&rect->height<=h-rect->y&&
                            (u!=gpu::Use::StorageWrite||(w==rect->width&&h==rect->height)),
                            name+" invalid rectangle");
                }
            }
            output|=u==gpu::Use::StorageWrite||u==gpu::Use::StorageUpdate;
        }
        require(output,at+" / a binding needs an observable write");
    }
    std::map<uint32_t,uint32_t> counts;
    for(auto& [id,entry]:queues){
        require(++counts[entry.batch]<=64,"external queue resource count");
        const auto& r=ir.resources[id];
        std::ranges::sort(entry.ports,{},[](auto p){return p->view.first;});
        uint32_t end{};
        for(auto p:entry.ports){
            require(p->access==entry.ports.front()->access,"conflicting whole-resource access");
            require(p->view.first<=end,"unclaimed queue interval");
            end=std::max(end,p->view.first+p->view.count);
        }
        require(end==(r.format==RenderFormat::Buffer?r.width:r.layers),"partial queue ownership");
    }
    Metadata metadata;
    try{
        auto [it,first]=manifests.try_emplace(e.manifest);
        if(first)it->second=detail::read(root,e.manifest);
        metadata=it->second.select(e.name,e.contract,e.configVersion);
    }
    catch(const std::exception& error){
        throw std::invalid_argument(step.name+" / "+e.name+" / "+step.instance+" / "+e.manifest+" / "+error.what());
    }
    require(metadata.submitted==submitted,"mismatched execution mode");
    require(metadata.name==e.name&&metadata.viewMode==RenderPassModeNames[unsigned(e.views.mode)]&&
            metadata.maxBatch==e.views.maxBatch&&metadata.history==e.views.history,
            "manifest name or view contract mismatch");
    return std::make_shared<ExternalPlan>(root,std::move(metadata));
}

// Called only after equality of wire programs. A changed implementation
// behind an identical, relocatable path must still stage a new executor.
bool same(const Plan::Data& before,const Plan::Data& next){
    if(!before.extensionCount&&!next.extensionCount)return true;
    if(before.extensionCount!=next.extensionCount||before.work.size()!=next.work.size())return false;
    for(size_t i=0;i<before.work.size();++i){
        const auto& a=before.work[i].extension;
        const auto& b=next.work[i].extension;
        if(bool(a)!=bool(b)||(a&&a->metadata.identity!=b->metadata.identity))return false;
    }
    return true;
}
}
