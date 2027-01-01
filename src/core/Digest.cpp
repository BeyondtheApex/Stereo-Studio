#include "Digest.hpp"
#include <limits>
#include <stdexcept>
#include <windows.h>
#include <bcrypt.h>
namespace studio::assets {
Digest digest(std::span<const std::byte> bytes) {
    Digest result;
    if(bytes.size()>std::numeric_limits<ULONG>::max())throw std::length_error("Asset digest input too large");
    // CNG declares a non-const PUCHAR for its read-only input.
    auto* data=reinterpret_cast<PUCHAR>(const_cast<std::byte*>(bytes.data()));
    if(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,data,ULONG(bytes.size()),result.data(),ULONG(result.size()))!=0)
        throw std::runtime_error("Cannot check asset digest");
    return result;
}
std::string hexDigest(std::span<const std::byte> data){
    constexpr char hex[]="0123456789abcdef";
    std::string result;
    result.reserve(64);
    for(auto b:digest(data)){result+=hex[b>>4];result+=hex[b&15];}
    return result;
}
}
