#pragma once
#include "SceneShaders.hpp"
#include "ScenePorts.hpp"
#include "renderer/Command.hpp"
#include "gpu/Device.hpp"
#include "contracts/generated/Gpu.hpp"
#include <array>

namespace studio::bridge {
// The scene adapter owns the relationship between published data and named
// template arguments. The renderer sees only reflected stages and views.
class ScenePrograms {
    render::PipelineCache& cache_;
    SceneShaders lib_;
    const wire::RenderShader& entry(std::string_view name)const{
        const auto& program=lib_.shader(name);
        ensure(ports::accepts(name,program),"Invalid reflected scene entry "+std::string(name));
        return program;
    }
public:
    ScenePrograms(render::PipelineCache& cache,const std::filesystem::path& path):cache_(cache),lib_(path){}
    render::KernelRef compute(std::string_view name)const{
        return render::Kernel::compute(cache_,lib_.document(),entry(name));
    }
    render::KernelRef raster(std::string_view vs,std::string_view ps,VkFormat format,bool depth,
                            uint32_t mask,VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT)const{
        render::RasterState state;
        state.mask=mask;state.samples=samples;state.color=format;
        if(depth)state.depth=VK_FORMAT_D32_SFLOAT;
        if(!format)state.bias=wire::RenderDepthBias{1.6f,1.35f};
        if(lib_.hasStream(vs))state.stream=lib_.stream(vs,{});
        return render::Kernel::graphics(cache_,lib_.document(),entry(vs),entry(ps),std::move(state));
    }
};

using SceneParameters=std::array<render::Parameter,ports::count>;
inline render::Parameter arrayImage(const Image& im,uint64_t generation=0){
    return render::Parameter::image(im,VK_IMAGE_VIEW_TYPE_2D_ARRAY,generation);
}
inline void bindScene(auto& recorder,const render::KernelRef& program,const SceneParameters& slots,
                      const contract::gpu::Params& values){
    recorder.bind(program,slots,program->constantBytes()?std::as_bytes(std::span(&values,1)):std::span<const std::byte>{});
}
}
