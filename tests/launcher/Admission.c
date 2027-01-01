// Querying a command provider must be observable independently of the DLL's
// lifetime. A second load has fresh static state and would hide duplicates.
#include "native/Module.h"
#include <stdio.h>

static void* STUDIO_CALL begin(const StudioStart* start){
    puts("unexpected_activation");
    return NULL;
}
static void STUDIO_CALL end(void* ptr){}
static uint32_t STUDIO_CALL step(void* ptr,const StudioBatch* batch){return 0;}

STUDIO_EXPORT const StudioModule* STUDIO_CALL studio_module_v2(uint32_t abi,uint32_t features){
    static const StudioChannel cmd={"test.cmd","u32",STUDIO_COMMAND,4,4,1,STUDIO_ACCEPT};
    static const StudioAccess access[]={{&cmd,STUDIO_READ|STUDIO_WATCH}};
    static const StudioSystem systems[]={{"test.probe",STUDIO_BEFORE,0,0.,1,access,begin,end,step}};
    static const StudioModule module={STUDIO_ABI,sizeof(StudioModule),0,sizeof(StudioSystem),
                                      1,systems,STUDIO_LAYOUT};
    puts("queried_once");
    return abi==STUDIO_ABI&&(features&STUDIO_FEATURE_BATCH)?&module:NULL;
}
