/** Dense animation records shared by optional host bindings and RuntimeIR.
 * Matrix rows follow the storage order of skin.slang's float4x4 elements.
 * Shape controls include a left/right sleeve pair per actor when present. */
export const characterMotion=Object.freeze({
    jointWorld:{layout:'skin-joint-world-v1',stride:64},
    shapeWeights:{layout:'skin-shape-weights-v1',stride:4}
} as const)
