#include "coverage.slangh"

// Fallback for a rig with one base-colour atlas. Limit to the hand
// proxy, then attenuate ocher yarn, metal and dark lashes.
float handZone(SurfacePoint point, uniform ObjectTags tags,
        uniform Subjects subjects, uniform StyleLighting lighting) {
    float3 reflectance=point.albedo;
    float warmth=(reflectance.r-reflectance.g)/(reflectance.r+.015);
    float ochre=(reflectance.g-reflectance.b)/(reflectance.r+.025);
    float separation=distance(point.position,subjects.hand.center);
    float normalSkin=smoothstep(.105,.30,warmth)*(1.-smoothstep(.195,.37,ochre))
        *smoothstep(.022,.095,reflectance.r)*(1.-smoothstep(.18,.55,point.metallic));
    float proximity=1.-smoothstep(.136,.178,separation);
    float thread=1.-smoothstep(.834,.874,point.roughness/max(.01,lighting.roughnessScale));
    return tags.actor?normalSkin*thread*proximity*step(.0001,subjects.hand.radius):0.;
}

float2 microSlope(float2 q,float width) {
    float2 cell=floor(q);
    float2 center=float2(hash21(cell),hash21(cell+float2(12.74,71.67)));
    float2 d=frac(q)-(.33+.34*center);
    float r=saturate(1.-9.7*dot(d,d));
    return d*(10.*r*r*(1.-smoothstep(.15,.51,width)));
}
float dermalBand(float2 uv){
    float2 p=floor(uv);
    float2 t=frac(uv);
    t=t*t*(3.-2.*t);
    return lerp(lerp(hash21(p),hash21(p+float2(1,0)),t.x),
                lerp(hash21(p+float2(0,1)),hash21(p+1.),t.x),t.y)-.5;
}
// Smith visibility, GGX normal distribution, Schlick Fresnel and NdotL.
// a2 is alpha squared including the estimated normal variance.
float dermalSpec(float3 n,float3 v,float3 l,float a2,float f0){
    float3 h=v+l;
    h*=rsqrt(max(1.e-10,dot(h,h)));
    float nl=saturate(dot(n,l)),nv=max(.0001,dot(n,v)),nh=saturate(dot(n,h));
    float spec=nh*nh*(a2-1.)+1.;
    float d=a2/(3.141593*spec*spec);
    float visibility=.5/max(.0001,nl*sqrt(nv*nv*(1.-a2)+a2)+nv*sqrt(nl*nl*(1.-a2)+a2));
    float grazing=1.-saturate(dot(v,h));
    float fresnel=f0+(1.-f0)*grazing*grazing*grazing*grazing*grazing;
    return fresnel*min(d*visibility,60.)*nl;
}

// Heights and highlights are tied to the model UVs. A conservative footprint
// fades unresolved bands before evaluating the microfacet response.
float3 skinResponse(SurfacePoint point, uniform ObjectTags tags, uniform Subjects subjects,
        uniform StyleLighting lighting, uniform SurfaceCoverage coverage,
        uniform float relief, uniform float coating, uniform float warmth, uniform float contact) {
    if(tags.actor){
        float zone=saturate(coverage.weight);
        float2 du=ddx(point.uv),dv=ddy(point.uv);
        float3 dx=ddx(point.position),dy=ddy(point.position);
        float3 n=point.normal,v=point.view,l=point.light;
        float3 dn=ddx(n),dm=ddy(n);
        float variance=min(.02,.085*(dot(dn,dn)+dot(dm,dm)));
        if(zone>0.){
            float det=du.x*dv.y-du.y*dv.x;
            float3 tangent=(dx*dv.y-dy*du.y)*sign(det);
            tangent-=n*dot(tangent,n);
            tangent*=rsqrt(max(dot(tangent,tangent),1.e-24));
            float3 bitangent=cross(n,tangent);
            bitangent*=sign(dot(bitangent,dy*du.x-dx*dv.x)*det);
            float footprint=max(length(du),length(dv));
            float2 q=point.uv;
            float2 groove=microSlope(q*1640.,footprint*1640.)
                        +microSlope(q.yx*3500.,footprint*3500.).yx;
            float coarse=dermalBand(q*137.);
            float fine=dermalBand(q*579.)*(1.-smoothstep(.15,.51,footprint*579.));
            float3 u=normalize(n+relief*(tangent*groove.x+bitangent*groove.y));
            // Replace the direct light's original reflection exactly
            // once. Environment and small source terms remain intact.
            float rough=point.roughness;
            float old=dermalSpec(n,v,l,rough*rough*rough*rough,.038);
            float broad=.549+.071*coarse-.062*fine;
            float tight=.338+.044*coarse+.041*fine;
            float soft=dermalSpec(u,v,l,pow(broad,4.)+variance,.028);
            float flash=dermalSpec(u,v,l,pow(tight,4.)+variance,.028);
            float spec=lerp(soft,flash,coating);
            float3 key=lighting.keyRGB.xyz*lighting.power*point.visibility*lerp(.65,1.,point.occlusion);
            float3 base=max(point.color-key*old,0.);
            float nl=dot(u,l);
            float wrap=saturate((nl+.48)/1.48)-saturate(nl);
            float3 blood=float3(.053,.008,.003)*warmth*wrap;
            float3 balanced=base*lerp(float3(1.),float3(1.027,.966,.932),warmth);
            balanced*=1.+float3(.040,.072,.09)*coarse+.075*fine;
            balanced+=base*(.32*relief*dot((u-n),l));
            // Author-controlled colour cue around contact. Recompute
            // the signed distance after skinning and pose corrections.
            float gap=distance(point.position,subjects.prop.center)-subjects.prop.radius;
            float blanch=1.-smoothstep(.0002,.004,gap);
            float edge=(1.-smoothstep(.006,.022,gap))*(1.-blanch);
            float proximityWeight=contact*step(.0001,subjects.prop.radius);
            balanced*=1.+proximityWeight*(float3(.019,.102,.105)*blanch
                +float3(.055,-.137,-.132)*edge);
            float3 response=balanced+key*(spec+blood);
            point.color=lerp(point.color,response,saturate(zone));
        }
    }
    return point.color;
}

float handSkin(SurfacePoint point, uniform ObjectTags tags, uniform uint side){
    return smoothstep(.15,.9,handCoverage(tags,side))*(1.-tags.nailMask);
}

float3 nailFinish(SurfacePoint point, uniform ObjectTags tags, uniform StyleLighting lighting,
        uniform uint side, uniform float polish, uniform float tipPosition, uniform float softbox) {
    if(tags.actor&&tags.nailMask>0.){
        float2 q=saturate(point.uv);
        float x=q.x*2.-1.,v=q.y;
        float2 width=max(.004,fwidth(q)*.71);
        float center=x*x;
        float arc=tipPosition-.045*center;
        float tip=smoothstep(arc-width.y-.013,arc+width.y+.013,v);
        float root=1.-smoothstep(.10-width.y,.21+width.y,v+.12*center);
        float wall=1.-smoothstep(.012,.112+width.x,min(q.x,1.-q.x));
        float groove=sin(q.x*62.83185+v*.68)*(1.-smoothstep(.014,.048,width.x));
        float seam=1.-smoothstep(.006,.074+width.y,v);
        float3 bed=lerp(float3(.978,.795,.824),float3(.77,.61,.59),wall*.89);
        bed=lerp(bed,float3(1.02,1.06,1.15),root*.65);
        bed=lerp(bed,float3(1.074,1.28,1.355),tip*.94);
        bed*=lerp(float3(1.),float3(.746,.618,.574),seam);
        bed*=1.+.011*groove;
        float3 n=point.normal,eyeRay=point.view,l=point.light;
        float oldRough=point.roughness;
        float old=dermalSpec(n,eyeRay,l,pow(oldRough,4.),.038);
        float rough=.30+.066*wall+.035*tip+.014*groove;
        float3 dx=ddx(n),dy=ddy(n);
        float variance=min(.045,.09*(dot(dx,dx)+dot(dy,dy)));
        float reflection=dermalSpec(n,eyeRay,l,pow(rough,4.)+variance,.041);
        float3 key=lighting.keyRGB.xyz*lighting.power*point.visibility*lerp(.65,1.,point.occlusion);
        float3 coated=max(0.,point.color-key*old)*bed+key*reflection;
        // A tall studio softbox, fixed in world space. The camera
        // sees its image move over the curved plate in each eye.
        float3 ray=reflect(-eyeRay,n);
        float2 panel=float2(ray.x+.24*ray.z+.016*groove,ray.y-.02);
        float2 spread=float2(.072+rough*.23,.51);
        float2 uvPanel=panel/spread;
        float image=exp(-dot(uvPanel,uvPanel))*smoothstep(.15,.63,ray.z);
        float power=softbox*saturate(.66*lighting.power+lighting.keyRGB.w);
        coated+=float3(.144,.153,.165)*image*(1.-.5*seam)*point.occlusion*power;
        point.color=lerp(point.color,coated,polish*handCoverage(tags,side)*tags.nailMask);
    }
    return point.color;
}
