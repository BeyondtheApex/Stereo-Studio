#include "SubmitPass.h"

namespace prism {
extern const StudioSubmitPassApi api;
void release() noexcept;
}

#ifdef PRISM_DLL
extern "C" __declspec(dllexport) const StudioSubmitPassApi* studioSubmitPass(uint32_t abi){
#else
extern "C" const StudioSubmitPassApi* studioDirectSubmitPass(uint32_t abi){
#endif
    return abi==STUDIO_SUBMIT_PASS_ABI?&prism::api:nullptr;
}

#ifdef PRISM_DLL
extern "C" __declspec(dllexport) void studioReleaseGate(){
#else
extern "C" void studioDirectReleaseGate(){
#endif
    prism::release();
}
