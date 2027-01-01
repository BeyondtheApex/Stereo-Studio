// World-space compression after sparse morphs, corrective skin and arm
// skinning. Source position.w is the full hand mask during upload.
// Three float4 values follow all weights, only on active contact frames.
float4 pressureRead(uint at) {
    return float4(shapeWeights[at],shapeWeights[at+1],shapeWeights[at+2],shapeWeights[at+3]);
}
void applyPressure(inout SurfaceVertex v, uint actor,float mask) {
    if(actor!=0 || mask<=0 || (world.count.w&4)==0)return;
    uint offset=world.count.w>>8;
    float4 source=pressureRead(offset);
    if(source.w<=0)return;
    float4 law=pressureRead(offset+4);
    float3 delta=v.position.xyz-source.xyz;
    float rr=dot(delta,delta);
    float cap=source.w+law.w;
    if(rr>=cap*cap || rr<=1.e-14)return;
    float4 profile=pressureRead(offset+8);
    float radius=sqrt(rr),gap=radius-source.w;
    float3 radial=delta/radius;
    float u=max(0.,1.-gap*gap/(law.w*law.w));
    float freeGap=gap-law.x*u*u*u;
    float slope=1.+6.*law.x*u*u*gap/(law.w*law.w);
    float stop=law.y+law.z*gap;
    float mixWidth=max(0.,profile.x-abs(freeGap-stop));
    float bound=max(freeGap,stop)+.25*mixWidth*mixWidth/profile.x;
    float w=saturate(.5+.5*(freeGap-stop)/profile.x);
    float stretch=lerp(1.,lerp(law.z,slope,w),profile.y);
    float distance=(bound-gap)*profile.y;
    float scale=1.+distance/radius;
    float3 n=v.normal.xyz,t=v.tangent.xyz;
    v.position.xyz+=radial*distance;
    v.normal.xyz=normalize(n+radial*(dot(n,radial)*(scale/stretch-1.)));
    v.tangent.xyz=normalize(scale*t+radial*(dot(t,radial)*(stretch-scale)));
}
