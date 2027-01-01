#include "Scene.slangh"
[[vk::binding(8)]] RaytracingAccelerationStructure world;
[[vk::binding(9)]] Texture2D<float4> sky;
[[vk::binding(10)]] Texture2D<float4> irradiance;
[[vk::binding(11)]] Texture2D<float4> dfg;
[[vk::binding(12)]] SamplerState horizon;
[[vk::binding(13)]] SamplerState linearClamp;
[[vk::binding(14)]] Texture2D<float4> base;
[[vk::binding(15)]] Texture2D<float4> normal;
[[vk::binding(16)]] Texture2D<float4> specular;
[[vk::binding(17)]] Texture2D<float4> emission;
[[vk::binding(18)]] Texture2D<float> depth;
[[vk::binding(19)]] Texture2D<float4> pane;
[[vk::binding(20)]] Texture2D<float4> tint;
[[vk::binding(21)]] Texture2D<float> paneDepth;
[[vk::binding(22)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> directOut;
[[vk::binding(23)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> indirectOut;
[[vk::binding(24)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> guides;
[[vk::binding(25)]] [[vk::image_format("rg16f")]] RWTexture2D<float2> velocity;
[[vk::binding(26)]] [[vk::image_format("r32f")]] RWTexture2D<float> deviceZ;
[[vk::binding(27)]] [[vk::image_format("r8")]] RWTexture2D<float> reactive;
[[vk::binding(28)]] StructuredBuffer<uint4> lightGrid;
[[vk::binding(29)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> specOut;
[[vk::binding(30)]] StructuredBuffer<uint> noise;
[[vk::binding(34)]] Texture2D<float4> previousSurface;
[[vk::binding(35)]] Texture2D<uint> previousVisibility;
[[vk::binding(36)]] Texture2D<uint> previousExtra;
[[vk::binding(37)]] [[vk::image_format("r32ui")]] RWTexture2D<uint> visibilityOut;
[[vk::binding(39)]] [[vk::image_format("rg16f")]] RWTexture2D<float2> surfaceMotion;
[[vk::binding(38)]] [[vk::image_format("r32ui")]] RWTexture2D<uint> extraOut;
struct Controls {uint eye;uint lightCount;};
[[vk::push_constant]] ConstantBuffer<Controls> config;

float2 latlong(float3 v){
    return float2(atan2(v.z,v.x)*(.5/PI)+.5,acos(clamp(v.y,-1.,1.))/PI);
}
float3 environment(float3 dir,float rough){
    return sky.SampleLevel(horizon,latlong(dir),rough*6).rgb;
}
float3 diffuseEnv(float3 n){return irradiance.SampleLevel(horizon,latlong(n),0).rgb;}
float3 solar(){return frame[4].w*float3(1,.841,.64);}
float3 daylight(float3 dir){
    float sun=saturate(dot(dir,unit(frame[4].xyz)));
    return environment(dir,0)+solar()*(.85*pow(sun,256)+8*smoothstep(.99993,.99999,sun));
}
uint hash(uint x){
    x^=x>>16;x*=0x7feb352du;x^=x>>15;x*=0x846ca68bu;return x^(x>>16);
}
float2 random2(uint seed,uint i){
    uint h=hash(seed);
    return frac(float2(h&65535u,h>>16)/65536.+float(i)*float2(.75487767,.56984029));
}
float2 phase(uint2 p,uint index){
    uint a=noise[(p.x&63u)+64*(p.y&63u)];
    return frac((float2(a&65535u,a>>16)+.5)/4096.+float(index)*float2(.75487767,.56984029));
}
float3 basis(float3 n,float3 p){
    float s=n.z>=0?1:-1;
    float a=-1/(s+n.z),b=n.x*n.y*a;
    return p.x*float3(1+s*n.x*n.x*a,s*b,-s*n.x)+p.y*float3(b,s+n.y*n.y*a,-n.y)+p.z*n;
}
float2 disk(float2 u){
    float s,c;
    sincos(2*PI*u.x,s,c);
    return sqrt(u.y)*float2(c,s);
}
float3 fresnel(float3 f,float vh){
    float x=1-saturate(vh),t=x*x;
    return f+(1-f)*t*t*x;
}
float3 brdf(Surface s,float3 V,float3 L){
    float nl=saturate(dot(s.n,L));
    float nv=max(.001,dot(s.n,V));
    float3 H=unit(V+L);
    float nh=saturate(dot(s.n,H)),vh=saturate(dot(V,H));
    float a=max(.006,s.rough*s.rough),a2=a*a;
    float d=1+nh*nh*(a2-1);
    float D=a2/(PI*d*d);
    float G=.5/max(.0001,nl*sqrt(nv*nv*(1-a2)+a2)+nv*sqrt(nl*nl*(1-a2)+a2));
    float3 F=fresnel(s.f0,vh);
    return nl*(s.albedo/PI+F*(D*G));
}

// The TLAS custom index and the firstInstance field use the same monotonically
// assigned object ID. PrimitiveIndex is always local to one glTF primitive.
struct Hit {uint object;uint primitive;float2 bary;float t;};
struct Triangle {Vertex a,b,c;float3 w;};
Triangle triangle(Obj o,uint prim,float2 bary){
    uint k=o.mesh.y+3*prim;
    Triangle t;
    t.a=vertices[o.mesh.x+indices[k]];t.b=vertices[o.mesh.x+indices[k+1]];t.c=vertices[o.mesh.x+indices[k+2]];
    t.w=float3(1-bary.x-bary.y,bary);
    return t;
}
float2 surfaceUV(Triangle t){return t.w.x*uvOf(t.a)+t.w.y*uvOf(t.b)+t.w.z*uvOf(t.c);}
bool covered(uint i,uint primitive,float2 bary){
    Obj o=objects[i];
    Material m=materials[o.mesh.w];
    float alpha=m.base.w;
    if(m.tex.x>=0)alpha*=texel(m.tex.x,surfaceUV(triangle(o,primitive,bary)),0).a;
    return !cutout(m,alpha);
}
bool shadow(float3 P,float3 L,float distance,uint mask=9){
    RayDesc ray;
    ray.Origin=P;ray.Direction=L;ray.TMin=.001;ray.TMax=distance;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(world,RAY_FLAG_NONE,mask,ray);
    while(q.Proceed()){
        if(q.CandidateType()==CANDIDATE_NON_OPAQUE_TRIANGLE&&
           covered(q.CandidateInstanceID(),q.CandidatePrimitiveIndex(),q.CandidateTriangleBarycentrics()))
            q.CommitNonOpaqueTriangleHit();
    }
    return q.CommittedStatus()==COMMITTED_TRIANGLE_HIT;
}
Hit nearest(float3 P,float3 L,float limit){
    RayDesc ray;
    ray.Origin=P;ray.Direction=L;ray.TMin=.001;ray.TMax=limit;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(world,RAY_FLAG_NONE,9,ray);
    while(q.Proceed()){
        if(q.CandidateType()==CANDIDATE_NON_OPAQUE_TRIANGLE&&
           covered(q.CandidateInstanceID(),q.CandidatePrimitiveIndex(),q.CandidateTriangleBarycentrics()))
            q.CommitNonOpaqueTriangleHit();
    }
    Hit h;
    h.t=-1;h.object=0;h.primitive=0;h.bary=0;
    if(q.CommittedStatus()==COMMITTED_TRIANGLE_HIT){
        h.object=q.CommittedInstanceID();h.primitive=q.CommittedPrimitiveIndex();
        h.bary=q.CommittedTriangleBarycentrics();h.t=q.CommittedRayT();
    }
    return h;
}
// Each texel estimate uses the actual triangle UV area and instance
// transform. The cone footprint is shared by all maps of one hit.
Surface evaluate(Hit h,float3 V,float cone,out float3 face){
    Obj o=objects[h.object];
    Material m=materials[o.mesh.w];
    Triangle t=triangle(o,h.primitive,h.bary);
    float2 uv=surfaceUV(t);
    float3 n=normalOf(o,t.a.n.xyz*t.w.x+t.b.n.xyz*t.w.y+t.c.n.xyz*t.w.z);
    float3 a=transform(o,t.a.p.xyz);
    float3 area=cross(transform(o,t.b.p.xyz)-a,transform(o,t.c.p.xyz)-a);
    face=unit(area);
    if(dot(face,V)<0)face=-face;
    float2 u=uvOf(t.b)-uvOf(t.a),v=uvOf(t.c)-uvOf(t.a);
    float ratio=abs(u.x*v.y-u.y*v.x)/max(length(area),1.e-10);
    float density=sqrt(ratio/max(.1,abs(dot(face,V))));
    float4 tan=t.a.t*t.w.x+t.b.t*t.w.y+t.c.t*t.w.z;
    float4 tangent=float4(tangentOf(o,tan.xyz),tan.w*o.center.w);
    float lod=clamp(log2(max(1.,cone*density*m.mode.z)),0.,6.);
    Surface s=decode(m,m.base*texel(m.tex.x,uv,lod),texel(m.tex.y,uv,lod),
        texel(m.tex.z,uv,lod).rgb,texel(m.tex.w,uv,lod).rgb,n,tangent);
    if(dot(s.n,face)<0)s.n=-s.n;
    return s;
}

uint4 candidates(float3 P){
    float4 bounds=asfloat(lightGrid[0]);
    uint3 dims=lightGrid[1].xyz;
    int3 cell=int3(floor(P*bounds.w-bounds.xyz));
    if(any(cell<0)||any(uint3(cell)>=dims))return uint4(0);
    return lightGrid[2+cell.x+dims.x*(cell.y+dims.y*cell.z)];
}
// One group builds a 128-light visibility bitset against the world-space bounds
// of the surfaces in the tile. The scalar candidate loop is uniform within it.
groupshared uint lowerBound[3];
groupshared uint upperBound[3];
groupshared uint lightMask[4];
uint ordered(float x){uint u=asuint(x);return (u&0x80000000u)!=0?~u:u^0x80000000u;}
float unpackFloat(uint u){return asfloat((u&0x80000000u)!=0?u^0x80000000u:~u);}
void findLights(float3 p,bool valid,uint lane){
    if(lane<3){lowerBound[lane]=0xffffffffu;upperBound[lane]=0;}
    if(lane<4)lightMask[lane]=0;
    GroupMemoryBarrierWithGroupSync();
    if(valid){
        [unroll] for(uint k=0;k<3;k++){
            InterlockedMin(lowerBound[k],ordered(p[k]));
            InterlockedMax(upperBound[k],ordered(p[k]));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if(lowerBound[0]!=0xffffffffu){
        float3 lo,hi;
        [unroll] for(uint j=0;j<3;j++){lo[j]=unpackFloat(lowerBound[j]);hi[j]=unpackFloat(upperBound[j]);}
        for(uint i=lane;i<config.lightCount;i+=64){
            float4 l=lights[i].position;
            float3 d=l.xyz-clamp(l.xyz,lo,hi);
            if(dot(d,d)<l.w*l.w)InterlockedOr(lightMask[i/32],1u<<(i%32));
        }
    }
    GroupMemoryBarrierWithGroupSync();
}
// Seven tagged visibility decisions plus their age. Save only the result
// of the binary shadow test. The current BRDF, distance, light colour and
// intensity are recomputed even for a successful reuse.
struct Cache {uint2 old,updated;uint next,hits;};
Cache emptyCache(){
    Cache c;
    c.old=0;c.updated=0;c.next=c.hits=0;
    return c;
}
Cache reprojectLights(uint2 pixel,uint index,float2 delta,float expectedZ,float3 normal){
    Cache c=emptyCache();
    if(!enabled(REUSE)||index==0||!enabled(LOCAL_SHADOW))return c;
    uint tile=hash((pixel.x>>4)+((pixel.y>>3)*127u));
    if(((index+tile)&3u)==0u)return c;
    float2 prev=float2(pixel)+.5+delta+frame[2].xy-frame[2].zw;
    if(any(prev<0)||any(prev>=frame[0].xy))return c;
    int2 pos=int2(prev);
    float4 prior=previousSurface[pos];
    if(abs(prior.z-expectedZ)>.003+.0015*expectedZ||dot(normal,unoct(prior.xy))<.95)return c;
    uint high=previousExtra[pos];
    uint age=(high>>24)&7u;
    if(age>=4u)return c;
    c.old=uint2(previousVisibility[pos],high&0xffffffu);
    c.updated.y=(age+1u)<<24;
    return c;
}
bool occluded(float3 P,float3 dir,float limit,uint id,bool store,inout Cache cache){
    if(!store||!enabled(REUSE)||cache.next>=7u)return shadow(P,dir,limit,1);
    uint slot=cache.next++;
    uint offset=(slot&3u)*8u;
    uint word=slot>>2;
    uint value=(cache.old[word]>>offset)&255u;
    bool blocked;
    if((value&127u)==id+1u){blocked=(value&128u)!=0;cache.hits++;}
    else blocked=shadow(P,dir,limit,1);
    cache.updated[word]|=((id+1u)|(blocked?128u:0u))<<offset;
    return blocked;
}
// At primary hits evaluate all lights. At diffuse and rough secondary
// hits draw one candidate proportional to its unshadowed contribution.
// Remap xi within the selected interval to keep it uniform at the next step.
float3 localLight(uint4 mask,float3 P,float3 origin,Surface s,float3 V,bool stochastic,float xi,
                  bool store,inout Cache cache){
    float3 local=0,sampleColor=0,Ls=0;
    float weightSum=0,maxT=0;
    if(!enabled(PRACTICALS))mask.w=0;
    [loop] for(uint k=0;k<4;k++){
        uint word=mask[k];
        while(word!=0){
            uint id=32*k+firstbitlow(word);word&=word-1;
            Light l=lights[id];
            float3 d=l.position.xyz-P;
            float r2=dot(d,d);
            float ratio=r2/(l.position.w*l.position.w);
            if(ratio>=1||dot(s.n,d)<=0)continue;
            float dist=sqrt(max(.0001,r2));
            float3 L=d/dist;
            float a=1-ratio*ratio;
            float intensity=l.color.w*frame[5].y*.01*a*a/max(.018,r2);
            if(intensity<.0005)continue;
            float3 value=l.color.rgb*intensity*brdf(s,V,L);
            if(stochastic){
                float w=max(1.e-7,luma(value));
                weightSum+=w;
                if(xi*weightSum<w){
                    sampleColor=value/w;Ls=L;maxT=dist-.065;
                    xi=xi*weightSum/w;
                }else xi=(xi*weightSum-w)/max(weightSum-w,1.e-7);
            }else{
                if(enabled(LOCAL_SHADOW)&&dist>.07&&occluded(origin,L,dist-.065,id,store,cache))continue;
                local+=value;
            }
        }
    }
    if(stochastic&&weightSum>0){
        if(enabled(LOCAL_SHADOW)&&maxT>.005&&shadow(origin,Ls,maxT,1))return 0;
        local=sampleColor*weightSum;
    }
    return local;
}

#include "Field.slangh"

float3 bounce(float3 P,float3 dir,float rough,float footprint,float limit,float xi,bool diffuse,bool oneLight,bool terminal,
              out float hitDistance,out float3 nextP,out float3 n,out float3 attenuation){
    Hit h=nearest(P,dir,limit);
    hitDistance=h.t;
    nextP=0;n=0;attenuation=0;
    if(h.t<0)return enabled(IBL)?environment(dir,diffuse?0:rough*.45):0;
    float3 Q=P+h.t*dir,light=unit(frame[4].xyz),face;
    float cone=footprint+h.t*(.0015+rough*rough*.045);
    Surface m=evaluate(h,-dir,cone,face);
    nextP=Q+face*.002;
    n=m.n;attenuation=m.albedo;
    float3 c=m.emission;
    if(terminal&&enabled(IBL))c+=m.albedo*(enabled(FIELD)?daylightTail(Q+face*.045,m.n):diffuseEnv(m.n)*.14);
    if(dot(m.n,light)>0&&(!enabled(SUN_SHADOW)||!shadow(nextP,light,110.)))
        c+=solar()*brdf(m,-dir,light);
    Cache unused=emptyCache();
    if(enabled(LOCAL)&&enabled(HIT_LIGHTS))
        c+=localLight(candidates(Q),Q,nextP,m,-dir,oneLight,xi,false,unused);
    return c;
}
float3 reflectedLight(float3 P,float3 dir,float rough,float footprint,float xi,out float distance){
    float3 unusedP,n,a;
    return bounce(P,dir,rough,footprint,85.,xi,false,false,true,distance,unusedP,n,a);
}

// Heitz's visible-normal sampling in the local reflection frame.
float3 reflectedDir(float3 V,float3 N,float rough,float2 u){
    float3 tangent=basis(N,float3(1,0,0));
    float3 B=cross(N,tangent);
    float a=rough*rough;
    float3 local=unit(float3(a*dot(tangent,V),a*dot(B,V),max(.001,dot(N,V))));
    float3 t1=local.z<.99999?unit(float3(-local.y,local.x,0)):float3(1,0,0);
    float3 t2=cross(local,t1);
    float2 p=disk(u);
    p.y=lerp(sqrt(saturate(1-p.x*p.x)),p.y,.5+.5*local.z);
    float3 h=p.x*t1+p.y*t2+sqrt(saturate(1-dot(p,p)))*local;
    float3 H=unit(tangent*(h.x*a)+B*(h.y*a)+N*max(0.,h.z));
    float3 R=reflect(-V,H);
    return dot(R,N)>0?R:reflect(-V,N);
}
float3 weight(Surface s,float3 V){
    float2 ab=dfg.SampleLevel(linearClamp,float2(saturate(dot(s.n,V)),s.rough),0).xy;
    return s.f0*ab.x+ab.y;
}
float3 finiteRadiance(float3 c){return all(isfinite(c))?clamp(c,0,65000):float3(0,0,0);}

[shader("compute")]
[numthreads(8,8,1)]
void lighting(uint3 tid:SV_DispatchThreadID,uint lane:SV_GroupIndex){
    uint2 p=tid.xy;
    uint index=uint(frame[3].x);
    float4 res=frame[0];
    bool valid=all(p<uint2(res.xy));
    float2 uv=(float2(p)+.5+frame[2].xy)*res.zw;
    Camera eye=camera(config.eye);
    float3 D=direction(eye,uv),V=-unit(D);
    float z=valid?depth[p]:1;
    float vz=viewDepth(z);
    float3 P=eye.pos+vz*D;
    if(enabled(LOCAL)&&!enabled(GRID))findLights(P,valid&&z<1,lane);
    if(!valid)return;
    float paneZ=paneDepth[p];
    bool window=paneZ<z&&enabled(GLASS);
    float primary=window?paneZ:z;
    float linearZ=viewDepth(primary);
    Camera prev=camera(config.eye,true);
    float3 prior=localPoint(prev,(primary>=1?prev.pos:eye.pos)+D*linearZ);
    float2 projected=prior.xy/(max(prior.z,.001)*frame[1].zw)*.5+.5;
    float2 motion=clamp((projected-uv)*res.xy,-32000,32000);
    velocity[p]=motion;
    deviceZ[p]=primary;
    if(window){
        prior=localPoint(prev,(z>=1?prev.pos:eye.pos)+D*vz);
        float2 backgroundUV=prior.xy/(max(prior.z,.001)*frame[1].zw)*.5+.5;
        motion=clamp((backgroundUV-uv)*res.xy,-32000,32000);
    }
    surfaceMotion[p]=motion;
    float3 result=0;
    float3 N=V;
    float rough=1;
    Cache cache=emptyCache();
    if(z>=1)result=daylight(-V);
    else {
        float4 g=normal[p];
        Surface s;
        N=unoct(g.xy);
        if(dot(N,V)<0)N=-N;
        s.n=N;s.rough=rough=g.z;
        s.albedo=base[p].rgb;s.metal=base[p].a;s.f0=specular[p].rgb;s.emission=emission[p].rgb;
        result=s.emission;
        float3 L=unit(frame[4].xyz);
        float3 face=unoct(float2(g.w,specular[p].a));
        if(dot(face,V)<0)face=-face;
        float bias=clamp(vz*.00018,.0007,.014);
        float3 origin=P+(face+V*.24)*bias;
        if(dot(N,L)>0){
            float2 jitter=enabled(SOFT)?disk(phase(p,index))*frame[5].x:float2(0);
            float3 sunDir=unit(basis(L,float3(jitter,1)));
            float visibility=enabled(SUN_SHADOW)&&shadow(origin,sunDir,120.)?0.:1.;
            result+=solar()*brdf(s,V,L)*visibility;
        }
        if(enabled(LOCAL)){
            uint4 mask=enabled(GRID)?candidates(P):uint4(lightMask[0],lightMask[1],lightMask[2],lightMask[3]);
            cache=reprojectLights(p,index,motion,prior.z,N);
            result+=localLight(mask,P,origin,s,V,false,0,true,cache);
        }
        float3 F=weight(s,V);
        if(enabled(IBL)){
            result+=diffuseEnv(N)*s.albedo*(enabled(GI)?(enabled(FIELD)?.009:.027):.82);
            if(!enabled(REFLECT))result+=environment(reflect(-V,N),rough)*F;
        }
    }
    // The light histories belong to the background. Composite the
    // transparent surface only after denoising the opaque lighting.
    guides[p]=float4(oct(N),vz,rough);
    directOut[p]=float4(finiteRadiance(result),max(prior.z,0));
    visibilityOut[p]=cache.updated.x;
    extraOut[p]=cache.updated.y|(cache.hits<<27);
    reactive[p]=max(window?.65:0.,saturate((luma(result)-1.6)*.15));
}


[shader("compute")]
[numthreads(8,8,1)]
void secondary(uint3 tid:SV_DispatchThreadID){
    uint2 p=tid.xy;
    uint index=uint(frame[3].x);
    bool alternate=enabled(ADAPTIVE)&&enabled(GI)&&enabled(REFLECT);
    // One whole group owns one checkerboard parity in a 16x8 tile.
    uint parity=(tid.x>>3)&1;
    if(alternate)p.x=(tid.x&~15u)+2*(tid.x&7u)+((tid.y+parity+index)&1u);
    float4 res=frame[0];
    if(any(p>=uint2(res.xy)))return;
    float z=depth[p];
    float availability=1,specDistance=0;
    float3 noisy=0,gloss=0;
    if(z<1){
        Camera eye=camera(config.eye);
        float3 D=direction(eye,(float2(p)+.5+frame[2].xy)*res.zw),V=-unit(D);
        float vz=viewDepth(z);
        float3 P=eye.pos+vz*D;
        float4 g=normal[p];
        float3 N=unoct(g.xy);
        if(dot(N,V)<0)N=-N;
        float3 face=unoct(float2(g.w,specular[p].a));
        if(dot(face,V)<0)face=-face;
        float3 origin=P+(face+V*.24)*clamp(vz*.00018,.0007,.014);
        float rough=g.z;
        Surface s;
        s.n=N;s.rough=rough;s.f0=specular[p].rgb;s.albedo=base[p].rgb;s.metal=0;s.emission=0;
        float3 F=weight(s,V);
        uint seed=hash(p.x+p.y*uint(res.x));
        float pixel=2.*frame[1].w*res.w;
        bool traceDiffuse=!alternate||parity==0;
        bool traceGlossy=!alternate||parity==1||(rough<.18&&largest(F)>.1);
        uint sampleIndex=alternate?(index>>1):index;
        availability=!traceDiffuse?0:!traceGlossy?2:1;
        if(traceDiffuse&&enabled(GI)&&largest(s.albedo)>.002){
            uint spp=uint(frame[5].w);
            for(uint j=0;j<spp;j++){
                float3 throughput=1,Q=origin,axis=N;
                float footprint=vz*pixel;
                for(uint path=0;path<uint(frame[5].z);path++){
                    uint sampleId=(sampleIndex*spp+j)+path*571;
                    float2 u=phase(p+uint2(13,37),sampleId);
                    float3 wi=basis(axis,float3(disk(u),sqrt(1-u.y)));
                    float distance;float3 nextP,n,attenuation;
                    float xi=random2(seed+0x68bc21ebu,sampleId).x;
                    float3 radiance=bounce(Q,wi,.58,footprint,60.,xi,true,true,
                        path+1==uint(frame[5].z),distance,nextP,n,attenuation);
                    noisy+=throughput*radiance*min(1.,5./max(luma(radiance),.01));
                    throughput*=attenuation;
                    if(distance<0||largest(throughput)<.015)break;
                    Q=nextP;axis=n;footprint+=distance*pixel;
                }
            }
            noisy*=.975/float(spp);
        }
        if(traceGlossy&&enabled(REFLECT)){
            float2 u=phase(p+uint2(43,7),sampleIndex);
            float3 R=reflectedDir(V,N,rough,u);
            float3 unusedP,n,a;
            float3 incoming=bounce(origin,R,rough,vz*pixel,85.,random2(seed,index).y,false,
                enabled(WEIGHTED)||rough>.3,true,specDistance,unusedP,n,a);
            gloss=F*min(incoming,14.);
        }
    }
    indirectOut[p]=float4(finiteRadiance(noisy),availability);
    specOut[p]=float4(finiteRadiance(gloss),clamp(specDistance,0,100.));
}

// Optional independent primary-visibility audit. Query unnormalised camera
// rays so CommittedRayT is linear view depth. Do not include this dispatch in
// pass-cost runs. Alpha tests use mip zero here, unlike raster derivatives.
[[vk::binding(31)]] RWStructuredBuffer<uint2> primaryHits;
[shader("compute")]
[numthreads(8,8,1)]
void audit(uint3 tid:SV_DispatchThreadID){
    uint2 p=tid.xy;
    if(any(p>=uint2(frame[0].xy)))return;
    Camera c=camera(config.eye);
    float2 uv=(float2(p)+.5+frame[2].xy)*frame[0].zw;
    float3 D=direction(c,uv);
    float near=frame[1].x;
    Hit h=nearest(c.pos+D*(near-.001),D,frame[1].y-near+.001);
    uint id=h.t<0?0:1+((h.object<<18)|h.primitive);
    primaryHits[p.x+p.y*uint(frame[0].x)]=uint2(id,asuint(h.t<0?frame[1].y:h.t+near-.001));
}

[[vk::binding(32)]] Texture2D<float4> background;
[[vk::binding(33)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> throughGlass;

// Open sheets and closed bottles often share the same transmission
// extension. Never pair the entrance of one with the back of another.
bool findExit(uint object,float3 W,float3 T,out float lengthInside,out float3 opposing){
    RayDesc ray;
    ray.Origin=W;
    ray.Direction=T;
    ray.TMin=.00045;
    ray.TMax=.45;
    RayQuery<RAY_FLAG_FORCE_NON_OPAQUE> q;
    q.TraceRayInline(world,RAY_FLAG_NONE,2,ray);
    while(q.Proceed()){
        if(q.CandidateType()==CANDIDATE_NON_OPAQUE_TRIANGLE&&q.CandidateInstanceID()==object)
            q.CommitNonOpaqueTriangleHit();
    }
    lengthInside=0;
    opposing=0;
    if(q.CommittedStatus()!=COMMITTED_TRIANGLE_HIT)return false;
    lengthInside=q.CommittedRayT();
    Obj o=objects[object];
    Triangle tri=triangle(o,q.CommittedPrimitiveIndex(),q.CommittedTriangleBarycentrics());
    float3 n=normalOf(o,tri.a.n.xyz*tri.w.x+tri.b.n.xyz*tri.w.y+tri.c.n.xyz*tri.w.z);
    opposing=dot(n,T)>0?-n:n;
    return true;
}

[shader("compute")]
[numthreads(8,8,1)]
void transmit(uint3 tid:SV_DispatchThreadID){
    uint2 p=tid.xy;
    float4 res=frame[0];
    if(any(p>=uint2(res.xy)))return;
    float4 back=background[p];
    float z=paneDepth[p];
    if(!enabled(GLASS)||z>=depth[p]){
        throughGlass[p]=back;
        return;
    }
    Camera eye=camera(config.eye);
    float2 uv=(float2(p)+.5+frame[2].xy)*res.zw;
    float3 D=direction(eye,uv),V=-unit(D);
    float4 layer=pane[p],glass=tint[p];
    float3 G=unoct(layer.xy);
    if(dot(G,V)<0)G=-G;
    float viewZ=viewDepth(z);
    float3 W=eye.pos+D*viewZ;
    float3 R=reflect(-V,G);
    float distance,footprint=2.*frame[1].w*res.w*viewZ;
    float3 reflected=enabled(REFLECT)?reflectedLight(W+G*.001,R,layer.z,footprint,.5,distance):
        (enabled(IBL)?environment(R,layer.z):0);
    float F=fresnel(.04.xxx,dot(V,G)).x;
    float3 color=lerp(.975.xxx,glass.rgb,.82);
    float3 transmitted=back.rgb*color;
    uint object=f32tof16(layer.w)-1024u;
    Obj o=objects[object];
    // Thin panes have almost parallel interfaces. Preserve the complete
    // background there, including decals, rather than bending a single ray.
    if(enabled(DIELECTRIC)&&o.mesh.z>=300&&largest(o.extent.xyz)<.35){
        float3 T=refract(-V,G,1./1.5);
        float travel;float3 opposing;
        if(findExit(object,W,T,travel,opposing)){
            float3 X=W+travel*T;
            float3 outDir=refract(T,opposing,1.5);
            if(dot(outDir,outDir)>.1){
                float exitF=fresnel(.04.xxx,-dot(T,opposing)).x;
                float3 attenuation=pow(max(color,.02),clamp(travel/.035,.2,5.));
                float3 radiance=reflectedLight(X+outDir*.001,outDir,.04,footprint,.5,distance);
                transmitted=attenuation*radiance;
                F+=(1.-F)*exitF;
            }else F=1.;
        }
    }
    float3 c=transmitted*(1.-F)*glass.a+reflected*F+color*(1-glass.a)*.035;
    throughGlass[p]=float4(finiteRadiance(c),1);
}
