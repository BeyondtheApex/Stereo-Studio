#include "style/Inputs.slangh"

float3 cones(RasterPoint point, uniform LinearImage color) {
    float2 domain=point.pixel/(point.size-1.);
    float cosA=domain.y;
    float r=sqrt(saturate(1.-cosA*cosA));
    float c=domain.x*2.-1.;
    float3 n=float3(sqrt(saturate(1.-c*c)),0.,c);
    float3 origin=point.eye==0 ? float3(0) : float3(-.125,1.5,-.375);
    float scale=point.eye==0 ? 1. : .0625;
    float3 center=origin+float3(0.,0.,scale);
    float front=sphereOcclusion(center-origin,n,scale*r);
    float back=sphereOcclusion(center-origin,-n,scale*r);
    float none=sphereOcclusion(center-origin,n,0);
    return float3(front,back,none);
}
