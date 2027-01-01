// A real, hidden SDL surface and swapchain. The CPU reference reads the
// two typed producers only when their dimensions match the window.
#define SDL_MAIN_HANDLED
#include "Window.hpp"
#include "host/Outputs.hpp"
#include "QueueGate.hpp"
#include "host/Preview.hpp"
#include "bridge/scene/SceneRenderer.hpp"
#include "runtime/Jobs.hpp"
#include "runtime/Program.hpp"
#include <array>
#include <charconv>
#include <chrono>
#include <fstream>
#include <stb_image.h>
#include <cstdio>
#include <cstring>

namespace {
using namespace studio;
static_assert(gpu::presentEnqueued(VK_SUCCESS)&&gpu::presentEnqueued(VK_SUBOPTIMAL_KHR)&&
              gpu::presentEnqueued(VK_ERROR_OUT_OF_DATE_KHR)&&gpu::presentEnqueued(VK_ERROR_SURFACE_LOST_KHR)&&
              gpu::presentEnqueued(VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)&&
              gpu::presentEnqueued(VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT));
static_assert(!gpu::presentEnqueued(VK_ERROR_OUT_OF_HOST_MEMORY)&&!gpu::presentEnqueued(VK_ERROR_OUT_OF_DEVICE_MEMORY)&&
              !gpu::presentEnqueued(VK_ERROR_DEVICE_LOST));
using Window=gpu::test::Window;
using Plan=std::shared_ptr<const wire::OutputPlan>;
using gpu::outputs::same;

struct Viewer {
    Window& screen;
    Present& surface;
    VkExtent2D extent;
    fs::path root;
    Evaluation eval{};
    Jobs jobs{0};
    Character actor;
    CastMember cast[1]{{&actor,0}};
    Plan left,tripod;
    std::array<Buffer,3> downloads;
    VkExtent2D readExtent{};
    VkFormat readFormat{};
    std::array<OutputRead,3> reads;
    std::vector<RenderTiming> retired;
    uint32_t number{};
    SceneRenderer renderer;
    Viewer(Window& w,Present& out,const fs::path& bin,const fs::path& cases)
        :screen(w),surface(out),extent(out.size),root(bin),renderer(out.vk,extent,512){
        renderer.setOutputs({host::windowOutput(out)});
        Program::read(cases/"window-left.ir.json").init(eval);
        left=eval.graph.outputs;
        Evaluation other{};
        Program::read(cases/"window-tripod.ir.json").init(other);
        tripod=other.graph.outputs;
        ensure(left&&tripod&&left->targets.size()==3&&left->targets[0].name=="pair"&&
               left->targets[1].name=="orbit"&&left->targets[2].kind==wire::TargetKind::Window,
               "Window test input changed");
        for(uint32_t i=0;i<reads.size();++i)reads[i]={i,&downloads[i]};
        actor.load(root/"assets/characters/studio.glb");actor.update(eval.pose);
        renderer.load(cast,eval.scene,jobs);
        configure(left);
        renderer.setTimingSink([this](const RenderTiming& t){retired.push_back(t);});
    }
    void configure(Plan p){
        eval.graph.outputs=p;
        renderer.prepareShaders(root/"spv",eval.graph);
        renderer.finishShaders(true);
    }
    void bind(Plan p){
        ensure(renderer.rebindOutputs(p),"Compatible window route rebuilt its producers");
        eval.graph.outputs=std::move(p);
    }
    void resize(int w,int h){
        auto drawable=screen.resize(w,h);
        surface.changed(int(drawable.width),int(drawable.height));
    }
    uint32_t slot()const{return number%Frames;}
    void begin(){
        for(int tries=0;tries<8;++tries){
            if(renderer.begin(slot()))return;
            SDL_PumpEvents();
        }
        throw std::runtime_error("No drawable swapchain image after resize");
    }
    void submit(bool read=true){
        if(read){readExtent=surface.size;readFormat=surface.format;}
        if(read)ensure(surface.images.at(surface.imageId).usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
               "This window test requires a readable swapchain");
        DrawState s{&eval.scene,eval.scene.camera.views(float(extent.width)/extent.height),&eval.graph};
        s.version=(1ull<<40)|number;s.sceneCamera=eval.scene.camera;
        ReadRequest request;request.version=s.version;if(read)request.outputs=reads;
        renderer.draw(slot(),cast,s,{},request);
        ++number;
    }
    void pixels(bool alternate){
        // A submitted old reader may retire while begin() replaces the surface.
        ensure(same(readExtent,extent),"Window pixel extent mismatch");
        gpu::test::pixels(readFormat,extent,downloads,alternate);
    }
    void finish(){
        renderer.flush();
        ensure(retired.size()==number,"Lost window retirement");
        auto& timing=retired.back();
        const uint64_t source=uint64_t(extent.width)*extent.height;
        const uint64_t destination=uint64_t(surface.size.width)*surface.size.height;
        ensure(timing.batches==2&&timing.views==3&&timing.routes.aliases==2&&timing.routes.draws==1&&
               timing.readbackBytes==(3*source+destination)*4,"Window accounting or producer mismatch");
    }
    void sample(std::string_view mode,std::string_view count,const fs::path& path){
        using Clock=std::chrono::steady_clock;
        uint32_t frames{};
        auto end=count.data()+count.size();
        auto [ptr,ec]=std::from_chars(count.data(),end,frames);
        ensure(ec==std::errc{}&&ptr==end&&frames>0&&frames<=10000,"Invalid sample count");
        ensure(mode=="stable"||mode=="recreate"||mode=="resize","Unknown window sample");
        struct Row {
            VkExtent2D extent;
            double events,acquire,record,frame;
        };
        constexpr uint32_t warmup=16;
        retired.reserve(warmup+frames);
        std::vector<Row> rows;rows.reserve(frames);
        for(uint32_t i=0;i<warmup;++i){begin();submit(false);}
        renderer.flush();
        auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
        for(uint32_t i=0;i<frames;++i){
            auto start=Clock::now();
            if(mode=="recreate")surface.dirty=true;
            if(mode=="resize")resize(i%2?320:413,i%2?180:237);
            auto ready=Clock::now();
            begin();
            auto acquired=Clock::now();
            submit(false);
            auto finish=Clock::now();
            rows.push_back({surface.size,ms(start,ready),ms(ready,acquired),ms(acquired,finish),ms(start,finish)});
        }
        renderer.flush();
        ensure(retired.size()==frames+warmup,"Lost timing samples");
        std::ofstream out(path);
        out<<"index,width,height,events_ms,begin_ms,record_present_ms,frame_ms,gpu_ms,draws,batches,attachment_B,upload_B\n";
        for(uint32_t i=0;i<frames;++i){
            auto& row=rows[i];
            auto& t=retired[warmup+i];
            ensure(t.frame==warmup+i&&t.batches==2&&t.views==3&&t.routes.aliases==2&&t.routes.draws==1&&
                   t.total>=0&&!t.readbackBytes&&!t.remappedBytes&&!t.routes.copies&&!t.routes.blits,
                   "Window measurement changed workload");
            out<<i<<','<<row.extent.width<<','<<row.extent.height<<','<<row.events<<','<<row.acquire<<','
               <<row.record<<','<<row.frame<<','<<t.total<<','<<t.draws<<','<<t.batches<<','
               <<t.attachmentBytes<<','<<t.uploadBytes<<'\n';
        }
        out.close();
        ensure(bool(out),"Cannot write window samples");
        ensure(SDL_GetWindowFlags(screen.window)&SDL_WINDOW_HIDDEN,"Window became visible during sampling");
    }
    void acquisition(){
        // Retry the same frame after abandoning a signalled acquire. A slot
        // mismatch must not enqueue a wait on another unsignalled semaphore.
        begin();
        auto swap=surface.swap;
        auto wrong=(slot()+1)%Frames;
        DrawState state{&eval.scene,eval.scene.camera.views(float(extent.width)/extent.height),&eval.graph};
        bool rejected=false;
        try{renderer.prepare(wrong,cast,state);}
        catch(const std::runtime_error& e){
            if(std::string_view(e.what()).find("does not own the output")==std::string_view::npos)throw;
            rejected=true;
        }
        ensure(rejected,"Prepared a slot that never acquired a window image");
        begin();
        ensure(surface.swap!=swap&&surface.acquisition,"Abandoned acquire was reused");
        renderer.flush(); // Loop resets retire prior frames after begin.
        submit();finish();pixels(false);
        ensure(!surface.acquisition,"Submission kept an already consumed acquire");

        // Model a dropped chain after its work has retired. The next acquire
        // must renegotiate before indexing any of its former images.
        surface.clear();
        ensure(surface.dirty&&!surface.swap&&surface.images.empty()&&surface.ready.empty(),
               "Released swapchain left stale handles");
        begin();submit();finish();pixels(false);

        // Inject a platform-loss notification with the old frame still
        // outstanding. The actual Vulkan surface is replaced on this device.
        begin();submit();
        surface.invalidateSurface();
        begin();
        ensure(!surface.surfaceLost&&retired.size()==number&&surface.surface,
               "Surface recreation left stale resources or an unretired image");
        pixels(false);
        submit();finish();pixels(false);
    }
    // Match the split target to the width of both eyes so sampling needs
    // no interpolation. Compare every channel against that frame's stereo pair.
    void previewModes(const fs::path& folder,bool keep){
        ensure(fs::create_directory(folder),"Use a new preview output directory");
        Options options{};options.extent=extent;
        host::InputWindow output{&surface,SDL_GetWindowID(surface.window),false,true};
        Preview preview({&output,1},options);
        auto read=[&](const fs::path& path,VkExtent2D size){
            const auto bytes=fs::file_size(path);
            ensure(bytes>0&&bytes<16u*1024*1024,"Unexpected preview file size");
            std::vector<uint8_t> encoded(bytes);
            ensure(bool(std::ifstream(path,std::ios::binary).read(reinterpret_cast<char*>(encoded.data()),bytes)),
                   "Truncated preview image");
            int w{},h{};
            std::unique_ptr<uint8_t,decltype(&stbi_image_free)> pixels(
                stbi_load_from_memory(encoded.data(),int(bytes),&w,&h,nullptr,4),&stbi_image_free);
            ensure(pixels&&w==int(size.width)&&h==int(size.height),"Unexpected preview dimensions");
            if(!keep)fs::remove(path);
            return pixels;
        };
        auto sample=[&](const char* label,int mode,bool explicitRoute=false,bool blank=false){
            options.view=mode;
            begin();
            auto area=blank?Viewport{}:preview.viewport();
            DrawState state{&eval.scene,eval.scene.camera.views(float(extent.width)/extent.height),&eval.graph};
            state.version=(1ull<<40)|number;state.sceneCamera=eval.scene.camera;
            ReadRequest request;request.version=state.version;request.desktop=request.still=true;
            request.stillFile=folder/(std::string(label)+".png");
            request.desktopFile=folder/(std::string(label)+"-window.png");
            renderer.draw(slot(),cast,state,area,request);
            ++number;
            renderer.flush();
            const auto width=extent.width,height=extent.height;
            const auto split=!explicitRoute&&mode==2;
            ensure(surface.size.width==width*(split?2:1)&&surface.size.height==height,"Unexpected drawable size");
            const auto expectedBytes=(uint64_t(width)*2+surface.size.width)*height*4;
            ensure(retired.size()==number&&retired.back().readbackBytes==expectedBytes,
                   "Unexpected presentation or extra transfer");
            auto a=read(request.stillFile,extent);
            auto b=read(folder/(std::string(label)+"-right.png"),extent);
            auto actual=read(request.desktopFile,surface.size);
            ensure(std::memcmp(a.get(),b.get(),width*height*4),"Indistinguishable preview eyes");
            for(uint32_t y=0;y<height;y++)for(uint32_t x=0;x<surface.size.width;x++){
                const auto i=(y*width+x%width)*4,dst=(y*surface.size.width+x)*4;
                for(uint32_t c=0;c<4;++c){
                    const bool right=!explicitRoute&&(mode==1||(split&&x>=width)||(mode==3&&c>0));
                    const auto expected=blank?actual.get()[c]:(right?b:a).get()[i+c];
                    ensure(actual.get()[dst+c]==expected,"Preview channel or route mismatch");
                }
            }
        };
        configure({});
        sample("left",0);
        sample("right",1);
        sample("anaglyph",3);
        sample("empty",0,false,true);
        resize(int(extent.width*2),int(extent.height));
        sample("split",2);
        resize(int(extent.width),int(extent.height));
        configure(left);
        sample("typed",3,true);
        if(!keep)fs::remove(folder);
        std::puts("Exact left, right, red/cyan, split, cleared and explicit TS preview images");
    }
    void exercise(){
        begin();submit(); // still a reader on slot zero
        auto initial=surface.swap;
        auto old=surface.size;
        resize(413,237);
        begin();
        ensure(!same(old,surface.size)&&initial!=surface.swap,"Window swapchain did not change");
        ensure(retired.size()==1,"Resize did not retire the prior window frame");
        pixels(false);
        submit();finish();
        ensure(!retired.back().remappedBytes&&retired[0].attachmentBytes==retired[1].attachmentBytes,
               "Window resize discarded producer state");

        // A suspended or zero-area target must not acquire or signal a semaphore.
        auto saved=surface.swap;
        surface.changed(0,237);
        ensure(!renderer.begin(slot())&&!renderer.begin(slot())&&surface.swap==saved,
               "Acquired an image while the drawable was suspended");
        resize(320,180);
        bind(tripod);
        begin();submit();finish();
        ensure(same(surface.size,old),"Window extent did not recover");
        pixels(true);
        bind(left);
        begin();submit();finish();pixels(false);

        // Pinned dimensions cannot silently follow the display. A rejection
        // leaves the old handle and acquisition semaphore available to retry.
        auto fixed=std::make_shared<wire::OutputPlan>(*left);
        fixed->targets.back().width=old.width;
        fixed->targets.back().height=old.height;
        configure(fixed);
        resize(397,211);
        saved=surface.swap;
        for(int i=0;i<2;++i){
            bool rejected=false;
            try{renderer.begin(slot());}
            catch(const std::invalid_argument& e){
                if(std::string_view(e.what()).find("target incompatible with adapter")==std::string_view::npos)throw;
                rejected=true;
            }
            ensure(rejected&&surface.swap==saved&&surface.dirty&&same(surface.size,old),
                   "An incompatible size consumed or replaced the active swapchain");
        }
        Options options{};
        host::InputWindow inputWindow{&surface,SDL_GetWindowID(surface.window),false,true};
        Preview preview({&inputWindow,1},options);
        preview.poll(0);
        ensure(!preview.begin(renderer,slot())&&preview.windowBlocked,
               "Preview did not suspend a rejected window");
        for(auto key:{SDLK_R,SDLK_ESCAPE}){
            SDL_Event event{};event.type=SDL_EVENT_KEY_DOWN;event.key.key=key;event.key.windowID=inputWindow.id;
            ensure(SDL_PushEvent(&event),"Cannot enqueue suspended input");
        }
        preview.poll(0);
        ensure(preview.reload&&preview.exit&&!preview.begin(renderer,slot()),
               "Suspended input or close request was ignored");
        configure(left);
        preview.windowBlocked=false; // successful watch publication
        ensure(preview.begin(renderer,slot()),"New negotiated program did not resume");
        submit();finish();
        resize(320,180);
        begin();submit();finish();pixels(false);
        acquisition();
        ensure(SDL_GetWindowFlags(screen.window)&SDL_WINDOW_HIDDEN,"Window test became visible");
        std::printf("window_resize_frames=%u prior_retired=1 zero_extent=2 strict_rejections=2 both_routes_exact=1 abandoned=1 recovered=1 reopened=1 close_and_reload=1\n",number);

        // Shut down with both a submitted reader and another acquired image.
        begin();submit();begin();
    }
};

// A later unrelated submission must not be pulled into a desktop
// replacement or into either owner's lifetime. The gate watchdog reports
// accidental queue drains, including calls hidden behind helper functions.
void isolatedWindow(Device& d,Window& screen,const fs::path& root,const fs::path& cases){
    gpu::test::QueueGate gate(d);
    {
        Present out(d,screen.window);
        out.vsync=false;
        ensure(out.resize(),"Missing isolated desktop");
        Viewer viewer(screen,out,root,cases);
        // Traverse both pages and recycle partial and full pages.
        auto frames=4*std::max(size_t(Frames),out.images.size())+1;
        for(size_t i=0;i<frames;++i){viewer.begin();viewer.submit(false);}
        gate.hold();
        gate.afterSubmit();
        out.changed(int(out.size.width),int(out.size.height));
        ensure(out.resize(),"Replacing an independent window failed");
    }
    gate.release();
    ensure(d.failedSubmissions.pending()==0,"Independent window entered fault recovery");
    std::printf("wsi_replaced=1 released=1 unrelated_pending=1\n");
}

void pendingWindow(Device& d,Window& screen,const fs::path& root,const fs::path& cases){
    gpu::test::QueueGate gate(d);
    {
        Present out(d,screen.window);
        out.vsync=false;
        ensure(out.resize(),"Missing retained desktop");
        Viewer viewer(screen,out,root,cases);
        viewer.begin();
        viewer.submit(false);
        // Submit the real presentation before holding a later transfer. No
        // binary WSI semaphore can depend on the future host signal.
        gate.hold();
        bool interrupted=false;
        try{d.immediateFor(0,[](VkCommandBuffer){});}
        catch(const std::runtime_error&){interrupted=true;}
        ensure(interrupted&&d.failedSubmissions.pending()==1,"Unexpected interruption state");
        gate.afterSubmit();
    }
    ensure(d.failedSubmissions.pending()==3,"Lost the renderer or presentation owner");
    gate.release();
    std::printf("deferred_shutdown owners=3 renderer=1 swapchain=1\n");
}
}

int main(int argc,char** argv)try{
    bool sample=argc==7&&std::string_view(argv[3])=="--sample";
    bool preview=(argc==4||argc==5)&&std::string_view(argv[3])=="--preview";
    if(argc!=3&&!sample&&!preview)
        throw std::runtime_error("Pass player and case directories, optionally --sample mode count csv or --preview [folder]");
    Window screen;
    studio::Device d;
    {
        studio::Present out(d,screen.window);
        d.init(studio::host::bootstrap({&out}),!sample,UINT32_MAX,14);
        out.vsync=false;
        ensure(out.resize(),"No initial drawable");
        Viewer viewer(screen,out,argv[1],argv[2]);
        if(sample)viewer.sample(argv[4],argv[5],argv[6]);
        else if(preview){
            auto dir=argc==5?std::filesystem::path(argv[4]):std::filesystem::temp_directory_path()/("studio-preview-"+std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
            viewer.previewModes(dir,argc==5);
        }else viewer.exercise();
    }
    if(!sample&&!preview){
        isolatedWindow(d,screen,argv[1],argv[2]);
        pendingWindow(d,screen,argv[1],argv[2]);
    }
    d.destroy();
    studio::ensure(!d.failedSubmissions.pending(),"Unreleased presentation owner");
    studio::ensure(!d.validationErrors&&!d.validationWarnings,"Window validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Window: %s\n",e.what());
    return 1;
}
