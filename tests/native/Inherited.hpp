#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstring>

// This test pipe has one reader. Never enter a blocking read until an entire
// slot has arrived, even if the producer has transferred only a prefix.
inline uint32_t inheritedSlot(uint32_t index,StudioSharedBufferInfo* info,void* handles[3]){
    // The broker sends only the typed allocation record and inherited
    // references. No renderer state, pixel or record bytes pass this way.
    const HANDLE pipe=GetStdHandle(STD_INPUT_HANDLE);
    DWORD bytes{};
    if(!PeekNamedPipe(pipe,nullptr,0,nullptr,&bytes,nullptr))return STUDIO_SHARED_FAILED;
    if(bytes<sizeof(index)+sizeof(*info)+3*sizeof(void*))return STUDIO_SHARED_PENDING;
    auto read=[&](void* dst,DWORD bytes){
        auto* p=static_cast<unsigned char*>(dst);
        while(bytes){
            DWORD done{};
            if(!ReadFile(pipe,p,bytes,&done,nullptr)||!done)return false;
            bytes-=done;p+=done;
        }
        return true;
    };
    uint32_t key{};
    return read(&key,sizeof(key))&&key==index&&read(info,sizeof(*info))&&read(handles,3*sizeof(void*));
}
