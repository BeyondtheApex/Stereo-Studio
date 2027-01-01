#pragma once
#include "gpu/Device.hpp"
#include <algorithm>
#include <iostream>

namespace transfer {
using namespace studio;
constexpr auto format=VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto storage=VK_IMAGE_USAGE_STORAGE_BIT;
constexpr auto host=VK_IMAGE_USAGE_HOST_TRANSFER_BIT;
constexpr auto upload=VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr auto capture=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;
constexpr auto destination=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
constexpr auto source=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr auto unused=VK_QUEUE_FAMILY_IGNORED;
constexpr VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
constexpr VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};

struct Capabilities {
    uint32_t transfer=unused,transferBits{};
    bool hostSupport{},separate{},direct{},extension{};
    PFN_vkCopyMemoryToImage put{};
    PFN_vkCopyImageToMemory get{};
    PFN_vkTransitionImageLayout transition{};
    bool init(Device& d,std::string_view route,bool validation,bool disable=false){
        separate=route=="transfer";
        extension=route=="ext";
        direct=route=="core"||extension;
        ensure(direct||separate||route=="shared","Unknown transfer route");
        DeviceBootstrap boot;
        boot.createDevice=[&](VkPhysicalDevice gpu,VkDeviceCreateInfo& input,VkDevice& device){
            VkDeviceCreateInfo info=input;
            uint32_t n{};
            vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,nullptr);
            std::vector<VkQueueFamilyProperties> props(n);
            vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,props.data());
            for(uint32_t i=0;i<props.size();++i){
                auto bits=props[i].queueFlags;
                if(props[i].queueCount&&(bits&VK_QUEUE_TRANSFER_BIT)&&!(bits&(VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT))){
                    transfer=i;transferBits=props[i].timestampValidBits;
                    break;
                }
            }
            const float priority=1;
            std::vector<VkDeviceQueueCreateInfo> queues(info.pQueueCreateInfos,info.pQueueCreateInfos+info.queueCreateInfoCount);
            if(disable)transfer=unused;
            if(separate&&transfer!=unused){
                queues.push_back({VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,nullptr,0,transfer,1,&priority});
                info.pQueueCreateInfos=queues.data();
                info.queueCreateInfoCount=uint32_t(queues.size());
            }
            std::vector<const char*> extensions;
            for(uint32_t i=0;i<info.enabledExtensionCount;++i)extensions.push_back(info.ppEnabledExtensionNames[i]);
            STUDIO_VK(vkEnumerateDeviceExtensionProperties(gpu,nullptr,&n,nullptr));
            std::vector<VkExtensionProperties> available(n);
            STUDIO_VK(vkEnumerateDeviceExtensionProperties(gpu,nullptr,&n,available.data()));
            auto supports=[&](std::string_view name){
                return std::ranges::any_of(available,[&](const auto& x){return name==x.extensionName;});
            };
            VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            VkPhysicalDeviceVulkan14Features features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
            VkPhysicalDeviceHostImageCopyFeatures ext{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES};
            if(!extension){
                query.pNext=&features;
                vkGetPhysicalDeviceFeatures2(gpu,&query);
                report(features,supports);
                hostSupport=features.hostImageCopy;
            }else if(supports(VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME)){
                query.pNext=&ext;
                vkGetPhysicalDeviceFeatures2(gpu,&query);
                hostSupport=ext.hostImageCopy;
            }
            VkPhysicalDeviceHostImageCopyFeatures enabled{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES};
            if(disable)hostSupport=false;
            if(direct&&hostSupport){
                hostSupport=probe(gpu);
                if(hostSupport){
                    enabled.pNext=const_cast<void*>(info.pNext);
                    enabled.hostImageCopy=VK_TRUE;
                    info.pNext=&enabled;
                    if(extension){
                        extensions.push_back(VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME);
                        info.enabledExtensionCount=uint32_t(extensions.size());
                        info.ppEnabledExtensionNames=extensions.data();
                    }
                }
            }
            STUDIO_VK(vkCreateDevice(gpu,&info,nullptr,&device));
        };
        d.init(boot,validation,UINT32_MAX,extension?13:14);
        const bool allowed=(!direct||hostSupport)&&(!separate||transfer!=unused);
        if(!allowed){
            // The device remains usable by the staged baseline. Never infer
            // support from an entry point exposed by the loader alone.
            direct=separate=false;
            return false;
        }
        if(direct){
            auto load=[&](const char* name){
                auto entry=std::string(name)+(extension?"EXT":"");
                auto fn=vkGetDeviceProcAddr(d.dev,entry.c_str());
                ensure(fn!=nullptr,"Missing enabled host copy entry");
                return fn;
            };
            put=reinterpret_cast<PFN_vkCopyMemoryToImage>(load("vkCopyMemoryToImage"));
            get=reinterpret_cast<PFN_vkCopyImageToMemory>(load("vkCopyImageToMemory"));
            transition=reinterpret_cast<PFN_vkTransitionImageLayout>(load("vkTransitionImageLayout"));
        }
        return true;
    }
    static bool probe(VkPhysicalDevice gpu){
        VkHostImageCopyDevicePerformanceQuery perf{VK_STRUCTURE_TYPE_HOST_IMAGE_COPY_DEVICE_PERFORMANCE_QUERY};
        VkImageFormatProperties2 properties{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,&perf};
        VkPhysicalDeviceImageFormatInfo2 image{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        image.format=format;
        image.type=VK_IMAGE_TYPE_2D;
        image.tiling=VK_IMAGE_TILING_OPTIMAL;
        image.usage=storage|host;
        const auto status=vkGetPhysicalDeviceImageFormatProperties2(gpu,&image,&properties);
        if(status==VK_ERROR_FORMAT_NOT_SUPPORTED)return false;
        checkResult(status,"Host format query");
        VkPhysicalDeviceHostImageCopyProperties layouts{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_PROPERTIES};
        VkPhysicalDeviceProperties2 limits{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&layouts};
        vkGetPhysicalDeviceProperties2(gpu,&limits);
        std::vector<VkImageLayout> src(layouts.copySrcLayoutCount),dst(layouts.copyDstLayoutCount);
        layouts.pCopySrcLayouts=src.data();
        layouts.pCopyDstLayouts=dst.data();
        vkGetPhysicalDeviceProperties2(gpu,&limits);
        std::cout<<"host supported=1 optimal="<<perf.optimalDeviceAccess<<" layout="<<perf.identicalMemoryLayout
                 <<" memory="<<layouts.identicalMemoryTypeRequirements<<" src="<<src.size()<<" dst="<<dst.size()<<'\n';
        return std::ranges::find(src,general)!=src.end()&&std::ranges::find(dst,general)!=dst.end();
    }
    static void report(const VkPhysicalDeviceVulkan14Features& f,auto supports){
#define PROPERTY(field,ext) std::cout<<"feature "<<#field<<" available="<<f.field<<" extension="<<#ext<<" advertised="<<supports(#ext)<<'\n'
        PROPERTY(globalPriorityQuery,VK_KHR_global_priority);
        PROPERTY(shaderSubgroupRotate,VK_KHR_shader_subgroup_rotate);
        PROPERTY(shaderSubgroupRotateClustered,VK_KHR_shader_subgroup_rotate);
        PROPERTY(shaderFloatControls2,VK_KHR_shader_float_controls2);
        PROPERTY(shaderExpectAssume,VK_KHR_shader_expect_assume);
        PROPERTY(rectangularLines,VK_KHR_line_rasterization);
        PROPERTY(bresenhamLines,VK_KHR_line_rasterization);
        PROPERTY(smoothLines,VK_KHR_line_rasterization);
        PROPERTY(stippledRectangularLines,VK_KHR_line_rasterization);
        PROPERTY(stippledBresenhamLines,VK_KHR_line_rasterization);
        PROPERTY(stippledSmoothLines,VK_KHR_line_rasterization);
        PROPERTY(vertexAttributeInstanceRateDivisor,VK_KHR_vertex_attribute_divisor);
        PROPERTY(vertexAttributeInstanceRateZeroDivisor,VK_KHR_vertex_attribute_divisor);
        PROPERTY(indexTypeUint8,VK_KHR_index_type_uint8);
        PROPERTY(dynamicRenderingLocalRead,VK_KHR_dynamic_rendering_local_read);
        PROPERTY(maintenance5,VK_KHR_maintenance5);
        PROPERTY(maintenance6,VK_KHR_maintenance6);
        PROPERTY(pipelineProtectedAccess,VK_EXT_pipeline_protected_access);
        PROPERTY(pipelineRobustness,VK_EXT_pipeline_robustness);
        PROPERTY(hostImageCopy,VK_EXT_host_image_copy);
        PROPERTY(pushDescriptor,VK_KHR_push_descriptor);
#undef PROPERTY
    }
};
}
