#include "style/Inputs.slangh"

// Symmetric quadrature over the same angular field in both eyes.
float3 spreadMist(RasterPoint point, uniform LinearImage src, uniform bool horizontal, uniform float spacing) {
    float2 direction=float2(horizontal?1:0,horizontal?0:1)*spacing*point.fullSize.y/point.fullSize;
    float3 light=src.sample(point.uv);
    float total=1.;
    [unroll]for(int i=1;i<=8;++i){
        float x=float(i)*.375;
        float w=exp(-.5*x*x);
        float2 d=float(i)*direction;
        light+=w*(src.sample(point.uv+d)+src.sample(point.uv-d));
        total+=2.*w;
    }
    return light/total;
}

// The projection derivative removes any off-axis shift along the view direction.
float focalPixels(float4x4 projection, float height) {
    float3 rowY=projection[1].xyz,forward=projection[3].xyz;
    return .5*height*length(cross(rowY,forward))/max(dot(forward,forward),1e-8);
}

// The lens reads a full-resolution pair of registered colour and depth
// images. Address both with the same eye, sensor dimensions and texel centre.
float3 plateColour(LinearImage source,float2 pixel,uint eye,float2 extent) {
    int2 p=int2(clamp(pixel,0.,extent-1.));
    return source.image.Load(int4(p,eye,0)).rgb;
}
float plateDepth(DepthImage source,float2 uv,uint eye,float2 extent) {
    int2 p=int2(clamp(uv*extent,0.,extent-1.));
    return linearDepth(source.image.Load(int4(p,eye,0)));
}

// Prefer the farther surface when reducing at an occlusion edge.
float4 estimatePupil(RasterPoint point, uniform LinearImage src, uniform DepthImage depth,
        uniform LensView lens, uniform float halfDiameter, uniform float maxRadius) {
    float focalPx=focalPixels(lens.projection(point.eye),point.fullSize.y);
    float pupilScale=halfDiameter*focalPx;
    float inverseFocus=rcp(max(lens.focus,.001));
    float limitRadius=maxRadius*point.fullSize.y;
    float3 rgb[4];
    float radius[4];
    float farthest=limitRadius;
    [unroll]for(int j=0;j<4;++j){
        float2 p=floor((point.uv+(float2(j&1,j>>1)-.5)*.5/point.size)*point.fullSize);
        float z=plateDepth(depth,(p+.5)/point.fullSize,point.eye,point.fullSize);
        radius[j]=clamp(pupilScale*(rcp(z)-inverseFocus),-limitRadius,limitRadius);
        farthest=min(farthest,radius[j]);
        rgb[j]=plateColour(src,p,point.eye,point.fullSize);
    }
    float total=0.;
    float3 light=0.;
    [unroll]for(int j=0;j<4;++j){
        float d=(radius[j]-farthest)/max(.6,.32*abs(farthest));
        float w=exp2(-d*d);
        light+=rgb[j]*w;
        total+=w;
    }
    return float4(light/total,farthest);
}

// Fixed disk with paired taps and no temporal jitter.
float4 blurCircle(RasterPoint point, uniform FieldImage src) {
    float4 center=src.load(point.pixel);
    float radius=abs(center.w);
    if(radius<=.8)return center;
    float3 light=center.xyz;
    float total=1.;
    float direction=sign(center.w);
    [unroll]for(int j=0;j<18;++j){
        float phase=float(j)*1.9416110387;
        float2 ray=float2(cos(phase),sin(phase))*sqrt((float(j)+.75)/18.25);
        float2 d=ray*radius/point.fullSize;
        float4 a=src.sample(point.uv+d);
        float4 b=src.sample(point.uv-d);
        // Two defocused surfaces can cover one another. Test the
        // donor's footprint instead of treating every depth change
        // as a hard silhouette. Sharp and opposite-side taps stay out.
        float2 donor=float2(a.w,b.w)*direction;
        float2 diff=(donor-radius)/max(1.25,.67*radius);
        float2 w=smoothstep(.28,1.4,donor)
            *smoothstep(-.65,.65,donor+.58-radius*length(ray))*exp2(-diff*diff);
        light+=w.x*a.xyz+w.y*b.xyz;
        total+=w.x+w.y;
    }
    return float4(light/total,center.w);
}

// Four bilinear samples cover one 4x4 tile at exact multiples of four.
float3 gatherHaze(RasterPoint point, uniform LinearImage src) {
    float2 d=.25/point.size;
    float2 e=float2(-d.x,d.y);
    return .25*(src.sample(point.uv-d)+src.sample(point.uv+d)
               +src.sample(point.uv-e)+src.sample(point.uv+e));
}

float3 resolveLens(RasterPoint point, uniform LinearImage source, uniform FieldImage disc,
        uniform LinearImage glare, uniform DepthImage depth, uniform LensView lens,
        uniform float halfDiameter, uniform float maxRadius, uniform bool diffraction,
        uniform float diffractionScale, uniform float scatter) {
    float focalPx=focalPixels(lens.projection(point.eye),point.fullSize.y);
    float pupilScale=halfDiameter*focalPx;
    float inverseFocus=rcp(max(lens.focus,.001));
    float limitRadius=maxRadius*point.fullSize.y;
    float3 axisMTF=float3(1.),cornerMTF=float3(1.);
    if(diffraction){
        // Normalized frequency f*lambda*Fpx/D at (0.5,0) and (0.5,0.5).
        float3 freq=float3(610.,550.,460.)*diffractionScale*focalPx;
        float3 x=saturate(freq),y=saturate(freq*1.41421356237);
        axisMTF=.63661977237*(acos(x)-x*sqrt(max(0.,1.-x*x)));
        cornerMTF=.63661977237*(acos(y)-y*sqrt(max(0.,1.-y*y)));
    }
    float coc=clamp(pupilScale*(rcp(plateDepth(depth,point.uv,point.eye,point.fullSize))-inverseFocus),-limitRadius,limitRadius);
    float radius=abs(coc);
    // A uniform disk with radius r has per-axis variance r*r/4.
    // Match the separable small blur and diffraction response at
    // axial and diagonal Nyquist with one normalized 3x3 kernel.
    float contrast=saturate(1.-.5*radius*radius);
    float3 axial=.5*(1.-cornerMTF*contrast*contrast);
    float3 diagonal=max(.5*(1.-axisMTF*contrast-axial),0.);
    float3 center=source.load(point.pixel);
    float3 card=0.,diag=0.;
    [unroll]for(int j=0;j<4;++j){
        float2 p=float2(j&1,j>>1)*2.-1.;
        diag+=source.load(point.pixel+p);
        card+=source.load(point.pixel+.5*float2(p.x-p.y,p.x+p.y));
    }
    float3 small=center+axial*(.25*card-center)+diagonal*(.25*diag-center);
    if(radius>.8){
        float2 q=point.uv*disc.size-.5;
        float2 base=floor(q),t=frac(q);
        float3 large=0.;
        float weight=0.;
        [unroll]for(int j=0;j<4;++j){
            float2 step=float2(j&1,j>>1);
            float4 point=disc.load(base+step);
            float2 spatial=lerp(1.-t,t,step);
            float delta=(point.w-coc)/max(1.1,.56*radius);
            float w=spatial.x*spatial.y*exp2(-delta*delta)
                *smoothstep(.12,min(1.35,.62*radius),point.w*sign(coc));
            large+=w*point.xyz;
            weight+=w;
        }
        float blend=smoothstep(.8,2.3,radius)*smoothstep(.008,.16,weight);
        small=lerp(small,large/max(.0001,weight),blend);
    }
    return lerp(small,glare.sample(point.uv),scatter);
}
