#pragma once

#include "Capture.hpp"

#include <cmath>
#include <string_view>

namespace studio::photo {

// Empty text means valid. Validate again on capture so non-IR callers get the same contract.
inline std::string_view sensorIssue(const CaptureSensor& sensor) noexcept {
    const auto& m=sensor.response;
    for(float v:m)
        if(!(v>=0.f && v<=4.f)) return "response needs nine finite coefficients in [0,4]";
    double norm=1.;
    for(int row=0;row<3;++row) {
        double sum=double(m[3*row])+m[3*row+1]+m[3*row+2];
        if(!(sum>=.01f && sum<=4.+1e-6)) return "response row sum must be in [0.01,4]";
        norm*=sum;
    }
    auto minor=[&](int a,int b,int c,int d){return double(m[a])*m[b]-double(m[c])*m[d];};
    const double determinant=m[0]*minor(4,8,5,7)-m[1]*minor(3,8,5,6)+m[2]*minor(3,7,4,6);
    if(!(std::abs(determinant)>1e-5*norm)) return "response is singular or ill-conditioned";
    const float well=sensor.fullWellElectrons;
    if(well!=0 && !(well>=1 && well<=1.e8f)) return "fullWellElectrons must be zero or in [1,100000000]";
    if(sensor.shotNoise && well==0) return "shotNoise requires positive fullWellElectrons";
    if(sensor.iso>10'000'000) return "iso must be in [0,10000000]";
    double t=sensor.exposureSeconds;
    if(t!=0 && !(t>=1.e-8 && t<=86400.)) return "exposureSeconds must be zero or in [1e-8,86400]";
    float f=sensor.fNumber;
    if(f!=0 && !(f>=.1f && f<=1024.f)) return "fNumber must be zero or in [0.1,1024]";
    float mm=sensor.focalLengthMm;
    if(mm!=0 && !(mm>=.1f && mm<=100000.f)) return "focalLengthMm must be zero or in [0.1,100000]";
    return {};
}

} // namespace studio::photo
