[[vk::binding(1)]] Texture2D<float4> resolved;
[[vk::binding(2)]] Texture2D<float4> halo;
[[vk::binding(3)]] SamplerState linearClamp;
[[vk::binding(12)]] [[vk::image_format("rgba8")]] RWTexture2D<float4> display;
float3 colorAt(int2 p, int2 edge) {
    return sqrt(max(0.0, resolved[clamp(p, int2(0), edge)].rgb));
}
[shader("compute")]
[numthreads(8,8,1)]
void finishPaint(uint3 tid : SV_DispatchThreadID) {
    int2 p = tid.xy;
    uint w, h;
    resolved.GetDimensions(w,h);
    int2 edge = int2(w-1,h-1);
    if (any(p > edge)) return;
    float3 c = colorAt(p,edge);
    float3 mean = 0.25*(colorAt(p+int2(1,0),edge)+colorAt(p-int2(1,0),edge)
                       +colorAt(p+int2(0,1),edge)+colorAt(p-int2(0,1),edge));
    // Recover medium-size value changes without amplifying surface grain.
    float3 outer=.125*(colorAt(p+int2(3,0),edge)+colorAt(p-int2(3,0),edge)
                +colorAt(p+int2(0,3),edge)+colorAt(p-int2(0,3),edge)
                +colorAt(p+int2(2,2),edge)+colorAt(p-int2(2,2),edge)
                +colorAt(p+int2(-2,2),edge)+colorAt(p-int2(-2,2),edge));
    float3 detail = c-mean;
    float delta = dot(float3(.21,.72,.07),.54*mean+.46*c-outer);
    // Ink dense seams at moderate contrast. Limit overshoot where thin
    // silhouettes already produce high-contrast, sub-pixel strokes.
    float contrast=abs(delta)+abs(dot(float3(.21,.72,.07),detail));
    // Judge fine detail relative to the surrounding tone. A subtle joint
    // can take more sharpening than a strong edge in the same shadow.
    float center=dot(c,float3(.21,.72,.07));
    float surround=dot(outer,float3(.21,.72,.07));
    float tone=smoothstep(.045,.42,min(center,surround));
    float relative=contrast/max(.035,.5*(center+surround));
    float gain=(1.-.76*smoothstep(.06,.26,contrast))/(1.+(1.-tone)*(.36+6.2*relative*relative));
    float ink = clamp(delta*.62*gain, -.058, .06);
    float3 aura=halo.SampleLevel(linearClamp,(p+.5)/float2(w,h),0).rgb;
    float3 enhance=clamp(.34*detail*gain,-.027,.035)+ink;
    // Limit the extra contrast as a fraction of the light already present.
    float budget=max(.0001,lerp(.088,.24,tone)*center);
    float shift=abs(dot(enhance,float3(.21,.72,.07)));
    c=saturate(c+enhance*(budget/max(budget,shift)));
    float3 diffusion=aura*(.99-.38*aura);
    display[p] = float4(c+(1-c)*diffusion,1.0);
}
