#include "runtime/Player.hpp"
#include <cstdlib>
#include <iostream>
#include <vector>

#if defined(STUDIO_SOLVER_MODULE) || defined(STUDIO_SOLVER_BUILTIN)
int contactProbe(int,char**,studio::PlayerHost,const std::filesystem::path&);
#endif

// The driver uses the same admission, host ports and player as the desktop.
int wmain(int argc,wchar_t** arguments){
    std::vector<std::filesystem::path> paths;
    std::vector<std::u8string> utf8;
    std::vector<char*> argv;
    try{
        for(auto variable:{L"STUDIO_TEST_INPUT",L"STUDIO_TEST_OBSERVER"})
            if(auto p=_wgetenv(variable);p&&*p)paths.emplace_back(p);
        for(int i=0;i<argc;++i)utf8.push_back(std::filesystem::path(arguments[i]).u8string());
        for(auto& s:utf8)argv.push_back(reinterpret_cast<char*>(s.data()));
        studio::PlayerHost host{.visible=false,.modules=paths};
#if defined(STUDIO_SOLVER_MODULE) || defined(STUDIO_SOLVER_BUILTIN)
        if(auto file=_wgetenv(L"STUDIO_TEST_CONTACT_TRACE");file&&*file)
            return contactProbe(argc,argv.data(),host,file);
#endif
        if(auto flag=_wgetenv(L"STUDIO_TEST_CHECK_ONLY");flag&&*flag){
            studio::checkLaunch(argc,argv.data(),host);
            return 0;
        }
        return studio::run(argc,argv.data(),host);
    }catch(const std::exception& e){std::cerr<<"Native host failed. "<<e.what()<<std::endl;return 1;}
}
