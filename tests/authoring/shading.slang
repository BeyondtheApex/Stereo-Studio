#include "style/Inputs.slangh"

float3 mixFinish(FinishPoint point, uniform float3 hue, uniform float strength) {
    return lerp(point.color,hue,strength);
}

float3 showHands(SurfacePoint point, uniform ObjectTags tags) {
    return float3(tags.handMask-tags.leftHandMask,tags.leftHandMask,tags.nailMask);
}
