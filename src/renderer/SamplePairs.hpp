#pragma once
#include "Compiled.hpp"
#include "gpu/ShaderReflection.hpp"
#include <algorithm>
#include <unordered_map>

namespace studio::render {
// SPIR-V sampler descriptors have no comparison bit. Follow the actual
// sampled-image operands through loads and table access chains instead of
// imposing every sampler's filtering requirements on every image.
inline std::vector<SamplePair> samplePairs(std::span<const uint32_t> words,const SpvReflectShaderModule& m){
    std::vector<SamplePair> result;
    std::unordered_map<uint32_t,uint32_t> roots;
    std::unordered_map<uint32_t,SamplePair> pairs;
    bool samplers=false;
    for(uint32_t i=0;i<m.descriptor_binding_count;++i){
        const auto& d=m.descriptor_bindings[i];
        samplers|=d.descriptor_type==SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLER;
        if(d.descriptor_type==SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLER||
           d.descriptor_type==SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLED_IMAGE)roots[d.spirv_id]=d.binding;
    }
    if(!samplers)return result;
    for(size_t i=5;i<words.size();){
        const size_t n=words[i]>>16;
        if(!n||n>words.size()-i)throw std::invalid_argument("Invalid SPIR-V instruction length");
        auto w=words.subspan(i,n);
        auto op=SpvOp(w[0]&0xffffu);
        if(n>=4&&(op==SpvOpLoad||op==SpvOpCopyObject||op==SpvOpAccessChain||op==SpvOpInBoundsAccessChain||
           op==SpvOpPtrAccessChain||op==SpvOpInBoundsPtrAccessChain)){
            if(auto r=roots.find(w[3]);r!=roots.end())roots[w[2]]=r->second;
            if(op==SpvOpCopyObject)if(auto p=pairs.find(w[3]);p!=pairs.end())pairs[w[2]]=p->second;
        }else if(n==5&&op==SpvOpSampledImage){
            auto image=roots.find(w[3]),sampler=roots.find(w[4]);
            if(image!=roots.end()&&sampler!=roots.end())pairs[w[2]]={image->second,sampler->second};
        }else if(n>=4&&((op>=SpvOpImageSampleImplicitLod&&op<=SpvOpImageSampleProjDrefExplicitLod)||
                 op==SpvOpImageGather||op==SpvOpImageDrefGather)){
            auto it=pairs.find(w[3]);
            if(it==pairs.end())throw std::invalid_argument("Cannot map sampled image and sampler to their descriptor bindings");
            auto pair=it->second;
            pair.comparison=op==SpvOpImageSampleDrefImplicitLod||op==SpvOpImageSampleDrefExplicitLod||
                op==SpvOpImageSampleProjDrefImplicitLod||op==SpvOpImageSampleProjDrefExplicitLod||op==SpvOpImageDrefGather;
            if(std::ranges::find(result,pair)==result.end())result.push_back(pair);
        }
        i+=n;
    }
    return result;
}
}
