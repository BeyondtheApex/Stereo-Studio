#include "style/Inputs.slangh"

// Estimate the horizon in a world-space radius at half resolution.
// The input image ties this visibility pass to its scene and viewpoint.
float4 horizonAO(RasterPoint point, uniform LinearImage color,
        uniform SurfaceDepth scene, uniform LensView lens,
        uniform float radius, uniform uint axes, uniform uint taps) {
    float z=scene.depth.sample(point.uv);
    float range=clamp(radius,.002,.5);
    float projection=.5*point.size.y*length(lens.projection(point.eye)[1].xyz);
    float pitch=z/max(projection,1.);
    if(z>=lens.farPlane*.99 || pitch>range) return float4(0,z,.001,0);
    float3 p=scene.positionAt(point.uv), n=scene.normalAt(point.uv);
    float grazing=abs(dot(n,normalize(lens.eyePosition-p)));
    float scale=clamp(pitch*lerp(2.2,.5,grazing),.00075,.025);
    float reach=clamp(range/pitch,1.,96.);
    float bias=.00019+.055*pitch;
    float phase=frac(dot(point.pixel,float2(.25,.5625)));
    float jitter=frac(dot(point.pixel,float2(.6875,.375)));
    float sum=0.;
    [unroll]for(int axis=0;axis<axes;++axis){
        float a=(axis+phase)*(3.14159265/axes);
        float2 ray=float2(cos(a),sin(a))/point.size;
        float2 horizon=0.;
        [unroll]for(int j=0;j<taps;++j){
            float t=(j+.53+.4*jitter)/taps;
            float2 step=ray*(.65+reach*t*t);
            float3 d0=scene.positionAt(point.uv-step)-p;
            float3 d1=scene.positionAt(point.uv+step)-p;
            float2 sq=max(float2(dot(d0,d0),dot(d1,d1)),1e-10);
            float2 up=(float2(dot(n,d0),dot(n,d1))-bias)*rsqrt(sq);
            float2 falloff=saturate(1.-sq/(range*range));
            horizon=max(horizon,(up-.045)*falloff);
        }
        sum+=horizon.x+horizon.y;
    }
    return float4(sum*(.5/axes),z,scale,grazing);
}

float4 cleanAO(RasterPoint point, uniform FieldImage raw) {
    float4 anchor=raw.load(point.pixel);
    float sum=0.,weight=0.;
    [unroll]for(int j=-1;j<=1;++j)[unroll]for(int i=-1;i<=1;++i){
        float4 other=raw.load(point.pixel+float2(i,j));
        float gap=(other.y-anchor.y)/max(.001,other.z+anchor.z);
        float w=exp2(-.66*(i*i+j*j)-gap*gap-3.*abs(other.w-anchor.w));
        sum+=w*other.x;
        weight+=w;
    }
    return float4(sum/max(weight,.001),anchor.yzw);
}

float3 applyAO(RasterPoint point, uniform LinearImage scene, uniform FieldImage occlusion,
        uniform DepthImage depth, uniform float strength) {
    float z=depth.sample(point.uv);
    float2 at=point.uv*occlusion.size-.5;
    float2 base=floor(at),t=frac(at);
    float sum=0.,weight=0.;
    [unroll]for(int j=0;j<=1;++j)[unroll]for(int i=0;i<=1;++i){
        float4 other=occlusion.load(base+float2(i,j));
        float gap=(other.y-z)/max(.00065,1.45*other.z);
        float2 spatial=lerp(1.-t,t,float2(i,j));
        float w=spatial.x*spatial.y*exp2(-gap*gap);
        sum+=w*other.x;
        weight+=w;
    }
    float3 baseColor=scene.sample(point.uv);
    float influence=saturate(sum/max(weight,.055)*max(0.,strength));
    float nonEmissive=1.-smoothstep(.78,2.1,luminance(baseColor));
    return baseColor*(1.-min(.84,influence)*nonEmissive*float3(.91,.97,1.));
}
