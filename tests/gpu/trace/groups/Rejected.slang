#include "Garden.slang"

// Each entry is independently valid. They must be rejected when linked
// with the Garden records, before a Vulkan pipeline can see the bad call.
[shader("raygeneration")]
void outOfBounds() {
    Payload p;
    p.value=0;
    TraceRay(world,RAY_FLAG_NONE,3,2,0,0,primary(0),p);
    output[DispatchRaysIndex().xy]=p.value;
}
[shader("raygeneration")]
void badMissIndex() {
    Payload p;
    p.value=0;
    TraceRay(world,RAY_FLAG_NONE,3,0,0,1,primary(0),p);
    output[DispatchRaysIndex().xy]=p.value;
}
[shader("raygeneration")]
void dynamicIndex() {
    Payload p;
    p.value=0;
    TraceRay(world,RAY_FLAG_NONE,3,DispatchRaysIndex().x&1,0,0,primary(0),p);
    output[DispatchRaysIndex().xy]=p.value;
}

struct Wrong { uint4 value; };
[shader("miss")]
void wrongPayload(inout Wrong p) { p.value=1; }
[shader("callable")]
void wrongCallable(inout Wrong d) { d.value=1; }
struct WrongAttributes { uint2 uv; };
[shader("intersection")]
void wrongAttributes() {
    WrongAttributes a;
    a.uv=1;
    ReportHit(.5,1,a);
}
