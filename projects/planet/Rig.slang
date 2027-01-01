#include "Parts.slangh"
[[vk::binding(3)]] RWStructuredBuffer<uint> commands;
[[vk::binding(4)]] Texture2D<float4> paint;
[[vk::binding(5)]] SamplerState wrapPaint;
struct Batch {uint limit;};
[[vk::push_constant]] ConstantBuffer<Batch> batch;
[shader("compute")]
[numthreads(64,1,1)]
void visibility(uint3 id:SV_DispatchThreadID){
    uint i=id.x;
    if(i>=batch.limit)return;
    uint offset=i*5;
    if(i>=uint(frame[3].z)||frame[8].w>=24500.){
        [unroll]for(uint j=0;j<5;j++)commands[offset+j]=0;
        return;
    }
    Part m=parts[i];
    float3 view=cameraSpace(partPos(m)-frame[8].xyz,9);
    float r=m.attr.w;
    float2 edge=frame[1].xy*(1.+frame[0].zw)*max(0.,view.z)+1.6*r+.035;
    bool inView=view.z+r>.12&&all(abs(view.xy)<edge);
    commands[offset]=inView?m.mesh.w:0;
    commands[offset+1]=inView?1:0;
    commands[offset+2]=m.mesh.z;
    commands[offset+3]=m.mesh.y;
    commands[offset+4]=i;
}
struct Surface {
    float4 position:SV_Position;
    float3 n:NORMAL;
    float3 xyz:TEXCOORD0;
    nointerpolation float2 material:TEXCOORD1;
};
[shader("vertex")]
Surface project(uint id:SV_VulkanVertexID,uint instance:SV_VulkanInstanceID,uint eye:SV_ViewID){
    Part obj=parts[instance];
    Vertex vertex=vertices[id];
    Surface f;
    f.xyz=world(obj,vertex.p.xyz);
    float3 p=cameraSpace(f.xyz-deckEye(eye),9);
    f.position=float4(p.xy/frame[1].xy-2.*frame[2].zw*frame[0].zw*p.z,frame[1].z,p.z);
    f.n=normalOf(obj,vertex.n.xyz);f.material=obj.attr.xy;
    return f;
}
struct Material {float4 base:SV_Target0;float4 surface:SV_Target1;};
float line(float d,float w,float aa){return ramp(w+aa,w-aa,abs(d));}
float grid(float2 v,float w,float aa){
    float2 d=abs(frac(v+.5)-.5);
    return line(min(d.x,d.y),w,aa);
}
float bars(float x){return abs(frac(x+.5)-.5);}
float glyph(float2 q,float aa){
    // Rounded stencil 07, broken bridges across the counters.
    float2 v=abs(q+float2(.392,0))-.17;
    float ring=line(length(max(0.,v))+min(0.,max(v.x,v.y))-.10,.062,aa);
    float a=abs(q.x+.392)>.033?ring:0.;
    float b=line(q.y-.396,.062,aa)*ramp(.32,.30,abs(q.x-.386));
    b=max(b,line(q.x-.4-.53*q.y,.073,aa)*ramp(.47,.43,abs(q.y)));
    return max(a,b);
}
void deckPaint(float2 p,float4 noise,float4 patina,float aa,inout float3 color,inout float rough,inout float glow,inout float3 n){
    float r=length(p);
    float a=atan2(p.x,p.y)/PI;
    float rib=line(bars(a*16.)*r*.19635,.011,aa)*ramp(12.,12.4,r);
    float expansion=max(line(r-11.4,.042,aa),max(line(r-26.4,.067,aa),line(r-34.,.05,aa)));
    float joint=grid(p/3.,.0026,aa/3.);
    float2 q=abs(frac(p/3.+.5)-.5)*3.;
    float bolt=ramp(.056+aa,.034-aa,length(q-.148));
    float seam=saturate(rib+expansion+joint+bolt)*ramp(.28,.075,aa);
    float patch=hash2(floor(p/3.));
    // Recessed sockets and a rolled bevel either side of each plate joint.
    float2 offset=frac(p/3.+.5)*3.-1.5;
    float2 socket=q-.148;
    float d=length(socket);
    float bevel=ramp(.087+aa,.024-aa,d);
    float2 slope=sign(offset)*(socket/max(.001,d))*(bevel-bolt);
    float2 edge=(q-.019)/.015;
    slope+=sign(offset)*exp(-edge*edge);
    n.xz-=slope*.37*ramp(.071,.008,aa);
    color*=1.-.43*bevel*ramp(.13,.04,aa);
    color*=lerp(.83,1.09,patch)*(1.-.64*seam);
    color*=1.-.32*grid(p/12.,.0018,aa/12.);
    float rim=max(line(r-14.,.168,aa),line(r-28.,.144,aa));
    float hazard=line(r-26.98,.36,aa)*line(bars(a*92.+.62*r),.23,min(.18,aa));
    float arc=line(r-22.,.393,aa)*ramp(.46,.423,bars(a*6.));
    float dash=line(r-20.76,.23,aa)*ramp(.24,.17,bars(a*32.));
    float lane=line(abs(p.x)-6.56,.129,aa)*ramp(13.4,14.,abs(p.y));
    float path=line(p.x,.135,aa)*line(bars(p.y/2.8),.244,aa/2.8)*ramp(7.,10.,abs(p.y));
    float centre=max(line(r-10.3,.106,aa),line(r-9.91,.039,aa));
    float mark=glyph((p+float2(0,.35))/9.4,aa/9.4);
    float chevron=line(p.y+.63*abs(p.x)-7.5,.31,aa)*ramp(2.91,2.74,abs(p.x));
    float white=saturate(max(path,max(mark,max(centre,max(dash,rim)))));
    float yellow=saturate(max(chevron,max(arc,max(hazard,lane))));
    float wear=saturate(noise.y*2.6-.34+.43*(patina.x-.5))*(1.-.84*seam);
    color=lerp(color,float3(.71,.735,.68),wear*white);
    color=lerp(color,float3(.98,.429,.069),wear*yellow);
    float slots=line(r-24.4,.143,aa)*line(bars(a*12.),.14,min(.14,.15*aa));
    float rail=line(abs(p.x)-7.1,.065,aa)*ramp(17.,18.,abs(p.y))*line(bars(p.y/4.),.21,aa*.25);
    color=lerp(color,float3(1.,.41,.032),saturate(slots+rail));
    glow=7.*(slots+rail);
    // Broad pools connect across plates, with local variation from paint,
    // drainage channels and the height of each plate.
    float film=.48*noise.x+.52*patina.x+.12*(noise.y-.5)+.063*(patch-.5);
    float pool=ramp(.53,.375,film+.043*(white+yellow)+.18*seam)*frame[22].z;
    color*=1.-.37*pool;
    rough=lerp(.392+.111*(noise.y-.5),.045,pool)+.16*seam;
}
[shader("fragment")]
Material surface(Surface f){
    Material mat;
    float3 n=unit(f.n);
    uint m=uint(f.material.x);
    float seed=f.material.y;
    float3 c=baseColor(m);
    float rough=m==6?.058:m==10?.165:m==1?.265:.41;
    float metal=(m==10||m==1||m==12||m==2)?.81:m==6?.32:.16;
    float glow=emission(m,seed);
    float3 absN=abs(n);
    float2 uv=absN.y>max(absN.x,absN.z)?f.xyz.xz:float2(absN.x>absN.z?f.xyz.z:f.xyz.x,f.xyz.y);
    float4 grain=paint.Sample(wrapPaint,uv/7.5);
    float4 fine=paint.Sample(wrapPaint,uv/1.78);
    float aa=clamp(.46*length(fwidth(uv)),.001,1.);
    if(m==11&&n.y>.7){
        float4 patina=paint.Sample(wrapPaint,rotate2(uv,.73)/18.9);
        deckPaint(uv,grain,patina,aa,c,rough,glow,n);
        metal=.38;
        // Wind ripples plus expanding rings from fresh impacts on the
        // wet paint. Ring derivatives vanish on unresolved distant panels.
        float2 ripple=0.;
        for(int i=0;i<2;i++){
            float2 q=uv*(i==0?1.72:2.36)+i*.342;
            float2 cell=floor(q);
            float t=2.31*timeNow()+hash2(cell+4.)*8.;
            float2 v=frac(q)-.5+.36*(float2(hash2(cell+floor(t)),hash2(cell+.327+floor(t)))-.5);
            float r=length(v);
            float d=r-.32*frac(t);
            float ring=sin(142.*d)*exp(-sq(d/.082))*ramp(.31,0.,r);
            ripple+=v*(ring/max(.002,r));
        }
        float2 swell=paint.Sample(wrapPaint,(uv-float2(.21,.087)*timeNow())/float2(6.7,2.3)).rg-.5;
        n.xz+=swell*.023+((grain.zw-.5)*.081+(fine.zw-.5)*.056)*(.17+rough)+
            ripple*precipitation()*.069*ramp(.046,.007,aa);
        n=unit(n);
    }else if(glow==0.){
        float panel=grid(uv/float2(3.,1.5),.006,aa*.64);
        if(m==12)panel=max(panel,line(bars(uv.y*5),.155,min(.16,aa*4.)));
        float2 cell=floor(uv/float2(3.,1.5)+.5);
        float4 streaks=paint.Sample(wrapPaint,uv/float2(3.7,12.3)+seed+grain.rb*.028);
        float runoff=ramp(.35,.74,.42*streaks.x+.22*streaks.y+.36*grain.x);
        if(m==6)c*=lerp(.54,1.35,step(.43,hash2(floor(uv/1.3))))+.4*n.y;
        else{
            c*=lerp(.86,1.07,hash2(cell+seed))*(1.-.19*runoff);
            float grime=ramp(.56,.84,runoff*.52+.27*grain.r+.21*grain.g);
            c=lerp(c,float3(.138,.069,.035),grime*.31*(1.-metal));
            rough+=.082*grime-.047*runoff;
        }
        c*=1.-.35*panel*ramp(.38,.05,aa);
        c*=.79+.32*seed;
        rough=clamp(rough+.117*(grain.x-.5),.055,1.);
    }
    c*=.70+.28*grain.g+.17*grain.r+.13*fine.g;
    mat.base=float4(c,metal);
    mat.surface=float4(encodeNormal(n),rough,glow);
    return mat;
}
