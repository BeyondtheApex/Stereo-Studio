#include "RenderPass.h"

int32_t prepare(const StudioRenderCreate*,void**,bool,uint32_t);
int32_t record(void*,const StudioRenderRecord*);
void commit(void*,const StudioRenderCommit*);
void destroy(void* context);
int32_t inherit(void*,uint32_t,const void*,uint32_t);

namespace {
int32_t create(const StudioRenderCreate* info,void** out){
#ifdef REPLACEMENT
    return prepare(info,out,PASS_HISTORY,1);
#else
    return prepare(info,out,PASS_HISTORY,0);
#endif
}
const StudioRenderPassApi api{sizeof(StudioRenderPassApi),STUDIO_RENDER_PASS_ABI,PASS_NAME,17,2,
    PASS_MODE,PASS_BATCH,PASS_HISTORY,3,PASS_HISTORY?512u:0u,PASS_HISTORY?0u:256u,
    create,record,commit,destroy,PASS_HISTORY?inherit:nullptr};
}
extern "C" __declspec(dllexport) const StudioRenderPassApi* studioRenderPass(uint32_t abi){
    return abi==STUDIO_RENDER_PASS_ABI?&api:nullptr;
}
