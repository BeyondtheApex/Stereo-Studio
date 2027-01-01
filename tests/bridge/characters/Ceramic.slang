#define STUDIO_FILTERED_MAPS
#include "../../../shaders/standard/Lighting.slangh"

// Project response shares light iteration, occlusion and G-buffer outputs.
struct Ceramic : ILightResponse {
    float3 evaluate(Surface s,Incident light) {
        float edge=1.-saturate(dot(s.view,s.normal));
        float lit=saturate(dot(s.normal,light.direction));
        return s.albedo*lerp(.08,.75,smoothstep(.22,.32,lit))+edge*edge*s.custom.xyz;
    }
};
[shader("fragment")]
Guides ceramic(Interpolants i,uint eye:SV_ViewID) {
    Surface s=evaluateSurface(i,eye);
    return guides(i,s,illuminate(s,Ceramic()));
}
