// Packed pose layout shared with the native producer.
#include "../../shaders/poseLayout.slangh"

float4 interpolateRotation(float4 q, float4 p, float t) {
    if(t==0.f) return q;
    float cosine=dot(q,p);
    if(cosine<0.f) p=-p;
    cosine=abs(cosine);
    if(cosine>=.9995f) return normalize(lerp(q,p,t));
    float angle=acos(cosine);
    return normalize(q*sin((1.f-t)*angle)+p*sin(t*angle));
}

float4 interpolatePoint(float4 q,float4 p,float t) {
    // w is inverse mass, not another coordinate.
    return float4(lerp(q.xyz,p.xyz,t),p.w);
}

void sampleRigid(ByteAddressBuffer a,ByteAddressBuffer b,RWByteAddressBuffer poses,uint i,float t){
    // Compatibility records precede the status and velocity fields.
    // The presentation buffer is not a solver input.
    const uint prefix=STUDIO_POSE_STATUS/STUDIO_POSE_STRIDE;
    uint address=i<prefix?STUDIO_POSE_STRIDE*i:STUDIO_POSE_EXTRA+STUDIO_POSE_STRIDE*(i-prefix);
    uint status=a.Load(STUDIO_POSE_STATUS)|b.Load(STUDIO_POSE_STATUS);
    if(i==0){
        poses.Store2(STUDIO_POSE_STATUS,uint2(status,0));
        poses.Store4(STUDIO_POSE_VELOCITY,0);
        poses.Store4(STUDIO_POSE_VELOCITY+16,0);
        poses.Store4(STUDIO_POSE_VELOCITY+32,0);
    }
    if(status==0){
        float4 rotation=interpolateRotation(asfloat(a.Load4(address)),asfloat(b.Load4(address)),t);
        float3 position=lerp(asfloat(a.Load3(address+STUDIO_POSE_XYZ)),asfloat(b.Load3(address+STUDIO_POSE_XYZ)),t);
        poses.Store4(address,asuint(rotation));
        poses.Store3(address+STUDIO_POSE_XYZ,asuint(position));
    }
}

void samplePoint(ByteAddressBuffer a,ByteAddressBuffer b,RWByteAddressBuffer dst,uint row,float t){
    const uint address=16u*row;
    float4 src=asfloat(a.Load4(address));
    float4 next=asfloat(b.Load4(address));
    dst.Store4(address,asuint(interpolatePoint(src,next,t)));
}
