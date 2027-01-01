// Cold bootstrap and hot device publication from an independent DLL.
// The producer's compute work and Vulkan device live in a separate process.
// The host receives the same logical channel as Aggregate.cpp.
#include "Channels.h"
#include "contracts/generated/Native.h"
#include "Inherited.hpp"

namespace {
uint32_t openSlot(const char* name,uint32_t index,StudioSharedBufferInfo* info,void* handles[3]){
    return std::strcmp(name,totals.name)?STUDIO_SHARED_FAILED:inheritedSlot(index,info,handles);
}
void* STUDIO_CALL start(const StudioStart*){static int marker;return &marker;}
void STUDIO_CALL stop(void*){}
uint32_t STUDIO_CALL send(void*,const StudioBatch* batch){
    auto& request=batch->ports[0].read;
    auto& result=batch->ports[1].write;
    if(request.count!=1||!result.device||result.data||result.marks||result.capacity!=3)return 0;
    const auto offer=*static_cast<const StudioSharedSlice*>(request.data);
    if(!result.device->receipts||offer.slot>=2)return 0;
    const auto& last=result.device->receipts[offer.slot];
    if(last.state==STUDIO_SHARED_STATE_OFFERED||offer.ready<=((uint64_t(last.ready[1])<<32)|last.ready[0]))return 0;
    result.device->next=offer;
    result.count=1;
    result.timestampNs=request.timestampNs;
    return 1;
}
}
extern "C" STUDIO_EXPORT const StudioModule* STUDIO_CALL studio_module_v2(uint32_t abi,uint32_t features){
    static const StudioSharedSource connector{2,openSlot};
    static const StudioChannel data{totals.name,totals.format,STUDIO_RESOURCE,sizeof(Totals),4,3,STUDIO_EXPOSE,&connector};
    static const StudioChannel command{"meters.offer","device.slice",STUDIO_COMMAND,sizeof(StudioSharedSlice),8,1,STUDIO_ACCEPT};
    static const StudioAccess ports[]={{&command,STUDIO_READ|STUDIO_WATCH},{&data,STUDIO_WRITE}};
    static const StudioSystem systems[]={{"meter.forward",STUDIO_AFTER,0,0.,2,ports,start,stop,send}};
    static const StudioModule module{STUDIO_ABI,sizeof(StudioModule),STUDIO_DATA_ID,sizeof(StudioSystem),1,systems,STUDIO_LAYOUT};
    return abi==STUDIO_ABI&&(features&STUDIO_FEATURE_SHARED)?&module:nullptr;
}
