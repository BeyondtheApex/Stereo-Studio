#pragma once
#include "Graph.hpp"
#include "gpu/Device.hpp"

namespace studio::gpu {
inline Id bind(Graph& g,const char* name,const Buffer& b,Owner owner=Owner::Slot,
               VkDeviceSize offset=0,VkDeviceSize bytes=VK_WHOLE_SIZE){
    if(offset>=b.bytes||(bytes!=VK_WHOLE_SIZE&&bytes>b.bytes-offset))
        throw std::invalid_argument("Native graph buffer view exceeds its allocation");
    const auto size=bytes==VK_WHOLE_SIZE?b.bytes-offset:bytes;
    return g.buffer(name,{b.handle,offset,size,b.usage,{},b.identity},owner);
}
// A temporary cannot own the allocation through submission.
inline Id bind(Graph&,const char*,const Buffer&&,Owner=Owner::Slot,
               VkDeviceSize=0,VkDeviceSize=VK_WHOLE_SIZE)=delete;
inline Id bind(Graph& g,const char* name,Image& im,Owner owner=Owner::Slot){
    return g.image(name,{im.handle,&im.layout,im.format,im.extent,im.aspect,im.layers,im.mips,uint32_t(im.samples),im.usage,{},im.shape},owner);
}
// Read mip zero of every layer from the registered image. The caller owns
// both allocations until retirement. Only the returned prefix is valid.
uint64_t readPixels(Graph&,Device&,Id,Buffer&,const char* label);
} // namespace studio::gpu
