#pragma once
#include "Launch.hpp"
#include "TimeDomain.hpp"
#include <fstream>
#include <iomanip>
#include <limits>

namespace studio {
// The matrix in each eye column is the one submitted to the raster pass,
// before any user filter or headset compositor. A row also exists for an
// offscreen exposure sample, which has no corresponding presentation time.
class ViewLog {
    std::ofstream output;
public:
    explicit ViewLog(const fs::path& path){
        if(path.empty())return;
        if(!path.parent_path().empty())fs::create_directories(path.parent_path());
        output.open(path);
        ensure(bool(output),"Cannot create view log");
        output<<"frame,presentation,presented,epoch,version,tick,time_s,input_s,animation_s,simulation_s,"
                "display_s,xr_predicted_ns,width,height,headset,near_m,far_m,focus_m,convergence_m";
        for(auto side:{"left","right"}){
            for(auto axis:{"x","y","z"})output<<','<<side<<"_eye_"<<axis;
            for(int row=0;row<4;++row)for(int col=0;col<4;++col)
                output<<','<<side<<"_vp_"<<row<<col;
        }
        output<<'\n';
    }

    void sample(const DrawState& draw,const Measure& m,VkExtent2D size,bool headset,float convergence){
        if(!output.is_open())return;
        ensure(draw.version==m.version,"View and frame versions disagree");
        const auto& views=draw.views;
        const auto focus=draw.focusOverride>0?draw.focusOverride:draw.scene->look.focus;
        output<<m.frame<<','<<m.presentation<<','<<m.presented<<','<<PresentationId::epoch(m.version)<<','<<m.version
              <<','<<m.tick<<','<<std::setprecision(std::numeric_limits<double>::max_digits10)
              <<m.sampleSeconds<<','<<m.inputSeconds<<','<<m.animationSeconds<<','<<m.simulationSeconds<<',';
        if(m.presented)output<<m.displaySeconds;
        output<<',';
        if(headset)output<<m.predictedNs;
        output<<','<<size.width<<','<<size.height<<','<<headset<<','
              <<std::setprecision(std::numeric_limits<float>::max_digits10)
              <<views.nearPlane<<','<<views.farPlane<<','<<focus<<',';
        if(!headset)output<<convergence;
        for(int eye=0;eye<2;++eye){
            const auto& p=views.eye[eye];
            output<<','<<p.x<<','<<p.y<<','<<p.z;
            // CSV suffixes give row first, unlike GLM's column-major indexing.
            for(int row=0;row<4;++row)for(int col=0;col<4;++col)output<<','<<views.vp[eye][col][row];
        }
        output<<'\n';
        ensure(bool(output),"Cannot write view log");
    }
    void finish(){
        if(!output.is_open())return;
        output.close();
        ensure(bool(output),"Cannot finish view log");
    }
};
} // namespace studio
