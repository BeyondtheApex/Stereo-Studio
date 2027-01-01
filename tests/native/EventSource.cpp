// Standalone ABI fixture. A public pipe input can drive a private event;
// an independent native pulse and two authors exercise the same registry.
#include "native/Module.h"
#include <cstring>
#include <new>

namespace {
constexpr StudioChannel a{"local.a","u32",STUDIO_EVENT,4,4,4};
constexpr StudioChannel b{"local.b","u32",STUDIO_EVENT,4,4,8};
constexpr StudioChannel fire{"local.fire","u32",STUDIO_EVENT,4,4,8,STUDIO_ACCEPT|STUDIO_EXPOSE};
constexpr StudioChannel merged{"local.merged","u32",STUDIO_EVENT,4,4,4};
constexpr StudioChannel shared{"local.shared","u32",STUDIO_EVENT,4,4,4,STUDIO_EXPOSE};
constexpr StudioChannel orphan{"local.orphan","u32",STUDIO_EVENT,4,4,4};
constexpr StudioChannel burst{"local.burst","u32",STUDIO_EVENT,4,4,4096};
constexpr StudioChannel retained{"local.retained","u32",STUDIO_EVENT,4,4,4096,STUDIO_EXPOSE};
constexpr StudioChannel tooLarge{"local.heavy","u32",STUDIO_EVENT,4,4,8000000};

using Observer=void(STUDIO_CALL *)(uint32_t,const StudioBatch*);
Observer observe{}; // installed before loading systems, immutable until close
void* STUDIO_CALL open(const StudioStart* start){
    return new(std::nothrow) StudioEntity{start->identity.world,start->identity.entity};
}
void STUDIO_CALL close(void* p){delete static_cast<StudioEntity*>(p);}

bool emit(StudioWrite& out,StudioEntity object,uint32_t count,uint32_t first){
    if(!out.capacity)return !out.data&&!out.marks;
    if(count>out.capacity||!out.data||!out.marks)return false;
    for(uint32_t i=0;i<count;++i){
        auto& mark=out.marks[i];
        if(mark.target.world||mark.target.key||mark.correlation||mark.operation||mark.reserved)return false;
        mark={object,first+i};
        static_cast<uint32_t*>(out.data)[i]=first+i;
    }
    out.count=count;
    return true;
}
uint32_t STUDIO_CALL source(void* p,const StudioBatch* batch){
    if(observe)observe(STUDIO_BEFORE,batch);
    if(batch->frame%4!=1)return 1;
    auto self=*static_cast<StudioEntity*>(p);
    return emit(batch->ports[0].write,self,2,11)&&emit(batch->ports[1].write,self,1,13)&&
           emit(batch->ports[2].write,self,2,31);
}
uint32_t STUDIO_CALL second(void* p,const StudioBatch* batch){
    return batch->frame%4!=1||emit(batch->ports[0].write,*static_cast<StudioEntity*>(p),2,21);
}
uint32_t STUDIO_CALL forward(void*,const StudioBatch* batch){
    auto& in=batch->ports[0].read;
    auto& out=batch->ports[1].write;
    if(!out.capacity)return !out.data&&!out.marks;
    if(!in.count||in.count>out.capacity)return 0;
    std::memcpy(out.data,in.data,in.count*sizeof(uint32_t));
    std::memcpy(out.marks,in.marks,in.count*sizeof(StudioMark));
    out.count=in.count;
    out.timestampNs=in.timestampNs;
    return 1;
}
uint32_t STUDIO_CALL read(void*,const StudioBatch* batch){
    if(observe)observe(STUDIO_AFTER,batch);
    return batch->ports[0].read.count!=0;
}
uint32_t STUDIO_CALL background(void*,const StudioBatch* batch){
    if(observe)observe(STUDIO_ASYNC,batch);
    return batch->ports[0].read.count!=0;
}
}

extern "C" STUDIO_EXPORT void STUDIO_CALL studio_events_observe(Observer test){observe=test;}
extern "C" STUDIO_EXPORT const StudioModule* STUDIO_CALL studio_module_v2(uint32_t abi,uint32_t features){
    constexpr auto watch=STUDIO_READ|STUDIO_WATCH;
    static const StudioAccess output[]={{&a,STUDIO_WRITE},{&merged,STUDIO_WRITE},
        {&shared,STUDIO_WRITE},{&burst,STUDIO_WRITE},{&tooLarge,STUDIO_WRITE},{&retained,STUDIO_WRITE}};
    static const StudioAccess relay[]={{&fire,watch},{&b,STUDIO_WRITE}};
    static const StudioAccess extra[]={{&merged,STUDIO_WRITE}};
    static const StudioAccess consumer[]={{&shared,watch},{&orphan,watch}};
    static const StudioAccess inbox[]={{&shared,watch}};
    static const StudioSystem systems[]={
        {"local.source",STUDIO_BEFORE,0,0,6,output,open,close,source},
        {"local.relay",STUDIO_BEFORE,0,0,2,relay,open,close,forward},
        {"local.other",STUDIO_AFTER,0,0,1,extra,open,close,second},
        {"local.reader",STUDIO_AFTER,0,0,2,consumer,open,close,read},
        {"local.observer",STUDIO_ASYNC,0,0,1,inbox,open,close,background}
    };
    static const StudioModule module{STUDIO_ABI,sizeof(StudioModule),0,sizeof(StudioSystem),5,systems,STUDIO_LAYOUT};
    return abi==STUDIO_ABI&&(features&STUDIO_FEATURE_EVENTS)&&(features&STUDIO_FEATURE_ASYNC)?&module:nullptr;
}
