#pragma once

namespace studio::gpu {
// Requested by the live renderer plan. Device::images records only the bits
// actually enabled on the logical device.
struct ImageFeatures {
    bool cubeArray{};
    bool compressedBC{};
    bool extendedStorage{};
    bool runtimeArrays{};
    bool variableDescriptors{};
    bool partiallyBound{};
    bool updateAfterBind{};
    void include(ImageFeatures other)noexcept{
        cubeArray|=other.cubeArray;
        compressedBC|=other.compressedBC;
        extendedStorage|=other.extendedStorage;
        runtimeArrays|=other.runtimeArrays;
        variableDescriptors|=other.variableDescriptors;
        partiallyBound|=other.partiallyBound;
        updateAfterBind|=other.updateAfterBind;
    }
    bool permits(ImageFeatures needs)const noexcept{
        return (!needs.cubeArray||cubeArray)&&(!needs.compressedBC||compressedBC)&&(!needs.extendedStorage||extendedStorage)&&
            (!needs.runtimeArrays||runtimeArrays)&&(!needs.variableDescriptors||variableDescriptors)&&
            (!needs.partiallyBound||partiallyBound)&&(!needs.updateAfterBind||updateAfterBind);
    }
};
}
