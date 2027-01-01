#include "runtime/Player.hpp"
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {
constexpr studio::PlayerHost host{
#ifdef STUDIO_TEST_SHARED_PRODUCER
    .allowPeer=false
#elif defined(STUDIO_TEST_HIDDEN_WINDOW)
    .visible=false
#endif
};
}

#ifdef _WIN32
int wmain(int argc,wchar_t** arguments){
    std::vector<std::u8string> utf8;
    std::vector<char*> argv;
    for(int i=0;i<argc;++i)utf8.push_back(std::filesystem::path(arguments[i]).u8string());
    for(auto& s:utf8)argv.push_back(reinterpret_cast<char*>(s.data()));
    try{return studio::run(argc,argv.data(),host);}
#else
int main(int argc,char** argv){
    try{return studio::run(argc,argv,host);}
#endif
    catch(const std::exception& e){std::cerr<<"studio failed. "<<e.what()<<std::endl;return 1;}
}
