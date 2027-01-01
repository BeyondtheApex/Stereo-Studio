#ifdef STUDIO_CUSTOM_SURFACE
#include "surfacePrograms.slangh"
Subjects styleSubjects() {
    return Subjects(Subject(world.prop.xyz,world.prop.w),Subject(world.hand.xyz,world.hand.w));
}
StyleLighting styleLighting() { return StyleLighting(world.keyRGB,world.key.w,world.control.y); }
float3 styleSurface(SurfacePoint point,ObjectTags tags) {
#include "surfaceBindings.slangh"
    return point.color;
}
#endif
// Linear scene light, before sensor output and display development.
float3 customSurface(float3 color,float3 albedo,float3 position,float3 normal,float3 view,float3 light,
                     float roughness,float metallic,float visibility,float occlusion,float2 uv,
                     uint kind,bool actor,uint eye,float time,float amount,float3 localPosition,
                     float handMask,float leftHandMask,float nailMask) {
#ifdef STUDIO_CUSTOM_SURFACE
    SurfacePoint point={color,albedo,position,normal,view,light,roughness,metallic,visibility,
                        occlusion,uv,eye,time,amount,localPosition};
    ObjectTags tags={kind,actor,handMask,leftHandMask,nailMask};
    return styleSurface(point,tags);
#else
    return color;
#endif
}
