#include "Words.hpp"
#include "Digest.hpp"
#include "Check.hpp"
#include <bit>
#include <fstream>
namespace studio {
std::filesystem::path moduleFilePath(const std::filesystem::path& path){
#ifdef _WIN32
    auto abs=std::filesystem::absolute(path).lexically_normal().make_preferred();
    const auto& text=abs.native();
    if(text.size()>=248&&!text.starts_with(L"\\\\?\\")&&!text.starts_with(L"\\\\.\\")){
        if(text.starts_with(L"\\\\"))return L"\\\\?\\UNC\\"+text.substr(2);
        return L"\\\\?\\"+text;
    }
#endif
    return path;
}
namespace {
std::vector<uint32_t> verifiedWords(const std::filesystem::path& file,std::string_view expected,
                                    std::string_view name,uint32_t wordCount){
    static_assert(std::endian::native==std::endian::little);
    const auto size=std::filesystem::file_size(file);
    if(wordCount)ensure(size==uint64_t(wordCount)*4,"Invalid word file size for "+std::string(name));
    else ensure(size>=20&&size<64000000&&size%4==0,"Invalid SPIR-V file size");
    std::vector<uint32_t> bytes(size/4);
    std::ifstream in(file,std::ios::binary);
    in.read(reinterpret_cast<char*>(bytes.data()),std::streamsize(size));
    ensure(in.good()&&in.peek()==std::char_traits<char>::eof()&&!in.bad(),wordCount?"Truncated word file":"Truncated SPIR-V file");
    const auto hash=assets::hexDigest(std::as_bytes(std::span(bytes)));
    ensure(hash==expected,(wordCount?"Damaged word file ":"Damaged shader module ")+std::string(name));
    return bytes;
}
}
std::vector<uint32_t> readShader(const std::filesystem::path& file,std::string_view expected,std::string_view name){
    return verifiedWords(moduleFilePath(file),expected,name,0);
}
std::vector<uint32_t> readWordFile(const std::filesystem::path& file,std::string_view expected,
                                   std::string_view name,uint32_t words){
    ensure(words>0&&words<=UINT32_MAX/4,"Invalid word count");
    return verifiedWords(moduleFilePath(file),expected,name,words);
}
}
