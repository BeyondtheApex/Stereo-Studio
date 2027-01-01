#pragma once
#include "gpu/Device.hpp"
#include "renderer/Plan.hpp"
#include <cstring>
#include <vector>

namespace studio::tables {
using namespace render;
using Images=std::vector<std::vector<std::byte>>;
inline void checkIds(std::span<const std::byte> ids){
    constexpr int width=80,height=48;
    ensure(ids.size()==2*width*height*4,"Wrong identity image extent");
    for(int eye=0;eye<2;++eye)for(int y=0;y<height;++y)for(int x=0;x<width;++x){
        const int u=x-2*eye-2,v=y-2;
        const bool inside=u>=0&&v>=0&&u/10<7&&v/9<5&&u%10<8&&v%9<6&&(u/10!=6||u%10>=4);
        uint32_t actual;
        std::memcpy(&actual,ids.data()+4*((eye*height+y)*width+x),sizeof(actual));
        ensure(actual==(inside?uint32_t(1+u/10+7*(v/9)):0),"Wrong per-instance texture coverage");
    }
}
inline Images read(Device& d,Executor& e,Receipt receipt,const Plan& plan){
    STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
    ensure(e.ready(receipt),"Texture table submission did not retire");
    Images result;
    for(uint32_t i=0;i<plan.description().outputs.size();++i){
        auto image=e.read(receipt,i).value();
        if(plan.description().outputs[i].name.ends_with(".id"))checkIds(image);
        result.emplace_back(image.begin(),image.end());
    }
    return result;
}
template<class F> void reject(F f,std::string_view diagnostic){
    try{f();}
    catch(const std::exception& e){
        if(std::string_view(e.what()).find(diagnostic)!=std::string_view::npos)return;
        throw;
    }
    throw std::runtime_error("Expected image table admission to fail");
}
}
