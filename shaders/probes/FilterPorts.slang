// Reflection only. Exercise the production filter adapter, including resources
// which disappear in a shader using fewer inputs or no camera depth.
#include "pass.slang"

float3 probeInputs(RasterPoint point, LinearImage a, LinearImage b, LinearImage c) {
    float depth = styleDepth(point.eye).sample(point.uv);
    return lerp(a.load(point.pixel), b.sample(point.uv), depth) + c.sample(point.uv);
}
STUDIO_RASTER(filter_ports, probeInputs(point, STUDIO_INPUT_A(LinearImage, v.eye),
    STUDIO_INPUT_B(LinearImage, v.eye), STUDIO_INPUT_C(LinearImage, v.eye)))
