#include "../../../shaders/poseLayout.slangh"

// Authoring supplies two control keys. Export the packed hand transform and
// a tint table directly to the consumer's existing read-only input views.
struct Key {
    float4 hand;
    float4 accent;
};
struct Control {
    float phase;
    uint selected;
};
[[vk::push_constant]] ConstantBuffer<Control> control;
[[vk::binding(0,0)]] StructuredBuffer<Key> keys;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> transforms;
[[vk::binding(2,0)]] RWStructuredBuffer<float4> colors;

[shader("compute")]
[numthreads(1,1,1)]
void deviceInputs() {
    float t = saturate(control.phase);
    float3 hand = lerp(keys[0].hand.xyz, keys[1].hand.xyz, t);
    float4 accent = lerp(keys[0].accent, keys[1].accent, t);
    // One scalar storage view also covers the 28-byte transform stride.
    for (uint word = 0; word < STUDIO_POSE_EXTRA / 4; ++word)
        transforms[word] = word == 3 ? asuint(1.f) : 0u;
    for (uint axis = 0; axis < 3; ++axis)
        transforms[STUDIO_POSE_XYZ / 4 + axis] = asuint(hand[axis]);
    uint rows, stride;
    colors.GetDimensions(rows, stride);
    for (uint row = 0; row < rows; ++row)
        colors[row] = row == control.selected ? accent : float4(1, 1, 1, 1);
}
