#include "Payload.slangh"

[shader("closesthit")]
void hitRay(inout SurfaceHit payload, BuiltInTriangleIntersectionAttributes attributes) {
    payload.result = uint4(InstanceID(), PrimitiveIndex(), asuint(RayTCurrent()), InstanceIndex());
}
