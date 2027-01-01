#include "style/Inputs.slangh"

float3 engravedSurface(SurfacePoint point, uniform ObjectTags tags, uniform Subjects subjects,
        uniform float power, uniform float3 amber, uniform float3 azure, uniform float3 patina) {
    float3 c=point.color;
    float3 ray=subjects.prop.center-point.position;
    float d2=dot(ray,ray);
    float facing=saturate(dot(point.normal,ray)*rsqrt(max(.00001,d2)));
    float radiance=power*step(.0001,subjects.prop.radius)/(1.+d2*115.);
    if(tags.actor){
        // A little moving blue fill on the fingers and the near sleeve.
        float3 fill=azure*(.09+.41*point.albedo)*radiance*facing;
        return c+fill;
    }
    if(tags.kind==3u){
        float sky=smoothstep(.2,.8,point.albedo.b-point.albedo.r);
        return c*lerp(float3(1.,.84,.66),float3(.085,.19,.31),sky);
    }
    if(tags.kind==10u){
        float3 v=point.localPosition*rsqrt(max(1.e-12,dot(point.localPosition,point.localPosition)));
        float radial=max(.0001,length(v.xz));
        float theta=atan2(v.x,v.z);
        float pixel=length(fwidth(v));
        float width=clamp(pixel*.435,.001,.05);
        float latitude=abs(abs(v.y+.13)-.124);
        float meridian=abs(sin(theta*8.))*radial*.125;
        float wire=min(abs(abs(v.y)-.764),meridian);
        float lines=(1.-smoothstep(.001,width+.003,wire))*smoothstep(.11,.38,radial);
        float edge=1.-smoothstep(.002,.004+width,latitude);
        float teeth=1.-smoothstep(.002,.005+width,abs(sin(theta*64.))*radial*.015625);
        float tall=1.-smoothstep(.1,.32,abs(sin(theta*8.)));
        teeth*=1.-smoothstep(.013,.015+width,latitude-.018*tall);
        float spacing=pixel/radial;
        teeth*=1.-smoothstep(.013,.033,spacing);
        lines*=1.-smoothstep(.03,.13,spacing);
        float3 bandAxis=normalize(float3(.29,1.,.26));
        float arc=dot(v,bandAxis);
        float orbit=1.-smoothstep(.003,.006+width,abs(abs(arc)-.32));
        float node=length(float2(meridian,abs(arc)-.32));
        float beads=1.-smoothstep(.021,.026+width,node);
        float enamel=1.-smoothstep(.29,.57,point.metallic);
        float ink=saturate(max(edge,.78*teeth)+.42*lines+.68*orbit+beads);
        ink*=lerp(1.,.45,smoothstep(.013,.052,pixel));
        float3 base=c*lerp(float3(1.),patina,enamel);
        float3 brass=amber*(.43+.45*point.visibility+.48*power);
        base=lerp(base,brass,ink*.87);
        base+=amber*(.24*beads+.1*teeth+.14*(1.-enamel))*power;
        return base;
    }
    float3 bounced=amber*radiance*(.11+.14*point.metallic)*facing;
    return c*lerp(float3(.69,.74,.82),float3(1.),point.metallic)+bounced;
}

float3 engravedFinish(FinishPoint point,
        uniform float3 azure) {
    float3 col=point.color;
    float y=luminance(col);
    float shadows=1.-smoothstep(.02,.35,y);
    float3 cool=col*float3(.76,.92,1.023)+.021*azure;
    float3 warm=col*float3(1.018,1.,.97);
    return lerp(warm,cool,.77*shadows);
}
