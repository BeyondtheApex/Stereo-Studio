#include "Package.hpp"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace studio::render::modules::detail {
namespace {
// Check the actual PE import closure before executing *any* code. Otherwise
// Windows can satisfy a missing or undeclared helper from a previous install
// that has not yet retired. The same rules are applied when freezing the graph.
using Name=std::string_view;
bool platform(Name name){
    constexpr Name system[]{
        "advapi32.dll","bcrypt.dll","comdlg32.dll","crypt32.dll","d3d12.dll","dxgi.dll","gdi32.dll","imm32.dll","kernel32.dll",
        "ntdll.dll","ole32.dll","oleaut32.dll","rpcrt4.dll","setupapi.dll","shell32.dll","shlwapi.dll",
        "user32.dll","version.dll","winmm.dll","ws2_32.dll","vulkan-1.dll","concrt140.dll","msvcp140.dll",
        "msvcp140_1.dll","msvcp140_2.dll","msvcp140_codecvt_ids.dll","msvcp140_atomic_wait.dll",
        "vcruntime140.dll","vcruntime140_1.dll","vcruntime140_threads.dll"};
    return name.starts_with("api-ms-win-")||std::ranges::find(system,name)!=std::end(system);
}
std::string folded(Name input){
    std::string word(input);
    for(char& c:word)if(c>='A'&&c<='Z')c=char(c-'A'+'a');
    return word;
}
struct Imports {
    Name bytes;
    std::vector<IMAGE_SECTION_HEADER> sections;
    std::vector<size_t> immediate;

    static void require(bool value){
        if(!value)throw std::invalid_argument("Invalid x64 DLL import table");
    }
    template<class T>T read(size_t offset)const{
        require(offset<=bytes.size()&&sizeof(T)<=bytes.size()-offset);
        T result;
        std::memcpy(&result,bytes.data()+offset,sizeof(T));
        return result;
    }
    Name span(DWORD rva)const{
        for(const auto& part:sections){
            if(rva<part.VirtualAddress||rva-part.VirtualAddress>=part.SizeOfRawData)continue;
            const size_t at=rva-part.VirtualAddress;
            require(part.PointerToRawData<=bytes.size()&&part.SizeOfRawData<=bytes.size()-part.PointerToRawData);
            return bytes.substr(part.PointerToRawData+at,part.SizeOfRawData-at);
        }
        throw std::invalid_argument("Invalid x64 DLL import address");
    }
    void table(const IMAGE_DATA_DIRECTORY& dir,bool delay,const Metadata& meta){
        if(!dir.VirtualAddress)return;
        const auto descriptors=span(dir.VirtualAddress);
        const size_t stride=delay?32:20;
        require(dir.Size<=descriptors.size()&&dir.Size<=1u<<20);
        for(size_t pos=0;pos+stride<=dir.Size;pos+=stride){
            const auto offset=size_t(descriptors.data()-bytes.data())+pos;
            const auto address=read<DWORD>(offset+(delay?4:12));
            if(!address)return;
            if(delay)require(read<DWORD>(offset)==1);
            const auto name=span(address);
            const auto n=name.substr(0,256).find('\0');
            require(n>4&&n!=name.npos);
            const auto dll=folded(name.substr(0,n));
            require(dll.ends_with(".dll")&&dll.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-")==dll.npos);
            if(platform(dll))continue;
            const auto listed=[&](const auto& dep){return folded(dep.file)==dll;};
            const auto match=std::ranges::find_if(meta.dependencies,listed);
            if(match==meta.dependencies.end())throw std::invalid_argument("undeclared DLL dependency "+dll);
            if(!delay)immediate.push_back(size_t(match-meta.dependencies.begin()));
        }
        throw std::invalid_argument("Unterminated DLL import table");
    }
    void check(const Metadata& meta){
        const auto dos=read<IMAGE_DOS_HEADER>(0);
        require(dos.e_magic==IMAGE_DOS_SIGNATURE&&dos.e_lfanew>0);
        const size_t nt=dos.e_lfanew;
        const auto image=read<IMAGE_NT_HEADERS64>(nt);
        const auto& file=image.FileHeader;
        const auto& opt=image.OptionalHeader;
        require(image.Signature==IMAGE_NT_SIGNATURE&&file.Machine==IMAGE_FILE_MACHINE_AMD64&&
                (file.Characteristics&IMAGE_FILE_DLL)&&file.NumberOfSections&&file.NumberOfSections<=96&&
                file.SizeOfOptionalHeader>=sizeof(opt)&&opt.Magic==IMAGE_NT_OPTIONAL_HDR64_MAGIC);
        const auto section=nt+offsetof(IMAGE_NT_HEADERS64,OptionalHeader)+file.SizeOfOptionalHeader;
        for(size_t i=0;i<file.NumberOfSections;++i)
            sections.push_back(read<IMAGE_SECTION_HEADER>(section+i*sizeof(IMAGE_SECTION_HEADER)));
        if(opt.NumberOfRvaAndSizes>IMAGE_DIRECTORY_ENTRY_IMPORT)
            table(opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT],false,meta);
        if(opt.NumberOfRvaAndSizes>IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT)
            table(opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT],true,meta);
    }
};
} // namespace

std::vector<size_t> checkImports(std::string_view bytes,const Metadata& meta){
    Imports imports{bytes,{},{}};
    imports.check(meta);
    return std::move(imports.immediate);
}
} // namespace studio::render::modules::detail
