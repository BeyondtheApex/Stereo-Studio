#include "Channels.h"
#include <new>

namespace {
void* STUDIO_CALL start(const StudioStart* s){
    if(!s->find(s->context,"meter","auxiliary"))return nullptr;
    return new(std::nothrow) Totals{};
}
void STUDIO_CALL stop(void* p){delete static_cast<Totals*>(p);}
uint32_t STUDIO_CALL aggregate(void* state,const StudioBatch* batch){
    const auto& entries=batch->ports[0].read;
    const auto& delta=batch->ports[0].changes;
    const auto& notifications=batch->ports[1].read;
    auto& result=batch->ports[2].write;
    if(!notifications.count||result.capacity!=1||!notifications.marks[0].correlation)return 0;
    auto& value=*static_cast<Totals*>(state);
    value.count=entries.count;value.sum=0;
    value.updates+=delta.count;
    value.notifications+=notifications.count;
    for(uint32_t i=0;i<entries.count;++i){
        if(!entries.entities[i])return 0;
        value.sum+=static_cast<const uint32_t*>(entries.data)[i];
    }
    *static_cast<Totals*>(result.data)=value;
    result.timestampNs=notifications.timestampNs;
    result.count=1;
    return 1;
}
}
extern "C" STUDIO_EXPORT const StudioModule* STUDIO_CALL studio_module_v2(uint32_t abi,uint32_t features){
    static const StudioAccess ports[]={{&level,STUDIO_READ|STUDIO_WATCH},
        {&changed,STUDIO_READ|STUDIO_WATCH},{&totals,STUDIO_WRITE}};
    static const StudioSystem systems[]={{"meter.sum",STUDIO_AFTER,0,0.,3,ports,start,stop,aggregate}};
    static const StudioModule module{STUDIO_ABI,sizeof(StudioModule),0,sizeof(StudioSystem),1,systems,STUDIO_LAYOUT};
    return abi==STUDIO_ABI&&(features&STUDIO_FEATURE_BATCH)?&module:nullptr;
}
