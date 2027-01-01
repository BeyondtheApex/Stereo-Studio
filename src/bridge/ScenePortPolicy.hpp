#pragma once
#include "contracts/generated/RendererIR.hpp"
#include <algorithm>
#include <iterator>
#include <span>
#include <type_traits>

namespace studio::bridge::ports::detail {
// The same slot may mean different things in unrelated programs. Check its
// spelling, access and sampler policy in the selected entry's own interface.
struct Port {
    std::string_view name;
    uint32_t binding;
    wire::RenderAccess access;
    std::string_view sampler;

    bool matches(const wire::RenderArgument& arg)const{
        if(name!=arg.name||binding!=arg.binding||access!=arg.access||
           arg.view||arg.views||arg.acceleration)return false;
        if(!arg.sampler)return sampler.empty();
        const auto i=static_cast<size_t>(*arg.sampler);
        return i<std::size(wire::RenderSamplerNames)&&wire::RenderSamplerNames[i]==sampler;
    }
};

struct Signature {
    std::string_view alias, entry;
    wire::RenderStage stage;
    size_t words;
    std::span<const Port> args;
    bool customizable;

    bool selects(std::string_view name)const{
        if(!alias.empty())return alias==name;
        if(!name.starts_with("filter_")||name.size()<=7||name.size()>128)return false;
        return std::ranges::all_of(name.substr(7),[](char c){
            return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_';
        });
    }
    bool accepts(const wire::RenderArgument& arg)const{
        return std::ranges::any_of(args,[&](auto& port){return port.matches(arg);});
    }
    bool accepts(std::string_view name,const wire::RenderShader& shader)const{
        if(shader.entry!=(entry.empty()?name:entry)||shader.stage!=stage||
           (shader.constants.size()!=words&&!(customizable&&shader.constants.empty())))return false;
        // A custom surface, finish or filter can optimize away any input.
        // SPIR-V admission independently requires *all* surviving descriptors.
        if(shader.args.size()>args.size()||(!customizable&&shader.args.size()!=args.size()))return false;
        for(auto it=shader.args.begin();it!=shader.args.end();++it)
            if(!accepts(*it)||std::find_if(shader.args.begin(),it,[&](auto& prev){
                return prev.binding==it->binding;
            })!=it)return false;
        return true;
    }
};

template<class T>
inline bool accepts(std::span<const Signature> signatures,std::string_view name,const T& arg){
    for(auto& signature:signatures)if(signature.selects(name)){
        if constexpr(std::is_same_v<T,wire::RenderArgument>)return signature.accepts(arg);
        else return signature.accepts(name,arg);
    }
    return false;
}
} // namespace studio::bridge::ports::detail
