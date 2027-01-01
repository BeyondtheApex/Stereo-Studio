#pragma once
#include "physics/Physics.hpp"
#include "gpu/CalibratedClock.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace studio_test {
using namespace studio;
using Clock=std::chrono::steady_clock;
std::atomic_uint32_t validationErrors{},validationWarnings{};
void check(bool value,const char* reason) {
    if (!value) throw std::runtime_error(reason);
}
void vk(VkResult result,const char* reason) {
    if (result!=VK_SUCCESS) throw std::runtime_error(std::string(reason)+" Vulkan code="+std::to_string(result));
}
VKAPI_ATTR VkBool32 VKAPI_CALL debugMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
      VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if (severity&VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ++validationErrors;
    else ++validationWarnings;
    std::fprintf(stderr,"VK: %s\n",data->pMessage);
    return VK_FALSE;
}

struct TestDevice {
    std::mutex queueMutex;
    gpu::FailedSubmissions failedSubmissions;
    PhysicsDevice borrowed;
    VkDebugUtilsMessengerEXT debug{};
    void init(bool validation,uint32_t api=VK_API_VERSION_1_4,bool useTimeline=true,bool useSync2=false,
              bool calibrate=false,bool requestConsumer=false) {
        auto& d=borrowed;
        d.queueMutex=&queueMutex;
        d.failedSubmissions=&failedSubmissions;
        d.apiVersion=api;
        VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        ai.apiVersion=d.apiVersion; ai.pApplicationName="studio_physics_check";
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo=&ai;
        const char* vkLayer="VK_LAYER_KHRONOS_validation";
        const char* ext=VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        VkValidationFeatureEnableEXT sync=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
        VkValidationFeaturesEXT vf{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
        vf.enabledValidationFeatureCount=1; vf.pEnabledValidationFeatures=&sync;
        if (validation) {
            ci.enabledLayerCount=1; ci.ppEnabledLayerNames=&vkLayer;
            ci.enabledExtensionCount=1; ci.ppEnabledExtensionNames=&ext;
            ci.pNext=&vf;
        }
        vk(vkCreateInstance(&ci,nullptr,&d.instance),"create instance");
        if (validation) {
            VkDebugUtilsMessengerCreateInfoEXT dc{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            dc.messageSeverity=VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT|
                               VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
            dc.messageType=VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT|
                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
            dc.pfnUserCallback=debugMessage;
            auto make=reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(d.instance,"vkCreateDebugUtilsMessengerEXT"));
            check(make!=nullptr,"missing validation callback");
            vk(make(d.instance,&dc,nullptr,&debug),"debug callback");
        }
        uint32_t count=0;
        vk(vkEnumeratePhysicalDevices(d.instance,&count,nullptr),"enumerate physical devices");
        check(count!=0,"no GPU");
        std::vector<VkPhysicalDevice> devices(count);
        vk(vkEnumeratePhysicalDevices(d.instance,&count,devices.data()),"enumerate physical devices");
        d.physicalDevice=devices.front();
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(d.physicalDevice,&props);
        check(props.apiVersion>=d.apiVersion,"requested API version unsupported");
        std::printf("device=%s driver=%x validation=%u api=%u.%u\n",props.deviceName,props.driverVersion,
                    unsigned(validation),VK_API_VERSION_MAJOR(api),VK_API_VERSION_MINOR(api));
        vkGetPhysicalDeviceQueueFamilyProperties(d.physicalDevice,&count,nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(d.physicalDevice,&count,families.data());
        constexpr auto required=VK_QUEUE_COMPUTE_BIT|VK_QUEUE_GRAPHICS_BIT;
        for (d.family=0;d.family<count;d.family++)
            if ((families[d.family].queueFlags&required)==required) break;
        check(d.family<count,"no graphics and compute queue");
        const float priority[]={1.f,1.f};
        VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qc.queueFamilyIndex=d.family;
        qc.queueCount=requestConsumer && families[d.family].queueCount>1 ? 2u : 1u;
        qc.pQueuePriorities=priority;
        VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
        d.timelineSemaphore=useTimeline;
        d.synchronization2=useSync2&&api>=VK_API_VERSION_1_3;
        timeline.timelineSemaphore=useTimeline?VK_TRUE:VK_FALSE;
        VkPhysicalDeviceSynchronization2Features modern{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
        if(d.synchronization2){
            modern.synchronization2=VK_TRUE;
            timeline.pNext=&modern;
        }
        VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dc.pNext=&timeline;
        const char* clockName{};
        if(calibrate&&families[d.family].timestampValidBits){
            uint32_t n{};
            vk(vkEnumerateDeviceExtensionProperties(d.physicalDevice,nullptr,&n,nullptr),"count device extensions");
            std::vector<VkExtensionProperties> available(n);
            vk(vkEnumerateDeviceExtensionProperties(d.physicalDevice,nullptr,&n,available.data()),"device extensions");
            clockName=calibratedClockExtension(chooseCalibratedClock(available));
            if(clockName){
                d.calibratedTimestamps=true;
                dc.enabledExtensionCount=1;
                dc.ppEnabledExtensionNames=&clockName;
            }
        }
        dc.queueCreateInfoCount=1;
        dc.pQueueCreateInfos=&qc;
        vk(vkCreateDevice(d.physicalDevice,&dc,nullptr,&d.device),"create device");
        vkGetDeviceQueue(d.device,d.family,0,&d.queue);
        if(qc.queueCount==2)vkGetDeviceQueue(d.device,d.family,1,&d.consumer);
    }
    ~TestDevice() {
        auto& d=borrowed;
        if (d.device) {
            for(;;){
                const auto done=vkDeviceWaitIdle(d.device);
                if(done==VK_SUCCESS||done==VK_ERROR_DEVICE_LOST){
                    if(!failedSubmissions.retire(d.device,done))std::terminate();
                    break;
                }
                std::fprintf(stderr,"Waiting for device retirement, VkResult %d\n",int(done));
            }
            vkDestroyDevice(d.device,nullptr);
        }
        if (debug) {
            auto close=reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(d.instance,"vkDestroyDebugUtilsMessengerEXT"));
            if (close) close(d.instance,debug,nullptr);
        }
        if (d.instance) vkDestroyInstance(d.instance,nullptr);
    }
};

double quantile(std::vector<double> data,double p) {
    std::sort(data.begin(),data.end());
    return data.at(static_cast<size_t>(std::ceil(data.size()*p)-1));
}
} // namespace studio_test
