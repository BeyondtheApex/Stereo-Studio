#include "Inputs.hpp"
#include <algorithm>
#include <limits>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <windows.h>
#include <bcrypt.h>

namespace studio::assets {
namespace {
using Path=std::filesystem::path;
using Bytes=std::vector<std::uint8_t>;
[[noreturn]] void error(const Path& path,DWORD code) {
    throw std::filesystem::filesystem_error("Cannot inspect or read asset",path,
                                          std::error_code(int(code),std::system_category()));
}

class File final {
    HANDLE handle;
    const Path& path;
public:
    File(const Path& name,bool reading):handle(CreateFileW(name.c_str(),reading?GENERIC_READ:FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ|FILE_SHARE_DELETE|(reading?0:FILE_SHARE_WRITE),
            nullptr,OPEN_EXISTING,reading?FILE_FLAG_SEQUENTIAL_SCAN:FILE_ATTRIBUTE_NORMAL,nullptr)),path(name) {
        if(handle==INVALID_HANDLE_VALUE) {
            const auto rc=GetLastError();
            if(reading||(rc!=ERROR_FILE_NOT_FOUND&&rc!=ERROR_PATH_NOT_FOUND))error(path,rc);
        }
    }
    File(const File&)=delete;
    File& operator=(const File&)=delete;
    ~File(){if(handle!=INVALID_HANDLE_VALUE)CloseHandle(handle);}
    explicit operator bool() const {return handle!=INVALID_HANDLE_VALUE;}
    FileState state() const {
        BY_HANDLE_FILE_INFORMATION file{};
        FILE_BASIC_INFO info{};
        if(!GetFileInformationByHandle(handle,&file)||
           !GetFileInformationByHandleEx(handle,FileBasicInfo,&info,sizeof(info)))error(path,GetLastError());
        if(file.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)
            error(path,ERROR_DIRECTORY);
        return {(std::uint64_t(file.nFileSizeHigh)<<32)|file.nFileSizeLow,
                (std::uint64_t(file.nFileIndexHigh)<<32)|file.nFileIndexLow,
                info.LastWriteTime.QuadPart,info.ChangeTime.QuadPart,file.dwVolumeSerialNumber};
    }
    void readExact(std::uint8_t* dst,DWORD n) const {
        DWORD used{};
        if(!ReadFile(handle,dst,n,&used,nullptr))error(path,GetLastError());
        if(used!=n)throw std::runtime_error("Asset changed while reading");
    }
    Bytes bytes(FileState known,std::size_t limit) const {
        if(!known.bytes||known.bytes>limit||known.bytes>std::numeric_limits<DWORD>::max())
            throw std::runtime_error("Character: empty or oversized file");
        Bytes result(std::size_t(known.bytes));
        readExact(result.data(),DWORD(result.size()));
        if(state()!=known)throw std::runtime_error("Asset changed while reading");
        return result;
    }

    // A warm admission only compares bytes. Do not allocate and zero another
    // asset-sized vector just to discard it after computing its digest.
    Digest fingerprint(FileState known) const {
        constexpr DWORD window=256*1024;
        if(known.bytes<=window){
            auto data=bytes(known,window);
            return digest(std::as_bytes(std::span(data)));
        }
        BCRYPT_HASH_HANDLE hash{};
        if(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE,&hash,nullptr,0,nullptr,0,0)!=0)
            throw std::runtime_error("Cannot start asset digest");
        std::unique_ptr<void,decltype(&BCryptDestroyHash)> cleanup(hash,&BCryptDestroyHash);
        auto chunk=std::make_unique_for_overwrite<std::uint8_t[]>(window);
        for(auto remaining=known.bytes;remaining;){
            const DWORD n=DWORD(std::min<std::uint64_t>(remaining,window));
            readExact(chunk.get(),n);
            if(BCryptHashData(hash,chunk.get(),n,0)!=0)
                throw std::runtime_error("Cannot update asset digest");
            remaining-=n;
        }
        if(state()!=known)throw std::runtime_error("Asset changed while reading");
        Digest result;
        if(BCryptFinishHash(hash,result.data(),ULONG(result.size()),0)!=0)
            throw std::runtime_error("Cannot finish asset digest");
        return result;
    }
};
}

std::optional<FileState> inspect(const Path& path) {
    File source(path,false);
    if(!source)return {};
    return source.state();
}

Bytes Inputs::read(const Path& file,std::size_t limit,const Path& logical) {
    File source(file,true);
    auto status=source.state();
    auto bytes=source.bytes(status,limit);
    sources.push_back({logical.empty()?file:logical,status,digest(std::as_bytes(std::span(bytes)))});
    return bytes;
}

bool Inputs::unchanged() const {
    for(const auto& entry:sources)
        if(inspect(entry.path)!=entry.state)return false;
    return true;
}

bool Inputs::matches() const {
    if(sources.empty())return false;
    for(const auto& entry:sources){
        File source(entry.path,true);
        if(source.state()!=entry.state)return false;
        if(source.fingerprint(entry.state)!=entry.content)return false;
    }
    return true;
}
void WatchList::add(const Path& path,std::optional<FileState> version) {
    const auto [it,inserted]=entries.try_emplace(path,Observed{version});
    if(!inserted&&it->second.state!=version)
        throw std::runtime_error("Different versions of one asset during import");
}
void WatchList::add(const Inputs& used) {
    for(const auto& file:used.files()){
        add(file.path,file.state);
        auto& content=entries.at(file.path).content;
        if(content&&*content!=file.content)
            throw std::runtime_error("Mismatched content for one imported asset");
        content=file.content;
    }
}
bool WatchList::poll() {
    bool changed=false;
    for(auto& [path,known]:entries) {
        Observed now;
        try { now.state=inspect(path); }
        catch(const std::filesystem::filesystem_error&) {now.error=true;}
        if(now.state==known.state&&now.error==known.error)continue;
        changed=true;
        known=now; // An observed change invalidates the previously admitted digest.
    }
    return changed;
}
} // namespace studio::assets
