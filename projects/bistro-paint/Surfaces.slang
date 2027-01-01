// Rasterise the smooth mesh normal and the source material index into a separate guide.
// Reuse the renderer's visibility result, including alpha-tested geometry and decals.
[[vk::binding(0)]] StructuredBuffer<float4> frame;
[[vk::binding(1)]] StructuredBuffer<float4> objects;
[[vk::binding(2)]] StructuredBuffer<float4> vertices;
[[vk::binding(3)]] Texture2DArray<float> sceneZ;

[[vk::binding(4)]] StructuredBuffer<float4> materials;
[[vk::binding(6)]] SamplerState maps;
[[vk::binding(7)]] Texture2D<float4> textures[];

struct Surface {
    float4 clip : SV_Position;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD1;
    nointerpolation uint material : TEXCOORD0;
};

Surface surfaceAt(uint vertex, uint instance, uint eye) {
    uint o = 9 * instance;
    float4 p = float4(vertices[3 * vertex].xyz, 1);
    float3 n = vertices[3 * vertex + 1].xyz;
    uint cam = 6 + 8 * eye;
    float3 q = float3(dot(p, objects[o]), dot(p, objects[o+1]), dot(p, objects[o+2])) - frame[cam].xyz;
    float4 lens = frame[1];
    float z = dot(q, frame[cam+3].xyz);
    float2 xy = float2(dot(q, frame[cam+1].xyz), -dot(q, frame[cam+2].xyz)) / lens.zw;
    xy -= frame[2].xy * (2 * frame[0].zw * z);
    Surface v;
    v.clip = float4(xy, (z - lens.x) * (lens.y / (lens.y - lens.x)), z);
    v.normal = normalize(float3(dot(n, objects[o+3].xyz), dot(n, objects[o+4].xyz), dot(n, objects[o+5].xyz)));
    v.uv = float2(vertices[3*vertex].w,vertices[3*vertex+1].w);
    v.material = asuint(objects[o+8].w);
    return v;
}

[shader("vertex")]
Surface projectSurface(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID, uint eye : SV_ViewID) {
    return surfaceAt(vertex, instance, eye);
}

// The transparent guide needs neither the paint UVs nor the material index.
struct GlazeSurface {
    float4 clip : SV_Position;
    float3 normal : NORMAL;
};

[shader("vertex")]
GlazeSurface projectGlaze(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID, uint eye : SV_ViewID) {
    Surface s = surfaceAt(vertex, instance, eye);
    GlazeSurface g;
    g.clip = s.clip;
    g.normal = s.normal;
    return g;
}

struct SurfaceData {
    float4 face : SV_Target0;
    float4 pigment : SV_Target1;
};

[shader("fragment")]
SurfaceData tagSurface(Surface v, uint eye : SV_ViewID) {
    float2 dx = ddx(v.uv), dy = ddy(v.uv);
    float deviceZ = sceneZ.Load(int4(int2(v.clip.xy), eye, 0));
    if (abs(deviceZ - v.clip.z) > 0.000001) discard;
    uint m=6*v.material;
    int index=int(materials[m+3].x);
    float3 coarse=materials[m].rgb;
    // The coarser pigment sample stays attached to the mesh under motion.
    if(index>=0) coarse*=textures[NonUniformResourceIndex(index)].SampleGrad(maps,v.uv,dx*exp2(1.22),dy*exp2(1.22)).rgb;
    float4 flags=materials[m+5];
    SurfaceData outData;
    outData.face=float4(normalize(v.normal),float(v.material));
    outData.pigment=float4(coarse,flags.x==1&&flags.y==1?1:0);
    return outData;
}

// Independent front-surface normal for reflection. The derivatives measure
// rotation per unit of projected world length, not per pixel.
[shader("fragment")]
float4 tagGlaze(GlazeSurface v, uint eye : SV_ViewID) : SV_Target0 {
    float3 n=normalize(v.normal);
    float3 dx=ddx(n), dy=ddy(n);
    float turn=sqrt(dot(dx,dx)+dot(dy,dy));
    float span=2*frame[1].w*frame[0].w/max(.00001,v.clip.w);
    float deviceZ=sceneZ.Load(int4(int2(v.clip.xy),eye,0));
    if(abs(deviceZ-v.clip.z)>.000001) discard;
    return float4(n*.5+.5,smoothstep(.55,7.,turn/span));
}
