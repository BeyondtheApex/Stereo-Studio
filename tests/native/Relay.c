#include "Channels.h"
#include <stdlib.h>

// Attach one value per target. Multiple commands for the same entity in
// one admission preserve each notification but commit only its final state.
static void* STUDIO_CALL start(const StudioStart* s){
    StudioEntity* target=(StudioEntity*)malloc(sizeof(StudioEntity));
    if(target){
        *target=s->find(s->context,"meter","primary");
        if(!target->world){free(target);return NULL;}
    }
    return target;
}
static void STUDIO_CALL stop(void* state){free(state);}
static uint32_t STUDIO_CALL relay(void* state,const StudioBatch* batch){
    const StudioRows* commands=&batch->ports[0].read;
    const StudioRows* existing=&batch->ports[1].read;
    StudioWrite* values=&batch->ports[1].write;
    StudioWrite* events=&batch->ports[2].write;
    if(!commands->count||commands->count>events->capacity)return 0;
    for(uint32_t i=0;i<commands->count;++i){
        LevelChange next=((const LevelChange*)commands->data)[i];
        StudioMark mark=commands->marks[i];
        if(!mark.target.world)mark.target=*(const StudioEntity*)state;
        events->marks[i]=mark;
        ((uint32_t*)events->data)[i]=next.level;
        ++events->count;
        uint32_t index=0;
        while(index<values->count&&values->marks[index].target.key!=mark.target.key)++index;
        if(next.remove){
            uint32_t j=0;
            while(j<existing->count&&existing->entities[j].key!=mark.target.key)++j;
            if(j==existing->count){
                if(index<values->count){
                    --values->count;
                    values->marks[index]=values->marks[values->count];
                    ((uint32_t*)values->data)[index]=((uint32_t*)values->data)[values->count];
                }
                continue;
            }
            mark.operation=STUDIO_REMOVE;
        }
        if(index==values->count)++values->count;
        values->marks[index]=mark;
        ((uint32_t*)values->data)[index]=next.level;
    }
    values->timestampNs=events->timestampNs=commands->timestampNs;
    return 1;
}
STUDIO_EXPORT const StudioModule* STUDIO_CALL studio_module_v2(uint32_t abi,uint32_t features){
    static const StudioAccess ports[]={{&request,STUDIO_READ|STUDIO_WATCH},
        {&level,STUDIO_READ|STUDIO_WRITE},{&changed,STUDIO_WRITE}};
    static const StudioSystem systems[]={{"meter.relay",STUDIO_BEFORE,0,0.,3,ports,start,stop,relay}};
    static const StudioObject objects[]={{"meter","primary"},{"meter","auxiliary"}};
    static const StudioModule module={STUDIO_ABI,sizeof(StudioModule),0,sizeof(StudioSystem),1,systems,STUDIO_LAYOUT,2,objects};
    return abi==STUDIO_ABI&&(features&STUDIO_FEATURE_EVENTS)?&module:NULL;
}
