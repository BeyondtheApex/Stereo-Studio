#pragma once
#include "gpu/Device.hpp"
#include "renderer/Command.hpp"
#include "runtime/FilterPlan.hpp"
#include <glm/glm.hpp>
#include <cstdio>
#include <map>
#include <memory>

namespace studio {
// Resources for one validated render graph. Built off the frame path, then
// published with the matching pipeline set. Only the original source array
// changes per frame slot. Scratch is ordered by the single graphics queue.
struct Filters {
    struct Pass {
        render::KernelRef pipeline;
        glm::vec4 outA{},bc{};
    };
    Device& device;
    std::shared_ptr<const FilterPlan> plan;
    std::vector<Image> images;
    std::map<std::string,render::KernelRef> pipelines;
    std::vector<Pass> passes;
    uint64_t bytes{},unsharedBytes{},allocated{};
    explicit Filters(Device& d,std::shared_ptr<const FilterPlan> p):device(d),plan(std::move(p)),passes(plan->steps.size()){}
    Filters(const Filters&)=delete;
    Image& image(Image& source,uint32_t id){return id?images[id-1]:source;}
    Image& display(Image& source){return image(source,plan->display);}
    Image& capture(Image& source){return image(source,plan->capture);}
    static VkFormat format(FilterTarget t){return t.scalar?VK_FORMAT_R16_SFLOAT:VK_FORMAT_R16G16B16A16_SFLOAT;}
    template<class Build>
    void initialize(Build create){
        for(size_t i=0;i<passes.size();++i){
            auto& step=plan->steps[i];
            auto& pipeline=pipelines[step.kernel];
            if(!pipeline)pipeline=create("filter_"+step.kernel,format(plan->targets[step.output-1]));
            passes[i].pipeline=pipeline;
        }
    }
    void targets(std::array<Image*,Frames> hdr){
        auto size=hdr.front()->extent;
        const auto layers=hdr.front()->layers;
        for(auto* src:hdr)
            ensure(src->layers==layers&&src->extent.width==size.width&&src->extent.height==size.height,
                   "Mismatched filter source array");
        std::vector<Image> fresh;fresh.reserve(plan->targets.size());
        uint64_t payload=0,resident=0;
        constexpr auto usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        for(auto& t:plan->targets){
            uint32_t d=t.divisor;
            VkExtent2D e{(size.width+d-1)/d,(size.height+d-1)/d};
            payload+=uint64_t(e.width)*e.height*layers*(t.scalar?2:8);
            auto& slot=fresh.emplace_back(device.arrayImage(e,format(t),usage,layers));
            VmaAllocationInfo info{};
            vmaGetAllocationInfo(device.allocator,slot.allocation,&info);
            resident+=info.size;
        }
        images=std::move(fresh);bytes=payload;allocated=resident;unsharedBytes=0;
        auto dims=[&](uint32_t id){
            auto e=image(*hdr[0],id).extent;
            return glm::vec2(float(e.width),float(e.height));
        };
        for(size_t i=0;i<passes.size();++i){
            const auto& step=plan->steps[i];
            auto& pass=passes[i];
            auto dst=dims(step.output);
            unsharedBytes+=uint64_t(dst.x)*uint64_t(dst.y)*layers*(plan->targets[step.output-1].scalar?2:8);
            pass.outA=glm::vec4(dst,dims(step.inputs[0]));
            pass.bc=glm::vec4(dims(step.inputs[1]),dims(step.inputs[2]));
        }
    }
    void report()const{
        std::printf("filters=%zu kernels=%zu scratch_images=%zu scratch_bytes=%llu unshared_bytes=%llu allocated_bytes=%llu display_slot=%u capture_slot=%u\n",
            passes.size(),pipelines.size(),images.size(),(unsigned long long)bytes,(unsigned long long)unsharedBytes,
            (unsigned long long)allocated,plan->display,plan->capture);
    }
};
}
