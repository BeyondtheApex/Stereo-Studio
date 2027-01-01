#pragma once
#include "gpu/Device.hpp"
#include <cmath>
#include <cstring>
#include <span>

namespace studio::render::test {
using Bytes=std::span<const std::byte>;

template<class T> T at(Bytes data,size_t i){
    ensure(i<data.size()/sizeof(T),"Readback bounds");
    T value;
    std::memcpy(&value,data.data()+sizeof(T)*i,sizeof(T));
    return value;
}
inline float channel(Bytes data,size_t pixel,int n){
    const unsigned h=at<uint16_t>(data,4*pixel+n),m=h&1023,e=(h>>10)&31;
    ensure(e!=31,"Non-finite output");
    return std::ldexp(float(e?m+1024:m),int(e?e:1)-25)*(h&32768?-1.f:1.f);
}
}
