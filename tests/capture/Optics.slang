#include "style/Inputs.slangh"

float3 chart(RasterPoint point, uniform LinearImage src) {
    uint x=uint(point.pixel.x),y=uint(point.pixel.y);
    uint phase=y<80u?x:x+y;
    float value=x<80u?.5:((phase&1u)!=0?.875:.125);
    return float3(value*(point.eye==0u?1.:.5));
}

float3 signedRadius(RasterPoint point, uniform FieldImage source) {
    float value=source.load(floor(point.pixel*.5)).w;
    return float3(max(value,0.),max(-value,0.),(point.eye==1u)?1.:0.);
}

float3 wedge(RasterPoint point, uniform LinearImage source) {
    uint i=(uint(point.pixel.x)+point.eye)%1025u;
    float small=float(i)/16777216.;
    return float3(small,-small,1.+float(i)/1024.);
}
