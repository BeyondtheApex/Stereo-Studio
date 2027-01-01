#pragma once
#include <glm/glm.hpp>
#include <vector>

namespace studio {
// Diagnostic raster in millimetres. One range along the inspection ray
// per grid cell. Pixel centers are integral, not half-integral.
struct SurfaceGrid {
    static constexpr int N=352;
    struct Range {float lo=1.e5f,hi=-1.e5f;};
    static void raster(std::vector<Range>& result,glm::vec3 a,glm::vec3 b,glm::vec3 c){
        const glm::vec3 u=b-a,v=c-a;
        const float det=u.x*v.y-v.x*u.y;
        if(std::abs(det)<1.e-7f)return;
        const auto mn=glm::max(glm::ivec2(0),glm::ivec2(glm::ceil(glm::min(a,glm::min(b,c)))));
        const auto mx=glm::min(glm::ivec2(N-1),glm::ivec2(glm::floor(glm::max(a,glm::max(b,c)))));
        for(int y=mn.y;y<=mx.y;++y)for(int x=mn.x;x<=mx.x;++x){
            const float dx=x-a.x,dy=y-a.y;
            const float s=(dx*v.y-dy*v.x)/det,t=(dy*u.x-dx*u.y)/det;
            if(s<0||t<0||s+t>1)continue;
            auto& pixel=result[y*N+x];
            const float z=a.z+s*u.z+t*v.z;
            pixel.hi=std::max(pixel.hi,z);pixel.lo=std::min(pixel.lo,z);
        }
    }
};
} // namespace studio
