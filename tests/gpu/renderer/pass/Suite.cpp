// One DLL serves several recording and independent queue contracts. These
// small filters make the selected dispatch and its history observable.
#include "SubmitPass.h"
#include <cstring>

int32_t prepare(const StudioRenderCreate*,void**,bool,uint32_t);
int32_t record(void*,const StudioRenderRecord*);
void commit(void*,const StudioRenderCommit*);
void destroy(void*);
int32_t inherit(void*,uint32_t,const void*,uint32_t);
extern "C" const StudioSubmitPassApi* studioSubmitPass(uint32_t);

namespace {
int32_t create(const StudioRenderCreate* info,void** out){return prepare(info,out,true,0);}
int32_t tint(const StudioRenderCreate* info,void** out){return prepare(info,out,true,1);}
const StudioRenderPassApi filters[]{
    {sizeof(StudioRenderPassApi),STUDIO_RENDER_PASS_ABI,"pigment",17,2,
        STUDIO_PASS_SINGLE,1,1,3,512,0,create,record,commit,destroy,inherit},
    {sizeof(StudioRenderPassApi),STUDIO_RENDER_PASS_ABI,"glaze",17,2,
        STUDIO_PASS_SINGLE,1,1,3,512,0,tint,record,commit,destroy,inherit},
    {sizeof(StudioRenderPassApi),STUDIO_RENDER_PASS_ABI,"duet",18,3,
        STUDIO_PASS_BATCH,2,1,3,512,0,create,record,commit,destroy,inherit}
};
}
extern "C" __declspec(dllexport) const StudioRenderPassApi* studioRenderPassByName(uint32_t abi,const char* name){
    if(abi!=STUDIO_RENDER_PASS_ABI||!name)return nullptr;
    for(const auto& pass:filters)if(!std::strcmp(name,pass.name))return &pass;
    return nullptr;
}
extern "C" __declspec(dllexport) const StudioSubmitPassApi* studioSubmitPassByName(uint32_t abi,const char* name){
    const auto* relay=studioSubmitPass(abi);
    if(!relay||!name)return nullptr;
    if(!std::strcmp(name,relay->name))return relay;
    static const auto echo=[]{
        auto table=*studioSubmitPass(STUDIO_SUBMIT_PASS_ABI);
        table.name="echo";table.contract=19;
        return table;
    }();
    return !std::strcmp(name,echo.name)?&echo:nullptr;
}
