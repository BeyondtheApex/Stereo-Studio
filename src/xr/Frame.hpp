#pragma once
#include "XrHost.hpp"
#include <utility>
namespace studio {
// A successfully begun image must be released even when the owner abandons
// the rest of the pulse, including a later failed desktop acquisition.
struct XrFrame {
    explicit XrFrame(XrHost* host):xr(host){}
    XrFrame(const XrFrame&)=delete;
    XrHost* xr;
    bool active=false;
    void finish(bool drawn){
        if(std::exchange(active,false))xr->end(drawn);
    }
    ~XrFrame(){try{finish(false);}catch(...){}}
};
}
