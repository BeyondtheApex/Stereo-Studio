#include "../../creation/styles/coverage.slangh"

float3 skinAtlas(SurfacePoint point, uniform ObjectTags tags, uniform SurfaceCoverage coverage) {
    float zone=coverage.weight;
    float2 local=point.uv*32.;
    if(zone<.95||any(local<0.)||any(local>=32.))return float3(0.);
    float id=1.+floor(local.x)+32.*floor(local.y);
    return float3(id/16.,frac(local));
}

float3 skinProbe(SurfacePoint point, uniform ObjectTags tags, uniform SurfaceCoverage coverage) {
    float zone=coverage.weight;
    float2 x=ddx(point.uv),y=ddy(point.uv);
    float footprint=sqrt(abs(x.x*y.y-x.y*y.x))*2048.;
    return tags.actor?float3(zone,footprint,point.roughness):float3(0.);
}

float3 labelAtlas(SurfacePoint point, uniform ObjectTags tags, uniform uint side) {
    float2 q=point.uv*32.;
    if(handCoverage(tags,side)<.95)return float3(0.);
    if(tags.nailMask>0.)return float3(0.,saturate(point.uv));
    if(any(q<0.)||any(q>=32.))return float3(0.);
    return float3((1.+floor(q.x)+32.*floor(q.y))/16.,frac(q));
}

float3 labelCoverage(SurfacePoint point, uniform ObjectTags tags, uniform uint side) {
    float w=handCoverage(tags,side);
    return float3(w,min(w,tags.leftHandMask),w*tags.nailMask);
}
