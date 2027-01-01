// A real hidden desktop swapchain, private OpenXR test runtime, and two
// offscreen references. Only the runtime reads the released XR array.
#define SDL_MAIN_HANDLED
#include "Window.hpp"
#include "host/Outputs.hpp"
#include "QueueGate.hpp"
#include "bridge/scene/SceneRenderer.hpp"
#include "runtime/Jobs.hpp"
#include "runtime/Program.hpp"
#include "xr/XrHost.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace {
using namespace studio;
using gpu::outputs::same;

void exercise(gpu::test::Window& window,Present& out,XrHost& xr,const fs::path& root,const fs::path& cases){
    Evaluation state{},alternate{};
    Program::read(cases/"xr-mirror.ir.json").init(state);
    Program::read(cases/"xr-tripod.ir.json").init(alternate);
    auto mirror=state.graph.outputs;
    auto tripod=alternate.graph.outputs;
    ensure(mirror&&tripod&&mirror->targets.size()==6&&mirror->targets[0].name=="projection"&&
           mirror->targets[1].name=="desktop"&&mirror->targets[2].name=="pair"&&
           mirror->targets[3].name=="orbit"&&mirror->targets[4].name=="record"&&
           mirror->targets[5].name=="head-record","XR window fixture changed");
    auto extent=xr.extent();
    ensure(same(out.size,extent),"Window does not match the two XR layers");
    const auto bytes=size_t(extent.width)*extent.height*4;
    std::ofstream reference("offscreen.rgba",std::ios::binary|std::ios::noreplace);
    ensure(bool(reference),"Expected an empty output directory");
    std::array<Buffer,3> downloads;
    Buffer isolated,ordinary;
    uint32_t captures{};
    OutputRead reads[]={{2,&downloads[0]},{3,&downloads[1]},{1,&downloads[2]},{4,&ordinary}};
    Jobs jobs{0};
    Character actor;
    actor.load(root/"assets/characters/studio.glb");actor.update(state.pose);
    CastMember cast[]={{&actor,0}};
    uint32_t submitted{},exactDesktop{};
    std::vector<RenderTiming> retired;
    SceneRenderer renderer(out.vk,extent,512);
    renderer.setOutputs({host::windowOutput(out),host::projectionOutput(xr)});
    renderer.load(cast,state.scene,jobs);
    renderer.prepareShaders(root/"spv",state.graph);
    renderer.finishShaders(true);
    renderer.setTimingSink([&](const RenderTiming& t){retired.push_back(t);});
    int64_t lastPrediction{};
    auto resize=[&](int w,int h){
        auto size=window.resize(w,h);
        out.changed(int(size.width),int(size.height));
    };
    xr.setOrigin({0,1.52f,1.2f});
    for(uint32_t frame=1;frame<=9;++frame){
        const bool camera=frame%2==0;
        if(auto target=camera?tripod:mirror;target!=state.graph.outputs){
            ensure(renderer.rebindOutputs(target),"Desktop rebind lost the XR producers");
            state.graph.outputs=target;
        }
        if(frame==3)resize(223,137);
        if(frame==4)out.changed(0,137);
        if(frame==5)resize(int(extent.width),int(extent.height));
        if(frame==7)out.invalidateSurface();
        StereoView eyes;
        ensure(xr.begin(eyes)&&xr.predictedTimeNs()>lastPrediction,"Missing XR projection sample");
        lastPrediction=xr.predictedTimeNs();
        uint32_t slot=(submitted+captures)%Frames;
        if(frame==4){
            ensure(!renderer.begin(slot),"Suspended window unexpectedly acquired");
            xr.end(false); // release the current image without a stale projection
            // Without resuming either device, request a single tripod image.
            // The second file target would require a current head prediction.
            ensure(renderer.begin(slot,SceneRenderer::Destination::FilesOnly),"No file slot");
            DrawState sample{&state.scene,state.scene.camera.views(float(extent.width)/extent.height),&state.graph};
            sample.sceneCamera=state.scene.camera;
            sample.version=(1ull<<40)|frame;
            OutputRead read{5,&isolated};
            ReadRequest request;
            request.version=sample.version;
            request.offscreenSample=true;
            request.outputs={&read,1};
            auto token=renderer.prepare(slot,cast,sample);
            bool rejected=false;
            try{renderer.draw(std::move(token),{},request);}
            catch(const std::exception& e){
                rejected=std::string_view(e.what()).find("unacquired XR prediction")!=std::string_view::npos;
            }
            ensure(rejected&&!isolated.bytes,"Unpredicted head pose reached a file");
            read.target=4;
            renderer.draw(std::move(token),{},request);
            renderer.flush();
            ensure(retired.size()==submitted+1,"Missing file sample retirement");
            const auto& t=retired.back();
            ensure(t.views==1&&t.batches==1&&
                   !t.routes.draws&&!t.routes.drawPasses&&t.readbackBytes==2*bytes,
                   "File sample rendered a display or projection");
            isolated.invalidate();
            ensure(isolated.bytes==ordinary.bytes&&ordinary.bytes==2*bytes&&
                   !std::memcmp(isolated.mapped,ordinary.mapped,2*bytes),
                   "File sample differs from the same lens on a display frame");
            ++captures;
            continue;
        }
        ensure(renderer.begin(slot),"No window image during XR rendering");
        ensure(out.images.at(out.imageId).usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT,"Window cannot be read");
        DrawState draw{&state.scene,eyes,&state.graph};
        draw.version=(1ull<<40)|frame;
        draw.sceneCamera=state.scene.camera;
        ReadRequest request;request.version=draw.version;
        request.outputs={reads,frame==3?4u:3u};
        renderer.draw(slot,cast,draw,{},request);
        xr.end(true);
        renderer.flush();
        ensure(retired.size()==++submitted+captures,"XR window retirement mismatch");
        const auto& timing=retired.back();
        ensure(timing.views==3&&timing.batches==2&&timing.routes.aliases==2u+(frame==3)&&
               timing.routes.draws==2&&timing.routes.drawPasses==2&&
               timing.readbackBytes==(frame==3?5:3)*bytes+size_t(out.size.width)*out.size.height*4,
               "The desktop and XR targets did not share their producers");
        if(frame==3){
            ensure(!same(extent,out.size),"Window extent did not change");
            downloads[0].invalidate();ordinary.invalidate();
        }else{
            gpu::test::pixels(out.format,extent,downloads,camera);
            ++exactDesktop;
        }
        reference.write(static_cast<const char*>(downloads[0].mapped),std::streamsize(2*bytes));
    }
    reference.close();
    ensure(reference.good()&&submitted==8&&exactDesktop==7&&captures==1,"Lost XR reference frame");
    ensure(SDL_GetWindowFlags(window.window)&SDL_WINDOW_HIDDEN,"XR desktop became visible");
    std::printf("xr_window_submitted=%u exact_desktop=%u suspended=1 surface_reopened=1 file_only=1 rejected_xr=1 xr_format=%s\n",
                submitted,exactDesktop,xr.format()==VK_FORMAT_R8G8B8A8_UNORM?"unorm":"srgb");
}
}

int main(int argc,char** argv)try{
    using namespace studio;
    ensure(argc==2&&std::getenv("XR_RUNTIME_JSON")&&std::getenv("STUDIO_TEST_XR_RELEASED")&&
           std::getenv("STUDIO_TEST_XR_APP_HANDS"),"Run with tests/xr/check_window.py");
    gpu::test::Window window;
    Device device;
    XrHost host;
    host.init();
    {
        Present out(device,window.window);
        device.init(studio::host::bootstrap({&out},&host),true,UINT32_MAX,14);
        host.attach(device);
        out.vsync=false;
        window.resize(int(host.extent().width),int(host.extent().height));
        ensure(out.resize(),"Missing XR desktop");
        exercise(window,out,host,fs::canonical(argv[0]).parent_path(),argv[1]);
    }
    if(std::getenv("STUDIO_TEST_XR_INTERRUPTED")){
        gpu::test::QueueGate gate(device);
        gate.hold();
        bool stopped=false,detached=false;
        try{device.immediateFor(0,[](VkCommandBuffer){});}
        catch(const std::runtime_error&){stopped=true;}
        gate.afterSubmit();
        try{host.detach();}
        catch(const std::runtime_error&){detached=true;}
        ensure(stopped&&detached&&host.closing()&&!host.running()&&device.failedSubmissions.pending()==2,
               "Lost interrupted OpenXR session owner");
        gate.release();
        std::puts("xr_interrupted owners=2 closed=1");
    }else{
        // A queue submission after xrEndFrame never uses an acquired image.
        gpu::test::QueueGate gate(device);
        gate.hold();
        gate.afterSubmit();
        host.detach();
        gate.release();
        std::puts("xr_detached unrelated_pending=1");
    }
    device.destroy();
    ensure(!device.failedSubmissions.pending(),"Unreleased OpenXR owner");
    ensure(!device.validationErrors&&!device.validationWarnings,"XR window validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"XR window: %s\n",e.what());
    return 1;
}
