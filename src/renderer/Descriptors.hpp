#pragma once
#include "Compiled.hpp"
#include "gpu/Device.hpp"
#include <algorithm>

namespace studio::render::detail {
struct Descriptor {
    VkDescriptorBufferInfo buffer{};
    VkDescriptorImageInfo image{};
    VkAccelerationStructureKHR hierarchy{};
    uint64_t identity{};
    bool operator==(const Descriptor& b)const{
        return identity==b.identity&&hierarchy==b.hierarchy&&buffer.buffer==b.buffer.buffer&&
            buffer.offset==b.buffer.offset&&buffer.range==b.buffer.range&&
            image.sampler==b.image.sampler&&image.imageView==b.image.imageView&&image.imageLayout==b.image.imageLayout;
    }
};
struct DescriptorSet {
    VkDescriptorSet set{};
    bool pending{};
    std::vector<Descriptor> written;
    std::vector<VkWriteDescriptorSetAccelerationStructureKHR> accelerations;
    void allocate(VkDevice device,VkDescriptorPool pool,VkDescriptorSetLayout layout,uint32_t variable=0){
        VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        VkDescriptorSetVariableDescriptorCountAllocateInfo count{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO,nullptr,1,&variable};
        if(variable)info.pNext=&count;
        info.descriptorPool=pool;info.descriptorSetCount=1;info.pSetLayouts=&layout;
        STUDIO_VK(vkAllocateDescriptorSets(device,&info,&set));
    }
    bool stage(VkWriteDescriptorSet& w,size_t i,const Argument& a,const Descriptor& next,bool replaced){
        auto& stored=written[i];
        if(next==stored&&!replaced)return false;
        stored=next;
        w={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet=set;w.dstBinding=a.binding;w.descriptorType=a.type;w.descriptorCount=1;
        w.dstArrayElement=a.element;
        w.pImageInfo=&stored.image;w.pBufferInfo=&stored.buffer;
        if(stored.hierarchy){
            auto& as=accelerations[i];
            as={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,nullptr,1,&stored.hierarchy};
            w.pNext=&as;
        }
        return true;
    }
};
}
