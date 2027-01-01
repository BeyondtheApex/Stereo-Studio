// Independent host data. This module deliberately knows only the public C ABI.
#include "native/Module.h"
#include <new>

namespace {
struct Clock {
    StudioEntity target;
    double rate;
};
void* STUDIO_CALL open(const StudioStart* start){
    const auto target=start->find(start->context,"app","meter");
    if(!target.world||target.world!=start->identity.world)return nullptr;
    return new(std::nothrow) Clock{target,start->identity.fixedHz};
}
void STUDIO_CALL close(void* ptr){delete static_cast<Clock*>(ptr);}
uint32_t STUDIO_CALL emit(void* ptr,const StudioBatch* batch){
    const auto& clock=*static_cast<Clock*>(ptr);
    if(batch->presented||!batch->periodic||batch->frame!=batch->tick||
       batch->seconds!=double(batch->tick)/clock.rate)return 0;
    auto& event=batch->ports[0].write;
    if(!event.capacity)return 1;
    event.marks[0]={clock.target,batch->tick};
    *static_cast<uint64_t*>(event.data)=batch->tick;
    event.count=1;
    return 1;
}
}
extern "C" STUDIO_EXPORT const StudioModule* STUDIO_CALL studio_module_v2(uint32_t abi,uint32_t features){
    static const StudioChannel edge{"clock.tick","u64",STUDIO_EVENT,8,8,1};
    static const StudioAccess output[]={{&edge,STUDIO_WRITE}};
    static const StudioSystem systems[]={
        {"clock.live",STUDIO_BEFORE,STUDIO_LIVE_ONLY,30.,1,output,open,close,emit}
    };
    static const StudioModule module{STUDIO_ABI,sizeof(StudioModule),0,sizeof(StudioSystem),1,systems,STUDIO_LAYOUT};
    return abi==STUDIO_ABI&&(features&STUDIO_FEATURE_EVENTS)?&module:nullptr;
}
