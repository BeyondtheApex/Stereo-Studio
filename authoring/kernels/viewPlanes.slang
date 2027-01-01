// A descriptor per logical view. Keep the view list static within a plan:
// the GPU can then use ordinary bindings without descriptor indexing.
// LIST(n) substitutes n camera indices for an operation.
#include "projection.slangh"
#ifndef VIEW_COUNT
#define VIEW_COUNT 1
#endif
#if VIEW_COUNT < 1 || VIEW_COUNT > 32
#error "Expected 1..32 logical views"
#endif
#define LIST_1(X) X(0)
#define LIST_2(X) LIST_1(X) X(1)
#define LIST_3(X) LIST_2(X) X(2)
#define LIST_4(X) LIST_3(X) X(3)
#define LIST_5(X) LIST_4(X) X(4)
#define LIST_6(X) LIST_5(X) X(5)
#define LIST_7(X) LIST_6(X) X(6)
#define LIST_8(X) LIST_7(X) X(7)
#define LIST_9(X) LIST_8(X) X(8)
#define LIST_10(X) LIST_9(X) X(9)
#define LIST_11(X) LIST_10(X) X(10)
#define LIST_12(X) LIST_11(X) X(11)
#define LIST_13(X) LIST_12(X) X(12)
#define LIST_14(X) LIST_13(X) X(13)
#define LIST_15(X) LIST_14(X) X(14)
#define LIST_16(X) LIST_15(X) X(15)
#define LIST_17(X) LIST_16(X) X(16)
#define LIST_18(X) LIST_17(X) X(17)
#define LIST_19(X) LIST_18(X) X(18)
#define LIST_20(X) LIST_19(X) X(19)
#define LIST_21(X) LIST_20(X) X(20)
#define LIST_22(X) LIST_21(X) X(21)
#define LIST_23(X) LIST_22(X) X(22)
#define LIST_24(X) LIST_23(X) X(23)
#define LIST_25(X) LIST_24(X) X(24)
#define LIST_26(X) LIST_25(X) X(25)
#define LIST_27(X) LIST_26(X) X(26)
#define LIST_28(X) LIST_27(X) X(27)
#define LIST_29(X) LIST_28(X) X(28)
#define LIST_30(X) LIST_29(X) X(29)
#define LIST_31(X) LIST_30(X) X(30)
#define LIST_32(X) LIST_31(X) X(31)
#define LIST_FOR(n) LIST_##n
#define LIST(n) LIST_FOR(n)

#define INPUT(i) STUDIO_VIEW(i, camera##i)
LIST(VIEW_COUNT)(INPUT)
[[vk::binding(VIEW_COUNT, 0)]] RWStructuredBuffer<float4> frusta;

// Planes corresponding to -w <= x,y <= w and 0 <= z <= w.
#define PLANES(i) { \
    float4x4 m=camera##i##VP(); \
    uint j=6u*(i); \
    frusta[j+0]=m[3]+m[0]; frusta[j+1]=m[3]-m[0]; \
    frusta[j+2]=m[3]+m[1]; frusta[j+3]=m[3]-m[1]; \
    frusta[j+4]=m[2];      frusta[j+5]=m[3]-m[2]; \
}

[shader("compute")]
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    LIST(VIEW_COUNT)(PLANES)
}
