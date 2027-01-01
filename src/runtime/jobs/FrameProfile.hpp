#pragma once
#include "Timing.hpp"
#include <algorithm>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace studio::jobs {

// CSV rows can retire after their source graph is replaced. Hold just the
// immutable names, never an executor, world or pointer to a task context.
struct FrameProfile {
    using Labels=std::vector<std::string>;
    using Schema=std::shared_ptr<const Labels>;
    Schema schema;
    std::vector<Timing> nodes;
    int64_t dispatch{};
    bool parallel{};

    static void header(std::ostream& stream,const Labels& names,std::string_view prefix={}) {
        if(prefix.empty())stream<<",jobs_parallel,jobs_dispatch_ns";
        else stream<<",job_"<<prefix<<"parallel,job_"<<prefix<<"dispatch_ns";
        for(const auto& phase:names)for(auto field:{"ready_ns","start_ns","end_ns","busy_ns","parts","workers"})
            stream<<",job_"<<prefix<<phase<<'_'<<field;
        stream<<",job_"<<prefix<<"additional";
    }
    void write(std::ostream& stream,const Labels& columns)const {
        stream<<','<<parallel<<','<<dispatch;
        auto emit=[&](const Timing& node,char separator){
            stream<<separator<<node.ready<<separator<<node.start<<separator<<node.end<<separator<<node.busy
                  <<separator<<node.partitions<<separator<<node.workers;
        };
        if(schema.get()==&columns) {
            for(const auto& node:nodes)emit(node,',');
            stream<<',';
            return;
        }
        // A watch reload can add, omit or reorder tasks after the header.
        // Keep columns tied to the original identities. New task records are
        // space separated with the same six fields in the last job column.
        for(const auto& name:columns) {
            if(schema) {
                const auto it=std::ranges::find(*schema,name);
                if(it!=schema->end()){emit(nodes[size_t(it-schema->begin())],',');continue;}
            }
            stream<<",,,,,,";
        }
        stream<<',';
        bool another=false;
        for(size_t i=0;i<nodes.size();++i)if(std::ranges::find(columns,(*schema)[i])==columns.end()){
            if(another)stream<<' ';
            stream<<(*schema)[i];
            emit(nodes[i],':');
            another=true;
        }
    }
};
} // namespace studio::jobs
