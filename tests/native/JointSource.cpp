#include "native/Module.h"
#include "JointFrames.hpp"
#include <cmath>
#include <new>
#ifdef JOINT_SHARED
#include "contracts/generated/Native.h"
#include "Inherited.hpp"
#endif

namespace {
using namespace tracker;
struct Source {
    int64_t lastNs=-1;
    bool online{};
};
void* STUDIO_CALL start(const StudioStart*){return new(std::nothrow) Source;}
void STUDIO_CALL stop(void* p){delete static_cast<Source*>(p);}
#ifdef JOINT_SHARED
uint32_t openSlot(const char* name,uint32_t index,StudioSharedBufferInfo* info,void* handles[3]){
    return std::strcmp(name,source)?STUDIO_SHARED_FAILED:inheritedSlot(index,info,handles);
}
constexpr uint32_t slots=3;
#endif
uint32_t STUDIO_CALL send(void* p,const StudioBatch* batch){
    auto& sensor=*static_cast<Source*>(p);
    auto& out=batch->ports[0].write;
    const auto frame=batch->frame;
    const auto now=std::llround(batch->seconds*1e9);
    if(out.capacity!=capacity||out.marks)return 0;
#ifdef JOINT_SHARED
    if(!out.device||!out.device->receipts||out.data)return 0;
    if(frame==1||frame==2||frame==9){
        const auto slot=frame==9?2u:uint32_t(frame-1);
        if(out.device->receipts[slot].state!=STUDIO_SHARED_STATE_EMPTY)return 0;
        out.device->next={1,slot,uint32_t(2*sizeof(Row))};
        out.count=frame==9?3:73;
        out.timestampNs=now;
    }else if(frame==3||frame==10){
        out.flags=STUDIO_CLEAR;
        out.timestampNs=now;
    }
#else
    if(!out.data||out.device)return 0;
    constexpr int64_t timeoutNs=20'000'000;
    // The fixture publishes on the same timeline as the presentation.
    // No callback waits for a packet. Explicit clear only on a transition.
    auto clear=[&]{
        if(sensor.online){out.flags=STUDIO_CLEAR;out.timestampNs=now;sensor.online=false;}
    };
    if(sensor.online&&now-sensor.lastNs>timeoutNs)clear();
    if(frame==10){clear();return 1;}
    if(!frame||frame==3||frame==4||frame==5)return 1;
    const auto timestamp=frame==6?now-50'000'000:frame==12?sensor.lastNs-1:now;
    if(timestamp<0||timestamp<=sensor.lastNs||timestamp>now||now-timestamp>timeoutNs)return 1;
    const auto pose=frame==2?Reverse:frame==8?Invalid:frame==9?Turn:frame==13?Missing:Pair;
    out.count=sample(static_cast<Row*>(out.data),pose);
    out.flags=0;
    out.timestampNs=timestamp;
    sensor.online=true;sensor.lastNs=timestamp;
#endif
    return 1;
}
}
extern "C" STUDIO_EXPORT const StudioModule* STUDIO_CALL studio_module_v2(uint32_t abi,uint32_t features){
#ifdef JOINT_SHARED
    static const StudioSharedSource gpu{slots,openSlot};
    constexpr uint32_t feature=STUDIO_FEATURE_SHARED;
    constexpr uint64_t layout=STUDIO_DATA_ID;
    const auto* device=&gpu;
#else
    constexpr uint32_t feature=STUDIO_FEATURE_BATCH,layout=0;
    constexpr const StudioSharedSource* device=nullptr;
#endif
    static const StudioChannel channel{source,format,STUDIO_RESOURCE,sizeof(Row),alignof(Row),capacity,STUDIO_EXPOSE,device};
    static const StudioAccess ports[]={{&channel,STUDIO_WRITE}};
    static const StudioSystem systems[]={{"tracking.frames",STUDIO_BEFORE,0,0.,1,ports,start,stop,send}};
    static const StudioModule module{STUDIO_ABI,sizeof(StudioModule),layout,sizeof(StudioSystem),1,systems,STUDIO_LAYOUT};
    return abi==STUDIO_ABI&&(features&feature)?&module:nullptr;
}
