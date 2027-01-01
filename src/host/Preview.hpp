#pragma once
#include "runtime/Launch.hpp"
#include "runtime/control/Playback.hpp"
#include "bridge/scene/SceneRenderer.hpp"
#include "host/Desktop.hpp"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <utility>
namespace studio {
struct Preview : control::Playback {
    std::span<host::InputWindow> windows;
    uint32_t gripWindow{};
    bool retiring{};
    Options& o;
    bool windowBlocked{};
    uint64_t handEventNs=0;
    // Polling can continue through a blocked window or an inactive XR frame.
    // Consume an edge only once a presentation sample has been admitted.
    uint64_t inputEpoch{};
    bool releasePending{};
    void synchronizeInput(uint64_t epoch){
        if(inputEpoch==epoch)return;
        inputEpoch=epoch;
        releasePending=false;
        handEventNs=0;
    }
    void sample(Inputs& input,uint64_t epoch){
        synchronizeInput(epoch);
        input.desktop=controls;
        input.desktopRelease=std::exchange(releasePending,false);
    }
    explicit Preview(std::span<host::InputWindow> displays,Options& options)
        :Playback(options.paused,options.view,options.style,!options.noCapture),windows(displays),o(options){}
    static void message(const std::string& text){std::cout<<text<<std::endl;}
    bool suspended()const{
        return windowBlocked||std::ranges::any_of(windows,[](const auto& w){
            return !w.optional&&!w.closing&&w.display&&w.display->suspended;
        });
    }
    Viewport viewport()const{
        // The unnamed preview is the only route using a legacy viewport.
        if(windows.empty()||!windows.front().display||windows.front().closing)return {};
        auto* present=windows.front().display;
        float aspect=float(o.extent.width)/o.extent.height*(o.view==2?2.f:1.f);
        int w=int(present->size.width),h=int(present->size.height);
        int rw=std::min(w,int(h*aspect)),rh=std::min(h,int(w/aspect));
        return {(w-rw)/2,(h-rh)/2,rw,rh,o.view};
    }
    // A rejected pinned size is retried only on new configuration or input.
    // The player keeps polling events and admitted background reloads.
    bool begin(SceneRenderer& renderer,uint32_t slot){
        if(windowBlocked)return false;
        try{return renderer.begin(slot);}
        catch(const WindowConfigurationError& e){
            if(windows.empty())throw;
            windowBlocked=true;
            message(std::string("Window output suspended. Resize or reload. ")+e.what());
            return false;
        }
    }
    void poll(uint64_t epoch){
        if(windows.empty())return;
        synchronizeInput(epoch);
        auto release=[&]{releasePending|=controls.hand&&controls.grip;};
        SDL_Event e;
        while(SDL_PollEvent(&e)){
            if(e.type==SDL_EVENT_QUIT){exit=true;continue;}
            const bool notification=e.type>=SDL_EVENT_WINDOW_FIRST&&e.type<=SDL_EVENT_WINDOW_LAST;
            uint32_t id{};
            if(notification)id=e.window.windowID;
            else switch(e.type){
            case SDL_EVENT_KEY_DOWN:case SDL_EVENT_KEY_UP:id=e.key.windowID;break;
            case SDL_EVENT_MOUSE_WHEEL:id=e.wheel.windowID;break;
            case SDL_EVENT_MOUSE_MOTION:id=e.motion.windowID;break;
            default:continue;
            }
            auto w=std::ranges::find(windows,id,&host::InputWindow::id);
            if(w==windows.end()||!w->display||w->closing||(!notification&&!w->input))continue;
            auto* present=w->display;
            switch(e.type){
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                w->closing=true;retiring=true;windowBlocked=false;
                if(!o.xr&&std::ranges::all_of(windows,&host::InputWindow::closing))exit=true;
                [[fallthrough]];
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                if(gripWindow==id){release();controls.grip=false;gripWindow=0;}
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                present->changed(e.window.data1,e.window.data2);windowBlocked=false;break;
            case SDL_EVENT_WINDOW_MINIMIZED:present->changed(0,0);break;
            case SDL_EVENT_WINDOW_MAXIMIZED:case SDL_EVENT_WINDOW_RESTORED:
                present->changed(1,1);windowBlocked=false;break;
            case SDL_EVENT_KEY_DOWN:
                if(e.key.repeat)break;
                switch(e.key.key){
                case SDLK_ESCAPE:exit=true;break;
                case SDLK_SPACE:key(paused?control::Op::Play:control::Op::Pause);break;
                case SDLK_HOME:key(control::Op::Restart);break;
                case SDLK_R:key(control::Op::Reload);break;
                case SDLK_S:key(control::Op::Capture);break;
                case SDLK_V:key(control::Op::View);break;
                case SDLK_F:key(control::Op::Style);break;
                case SDLK_G:handEventNs=e.key.timestamp;controls.grip=true;gripWindow=id;break;
                case SDLK_H:handEventNs=e.key.timestamp;release();controls.hand=!controls.hand;controls.position={-.27f,1.165f,.32f};break;
                case SDLK_C:key(recording?control::Op::StopRecording:control::Op::Record);break;
                case SDLK_0:release();gripWindow=0;controls=Controls{};break;
                default:break;}
                break;
            case SDL_EVENT_KEY_UP:
                if(e.key.key==SDLK_G&&gripWindow==id){
                    handEventNs=e.key.timestamp;release();controls.grip=false;gripWindow=0;
                }
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                if(controls.hand&&(SDL_GetModState()&SDL_KMOD_SHIFT))
                    controls.position.z=std::clamp(controls.position.z-.024f*e.wheel.y,.08f,.72f);
                else controls.zoom=std::clamp(controls.zoom*std::exp(-.087f*e.wheel.y),.27f,3.8f);
                break;
            case SDL_EVENT_MOUSE_MOTION:
                if(e.motion.state&SDL_BUTTON_RMASK){
                    controls.yaw-=.005f*e.motion.xrel;controls.pitch+=.004f*e.motion.yrel;
                }
                if(e.motion.state&SDL_BUTTON_LMASK){
                    handEventNs=e.motion.timestamp;
                    if(!controls.hand){controls.hand=true;controls.position={-.27f,1.165f,.32f};}
                    controls.position.x=std::clamp(controls.position.x+.0013f*e.motion.xrel,-.68f,.60f);
                    controls.position.y=std::clamp(controls.position.y-.0013f*e.motion.yrel,.71f,1.78f);
                }
                break;
            default:break;
            }
        }
    }
};
} // namespace studio
