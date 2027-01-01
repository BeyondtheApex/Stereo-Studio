#pragma once
#include "renderer/Session.hpp"
#include "core/Digest.hpp"
#include "core/Check.hpp"
#include <glm/packing.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace live {
using namespace studio;
using namespace studio::render;
using Bytes=std::span<const std::byte>;

// File and host observations only run in the correctness process. A final
// frame can't substitute for the history or the independently frozen taps.
struct Proof {
    std::vector<assets::Digest> color,depth;
    std::vector<std::byte> frozen;
    glm::vec4 finder{};
    static glm::vec4 pixel(Bytes source,size_t i){
        ensure((i+1)*8<=source.size(),"Incomplete color view");
        std::array<uint32_t,2> bits{};
        std::memcpy(bits.data(),source.data()+i*8,8);
        return {glm::unpackHalf2x16(bits[0]),glm::unpackHalf2x16(bits[1])};
    }
    static void close(glm::vec4 a,glm::vec4 b,float tolerance){
        for(int i=0;i<4;++i)ensure(std::abs(a[i]-b[i])<=tolerance,"Pixel differs from the producer");
    }
    static Bytes data(Session& session,Unit unit,const char* label){
        auto port=session.plan(unit).output(label);
        return session.read(unit,session.decision(unit).receipt.value(),port).value();
    }
    void check(Session& s,uint32_t frame,float hand,bool outputs){
        auto front=s.unit("front");
        auto film=data(s,front,"filmTest");
        auto z=data(s,front,"depthTest");
        constexpr uint32_t area=1920*1080;
        ensure(film.size()==area*16&&z.size()==area*8,"Missing stereo color or depth");
        color.push_back(assets::digest(film));
        depth.push_back(assets::digest(z));
        float level=std::clamp(.7f+.5f*hand,.05f,.95f);
        for(uint32_t eye=0;eye<2;++eye){
            uint32_t at=eye*area+54*1920+50;
            auto p=pixel(film,at);
            ensure(std::abs(p[eye]-level)<.001f&&p[1-eye]==.125f&&p.w==1,"Incorrect solver pose or eye");
            float distance{};
            std::memcpy(&distance,z.data()+at*4,4);
            ensure(distance>=.25&&distance<.5,"Depth outside calibrated panel");
        }
        if(!outputs)return;
        auto display=data(s,s.unit("monitor"),"composedTest");
        auto unlit=pixel(display,400*960+210);
        ensure(unlit.x==.125f&&std::abs(unlit.y-level)<.001f,"Monitor has the wrong current eye");
        auto object=pixel(display,270*960+660);
        ensure(std::abs(object.x-finder.x)<.001f&&std::abs(object.y-finder.y)<.001f,
               "Object did not sample the last completed viewfinder");
        auto inset=pixel(display,50*960+110);
        ensure(std::abs(inset.x-(finder.x+.125f)*.5f)<.001f&&
               std::abs(inset.y-(finder.y+level)*.5f)<.001f,"Picture in picture lost the shared image");
        auto camera=s.unit("finder");
        if(s.decision(camera).receipt)finder=pixel(data(s,camera,"viewTest"),0);
        auto photo=s.unit("camera");
        auto& shot=s.decision(photo);
        if(!shot.receipt)return;
        const bool second=shot.iteration==1;
        ensure(shot.sample.sequence==frame-uint32_t(second),"Exposure clock changed during photo");
        if(!second){
            frozen.assign(film.begin(),film.end());
            ensure(!s.read(photo,*shot.receipt,s.plan(photo).output("photo")),"Unexpected intermediate photo");
            return;
        }
        auto picture=data(s,photo,"photo");
        ensure(picture.size()==320*180*2*8,"Truncated photo");
        for(uint32_t y=0;y<180*2;++y)for(uint32_t x=0;x<320;++x){
            auto at=y*6*1920+x*6;
            auto expected=.5f*pixel(frozen,at+1921);
            expected+=.5f*pixel(frozen,at+4*1921);
            close(pixel(picture,y*320+x),expected,.0005f);
        }
        frozen.clear();
    }
};
}
