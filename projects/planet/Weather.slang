#include "Medium.slangh"
[[vk::binding(4)]] [[vk::image_format("r16f")]] RWTexture3D<float> opticalDepth;
// Integrate columns parallel to sunlight. The two eyes share the cache,
// including penumbra and storm position. The camera never anchors the field.
[shader("compute")]
[numthreads(8,8,1)]
void illuminate(uint3 id:SV_DispatchThreadID){
    uint nx,ny,nz;opticalDepth.GetDimensions(nx,ny,nz);
    if(id.x>=nx||id.y>=ny||frame[4].w>130.||disabled(4)||disabled(2))return;
    float2 foot=LightBase.xy+(float2(id.xy)+.5)/float2(nx,ny)*LightSpan.xy;
    float dz=LightSpan.z/float(nz),sum=0.;
    for(int k=int(nz)-1;k>=0;--k){
        float y=LightBase.z+(k+.5)*dz;
        float2 xz=foot+y*skyKey().xz/skyKey().y;
        float3 p=float3(xz.x,y,xz.y);
        float thickness=density(p,heightOf(p),.15,false).extinction*dz/skyKey().y;
        opticalDepth[uint3(id.xy,k)]=min(20.,sum+.5*thickness);
        sum+=thickness;
    }
}
