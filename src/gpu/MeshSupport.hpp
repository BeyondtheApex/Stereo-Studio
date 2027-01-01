#pragma once
#include <vulkan/vulkan.h>
#include <array>
#include <cstdint>
#include <stdexcept>

namespace studio::gpu {
struct MeshFeatures {
    bool mesh{},task{},multiview{};
    void include(MeshFeatures f)noexcept{
        mesh|=f.mesh;task|=f.task;multiview|=f.multiview;
    }
    bool permits(MeshFeatures f)const noexcept{
        return (!f.mesh||mesh)&&(!f.task||task)&&(!f.multiview||multiview);
    }
};
struct MeshSupport {
    VkDevice device{};
    MeshFeatures enabled;
    VkPhysicalDeviceMeshShaderPropertiesEXT limits{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT};
    PFN_vkCmdDrawMeshTasksEXT draw{};
    PFN_vkCmdDrawMeshTasksIndirectEXT indirect{};
    void validate(std::array<uint32_t,3> groups,bool task)const{
        if(!enabled.mesh||(task&&!enabled.task))throw std::invalid_argument("Mesh or task stage unavailable");
        auto axis=task?limits.maxTaskWorkGroupCount:limits.maxMeshWorkGroupCount;
        uint32_t available=task?limits.maxTaskWorkGroupTotalCount:limits.maxMeshWorkGroupTotalCount;
        for(size_t i=0;i<3;++i){
            const auto n=groups[i];
            if(!n||n>axis[i]||n>available)throw std::invalid_argument("Mesh command exceeds workgroup limits");
            available/=n;
        }
    }
};
}
