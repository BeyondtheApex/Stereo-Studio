#include "Internal.hpp"
#include "PngCodec.hpp"
#include "ColorTags.hpp"

#include <algorithm>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif
#include <array>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <mutex>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <exception>
#include <thread>
#include <utility>
#include <vector>

// Writers intentionally use small uncompressed, little-endian subsets of EXR and TIFF/DNG.
// Streaming in row groups bounds scratch memory independently of the number of output pixels.
namespace studio::photo {
namespace {
using U8 = std::uint8_t;
using U16 = std::uint16_t;
using U32 = std::uint32_t;
using U64 = std::uint64_t;
using Bytes = std::vector<U8>;
namespace fs = std::filesystem;
static_assert(std::endian::native==std::endian::little && sizeof(float)==4 && sizeof(double)==8);
constexpr auto blockBytes=256u*1024;

template<class T> void put(Bytes& b,T v) {
    const auto i=b.size();
    b.resize(i+sizeof(T));
    std::memcpy(b.data()+i,&v,sizeof(T));
}

void bytes(Bytes& b, std::string_view text) {
    b.insert(b.end(),text.begin(),text.end());
}

void zstr(Bytes& b,std::string_view text) {
    bytes(b,text);
    b.push_back(0);
}

void checkStop(const Progress& p) {
    if(p.stop.stop_requested()) throw Cancelled{};
}

class File {
    std::ofstream out;
    Progress& progress;
    fs::path file;
    void check() {
        if(!out) {
            const auto name=file.u8string();
            throw std::runtime_error("capture I/O error on "+
                                     std::string(reinterpret_cast<const char*>(name.data()),name.size()));
        }
    }
public:
    File(const fs::path& path, Progress& p) :
        out(path,std::ios::binary), progress(p), file(path.filename()) { check(); }

    void write(const Bytes& buf) {
        checkStop(progress);
        if(progress.rate) {
            const auto elapsed=std::chrono::duration<double>(double(progress.bytes+buf.size())/double(progress.rate));
            const auto finish=progress.begin+std::chrono::duration_cast<Clock::duration>(elapsed);
            if(Clock::now()<finish) {
                std::mutex m;
                std::unique_lock lock(m);
                std::condition_variable_any wait;
                wait.wait_until(lock,progress.stop,finish,[]{return false;});
                checkStop(progress);
            }
        }
        out.write(reinterpret_cast<const char*>(buf.data()),static_cast<std::streamsize>(buf.size()));
        check();
        progress.bytes+=buf.size();
    }

    void close() {
        out.close();
        check();
    }
};

std::string description(const CaptureFrame& f,U32 layer) {
    std::ostringstream s;
    s.imbue(std::locale::classic());
    s << std::setprecision(17) << "Studio synthetic image, camera " << eyeName(f,layer)
      << ", scene-linear sRGB D65, frame " << f.id << ", world " << f.version
      << ", sample " << f.timing.sampleSeconds.value_or(f.timeSeconds) << " seconds, exposure " << f.outputs.exposureEV << " EV";
    const auto& t=f.timing;
    if(t.inputSeconds) s << ", inputSeconds=" << *t.inputSeconds;
    if(t.animationSeconds) s << ", animationSeconds=" << *t.animationSeconds;
    if(t.simulationSeconds) s << ", simulationSeconds=" << *t.simulationSeconds;
    if(t.physicsTick) s << ", physicsTick=" << *t.physicsTick;
    if(t.displaySeconds) s << ", displaySeconds=" << *t.displaySeconds;
    if(t.predictedDisplayNs) s << ", predictedDisplayNs=" << *t.predictedDisplayNs;
    if(t.sampleSeconds) s << ", sampleSeconds=" << *t.sampleSeconds;
    if(f.shutter) {
        const auto& shutter=*f.shutter;
        s << ", exposureIndex=" << shutter.exposureIndex << ", shutterOpenSeconds=" << shutter.openSeconds
          << ", shutterCloseSeconds=" << shutter.closeSeconds << ", shutterTaps=" << shutter.taps.size();
    }
    if(f.outputs.sensor!=CaptureSensor{}) {
        s << ", sensor=linear-rgb-v1, fullWellElectrons=" << f.outputs.sensor.fullWellElectrons
          << ", shotNoise=" << f.outputs.sensor.shotNoise << ", readNoise=" << f.outputs.readNoise
          << ", seed=" << f.outputs.seed;
    }
    return s.str();
}

// OpenEXR scanline images. Channel list and scanline samples both follow alphabetical order.
void exrHeader(Bytes& b, const CaptureFrame& f, U32 layer) {
    auto attr=[&](const char* key,const char* type,auto data) {
        zstr(b,key);
        zstr(b,type);
        const auto pos=b.size();
        put(b,0u);
        data();
        U32 n=U32(b.size()-pos-4);
        std::memcpy(b.data()+pos,&n,sizeof(n));
    };
    auto text=[&](const char* key,std::string_view value) {
        attr(key,"string",[&]{bytes(b,value);});
    };
    attr("channels","chlist",[&]{
        for(const char* channel:{"A","B","G","R","Z"}) {
            const bool z=*channel=='Z';
            if(z && f.depthMeters.empty()) continue;
            zstr(b,channel);
            put(b,z?2u:1u); // FLOAT / HALF
            put(b,0u);      // pLinear and padding
            put(b,1u); put(b,1u);
        }
        b.push_back(0);
    });
    attr("compression","compression",[&]{b.push_back(0);});
    for(auto key:{"dataWindow","displayWindow"})
        attr(key,"box2i",[&]{ put(b,0u); put(b,0u); put(b,f.width-1); put(b,f.height-1); });
    attr("lineOrder","lineOrder",[&]{b.push_back(0);});
    attr("pixelAspectRatio","float",[&]{put(b,1.f);});
    attr("screenWindowCenter","v2f",[&]{put(b,0.f);put(b,0.f);});
    attr("screenWindowWidth","float",[&]{put(b,1.f);});
    attr("chromaticities","chromaticities",[&]{
        for(float v:{.64f,.33f,.30f,.60f,.15f,.06f,.3127f,.3290f}) put(b,v);
    });
    text("name",eyeName(f,layer));
    text("view",eyeName(f,layer));
    text("type","scanlineimage");
    if(f.layers>1) attr("chunkCount","int",[&]{put(b,f.height);});
    text("studioFrameId",std::to_string(f.id));
    text("studioWorldVersion",std::to_string(f.version));
    attr("studioTimeSeconds","double",[&]{put(b,f.timeSeconds);});
    const auto& t=f.timing;
    auto seconds=[&](const char* name,double value) {attr(name,"double",[&]{put(b,value);});};
    seconds("studioSampleSeconds",t.sampleSeconds.value_or(f.timeSeconds));
    if(t.inputSeconds) seconds("studioInputSeconds",*t.inputSeconds);
    if(t.animationSeconds) seconds("studioAnimationSeconds",*t.animationSeconds);
    if(t.simulationSeconds) seconds("studioSimulationSeconds",*t.simulationSeconds);
    if(t.physicsTick) text("studioPhysicsTick",std::to_string(*t.physicsTick));
    if(t.displaySeconds) seconds("studioDisplaySeconds",*t.displaySeconds);
    if(t.predictedDisplayNs) text("studioPredictedDisplayNs",std::to_string(*t.predictedDisplayNs));
    if(f.shutter) {
        const auto& shutter=*f.shutter;
        text("studioExposureIndex",std::to_string(shutter.exposureIndex));
        seconds("studioShutterOpenSeconds",shutter.openSeconds);
        seconds("studioShutterCloseSeconds",shutter.closeSeconds);
        attr("studioShutterTapCount","int",[&]{put(b,U32(shutter.taps.size()));});
        text("studioShutter",shutterJson(shutter));
        if(!f.depthMeters.empty()) seconds("studioDepthTimeSeconds",f.timeSeconds);
    }
    text("colorInteropID","lin_rec709_scene");
    text("studioColorSpace","scene-linear sRGB D65");
    if(!f.depthMeters.empty()) text("studioDepthUnits","metres, positive axial, zero invalid");
    b.push_back(0);
}

void writeExr(const fs::path& path,const CaptureFrame& f,Progress& p) {
    File file(path,p);
    Bytes block;
    const bool multi=f.layers>1;
    const U32 rowBytes=f.width*(f.depthMeters.empty()?8u:12u);
    const U32 chunkBytes=rowBytes+(multi?12u:8u);
    const auto rows=U64(f.height)*f.layers;
    block.reserve(std::max<std::size_t>({rows*8+2048,blockBytes+chunkBytes}));
    put(block,20000630u);
    put(block,multi?0x1002u:2u);
    for(U32 eye=0;eye<f.layers;++eye) exrHeader(block,f,eye);
    if(multi) block.push_back(0);
    const U64 base=block.size()+rows*8;
    for(U64 row=0;row<rows;++row) put(block,base+row*chunkBytes);
    file.write(block);
    block.clear();
    for(U32 eye=0;eye<f.layers;++eye) {
        for(U32 y=0;y<f.height;++y) {
            if(multi) put(block,eye);
            put(block,y);
            put(block,rowBytes);
            const auto pixel=(std::size_t(eye)*f.height+y)*f.width;
            const auto* src=f.rgba.data()+pixel*4;
            const auto start=block.size();
            block.resize(start+rowBytes);
            auto* dest=block.data()+start;
            U32 x=0;
#if defined(_M_X64) || defined(__SSE2__)
            // Transpose eight packed HALF pixels into EXR's planar A, B, G, R order.
            for(;x+8<=f.width;x+=8) {
                const auto* data=reinterpret_cast<const __m128i*>(src+4*x);
                const auto a=_mm_loadu_si128(data), b=_mm_loadu_si128(data+1);
                const auto c=_mm_loadu_si128(data+2), d=_mm_loadu_si128(data+3);
                const auto even0=_mm_unpacklo_epi16(a,b), odd0=_mm_unpackhi_epi16(a,b);
                const auto even1=_mm_unpacklo_epi16(c,d), odd1=_mm_unpackhi_epi16(c,d);
                const auto rg0=_mm_unpacklo_epi16(even0,odd0), ba0=_mm_unpackhi_epi16(even0,odd0);
                const auto rg1=_mm_unpacklo_epi16(even1,odd1), ba1=_mm_unpackhi_epi16(even1,odd1);
                auto store=[&](U32 ch,__m128i plane) {
                    _mm_storeu_si128(reinterpret_cast<__m128i*>(dest+2*(ch*f.width+x)),plane);
                };
                store(0,_mm_unpackhi_epi64(ba0,ba1));
                store(1,_mm_unpacklo_epi64(ba0,ba1));
                store(2,_mm_unpackhi_epi64(rg0,rg1));
                store(3,_mm_unpacklo_epi64(rg0,rg1));
            }
#endif
            for(U32 ch=0;ch<4;++ch) {
                for(U32 k=x;k<f.width;++k)
                    std::memcpy(dest+2*k,src+4*k+3-ch,2);
                dest+=2*f.width;
            }
            if(!f.depthMeters.empty()) std::memcpy(dest,f.depthMeters.data()+pixel,f.width*sizeof(float));
            if(block.size()>=blockBytes || y+1==f.height) {
                file.write(block);
                block.clear();
            }
        }
    }
    file.close();
}

float positiveHalf(U16 v) {
    // Only positive, finite values are looked up. Build this once per worker.
    if(v<1024) return std::ldexp(float(v),-24);
    return std::bit_cast<float>((U32(v)<<13)+0x38000000u);
}

struct Lookup {
    std::array<U8,65536> preview{};
    std::array<std::array<U16,65536>,3> sensor{};
    std::array<U8,4> bayer{};
    CaptureOutputs prev{};
    bool valid=false;

    void update(const CaptureOutputs& o) {
        if(valid && prev.exposureEV==o.exposureEV && prev.cfa==o.cfa && prev.blackLevel==o.blackLevel
           && whiteLevel(prev)==whiteLevel(o) && prev.gain==o.gain && prev.dng==o.dng && prev.preview==o.preview)
            return;
        prev=o;
        valid=true;
        for(int i=0;i<4;i++) {
            auto c=cfaName(o.cfa)[i];
            bayer[i]=c=='R'?0:c=='G'?1:2;
        }
        const double exp=std::exp2(double(o.exposureEV));
        const double range=double(whiteLevel(o)-o.blackLevel);
        if(o.dng) for(auto& channel:sensor) channel.fill(o.blackLevel);
        for(U16 v=0;v<0x7c00;v++) {
            const double linear=positiveHalf(v)*exp;
            if(o.dng) {
                for(unsigned c=0;c<3;c++)
                    sensor[c][v]=U16(std::floor(std::min(1.0,linear*o.gain[c])*range+0.5)+o.blackLevel);
            }
            if(o.preview) {
                const auto x=std::min(1.0,linear);
                const auto srgb=x<=.0031308 ? 12.92*x : 1.055*std::pow(x,1./2.4)-.055;
                preview[v]=U8(std::floor(srgb*255.+.5));
            }
        }
    }
};

// Uncompressed CFA DNG with optional Exif IFD. Effective codes are stored in 16-bit words.
Bytes dngHeader(const CaptureFrame& f,U32 eye,const Lookup& lut) {
    const auto& o=f.outputs;
    const auto& profile=o.sensor;
    constexpr U16 byte=1,ascii=2,shortTag=3,longTag=4,rational=5,undefined=7,signedRational=10,doubleTag=12;
    struct Tag { U16 id,type; U32 count; Bytes data; };
    std::vector<Tag> tags,exif;
    auto small=[&](U16 id,U16 v) {
        Bytes b; put(b,v); tags.push_back({id,shortTag,1,std::move(b)});
    };
    auto longs=[&](U16 id,std::initializer_list<U32> values) {
        Bytes b;
        for(auto value:values) put(b,value);
        tags.push_back({id,longTag,U32(values.size()),std::move(b)});
    };
    auto txt=[&](U16 id,std::string_view str) {
        Bytes data;
        zstr(data,str);
        tags.push_back({id,ascii,U32(data.size()),std::move(data)});
    };
    auto rationalTag=[&](U16 id,double value,U32 precision) {
        if(!value) return;
        U32 denominator=precision;
        // Preserve common photographic fractions (e.g. 1/48, 1/125) exactly.
        const auto reciprocal=std::round(1./value);
        if(reciprocal>=1 && std::abs(value*reciprocal-1.)<1.e-10)
            denominator=U32(reciprocal);
        else if(value*denominator>4294967295.)
            denominator=U32(4294967295./value);
        const U32 numerator=U32(std::round(value*denominator));
        const auto common=std::gcd(numerator,denominator);
        Bytes v;
        put(v,numerator/common);
        put(v,denominator/common);
        tags.push_back({id,rational,1,std::move(v)});
    };
    if(profile.exposureSeconds || profile.fNumber || profile.iso || profile.focalLengthMm) {
        rationalTag(33434,profile.exposureSeconds,100'000'000);
        rationalTag(33437,profile.fNumber,10000);
        if(profile.iso) {
            small(34855,U16(std::min(65535u,profile.iso)));
            small(34864,3); // SensitivityType = ISO speed
            longs(34867,{profile.iso});
        }
        tags.push_back({36864,undefined,4,{'0','2','3','2'}});
        rationalTag(37386,profile.focalLengthMm,10000);
        exif.swap(tags);
    }
    longs(254,{0}); longs(256,{f.width}); longs(257,{f.height});
    small(258,16); small(259,1); small(262,32803);
    txt(270,description(f,eye)); txt(271,"Studio"); txt(272,"Synthetic RGB");
    longs(273,{0});
    small(274,1); small(277,1); longs(278,{f.height}); longs(279,{f.width*f.height*2u});
    small(284,1); txt(305,"Studio synthetic camera");
    tags.push_back({33421,shortTag,2,{2,0,2,0}});
    tags.push_back({33422,byte,4,Bytes(lut.bayer.begin(),lut.bayer.end())});
    if(!exif.empty()) longs(34665,{0});
    tags.push_back({50706,byte,4,{1,4,0,0}});
    tags.push_back({50707,byte,4,{1,1,0,0}});
    txt(50708,"Studio Synthetic RGB D65");
    tags.push_back({50710,byte,3,{0,1,2}});
    small(50711,1);
    tags.push_back({50713,shortTag,2,{1,0,1,0}});
    small(50714,o.blackLevel); longs(50717,{whiteLevel(o)});
    longs(50719,{0,0}); longs(50720,{f.width,f.height});
    constexpr double xyzToSrgb[]={3.2404542,-1.5371385,-.4985314,-.9692660,1.8760108,.0415560,
                                  .0556434,-.2040259,1.0572252};
    // DNG ColorMatrix1 is XYZ -> camera, not camera -> XYZ. The same normalization
    // must be used for the D65 neutral vector and the three matrix rows.
    const auto& response=profile.response;
    std::array<double,3> whitePoint{};
    for(unsigned c=0;c<3;++c)
        for(unsigned i=0;i<3;++i) whitePoint[c]+=double(o.gain[c])*response[3*c+i];
    const double norm=*std::max_element(whitePoint.begin(),whitePoint.end());
    const U32 precision=response==CaptureSensor{}.response?1'000'000u:100'000'000u;
    Bytes matrix,neutral;
    for(unsigned c=0;c<3;c++) {
        for(unsigned i=0;i<3;i++) {
            double element=0.;
            for(unsigned j=0;j<3;++j) element+=response[3*c+j]*xyzToSrgb[3*j+i];
            put(matrix,std::int32_t(std::lround((o.gain[c]/norm)*element*precision)));
            put(matrix,std::int32_t(precision));
        }
        put(neutral,U32(std::lround((whitePoint[c]/norm)*precision)));
        put(neutral,precision);
    }
    tags.push_back({50721,signedRational,9,std::move(matrix)});
    tags.push_back({50728,rational,3,std::move(neutral)});
    small(50778,21); // D65
    longs(50829,{0,0,f.height,f.width});
    if(profile.shotNoise) {
        // Normalized signal variance before clipping and integer quantization.
        const auto read=double(o.readNoise)/double(whiteLevel(o)-o.blackLevel);
        Bytes params;
        for(float gain:o.gain) {
            put(params,double(gain)/profile.fullWellElectrons);
            put(params,read*read);
        }
        tags.push_back({51041,doubleTag,6,std::move(params)});
    }
    Bytes data{'I','I',42,0,8,0,0,0};
    std::size_t strip{},exifPointer{};
    auto directory=[&](const std::vector<Tag>& entries) {
        put(data,U16(entries.size()));
        const U32 extra=U32(data.size()+12*entries.size()+4);
        Bytes aux;
        for(const auto& t:entries) {
            put(data,t.id); put(data,t.type); put(data,t.count);
            if(t.id==273) strip=data.size();
            if(t.id==34665) exifPointer=data.size();
            if(t.data.size()<=4) {
                const auto size=data.size();
                data.resize(size+4);
                std::memcpy(data.data()+size,t.data.data(),t.data.size());
            } else {
                put(data,extra+U32(aux.size()));
                aux.insert(aux.end(),t.data.begin(),t.data.end());
                if(aux.size()%2) aux.push_back(0);
            }
        }
        put(data,0u);
        data.insert(data.end(),aux.begin(),aux.end());
        if(data.size()%4) data.resize((data.size()+3)&~std::size_t{3});
    };
    directory(tags);
    if(!exif.empty()) {
        const auto offset=U32(data.size());
        std::memcpy(data.data()+exifPointer,&offset,4);
        directory(exif);
    }
    const auto start=U32(data.size());
    std::memcpy(data.data()+strip,&start,4);
    return data;
}

float readOffset(U32& state,float rms) {
    // Four independent 8-bit uniforms, scaled by their combined standard deviation.
    state=state*1664525u+1013904223u;
    U32 x=state;
    x^=x>>16; x*=0x7feb352du; x^=x>>15; x*=0x846ca68bu; x^=x>>16;
    const auto sum=int(x>>24)+int((x>>16)&255)+int((x>>8)&255)+int(x&255)-510;
    return float(sum)*(rms/147.80054f);
}

const std::array<float,65536>& halfTable() {
    static const auto values=[] {
        std::array<float,65536> table{};
        for(U16 i=0;i<0x7c00;++i) {
            const auto value=positiveHalf(i);
            table[i]=value;
            table[32768+i]=-value;
        }
        return table;
    }();
    return values;
}

// Counter seeded per frame/eye/photosite. A different branch at one pixel cannot
// shift the shot-noise stream for its neighbors. Return an open interval (0,1).
struct Draws {
    U64 state;
    double uniform() {
        U64 v=(state+=0x9e3779b97f4a7c15ULL);
        v=(v^(v>>30))*0xbf58476d1ce4e5b9ULL;
        v=(v^(v>>27))*0x94d049bb133111ebULL;
        return (double(std::int64_t((v^(v>>31))>>12))+.5)*0x1p-52;
    }
};

double charge(double mean,double fullWell,Draws random) {
    if(mean<=0.) return 0.;
    if(mean<10.) {
        // Number of arrivals before one integration interval (unit exponential spacings).
        const double limit=std::exp(-mean);
        double product=random.uniform();
        double n=0.;
        while(product>limit && n<fullWell) {
            ++n;
            product*=random.uniform();
        }
        return std::min(n,fullWell);
    }
    const double root=std::sqrt(mean);
    // Poisson lower-tail bound exp(-72) or smaller, also protects very bright HDR highlights.
    if(mean-fullWell>12.*root) return fullWell;
    // W. Hörmann, transformed rejection (PTRS), Insurance: Mathematics & Economics 12 (1993).
    const double width=.931+2.53*root;
    const double shape=.02483*width-.059;
    const double squeeze=.9277-3.6224/(width-2.);
    for(;;) {
        const double u=random.uniform()-.5;
        const double edge=.5-std::abs(u);
        const double v=random.uniform();
        if(edge>=.07 && v<=squeeze) {
            // In the central interval and after the saturation guard, the proposed
            // count lies between 4 and 101 million, so truncation is floor.
            const int n=int(mean+.43+u*(width+2.*shape/edge));
            return std::min(double(n),fullWell);
        }
        if(edge<.013 && v>edge) continue;
        const double n=std::floor(mean+.43+u*(width+2.*shape/edge));
        if(n<0.) continue;
        const double proposal=v*(1.1239+1.1328/(width-3.4))/(width+shape/(edge*edge));
        // Bound the Poisson deviance before paying for log(n!). For n>0 its
        // second derivative is 1/n, and the Stirling correction lies in (0,1/12n).
        // Taylor's lower bound on exp(x) and (1-x/64)^64 <= exp(-x) give
        // conservative rejection/acceptance tests. Keep the exact test on overlap.
        if(n>0.) {
            const double d=(mean-n)*(mean-n);
            const double lo=d/std::max(mean,n);
            const double scaled=(6.283185307179586*n)*proposal*proposal;
            if(scaled*(1.+lo*(1.+lo*(.5+lo*(1./6.+lo/24.))))>1.00000001) continue;
            const double hi=d/std::min(mean,n)+1./(6.*n);
            if(hi<64.) {
                double lower=1.-hi/64.;
                lower*=lower; lower*=lower; lower*=lower;
                lower*=lower; lower*=lower; lower*=lower;
                if(scaled<lower*.99999999) return std::min(n,fullWell);
            }
        }
        const double target=n*std::log(mean)-mean-std::lgamma(n+1.);
        if(std::log(proposal)<=target) return std::min(n,fullWell);
    }
}

struct SensorModel {
    std::array<double,9> weights{};
    std::array<double,3> gain;
    double well,range,black;
    U64 seed;
    long white;
    float rms;
    bool photons;

    SensorModel(const CaptureOutputs& o,U32 key):
        gain{o.gain[0],o.gain[1],o.gain[2]},well(o.sensor.fullWellElectrons),
        range(whiteLevel(o)-o.blackLevel),black(o.blackLevel),seed(U64(key)<<32),
        white(long(whiteLevel(o))),rms(o.readNoise),photons(o.sensor.shotNoise) {
        const double exposure=std::exp2(double(o.exposureEV));
        for(unsigned i=0;i<9;i++) weights[i]=o.sensor.response[i]*exposure;
    }
    U16 sample(const float* colors,const U16* src,U32 channel,U32 pixel,U32& readRandom) const {
        const double* row=weights.data()+3*channel;
        double light=std::max(0.,row[0]*colors[src[0]]+row[1]*colors[src[1]]+row[2]*colors[src[2]]);
        if(photons) light=charge(light*well,well,{seed|pixel})/well;
        else if(well>0.) light=std::min(1.,light);
        const double code=black+range*std::min(1.,light*gain[channel]);
        const float offset=rms>0.f?readOffset(readRandom,rms):0.f;
        return U16(std::clamp(long(code+offset+.5),0L,white));
    }
};

// Advance the existing 32-bit readout LCG to any row, so a different block size
// or thread schedule leaves the per-pixel noise sequence unchanged.
U32 advanceReadout(U32 value,U32 samples) {
    U32 multiplier=1664525u,offset=1013904223u;
    while(samples) {
        if(samples&1) value=multiplier*value+offset;
        offset*=multiplier+1;
        multiplier*=multiplier;
        samples>>=1;
    }
    return value;
}

U32 sensorSeed(const CaptureFrame& f,U32 eye) {
    // Subsample count and intermediate renders can renumber anchor frames.
    // Keep noise attached to the authored exposure when there is a shutter.
    const U64 id=f.shutter?f.shutter->exposureIndex:f.id;
    return f.outputs.seed ^ U32(id) ^ (U32(id>>32)*0xd1b54a35u)
        ^ ((eyeName(f,eye)[0]=='r')?0x8cb92ba7u:0xa4aba1c3u);
}

struct DngRaster {
    const CaptureFrame& f;
    const Lookup& lut;
    const U16* source;
    U32 seed,white,rowsPerBlock,blocks;
    std::optional<SensorModel> model;

    DngRaster(const CaptureFrame& frame,U32 eye,const Lookup& lookup):
        f(frame),lut(lookup),source(f.rgba.data()+U64(eye)*f.height*f.width*4),
        seed(sensorSeed(f,eye)),
        white(whiteLevel(f.outputs)),rowsPerBlock((blockBytes+2*f.width-1)/(2*f.width)),
        blocks((f.height+rowsPerBlock-1)/rowsPerBlock) {
        if(f.outputs.sensor.response!=CaptureSensor{}.response || f.outputs.sensor.fullWellElectrons>0)
            model.emplace(f.outputs,seed);
    }

    void fill(Bytes& block,U32 index,const Progress& progress) const {
        const U32 start=index*rowsPerBlock;
        const U32 end=std::min(start+rowsPerBlock,f.height);
        block.resize((end-start)*f.width*2u);
        U32 rng=f.outputs.readNoise>0.f?advanceReadout(seed,start*f.width):seed;
        for(U32 y=start;y<end;y++) {
            auto* dst=block.data()+(y-start)*f.width*2u;
            const auto* src=source+std::size_t(y)*f.width*4;
            const U32 c0=lut.bayer[(y&1)*2];
            const U32 c1=lut.bayer[(y&1)*2+1];
            if(model) {
                checkStop(progress);
                const float* colors=halfTable().data();
                for(U32 x=0;x<f.width;x++) {
                    const U16 value=model->sample(colors,src+x*4,(x&1)?c1:c0,y*f.width+x,rng);
                    std::memcpy(dst+x*2,&value,2);
                }
            } else {
                // Preserve the existing single-channel lookup, including its rounding order.
                for(U32 x=0;x<f.width;x++) {
                    const U32 ch=(x&1)?c1:c0;
                    U16 value=lut.sensor[ch][src[x*4+ch]];
                    if(f.outputs.readNoise>0.f)
                        value=U16(std::clamp(std::lround(float(value)+readOffset(rng,f.outputs.readNoise)),0L,long(white)));
                    std::memcpy(dst+x*2,&value,2);
                }
            }
        }
    }
};

void writeDng(const fs::path& path,const CaptureFrame& f,U32 eye,const Lookup& lut,Progress& p) {
    File file(path,p);
    file.write(dngHeader(f,eye,lut));
    DngRaster raster(f,eye,lut);
    Bytes block;
    for(U32 i=0;i<raster.blocks;i++) {
        raster.fill(block,i,p);
        file.write(block);
    }
    file.close();
}

void writePreview(const fs::path&,const CaptureFrame&,U32,const Lookup&,Progress&);

// A fixed scratch window serves all scanlines. Each file write depends on
// its row group and the prior write. Reuse follows the last read of a slot.
void writeDngBurst(const fs::path& stage,const CaptureFrame& f,const Lookup& lut,Progress& p,
                   EncodeWorkers& workers) {
    std::array<std::optional<File>,2> files;
    std::array<std::optional<DngRaster>,2> rasters;
    for(U32 eye=0;eye<f.layers;++eye) {
        files[eye].emplace(stage/(std::string(eyeName(f,eye))+".dng"),p);
        files[eye]->write(dngHeader(f,eye,lut));
        rasters[eye].emplace(f,eye,lut);
    }
    const U32 count=rasters[0]->blocks;
    std::array<Bytes,EncodeWorkers::scratchSlots> blocks;
    Progress other{p.stop,p.rate,p.begin};
    EncodeWorkers::Action independent;
    if(f.outputs.exr || f.outputs.preview)independent=[&](U32){
        if(f.outputs.exr) writeExr(stage/"linear.exr",f,other);
        if(f.outputs.preview) for(U32 eye=0;eye<f.layers;++eye)
            writePreview(stage/(std::string(eyeName(f,eye))+".png"),f,eye,lut,other);
    };
    workers.ordered(count*f.layers,[&](U32 i){
        rasters[i/count]->fill(blocks[i%blocks.size()],i%count,p);
    },[&](U32 i){
        files[i/count]->write(blocks[i%blocks.size()]);
    },std::move(independent));
    for(U32 eye=0;eye<f.layers;++eye) files[eye]->close();
    p.bytes+=other.bytes;
}

// PNG with one zlib stream of stored DEFLATE blocks. No DLL or private image codecs required.
void big(Bytes& dst,U32 value) { put(dst,std::byteswap(value)); }

void pngChunk(Bytes& buffer, std::string_view type,std::span<const U8> src) {
    big(buffer,U32(src.size()));
    const auto begin=buffer.size();
    bytes(buffer,type);
    buffer.insert(buffer.end(),src.begin(),src.end());
    const auto crc=fpng::fpng_crc32(buffer.data()+begin,buffer.size()-begin);
    big(buffer,crc);
}

void writePreview(const fs::path& path,const CaptureFrame& f,U32 eye,const Lookup& lut,Progress& p) {
    File file(path,p);
    initializePng();
    Bytes buf{137,80,78,71,13,10,26,10};
    buf.reserve(blockBytes+66000);
    Bytes hdr;
    big(hdr,f.width);
    big(hdr,f.height);
    for(auto b:{8,2,0,0,0}) hdr.push_back(U8(b));
    pngChunk(buf,"IHDR",hdr);
    buf.insert(buf.end(),srgbChunks.begin(),srgbChunks.end());
    hdr.clear();
    zstr(hdr,"Description");
    bytes(hdr,description(f,eye));
    pngChunk(buf,"tEXt",hdr);
    Bytes line(1+3*f.width,0);
    Bytes chunk{0x78,0x01};
    chunk.reserve(65548);
    U32 adler=fpng::FPNG_ADLER32_INIT;
    for(U32 y=0;y<f.height;++y) {
        const auto* rgba=f.rgba.data()+(std::size_t(eye)*f.height+y)*f.width*4;
        for(U32 x=0;x<f.width;++x) {
            line[x*3+1]=lut.preview[rgba[x*4+0]];
            line[x*3+2]=lut.preview[rgba[x*4+1]];
            line[x*3+3]=lut.preview[rgba[x*4+2]];
        }
        for(std::size_t start=0;start<line.size();start+=65535) {
            const U16 size=U16(std::min<std::size_t>(65535,line.size()-start));
            const bool last=y+1==f.height && start+size==line.size();
            chunk.push_back(U8(last));
            put(chunk,size);
            put(chunk,U16(~size));
            chunk.insert(chunk.end(),line.begin()+start,line.begin()+start+size);
            adler=fpng::fpng_adler32(line.data()+start,size,adler);
            if(last) big(chunk,adler);
            pngChunk(buf,"IDAT",chunk);
            chunk.clear();
        }
        if(buf.size()>=blockBytes) {file.write(buf);buf.clear();}
    }
    pngChunk(buf,"IEND",{});
    file.write(buf);
    file.close();
}

} // namespace

void encode(const fs::path& stage,const CaptureFrame& f,Progress& p,EncodeWorkers* workers) {
    checkStop(p);
    const bool derived=f.outputs.dng || f.outputs.preview;
    static thread_local Lookup lookup;
    if(derived) lookup.update(f.outputs);
    const Lookup& lut=lookup;
    static const bool canSplit=std::thread::hardware_concurrency()>=8;
    if(workers && !p.rate && f.outputs.dng && f.outputs.sensor.shotNoise &&
       (canSplit || (!f.outputs.exr && !f.outputs.preview)) && U64(f.width)*f.height*f.layers>=(1u<<20)) {
        writeDngBurst(stage,f,lut,p,*workers);
        return;
    }
    const auto threshold=f.outputs.dng && f.outputs.sensor.shotNoise ? (1u<<18) : (1u<<20);
    const bool large=U64(f.width)*f.height*f.layers >= threshold;
    const bool pooled=workers && large && !p.rate && derived && (f.layers>1 || f.outputs.exr);
    // Balance a costly Poisson mosaic on each eye against EXR + two previews on the writer.
    const bool splitPreview=pooled && f.outputs.exr && f.outputs.dng && f.outputs.preview && f.outputs.sensor.shotNoise;
    auto branch=[&](U32 i, Progress& progress) {
        checkStop(progress);
        const std::string eye=eyeName(f,i);
        if(f.outputs.dng) writeDng(stage/(eye+".dng"),f,i,lut,progress);
        if(f.outputs.preview && !splitPreview) writePreview(stage/(eye+".png"),f,i,lut,progress);
    };
    if(!pooled) {
        if(f.outputs.exr) writeExr(stage/"linear.exr",f,p);
        if(derived) for(U32 i=0;i<f.layers;++i) branch(i,p);
        return;
    }
    // Share the immutable payload. Keep the lifetime inside one publication transaction.
    std::array<Progress,2> eyes{p,p};
    workers->outputs(f.layers+U32(f.outputs.exr),[&](U32 lane) {
        if(lane<f.layers) return branch(lane,eyes[lane]);
        writeExr(stage/"linear.exr",f,p);
        if(splitPreview) for(U32 i=0;i<f.layers;++i)
            writePreview(stage/(std::string(eyeName(f,i))+".png"),f,i,lut,p);
    });
    for(U32 i=0;i<f.layers;++i) p.bytes+=eyes[i].bytes;
}

} // namespace studio::photo
