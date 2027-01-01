#pragma once
#include "host/Window.hpp"
#include <SDL3/SDL.h>
#include <array>
#include <cstring>

// The window stays hidden. Keep this fixture alive until all presentations,
// the Vulkan device and its surface have been released. SDL video is shared.
namespace studio::gpu::test {
struct Window {
    SDL_Window* window{};
    explicit Window(int width=320,int height=180){
        if(!SDL_InitSubSystem(SDL_INIT_VIDEO))throw std::runtime_error(SDL_GetError());
        window=SDL_CreateWindow("Studio output regression",width,height,
                                SDL_WINDOW_VULKAN|SDL_WINDOW_RESIZABLE|SDL_WINDOW_HIDDEN);
        if(!window){
            std::runtime_error error(SDL_GetError());
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            throw error;
        }
    }
    Window(const Window&)=delete;
    ~Window(){SDL_DestroyWindow(window);SDL_QuitSubSystem(SDL_INIT_VIDEO);}
    VkExtent2D resize(int width,int height){
        if(!SDL_SetWindowSize(window,width,height)||!SDL_SyncWindow(window))
            throw std::runtime_error(SDL_GetError());
        SDL_PumpEvents();
        int w{},h{};
        if(!SDL_GetWindowSizeInPixels(window,&w,&h))throw std::runtime_error(SDL_GetError());
        ensure(w>0&&h>0&&(SDL_GetWindowFlags(window)&SDL_WINDOW_HIDDEN),"SDL resize did not preserve hidden output");
        return {uint32_t(w),uint32_t(h)};
    }
};

inline void pixels(VkFormat format,VkExtent2D extent,std::array<Buffer,3>& downloads,bool alternate){
    for(auto& b:downloads)b.invalidate();
    auto* pair=static_cast<const uint8_t*>(downloads[0].mapped);
    auto* camera=static_cast<const uint8_t*>(downloads[1].mapped);
    auto* actual=static_cast<const uint8_t*>(downloads[2].mapped);
    size_t bytes=size_t(extent.width)*extent.height*4;
    ensure(std::memcmp(pair,camera,bytes)&&std::memcmp(pair,pair+bytes,bytes),"Indistinguishable window sources");
    auto* expected=alternate?camera:pair;
    const bool bgra=format==VK_FORMAT_B8G8R8A8_UNORM||format==VK_FORMAT_B8G8R8A8_SRGB;
    for(size_t i=0;i<bytes;i+=4)
        ensure(actual[i+(bgra?2:0)]==expected[i]&&actual[i+1]==expected[i+1]&&
               actual[i+(bgra?0:2)]==expected[i+2]&&actual[i+3]==expected[i+3],
               "Window pixels differ from the TS binding");
}
}
