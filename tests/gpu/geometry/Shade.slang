[[vk::binding(0,0)]] Texture2D<float4> current;
[[vk::binding(1,0)]] Texture2D<float4> materials[32];
[[vk::binding(2,0)]] Texture2DArray<float4> layers;

float4 sampleCell(float4 value, uint material) {
    return float4(value.rgb, (material + 1) / 255.0);
}

[shader("fragment")]
float4 gridFixed(nointerpolation uint material : TEXCOORD0) : SV_Target {
    return sampleCell(current.Load(int3(0,0,0)), material);
}

[shader("fragment")]
float4 gridIndexed(nointerpolation uint material : TEXCOORD0) : SV_Target {
    return sampleCell(materials[NonUniformResourceIndex(material)].Load(int3(0,0,0)), material);
}

[shader("fragment")]
float4 gridLayer(nointerpolation uint material : TEXCOORD0) : SV_Target {
    return sampleCell(layers.Load(int4(0,0,material,0)), material);
}
