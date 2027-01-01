#include "pass.slang"
[shader("fragment")]
float4 verifyLayout(Screen v):SV_Target0 {
    DepthImage depth={zBuffer,world.info.xy,v.eye};
    SurfaceDepth scene={depth,world.inverseVP[v.eye],world.eyes[v.eye].xyz};
    return packOutput(scene.positionAt(v.uv));
}
