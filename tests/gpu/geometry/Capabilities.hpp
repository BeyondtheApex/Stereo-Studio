#pragma once
#include "gpu/Device.hpp"
#include <algorithm>
#include <iostream>

namespace geo {
using namespace studio;
using Mode=std::string_view;
constexpr uint32_t count=32,edge=512;
constexpr auto format=VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkExtent2D extent{edge,edge};
constexpr uint32_t material(uint32_t cell,uint32_t width){return (cell*13+cell/width*7)&31u;}
constexpr uint32_t pixel(uint32_t id){
    return ((id*5+31)&255)|(((id*17+9)&255)<<8)|(((id*57+13)&255)<<16)|((id+1)<<24);
}
struct Features {
    const bool fixed,table,mesh,layer,indexing;
    bool supported{};
    PFN_vkCmdDrawMeshTasksEXT draw{};
    explicit Features(Mode mode):
        fixed(mode=="fixed"),table(mode=="table"),mesh(mode=="mesh"),layer(mode=="layer"),
        indexing(table||mesh||mode=="batch"){
        ensure(fixed||indexing||layer,"Unknown geometry route");
    }
    bool init(Device& d,bool validation){
        DeviceBootstrap boot;
        boot.sampledImageIndexing=indexing;
        boot.mesh.mesh=mesh;
        d.init(boot,validation,UINT32_MAX,14);
        {
            const auto gpu=d.gpu;
            uint32_t n{};
            STUDIO_VK(vkEnumerateDeviceExtensionProperties(gpu,nullptr,&n,nullptr));
            std::vector<VkExtensionProperties> extensions(n);
            STUDIO_VK(vkEnumerateDeviceExtensionProperties(gpu,nullptr,&n,extensions.data()));
            const bool advertised=std::ranges::any_of(extensions,[](const auto& ext){
                return Mode(ext.extensionName)==VK_EXT_MESH_SHADER_EXTENSION_NAME;
            });
            VkPhysicalDeviceMeshShaderFeaturesEXT feature{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT};
            VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            VkPhysicalDeviceMeshShaderPropertiesEXT limits{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT};
            VkPhysicalDeviceVulkan12Properties core{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
            if(advertised){
                query.pNext=&feature;
                core.pNext=&limits;
            }
            VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&core};
            vkGetPhysicalDeviceProperties2(gpu,&properties);
            vkGetPhysicalDeviceFeatures2(gpu,&query);
            supported=feature.meshShader&&limits.maxMeshOutputVertices>=128&&limits.maxMeshOutputPrimitives>=64&&
                limits.maxMeshWorkGroupInvocations>=32&&limits.maxMeshWorkGroupSize[0]>=32&&
                limits.maxMeshWorkGroupCount[0]>=128&&limits.maxMeshWorkGroupTotalCount>=128;
            std::cout<<"features mesh="<<feature.meshShader<<" task="<<feature.taskShader
                     <<" queries="<<feature.meshShaderQueries
                     <<" vertices="<<limits.maxMeshOutputVertices<<" primitives="<<limits.maxMeshOutputPrimitives
                     <<" sampled="<<properties.properties.limits.maxPerStageDescriptorSampledImages
                     <<" native="<<core.shaderSampledImageArrayNonUniformIndexingNative<<'\n';
        }
        if(mesh&&(!supported||!d.meshSupport))return false;
        if(indexing&&(!d.sampledImageIndexing||d.props.limits.maxPerStageDescriptorSampledImages<count||
            d.props.limits.maxDescriptorSetSampledImages<count))return false;
        ensure(d.sampledImageIndexing==indexing,"Unexpected descriptor indexing enabled");
        if(mesh)draw=d.meshSupport->draw;
        return true;
    }
};
}
