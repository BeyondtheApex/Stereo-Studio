#include "Parts.slangh"
[[vk::binding(3)]] Texture2D<float4> albedo;
[[vk::binding(4)]] Texture2D<float4> surfaceData;
[[vk::binding(5)]] Texture2D<float> depth;
[[vk::binding(6)]] Texture2D<float4> atmosphere;
[[vk::binding(7)]] SamplerState bilinear;
[[vk::binding(8)]] RaytracingAccelerationStructure station;
[[vk::binding(9)]] StructuredBuffer<uint> indices;
[[vk::binding(10)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> current;
[[vk::binding(11)]] [[vk::image_format("rg16f")]] RWTexture2D<float2> motion;
#include "Lanterns.slangh"
bool obstructed(float3 origin,float3 direction,float limit){
    RayDesc r={origin,.002,direction,limit};
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(station,RAY_FLAG_NONE,1,r);
    while(q.Proceed()){}
    return q.CommittedStatus()==COMMITTED_TRIANGLE_HIT;
}
float3 environment(float3 d){
    float e=ramp(-.45,.025,d.y);
    float3 sky=lerp(float3(.86,1.04,1.19),float3(.135,.39,.79),ramp(-.14,.79,d.y));
    return lerp(float3(.012,.034,.072),sky*float3(.062,.098,.173),e)+
           float3(.24,.36,.6)*pow(saturate(dot(d,frame[27].xyz)),38.)*.57;
}
#include "Local.slangh"
float3 reflection(float3 origin,float3 d){
    float3 env=environment(d);
    RayDesc r={origin,.006,d,625.};
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(station,RAY_FLAG_NONE,1,r);
    while(q.Proceed()){}
    if(q.CommittedStatus()!=COMMITTED_TRIANGLE_HIT)return env;
    Part m=parts[q.CommittedInstanceID()];
    uint j=m.mesh.z+q.CommittedPrimitiveIndex()*3;
    float2 bary=q.CommittedTriangleBarycentrics();
    float3 n=normalOf(m,vertices[m.mesh.y+indices[j]].n.xyz*(1.-bary.x-bary.y)+
        vertices[m.mesh.y+indices[j+1]].n.xyz*bary.x+vertices[m.mesh.y+indices[j+2]].n.xyz*bary.y);
    float3 light=float3(.052,.089,.171)*(.85+.58*n.y)+float3(.226,.284,.361)*saturate(dot(n,frame[27].xyz));
    float3 reflected=baseColor(uint(m.attr.x))*(light+min(3.8,emission(uint(m.attr.x),m.attr.y)));
    return lerp(env,reflected,exp(-q.CommittedRayT()*.0016));
}
float3 directionCone(float3 n,float2 uv){
    float3 t=unit(cross(n,abs(n.y)>.95?float3(0,0,1):float3(0,1,0)));
    float s,c;sincos(uv.x*(2.*PI),s,c);
    return (t*c+cross(n,t)*s)*sqrt(uv.y)+n*sqrt(1.-uv.y);
}
float3 illuminate(float3 p,float3 v,float4 a,float4 b,float2 random,float distance){
    float3 n=decodeNormal(b.xy);
    float3 sun=frame[27].xyz;
    float rough=b.z,metal=a.w;
    float3 halfVector=unit(v+sun);
    float nv=saturate(dot(n,v)),nl=saturate(dot(n,sun)),nh=saturate(dot(n,halfVector));
    float3 origin=p+n*max(.013,min(.25,distance*.00006));
    float shadow=1.,ao=1.;
    bool rt=!disabled(64);
    if(rt){
        float3 penumbra=unit(sun+directionCone(sun,random)*.009);
        if(nl>0.&&obstructed(origin,penumbra,1024.))shadow=.045;
        [unroll]for(int i=0;i<3;i++){
            float2 xi=frac(random+float2(.333333,.618034)*i);
            if(obstructed(origin,directionCone(n,xi),i==0?1.3:9.))ao-=.276;
        }
    }
    float3 f0=lerp(.037.xxx,a.rgb,metal);
    float3 fresnel=f0+(1.-f0)*pow(1.-nv,5.);
    float3 albedoColor=a.rgb*(1.-.74*metal);
    float alpha=max(.012,rough*rough);
    float ndf=sq(alpha)/max(.000003,PI*sq(nh*nh*(sq(alpha)-1.)+1.));
    float k=.125*sq(rough+1.);
    float geom=1./(4.*(nv*(1.-k)+k)*(nl*(1.-k)+k));
    float3 spec=f0+(1.-f0)*pow(1.-saturate(dot(halfVector,v)),5.);
    float3 lit=(albedoColor+spec*ndf*geom)*nl*float3(.265,.34,.433)*shadow;
    float3 bounce=lerp(float3(.025,.041,.062),float3(.071,.137,.216),n.y*.5+.5);
    lit+=albedoColor*bounce*ao;
    float3 rd=reflect(-v,n);
    float3 env=environment(rd);
    float wet=frame[22].z*ramp(.53,.155,rough);
    if(rt&&wet>.12&&b.w==0.&&!disabled(128)&&distance<600.){
        // Stratified rays on a projected disk. At grazing incidence the
        // lateral extent of the reflected lobe contracts with N.V.
        float3 t=unit(cross(rd,abs(rd.y)<.99?float3(0,1,0):float3(0,0,1)));
        float3 bitangent=cross(rd,t);
        float3 incoming=0.;
        [loop]for(int i=0;i<4;i++){
            float s,c;
            sincos((random.x+.381966*i)*2.*PI,s,c);
            float width=alpha*.51*sqrt((random.y+i)*.25);
            float3 dir=unit(rd+width*(t*c*lerp(.35,1.,nv)+bitangent*s));
            incoming+=reflection(origin,dir);
        }
        env=lerp(env,incoming*.25,ramp(600.,390.,distance)*ramp(.12,.52,wet));
    }
    lit+=env*fresnel*lerp(.48,1.02,wet)*lerp(ao,1.,wet);
    lit+=a.rgb*b.w;
    if(flash()>.001){
        float3 bolt=unit(frame[24].xyz*1000.-p);
        float visible=rt&&obstructed(origin,bolt,1200.)?.14:1.;
        float scatter=.085*ao+.81*visible*saturate(dot(n,bolt));
        lit+=flash()*float3(.32,.48,.77)*scatter*(albedoColor+wet*.25);
    }
    return lit;
}
[shader("compute")]
[numthreads(8,8,1)]
void compose(uint3 id:SV_DispatchThreadID){
    uint2 p=id.xy;
    if(any(p>=uint2(frame[0].xy)))return;
    float2 uv=(float2(p)+.5)*frame[0].zw;
    uint sw,sh;atmosphere.GetDimensions(sw,sh);
    float2 centre=uv+frame[2].zw*frame[0].zw;
    float2 u=centre-frame[2].zw/float2(sw,sh);
    float4 bg=atmosphere.SampleLevel(bilinear,u,0.);
    float z=depth[p];
    float2 previous;
    float guide;
    float3 color=bg.rgb;
    if(z>0.){
        float3 d=ray(centre,9);
        float3 rel=d*(frame[1].z/z);
        float3 xyz=deckEye(lens.eye)+rel;
        float distance=length(rel);
        float2 q=frac(float2(interleaved(p),interleaved(p.yx+73))+float2(.618034,.414214)*frame[2].y);
        float3 lit=illuminate(xyz,-unit(d),albedo[p],surfaceData[p],q,distance);
        lit+=localLights(p,deckEye(lens.eye),unit(d),distance,albedo[p],surfaceData[p]);
        float fog=exp(-distance*(.000182+.00051*frame[29].z+.0011*max(0.,precipitation()-frame[29].z)))*
                  ramp(18000.,11600.,distance);
        // The bottom of each riser disappears into the same deep fog bank.
        float bank=xyz.y+18.*sin(xyz.x*.038+timeNow()*.36)+23.*cos(xyz.z*.019+timeNow()*.27);
        fog*=ramp(-313.,-30.,bank);
        color=lerp(bg.rgb,lit,fog);
        previous=projectOld(xyz-frame[15].xyz-frame[16].xyz*eyeOffset(lens.eye),16);
        guide=log2(1.+distance);
    }else{
        float3 d=unit(ray(centre));
        float3 rel=d*bg.w;
        if(frame[8].w<16400.){
            float3 lights=localLights(p,deckEye(lens.eye),unit(ray(centre,9)),60000.,0.,0.);
            color+=lights*exp(-frame[8].w*.00023)*ramp(16400.,11800.,frame[8].w);
        }
        if(bg.w<20000.){
            rel+=frame[19].xyz+(frame[5].xyz-frame[12].xyz)*(.001*eyeOffset(lens.eye));
            rel.xz-=float2(.011,.004)*frame[22].w;
        }
        previous=projectOld(rel,12);
        guide=-log2(1.+bg.w);
    }
    motion[p]=clamp(previous-centre,-2.,2.);
    current[p]=float4(min(color,100.),guide);
}
