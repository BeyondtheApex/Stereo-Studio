// No graphics, solver or ECS import. The engine offers only a C ABI.
#include "native/Module.h"
#include "runtime/solver/Records.h"
#include <stdlib.h>
#include <string.h>

static void* STUDIO_CALL start(const StudioStart* s){
    StudioEntity hand=s->find(s->context,"control","hand");
    if(!hand.world)return NULL;
    StudioEntity* owner=(StudioEntity*)malloc(sizeof(hand));
    if(owner)*owner=hand;
    return owner;
}
static void STUDIO_CALL stop(void* state){free(state);}
static uint32_t STUDIO_CALL observe(void* state,const StudioBatch* b){
    const StudioRows* feedback=&b->ports[0].read;
    StudioWrite* receipt=&b->ports[1].write;
    if(feedback->count!=1||receipt->capacity!=1||!feedback->marks)return 0;
    const StudioMark* mark=feedback->marks;
    const StudioEntity* owner=(const StudioEntity*)state;
    const StudioMotionSample* value=(const StudioMotionSample*)feedback->data;
    if(mark->target.world!=owner->world||mark->target.key!=owner->key||
       mark->correlation!=b->tick||value->tick!=b->tick||!value->generation||!value->topology)return 0;
    memcpy(receipt->data,value,sizeof(*value));
    receipt->timestampNs=feedback->timestampNs;
    receipt->count=1;
    return 1;
}
STUDIO_EXPORT const StudioModule* STUDIO_CALL studio_module_v2(uint32_t abi,uint32_t features){
    static const StudioChannel feedback={"solver.feedback",STUDIO_MOTION_FORMAT,STUDIO_EVENT,
        sizeof(StudioMotionSample),8,1,STUDIO_ACCEPT};
    static const StudioChannel receipt={"solver.receipt",STUDIO_MOTION_FORMAT,STUDIO_RESOURCE,
        sizeof(StudioMotionSample),8,1,STUDIO_EXPOSE};
    static const StudioAccess ports[]={{&feedback,STUDIO_READ|STUDIO_WATCH},{&receipt,STUDIO_WRITE}};
    static const StudioSystem systems[]={{"solver.observe",STUDIO_BEFORE,0,0.,2,ports,start,stop,observe}};
    static const StudioModule module={STUDIO_ABI,sizeof(StudioModule),0,sizeof(StudioSystem),1,systems,STUDIO_LAYOUT,0,NULL};
    return abi==STUDIO_ABI&&(features&STUDIO_FEATURE_EVENTS)?&module:NULL;
}
