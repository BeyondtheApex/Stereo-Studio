// Standalone C producer. No engine imports, registry or compiler-specific types.
#include "native/Interaction.h"
#include <stdlib.h>

static void* STUDIO_CALL start(const StudioStart* start) {
    StudioWorld* copy=(StudioWorld*)malloc(sizeof(StudioWorld));
    if(copy)*copy=start->identity;
    return copy;
}
static void STUDIO_CALL stop(void* memory){free(memory);}

static uint32_t STUDIO_CALL calibrate(void* memory,const StudioBatch* batch){
    const StudioControlView* in=(const StudioControlView*)batch->ports[0].read.data;
    StudioWrite* command=&batch->ports[1].write;
    StudioEdits* out=(StudioEdits*)command->data;
    const StudioWorld* world=(const StudioWorld*)memory;
    if(world->replay||world->world!=(uint64_t)in->version.world||
       world->generation!=(uint64_t)in->version.generation||
       in->version.world!=in->previous.logical.world||
       in->sample.tick!=in->previous.tick)return 0;
    const StudioRecordedControl* hand=&in->sample.right;
    if(in->sample.has_right&&hand->targeted&&!hand->cancelled){
        command->count=1;
        out->source=in->version;
        out->mask=STUDIO_RIGHT;
        out->right.position[0]=hand->position[0]+0.015625f;
        out->right.position[1]=hand->position[1];
        out->right.position[2]=hand->position[2];
        out->right.pressed=hand->pressed;
        out->right.weight=hand->weight;
        if(hand->has_rotation){
            out->right.has_rotation=1;
            for(unsigned i=0;i<4;++i)out->right.rotation[i]=hand->rotation[i];
        }
    }
    return 1;
}

STUDIO_EXPORT const StudioModule* STUDIO_CALL studio_module_v2(uint32_t abi,uint32_t features){
    static const StudioAccess access[]={{&studio_control_sample,STUDIO_READ},{&studio_control_edits,STUDIO_WRITE}};
    static const StudioSystem systems[]={{"calibrate",STUDIO_BEFORE,STUDIO_LIVE_ONLY,0.,2,access,start,stop,calibrate}};
    static const StudioModule module={
        STUDIO_ABI,sizeof(StudioModule),STUDIO_DATA_ID,sizeof(StudioSystem),1,systems,STUDIO_LAYOUT
    };
    return abi==STUDIO_ABI&&(features&STUDIO_FEATURE_BATCH)?&module:NULL;
}
