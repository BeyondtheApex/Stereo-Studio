#pragma once
#include "gpu/graph/RayScene.hpp"
#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Optional host adapter for the packed records from standard.scene(). The
// renderer, graph and device do not know the standard library's row layout.
namespace studio::standard {
struct Instance {
    VkTransformMatrixKHR current,previous;
    std::array<float,4> tint;
    uint32_t material,object,flags,payload;
};
static_assert(sizeof(Instance)==128&&offsetof(Instance,material)==112);

// Preserve raster rows for InstanceIndex(). An object may have several
// material sections on different BLAS, all with the same transform.
inline std::vector<VkAccelerationStructureInstanceKHR> rayInstances(
    std::span<const uint32_t> rows,auto mask,std::span<const uint32_t> meshes={}){
    constexpr auto width=sizeof(Instance)/sizeof(uint32_t);
    if(rows.empty()||rows.size()%width||rows.size()/width>65536||
       (!meshes.empty()&&meshes.size()!=rows.size()/width))
        throw std::invalid_argument("Invalid standard instance table");
    std::unordered_set<uint64_t> seen;
    std::unordered_map<uint32_t,const VkTransformMatrixKHR*> transforms;
    std::vector<VkAccelerationStructureInstanceKHR> result(rows.size()/width);
    seen.reserve(result.size());
    for(size_t i=0;i<result.size();++i){
        auto& item=result[i];
        Instance record{};
        std::memcpy(&record,rows.data(),sizeof(record));
        rows=rows.subspan(width);
        const auto id=record.object;
        const auto part=(uint64_t(id)<<32)|(meshes.empty()?0:meshes[i]);
        if(!id||id>0xffffff||!seen.insert(part).second||!gpu::validTransform(record.current))
            throw std::invalid_argument("Invalid standard ray instance");
        if(!meshes.empty()){
            const auto [it,added]=transforms.emplace(id,&item.transform);
            if(!added&&std::memcmp(it->second,&record.current,sizeof(record.current)))
                throw std::invalid_argument("Conflicting transforms for one object");
        }
        const auto bits=mask(std::as_const(record));
        if(!std::in_range<uint8_t>(bits))throw std::invalid_argument("Invalid standard ray mask");
        item.transform=record.current;
        item.instanceCustomIndex=id;
        item.mask=static_cast<uint8_t>(bits);
    }
    return result;
}
inline auto rayInstances(std::span<const uint32_t> rows){
    return rayInstances(rows,[](const Instance&){return 255;});
}
} // namespace studio::standard
