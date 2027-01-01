#include <cstdlib>
#if STUDIO_DELAY
#include <windows.h>
#include <delayimp.h>
#endif
extern "C" __declspec(dllimport) int studioCounter();
// A symbol-resolution fixture, not a render callback. The loader must not
// invoke even a correctly named entry point. A separate test checks the ABI.
extern "C" __declspec(dllexport) void studioRenderPass(){std::abort();}
extern "C" __declspec(dllexport) int result(){
    const auto answer=studioCounter()+STUDIO_BIAS;
#if STUDIO_DELAY
    // A plugin owns any reference acquired by its own delay-load helper.
    if(!__FUnloadDelayLoadedDLL2("render_counter_a.dll"))return -1;
#endif
    return answer;
}
