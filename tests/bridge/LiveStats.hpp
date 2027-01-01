#pragma once
#include "bridge/Solver.hpp"
#include <chrono>
#include <fstream>
#include <iomanip>

namespace live {
using namespace studio;
using namespace studio::render;
using Clock=std::chrono::steady_clock;
inline double ms(Clock::time_point start){return std::chrono::duration<double,std::milli>(Clock::now()-start).count();}

struct Row {
    uint32_t index{},steps{};
    double world{},solve{},pose{},adapt{},issue{},wait{},total{},front{},gpu{},frontGpu{},sdkGpu{},sdkWait{};
    double monitor{},meter{},finder{},camera{};
    uint64_t submits{},draws{},barriers{},allocations{},resident{},upload{},read{},copy{},builds{},hits{},descriptors{};
    uint64_t table{},ranges{},sdk{},photo{},sequence{},tick{};
    void observe(const Costs& now,const Costs& old){
        submits+=now.submissions-old.submissions;
        if(now.submissions!=old.submissions)barriers+=now.graph.bufferBarriers+now.graph.imageBarriers;
        draws+=now.draws-old.draws;
        auto& a=now.resources;
        auto& b=old.resources;
        allocations+=a.allocations-b.allocations;
        resident+=a.allocatedBytes;
        upload+=a.uploadBytes-b.uploadBytes;
        read+=a.readbackBytes-b.readbackBytes;
        copy+=a.copiedBytes-b.copiedBytes;
        builds+=now.pipelineBuilds-old.pipelineBuilds;
        hits+=now.pipelineHits-old.pipelineHits;
        descriptors+=now.descriptorWrites-old.descriptorWrites;
    }
    static void save(std::span<const Row> rows,const char* path){
        std::ofstream f(path,std::ios::trunc);
        f<<"index,steps,worldMs,solverMs,poseMs,adapterMs,recordMs,waitMs,wallMs,renderMs,frontMs,"
           "graphicsMs,frontGpuMs,solverGpuMs,solverWaitMs,submissions,draws,barriers,allocations,"
           "bytes,uploads,readbacks,copies,builds,hits,descriptors,tableBytes,ranges,sdkSubmits,photo,sequence,tick,monitorMs,meterMs,finderMs,cameraMs\n";
        f<<std::fixed<<std::setprecision(7);
        for(auto& r:rows)
            f<<r.index<<','<<r.steps<<','<<r.world<<','<<r.solve<<','<<r.pose<<','<<r.adapt<<','<<r.issue
             <<','<<r.wait<<','<<r.total<<','<<r.adapt+r.issue+r.wait<<','<<r.front
             <<','<<r.gpu<<','<<r.frontGpu<<','<<r.sdkGpu<<','<<r.sdkWait<<','<<r.submits<<','<<r.draws
             <<','<<r.barriers<<','<<r.allocations<<','<<r.resident<<','<<r.upload<<','<<r.read
             <<','<<r.copy<<','<<r.builds<<','<<r.hits<<','<<r.descriptors<<','<<r.table<<','<<r.ranges
             <<','<<r.sdk<<','<<r.photo<<','<<r.sequence<<','<<r.tick
             <<','<<r.monitor<<','<<r.meter<<','<<r.finder<<','<<r.camera<<'\n';
        f.close();
        ensure(bool(f),"Cannot write sample CSV");
    }
};
}
