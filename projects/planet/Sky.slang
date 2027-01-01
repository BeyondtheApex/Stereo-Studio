#include "Medium.slangh"
#include "Burst.slangh"
[[vk::binding(8)]] Texture3D<float2> stormLight;
[[vk::binding(4)]] Texture3D<float> lightField;
[[vk::binding(5)]] SamplerState linearClamp;
[[vk::binding(6)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> sky;
[[vk::binding(7)]] StructuredBuffer<float4> channel;
struct CloudSettings {uint eye;uint steps;uint segments;};
[[vk::push_constant]] ConstantBuffer<CloudSettings> settings;

// Distance from the eye ray to each 3-D channel segment. Accumulate the
// closest illuminated core *inside* the volume with the foreground optical
// thickness. Instantiate the channel in the frame of each strike. For
// in-cloud flashes the foreground naturally hides the luminous core.
float2 discharge(float3 o,float3 d,float pixel){
    if(burst()<.018||frame[30].w<.5||frame[30].w>2.5)return 0.;
    bool distant=frame[30].w<1.5;
    float scale=distant?1.:.62;
    float3 anchor=distant?float3(-2.15,7.83,-25.7):float3(-1.4,5.5,-26.);
    float3 delta=frame[24].xyz-o;
    if(dot(delta,d)<=0.)return 0.;
    if(!distant){
        delta.xz=rotate2(delta.xz,2.31);
        d.xz=rotate2(d.xz,2.31);
    }
    o=anchor-delta/scale;
    float3 centre=float3(-1.4,5.5,-26.)-o;
    float3 offset=centre-dot(centre,d)*d;
    if(dot(offset,offset)>39.)return 0.;
    float2 best=0.;
    [loop]for(uint j=0;j<settings.segments;j++){
        float4 start=channel[2*j],end=channel[2*j+1];
        float3 a=start.xyz-o,axis=end.xyz-start.xyz;
        float3 projected=axis-d*dot(d,axis);
        float u=saturate(-dot(a,projected)/max(1.e-10,dot(projected,projected)));
        float3 v=a+u*axis;
        float t=dot(v,d);
        if(t<=0.)continue;
        float r=length(v-t*d);
        float width=max(.0029,t*pixel*.68);
        float falloff=ramp(1.46,2.55,v.y+o.y);
        float energy=lerp(start.w,end.w,u);
        float power=energy*falloff*(1.7*exp(-sq(r/width))*.017/width+.22*exp(-r*22.)+.023*exp(-r*3.1));
        if(power>best.y)best=float2(t,power);
    }
    return float2(best.x*scale,best.y);
}
float3 stars(float3 rd){
    // Smooth subpixel stars with a sparse population of brighter giants.
    float2 s=rd.xy/(1.22+rd.z);
    float2 uv=rotate2(s,.39);
    float4 dust=field(uv*.27+.28,0);
    float band=exp(-abs(uv.y-.35+(.5-dust.g)*.13)*19.);
    float3 c=float3(.00085,.00174,.0046)+band*sq(dust.r)*float3(.026,.041,.076);
    float scale=780.;
    for(int i=0;i<2;i++){
        float2 p=s*scale;
        float2 v=floor(p);
        float key=hash2(v+frame[3].w);
        float2 delta=frac(p)-.5;
        float r2=dot(delta,delta);
        float point=ramp(.985,1.,key);
        c+=lerp(float3(.48,.72,1.),float3(1.,.88,.74),hash2(v+13.))*point*point*
           (exp(-r2*(i==0?39.:82.))+.039*exp(-r2*15.))*(i==0?.14:.66);
        scale*=.38;
    }
    float mu=saturate(dot(rd,solar()));
    c*=lerp(.015,1.,ramp(10.,59.,frame[4].w));
    return c+float3(1.,.88,.66)*(22.*ramp(.999958,.999973,mu)+.09*exp((mu-1.)*86.));
}
float daylight(float n){return ramp(-.105,.105,n);}
// Slant path in an exponential atmosphere. On the night side measure the
// altitude at closest approach, including the second half of the chord.
float3 sunlight(float n,float h=0.){
    float tangent=h-.5*(radius()+h)*sq(min(0.,n));
    float column=exp(-max(-2.,tangent)*.116)/
                 (.036+.5*(max(0.,n)+sqrt(sq(max(0.,n))+.00096)));
    column*=1.+ramp(.0,-.051,n);
    return ramp(-3.4,2.6,tangent+max(0.,n)*115.)*exp(-float3(.038,.077,.155)*column);
}
float3 clearAir(float3 eye,float3 rd,float b,float h,float dist,float3 behind){
    float2 atm=shell(b,h,95.);
    float a=max(0.,atm.x),z=min(atm.y,dist);
    if(z<=a||disabled(32))return behind;
    float mu=dot(rd,solar());
    float phase=.72+.49*mu*mu;
    float aerosol=.28/pow(max(.016,1.35-1.33*mu),1.32);
    float mid=clamp(-b,a,z);
    float3 stepColor=0.,T=1.;
    const int n=24;
    float next=a;
    float day=dot(centreOffset(eye),solar());
    [loop] for(int j=0;j<n;j++){
        float u=float(j+1)/n;
        float t=next;
        next=mid+sq(1.-u)*(a-mid)+u*u*(z-mid);
        float d=.5*(t+next),ds=next-t;
        float alt=heightOf(eye+d*rd);
        float nz=(day+mu*d)/(radius()+alt);
        float profile=exp(-max(-1.5,alt)*.118);
        float haze=.0071*exp(-max(-1.,alt)*.305);
        float3 rayleigh=float3(.004,.0114,.031)*profile;
        // Broad absorption in the stratosphere also tints long paths
        // through the planet's penumbra blue.
        float3 ozone=float3(.00043,.00091,.00008)*saturate(1.-abs(alt-23.)/16.);
        float3 extinction=rayleigh+haze+ozone;
        float3 transmission=exp(-extinction*ds);
        float3 scatter=(rayleigh*phase+haze*aerosol)/(extinction+1.e-10);
        float dusk=nz+sqrt(max(0.,2.*alt/radius()))*.46;
        float3 diffuse=float3(.041,.072,.115)*ramp(-.195,-.046,dusk)+
                       float3(.038,.072,.142)*daylight(dusk);
        float3 src=sunlight(nz,alt)*scatter*(.79+.87*ramp(7.,41.,alt))+diffuse;
        // The light columns also cast shadows in the surrounding haze.
        if(h<105.&&!disabled(4)&&!disabled(2)&&alt<19.){
            float3 uvw=sunCoordinates(eye+d*rd);
            float cover=ramp(.49,.34,max3(abs(uvw-.5)))*ramp(105.,76.,h);
            if(cover>.001){
                float tau=lightField.SampleLevel(linearClamp,uvw,0);
                src*=1.-cover*.46*(1.-exp(-.36*tau));
            }
        }
        stepColor+=T*(1.-transmission)*src;
        T*=transmission;
    }
    return stepColor+behind*T;
}
float2 sunlightDepth(float3 p,float h,float footprint,Medium m){
    if(disabled(4))return 0.;
    float3 uvw=sunCoordinates(p);
    float w=ramp(128.,89.,frame[4].w)*ramp(.495,.39,max3(abs(uvw-.5)));
    float tau=0.;
    if(w>.001)tau=lightField.SampleLevel(linearClamp,uvw,0);
    // The shared optical depth suffices for rain. Even in deep shadow
    // cloud water needs a second, local estimate of the visible sky.
    if(w>.999&&m.extinction-m.rain<.006)return float2(tau,tau);
    // A narrowing cone resolves contact shadows missed by the shared
    // light volume. Outside it, follow the local planetary horizon.
    float3 up=centreOffset(p)/(radius()+h);
    float3 key=unit(solar()+up*max(0.,.29-dot(up,solar())));
    key=unit(lerp(key,skyKey(),w));
    float d=clamp(.49*footprint,.054,.38);
    float local=m.extinction*d*.42;
    [loop]for(int k=0;k<6;k++){
        float3 v=p+key*d;
        float s=density(v,heightOf(v),max(footprint*.86,d*.15),k<3).extinction;
        local+=s*d*1.21;
        if(local>11.||d>lerp(8.,.61,w))break;
        d*=2.38;
    }
    // Local skylight arrives through openings above a bank even when
    // a separate, distant bank blocks the low sun.
    float skyTau=local;
    if(h<13.&&m.extinction-m.rain>.008&&footprint<.78){
        float3 probe=unit(up+.46*key);
        float a=clamp(footprint,.13,.51);
        skyTau=.38*m.extinction*a;
        [unroll]for(int j=0;j<3;j++){
            float3 v=p+a*probe;
            skyTau+=density(v,heightOf(v),max(.022,a*.12),j==0).extinction*a;
            a*=3.4;
        }
        skyTau=lerp(skyTau,local,ramp(.32,.78,footprint));
    }
    return float2(lerp(local,.81*local+.65*tau,w),skyTau);
}
float3 inscatter(Medium m,float3 p,float h,float2 depth,float mu){
    float tau=depth.x;
    float day=dot(centreOffset(p),solar())/(radius()+h);
    // Successive scattering orders broaden the lobe and reduce effective
    // extinction. The sky remains a directional fill after local sunset.
    float direct=exp(-1.38*tau),through=exp(-.28*tau),deep=exp(-.063*tau);
    float phase=.69+.18*mu*mu+.13/pow(max(.055,1.39-1.31*mu),1.5);
    float powder=1.-.53*exp(-m.extinction*2.3);
    float altitude=.093+.907*ramp(-6.55,5.35,h);
    float3 incident=sunlight(day,h)*float3(1.24,1.19,1.09);
    // Fade direct sunset illumination below the local horizon. Only
    // diffuse sky and light scattered through the upper air remain.
    float sunlit=ramp(-.067,.024,day);
    incident*=sunlit;
    float3 broad=incident*(phase*direct*1.93*powder+.29*through+.084*deep);
    broad*=lerp(float3(.096,.19,.26),float3(1.),altitude);
    float skyView=ramp(-.23,-.055,day);
    float3 bounce=lerp(float3(.023,.045,.079),float3(.205,.329,.54),daylight(day));
    float3 ambient=bounce*(.22+.78*m.ambient)*(.26+.74*deep)*(.21+.79*altitude);
    float3 rim=lerp(float3(.054,.091,.147),float3(.214,.315,.48),ramp(-3.,10.,h));
    float low=ramp(-4.,-.6,h)*ramp(3.5,.4,h);
    ambient+=rim*(.037+(.59+.34*low)*direct*powder+.141*through+.046*deep)*
                  (.32+.68*ramp(-4.,1.4,h));
    // Multiple scattering at the ceiling lights the lower deck even
    // where a long column shadows the direct light.
    ambient+=float3(.013,.025,.043)*(.21+.79*m.ambient)*low*(1.-deep);
    float overhead=exp(-1.52*depth.y);
    float nearField=ramp(162.,39.,length(p-frame[4].xyz));
    float broken=.68+nearField*1.05*(field((p.xz+h*float2(.38,.15))/94.,4.).g-.5);
    float diffuse=(.014+.63*overhead+.145*exp(-.31*depth.y))*(.13+.87*powder);
    float3 fill=lerp(float3(.108,.172,.226),float3(.236,.274,.337),ramp(-4.,5.,h));
    float cloudWater=max(0.,m.extinction-m.rain);
    // Rain between the observer and a distant bank must not inherit the
    // bright silver tops. Preserve the path to the darker layer underneath.
    ambient+=fill*diffuse*broken*ramp(13.,7.,h)*(.29+.71*ramp(-7.,-.25,h))*
             ramp(.0,.036,cloudWater);
    ambient*=skyView;
    float3 pulse=0.;
    if(burst()>=.002){
        float3 uv=burstUV(p);
        float edge=max3(abs(uv-.5));
        if(edge<.5){
            float light=stormLight.SampleLevel(linearClamp,uv,0).x;
            float cloud=1.-exp(-cloudWater*2.);
            float response=lerp(.035,.69,cloud)*(.48+.65*exp(-.43*depth.y))+.11*saturate(m.rain*3.);
            pulse=float3(.49,.64,1.)*burst()*light*response*ramp(.5,.33,edge);
        }
    }
    return (broad+ambient)*lerp(1.,.24,saturate(2.*m.rain))*(1.-.14*m.storm)+pulse;
}
float3 deepCloud(float3 p){
    float4 w=field((p.xz-timeNow()*.009)/148.,0.);
    float nz=dot(centreOffset(p),solar())/radius();
    return lerp(float3(.035,.088,.155),float3(.205,.324,.42),w.r)*
       (.02+.98*daylight(nz))+.13*sunlight(nz)*w.g;
}

[shader("compute")]
[numthreads(8,8,1)]
void integrate(uint3 id:SV_DispatchThreadID){
    uint w,h;sky.GetDimensions(w,h);
    if(any(id.xy>=uint2(w,h)))return;
    float2 uv=(float2(id.xy)+.5+frame[2].zw)/float2(w,h);
    float3 origin=cameraPosition(settings.eye),rd=unit(ray(uv));
    float h0=frame[4].w,b=dot(centreOffset(origin),rd),mu=dot(rd,solar());
    float2 outside=shell(b,h0,20.);
    float2 base=shell(b,h0,-9.6);
    bool covered=base.x>0.&&base.y>=base.x;
    float start=max(0.,outside.x),end=covered?base.x:outside.y;
    if(start>0.)start=max(0.,start-1.);
    float pixelSize=2.*frame[1].y/h;
    float2 bolt=discharge(origin,rd,pixelSize);
    float visibility=1.;
    float trans=1.,dist=0.;
    float3 sum=0.;
    float jitter=frac(hash2(float2(id.xy)+.32)+.618033989*frame[2].y);
    if(!disabled(2)&&end>start){

        // Bound the path in dense horizontal haze. Concentrate integration
        // steps close to the observer as the angular size of features grows.
        float path=min(end-start,lerp(125.,910.,ramp(11.,51.,h0)));
        float stretch=lerp(.96,.21,ramp(0.,22.,start));
        uint budget=settings.steps;

        // Refine intersected intervals in place. Only advance the
        // coarse index once the interval has been integrated.
        float t=start;
        float fineEnd=start,fineStepLength=0.;
        [loop] for(uint i=0;i<budget&&trans>.006;){
            float f=float(i+1)/float(budget);
            float stop=start+path*lerp(f,f*f*lerp(1.,f,.73),stretch);
            float stepLength=stop-t;
            float fineStep=max(.074,pixelSize*t*1.86);
            bool refine=t<fineEnd;
            float dt=refine?min(stepLength,fineStepLength):stepLength;
            float s=t+lerp(.5,jitter,.83)*dt;
            float3 p=origin+s*rd;
            float hgt=heightOf(p);
            float footprint=max(max(pixelSize*.64,.00057)*s,dt*.125);
            Medium m=density(p,hgt,footprint,true);
            if(!refine&&dt>fineStep*1.7&&m.extinction-m.rain>.034){
                fineEnd=stop;
                fineStepLength=dt/clamp(ceil(dt/fineStep),2.,4.);
                continue;
            }
            if(stepLength-dt<.0001){i++;t=stop;}
            else t+=dt;
            if(m.extinction<.0005)continue;
            float weight=trans*(1.-exp(-m.extinction*dt));
            float2 tau=sunlightDepth(p,hgt,footprint,m);
            sum+=weight*inscatter(m,p,hgt,tau,mu);
            dist+=weight*s;
            trans-=weight;
            if(s<bolt.x)visibility=trans;
        }
    }
    // Composite the cloudy and unoccluded portions independently. The
    // distant sky must never pull the cloud motion vector out to infinity.
    float opacity=1.-trans;
    float cloudDepth=dist/max(.00001,opacity);
    float backgroundDepth=covered?base.x:30000.;
    float3 color=0.;
    if(opacity>.00001)
        color=opacity*clearAir(origin,rd,b,h0,cloudDepth,sum/opacity);
    if(trans>.0001){
        float3 bg=covered?deepCloud(origin+rd*base.x):stars(rd);
        color+=trans*clearAir(origin,rd,b,h0,backgroundDepth,bg);
    }
    color+=visibility*ramp(.008,.067,visibility)*bolt.y*burst()*float3(.42,.64,1.);
    float depth=1.-exp(-min(7.,dist+trans*backgroundDepth)*.19*frame[29].z);
    color=lerp(color,float3(.06,.091,.136),depth*.28);
    float guide=opacity>.05?max(.01,cloudDepth):backgroundDepth;
    sky[id.xy]=float4(max(0.,color),guide);
}
