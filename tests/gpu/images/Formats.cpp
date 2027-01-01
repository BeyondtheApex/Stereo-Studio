#include "gpu/Device.hpp"
#include "gpu/ImageFormats.hpp"
#include "gpu/graph/Commands.hpp"
#include "renderer/TextureStream.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace {
using namespace studio;
using namespace studio::render;
using namespace std::filesystem;
using Clock=std::chrono::steady_clock;
using Bytes=std::span<const std::byte>;
constexpr unsigned width=1920,height=1080,slots=2,frames=180;
constexpr size_t pixels=width*height*2;
double ms(Clock::time_point start){return std::chrono::duration<double,std::milli>(Clock::now()-start).count();}
void wait(Device& d,gpu::TimelinePoint p){STUDIO_VK(d.wait(p,10'000'000'000ull));}
void reject(auto fn){
    try{fn();}catch(const std::exception&){return;}
    throw std::runtime_error("Accepted incompatible image or range");
}
template<class T>T value(Bytes bytes,size_t at){
    T result;
    ensure((at+1)*sizeof(T)<=bytes.size(),"Short pixel read");
    std::memcpy(&result,bytes.data()+at*sizeof(T),sizeof(T));
    return result;
}
double half(uint16_t h){
    const auto e=(h>>10)&31;
    ensure(e!=31,"Non-finite motion vector");
    return std::ldexp(double((e?1024:0)+(h&1023))*(h&32768?-1:1),e?e-25:-24);
}
std::array<std::byte,16> gray(unsigned c){
    std::array<std::byte,16> block{std::byte(64)};
    for(unsigned i=0;i<8;i++)for(unsigned n=0;n<7;n++)if((c>>1)&(1u<<n)){
        const auto bit=7+7*i+n;
        block[bit/8]|=std::byte(1u<<(bit%8));
    }
    return block;
}
void stream(Device& d,const Plan& plan){
    using namespace gpu;
    const auto shape=TextureStream::layout(plan,"chain");
    ensure(shape.bytes==192&&shape.view==VK_IMAGE_VIEW_TYPE_2D_ARRAY,"Incorrect BC mip block count");
    TextureStream stream(d,plan,"chain",1);
    Commands commands(d,d.graphQueue(),1);
    Executor reader(d,plan,1);
    std::vector<std::byte> data;
    for(unsigned mip=0;mip<3;mip++)for(unsigned layer=0;layer<2;layer++){
        const auto block=gray(32*(1+mip+layer*3));
        for(unsigned i=0;i<(mip?1u:4u);i++)data.insert(data.end(),block.begin(),block.end());
    }
    ensure(commands.begin(0),"Missing upload slot");
    auto& graph=commands.graph();
    reject([&]{stream.record(graph,1,Bytes(data).first(191));});
    ensure(stream.record(graph,1,data),"BC stream refused");
    auto input=stream.publish(commands.commit("BC mip chain"));
    auto ticket=reader.execute(0,{&input,1}).value();
    wait(d,ticket.point);
    auto result=reader.read(ticket,0).value();
    ensure(result.size()==96&&stream.costs().uploadBytes==data.size(),"Mip stream changed size");
    for(unsigned i=0;i<24;i++)ensure(std::abs(value<float>(result,i)-32*(1+i/4)/255.f)<.001,
                                      "Incorrect layer, mip or BC color");
    ensure(commands.retire(0)&&commands.begin(0),"BC upload did not retire");
    ensure(!stream.record(graph,2,data),"Overwrote retained mip chain");
    input={};commands.cancel();
    Resources pool(d,1);
    const auto both=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    reject([&]{pool.image({7,5},VK_FORMAT_BC7_UNORM_BLOCK,both|VK_IMAGE_USAGE_STORAGE_BIT);});
    reject([&]{pool.image({7,5},VK_FORMAT_BC5_UNORM_BLOCK,both,1,1,VK_SAMPLE_COUNT_4_BIT);});
    auto handle=pool.image({7,5},VK_FORMAT_BC7_UNORM_BLOCK,both);
    ensure(commands.begin(0),"Missing edge slot");
    pool.begin(graph,0);
    const auto id=pool.bind(handle);
    reject([&]{pool.clearColor(id);});
    reject([&]{pool.uploadImage({id},Bytes(data).first(63));});
    reject([&]{pool.uploadImage({id},Bytes(data).first(65));});
    reject([&]{pool.uploadImage({id,0,0,1,{0,0},{3,4}},gray(128));});
    reject([&]{pool.uploadImage({id,0,0,1,{3,4},{4,1}},gray(128));});
    pool.uploadImage({id},Bytes(data).first(64));
    pool.uploadImage({id,0,0,1,{4,4},{3,1}},gray(224));
    auto read=pool.readImage({id});
    auto point=commands.commit("BC edge block");
    pool.submitted(point);wait(d,point);
    ensure(pool.retire(0)&&commands.retire(0),"BC edge did not retire");
    auto edge=pool.read(read);
    ensure(edge.size()==64&&!std::memcmp(edge.data(),data.data(),48)&&
           !std::memcmp(edge.data()+48,gray(224).data(),16),"Compressed edge upload changed adjacent blocks");
}
void formats(Device& d,const Plan& plan){
    Executor e(d,plan,2);
    for(unsigned i=0;i<3;++i){
        const auto receipt=e.execute(i%2).value();
        wait(d,receipt.point);
        auto read=[&](const char* name,size_t size){
            auto data=e.read(receipt,plan.output(name)).value();
            ensure(data.size()==size,"Image transfers must not include padding");
            return data;
        };
        auto v=read("motion",36),l=read("luminance",18),z=read("distance",36);
        auto m=read("mask",9),c=read("edges",18),light=read("radiance",36);
        for(unsigned p=0;p<9;p++){
            ensure(value<uint32_t>(v,p)==0x3800b400&&value<uint16_t>(l,p)==0x3000&&value<float>(z,p)==float(p),
                   "Storage format routing mismatch");
            ensure(m[p]==std::byte(17*p)&&c[2*p]==std::byte(255-2*p)&&c[2*p+1]==std::byte(254-2*p),
                   "Incorrect short mask upload");
            ensure(value<uint32_t>(light,p)==(960u|(1024u<<11)|(448u<<22)),"Packed RGB lanes changed");
        }
        auto copy=read("copied",64);
        for(unsigned p=0;p<4;p++)ensure(!std::memcmp(copy.data()+p*16,gray(128).data(),16),"BC copy mismatch");
        auto decoded=read("observed",7*5*3*16);
        const float mid=128/255.f;
        const std::array<float,12> target{1,64/255.f,-1,1,0,0,0,0,mid,mid,.21586f,mid};
        for(unsigned p=0;p<7*5;p++)for(unsigned n=0;n<target.size();n++)
            ensure(std::abs(value<float>(decoded,p*12+n)-target[n])<.0015f,"BC endpoint or sRGB conversion");
    }
    auto stats=e.costs();
    ensure(stats.submissions==3&&stats.copies==3&&stats.resources.uploadBytes==27+6*64&&
           stats.resources.copiedBytes==3*64,"Static image reuploaded or hidden work");
    std::printf("fields=6 compressed=6 layers=2 levels=3 uploads=%llu copies=%llu\n",
                stats.resources.uploadBytes,stats.resources.copiedBytes);
}
void compare(Device& d,const Plan& wide,const Plan& packed){
    Executor a(d,wide,slots),b(d,packed,slots);
    auto first=a.execute(0).value(),second=b.execute(0).value();
    wait(d,second.point);
    auto x=a.read(first,wide.output("vectors")).value(),y=b.read(second,packed.output("vectors")).value();
    auto u=a.read(first,wide.output("length")).value(),v=b.read(second,packed.output("length")).value();
    ensure(x.size()==8*pixels&&y.size()==4*pixels&&u.size()==2*pixels&&v.size()==u.size(),"Wrong vector size");
    ensure(!std::memcmp(u.data(),v.data(),u.size()),"Motion consumer changed");
    double error{},squares{};
    for(size_t p=0;p<pixels;p++){
        ensure(value<uint32_t>(x,2*p)==value<uint32_t>(y,p),"Motion bits differ");
        const double vx=(double(p%width)+.5-960.)/967.*(p>=width*height?.75:-.75);
        const double vy=(double((p/width)%height)+.5-540.)/557.*.625;
        auto dx=std::abs(vx-half(value<uint16_t>(y,p*2)));
        auto dy=std::abs(vy-half(value<uint16_t>(y,p*2+1)));
        error=std::max({error,dx,dy});squares+=dx*dx+dy*dy;
    }
    ensure(error<.0005,"Unexpected motion quantization");
    std::printf("motion=%zu exact=1 consumer=%zu max_error=%.10g rms=%.10g\n",
                pixels,u.size(),error,std::sqrt(squares/(2*pixels)));
}
void check(Device& d,const path& dir,const Plan& f){
    auto levels=Plan::load(dir/"Levels.ir.json"),wide=Plan::load(dir/"Wide.ir.json"),packed=Plan::load(dir/"Packed.ir.json");
    ensure(f.imageFeatures().compressedBC&&f.imageFeatures().extendedStorage&&
           !wide.imageFeatures().compressedBC&&!packed.imageFeatures().extendedStorage,"Wrong feature aggregate");
    for(auto format:{VK_FORMAT_R8_UNORM,VK_FORMAT_R8G8_UNORM,VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16G16_SFLOAT,
            VK_FORMAT_R32_SFLOAT,VK_FORMAT_B10G11R11_UFLOAT_PACK32,VK_FORMAT_BC5_UNORM_BLOCK,VK_FORMAT_BC5_SNORM_BLOCK,
            VK_FORMAT_BC6H_UFLOAT_BLOCK,VK_FORMAT_BC6H_SFLOAT_BLOCK,VK_FORMAT_BC7_UNORM_BLOCK,VK_FORMAT_BC7_SRGB_BLOCK}){
        const auto info=gpu::imageSupport(d.gpu,format,VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        ensure(info.sampled()&&info.copyTo()&&info.copyFrom()&&(info.limits.sampleCounts&1),"Unsupported sample chain");
        std::printf("format=%d sampled=%d linear=%d storage=%d color=%d blend=%d copy=%d%d samples=%u\n",
            int(format),info.sampled(),info.linear(),info.storage(),info.color(),info.blend(),
            info.copyFrom(),info.copyTo(),info.limits.sampleCounts);
    }
    formats(d,f);stream(d,levels);compare(d,wide,packed);
}
struct Sample {double cpu{},gpu{},retire{},elapsed{};};
void measure(Device& d,const Plan& p,const path& csv,double load,double init){
    auto start=Clock::now();
    Executor e(d,p,slots);
    e.enableTiming();
    const double create=ms(start);
    std::array<Receipt,slots> pending{};
    std::array<Sample,frames> samples{};
    auto retire=[&](unsigned i){
        auto receipt=pending[i%slots];
        wait(d,receipt.point);
        samples[i].gpu=e.gpuMilliseconds(receipt).value();
    };
    for(unsigned i=0;i<frames;i++){
        auto frame=Clock::now();
        if(i>=slots)retire(i-slots);
        samples[i].retire=ms(frame);
        auto record=Clock::now();
        pending[i%slots]=e.execute(i%slots,{},{},HostCopies::Omit).value();
        samples[i].cpu=ms(record);
        samples[i].elapsed=ms(frame);
    }
    for(unsigned i=frames-slots;i<frames;i++)retire(i);
    auto c=e.costs();
    ensure(c.submissions==frames&&c.draws==2*frames&&!c.copies&&!c.resources.readbackBytes&&!c.resources.uploadBytes,
           "Unexpected work in the timing run");
    std::ofstream out(csv);
    out<<"cpu,gpu,retire,elapsed\n";
    for(auto& s:samples)out<<s.cpu<<','<<s.gpu<<','<<s.retire<<','<<s.elapsed<<'\n';
    out.close();ensure(bool(out),"Missing timing output");
    std::printf("load_ms=%.7g init_ms=%.7g create_ms=%.7g frames=%u slots=%u submissions=%llu draws=%llu "
                "descriptors=%llu peak=%llu barriers=%u gpu_id=%u driver=%u api=%u\n",
        load,init,create,frames,slots,c.submissions,c.draws,c.descriptorWrites,c.resources.peakBytes,
        c.graph.imageBarriers,d.props.deviceID,d.props.driverVersion,d.props.apiVersion);
}
}
int main(int argc,char** argv)try{
    const bool timing=argc==4&&std::string_view(argv[1])=="--time";
    ensure(timing||(argc==3&&std::string_view(argv[1])=="--verify"),"Expected --verify folder or --time IR CSV");
    auto start=Clock::now();
    auto plan=Plan::load(timing?path(argv[2]):path(argv[2])/"Formats.ir.json");
    const auto load=ms(start);
    Device d;
    if(!timing){
        d.init({},true,UINT32_MAX,14);
        ensure(!d.images.compressedBC&&!d.images.extendedStorage,"Default device unexpectedly requested image features");
        reject([&]{Executor missing(d,plan,1);});
        d.destroy();
        ensure(!d.validationErrors&&!d.validationWarnings,"Unexpected diagnostics on disabled device");
    }
    Device device;
    DeviceBootstrap request;
    request.images=plan.imageFeatures();
    start=Clock::now();
    device.init(request,!timing,UINT32_MAX,14);
    const auto init=ms(start);
    if(timing)measure(device,plan,argv[3],load,init);
    else check(device,argv[2],plan);
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Image validation diagnostics");
    return 0;
}catch(const std::exception& e){std::fprintf(stderr,"Image checks: %s\n",e.what());return 1;}
