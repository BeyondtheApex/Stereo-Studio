#pragma once
#include <cstdlib>
#include <new>

// Opt-in current-thread counters. Include once per test executable.
namespace {
thread_local size_t* allocations{};
}
void* operator new(size_t n){
    if(allocations)++*allocations;
    if(auto* p=std::malloc(n?n:1))return p;
    throw std::bad_alloc();
}
void operator delete(void* p)noexcept{std::free(p);}
void operator delete(void* p,size_t)noexcept{std::free(p);}
void* operator new[](size_t n){return ::operator new(n);}
void operator delete[](void* p)noexcept{std::free(p);}
void operator delete[](void* p,size_t)noexcept{std::free(p);}
#if defined(_MSC_VER)
void* operator new(size_t n,std::align_val_t a){
    if(allocations)++*allocations;
    if(auto* p=_aligned_malloc(n?n:1,size_t(a)))return p;
    throw std::bad_alloc();
}
void operator delete(void* p,std::align_val_t)noexcept{_aligned_free(p);}
void operator delete(void* p,size_t,std::align_val_t)noexcept{_aligned_free(p);}
void* operator new[](size_t n,std::align_val_t a){return ::operator new(n,a);}
void operator delete[](void* p,std::align_val_t)noexcept{_aligned_free(p);}
void operator delete[](void* p,size_t,std::align_val_t)noexcept{_aligned_free(p);}
#endif
