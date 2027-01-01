#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>

// The sensor owns this ABI. --describe exports its actual layout for TS.
// Neither the producer nor the renderer needs to know the target skeleton.
namespace tracker {
struct Row {
    uint32_t id,valid;
    float p[3],q[4];
};
constexpr char source[]="motion.raw",format[]="tracker.joints.v1";
constexpr uint32_t capacity=80;
using Frame=std::array<Row,capacity>;

enum Pose { Empty,Pair,Reverse,Invalid,Turn,Missing,Single };
inline uint32_t sample(Row* rows,Pose pose){
    if(pose==Empty)return 0;
    const Row lead{41,1,{22.5,7.5,55},{0,0,1,0}};
    const Row guest{0xfd129ef0,1,{-55,27.5,22.5},{0,-2,0,0}};
    rows[0]=guest;
    if(pose==Single)return 1;
    rows[1]=lead;
    rows[2]={0xfffffff1,1,{0,0,0},{0,0,0,1}}; // ignored, not a dense index
    if(pose==Reverse)std::swap(rows[0],rows[1]);
    if(pose==Invalid){
        rows[0].p[0]=std::numeric_limits<float>::quiet_NaN();
        rows[1].q[2]=0;
        rows[3]={7,0,{1,2,3},{1,0,0,0}};
        return 4;
    }
    if(pose==Missing){
        rows[0].q[0]=std::numeric_limits<float>::infinity();
        rows[1].valid=0;
        return 3;
    }
    if(pose==Turn){
        rows[0]={7,1,{15,35,55},{-3,1,2,4}};
        rows[1].q[0]=.25f;
        rows[2]=guest;
        rows[2].q[3]=.5f;
        return 3;
    }
    // Duplicates in *different* SIMD waves are ambiguous. One of those
    // rows would move the arm across the frame if the winner leaked out.
    for(unsigned i=3;i<73;++i)rows[i]={i==3||i==72?7u:1000u+i,1,{125,35,5},{0,0,1,0}};
    return 73;
}
} // namespace tracker
