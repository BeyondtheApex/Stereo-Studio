#include "Payload.slangh"

[shader("miss")]
void missRay(inout SurfaceHit payload) {
    payload.result = 0xffffffffu;
}
