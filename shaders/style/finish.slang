#ifdef STUDIO_CUSTOM_FINISH
#include "finishPrograms.slangh"
#include "Depth.slangh"
float3 styleFinish(FinishPoint point) {
#include "finishBindings.slangh"
    return point.color;
}
#endif
// User style stage. The argument is linear and display-referred; scene EXR is upstream.
float3 customFinish(float3 color,float2 uv,uint eye,float time,uint style,float amount) {
#ifdef STUDIO_CUSTOM_FINISH
    FinishPoint point={color,uv,eye,time,style,amount,world.info.xy};
    return styleFinish(point);
#else
    float3 c=color;
    if(style==1) {
        float y=luminance(c);
        c=lerp(float3(.021,.058,.102),float3(1,.845,.674),smoothstep(.02,1,y));
        c=lerp(color,c,.38)*float3(1,.969,.915);
    } else if(style==2) {
        float3 bands=floor(color*6+.4)/6;
        c=lerp(bands,color,.22)*float3(.93,1.02,1.08);
    } else if(style==3) {
        float y=luminance(c);
        c=lerp(float3(.016,.022,.027),float3(1.03,1.01,.95),saturate((y-.1)*1.18+.04));
    }
    return lerp(color,c,amount);
#endif
}
