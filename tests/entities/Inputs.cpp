#include "assets/Inputs.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
namespace fs=std::filesystem;
using namespace studio::assets;
using Bytes=std::vector<std::uint8_t>;

struct Fixture {
    fs::path folder=fs::temp_directory_path()/
        ("studio-inputs-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path file=folder/"source.bin",other=folder/"other.bin";
    Fixture(){
        if(!fs::create_directory(folder))throw std::runtime_error("Cannot create input fixture");
    }
    ~Fixture(){
        std::error_code ec;
        fs::remove(file,ec);
        fs::remove(other,ec);
        fs::remove(folder,ec);
    }
};

void check(bool ok,const char* error){
    if(!ok)throw std::runtime_error(error);
}

void write(const fs::path& path,const Bytes& data){
    std::ofstream f(path,std::ios::binary);
    f.exceptions(std::ios::badbit|std::ios::failbit);
    f.write(reinterpret_cast<const char*>(data.data()),std::streamsize(data.size()));
    f.close();
}

template<class Fn> void rejects(Fn fn){
    try{fn();}
    catch(const std::runtime_error&){return;}
    throw std::runtime_error("Invalid input admitted");
}
}

int main()try{
    Fixture fixture;
    WatchList monitor;
    monitor.add(fixture.file,{});
    check(!monitor.poll(),"Unchanged absent source");
    Inputs empty;
    check(!empty.matches(),"Empty catalog hit");
    write(fixture.file,{});
    rejects([&]{empty.read(fixture.file,128);});
    check(empty.files().empty()&&monitor.poll()&&!monitor.poll(),"Invalid empty file in manifest");
    constexpr auto block=256u*1024;
    for(auto size:{1u,block-1,block,block+1,2*block,5*block+73}){
        Bytes bytes(size);
        for(unsigned i=0;i<size;++i)bytes[i]=std::uint8_t((i*37+(i>>13)*23)>>3);
        write(fixture.file,bytes);
        const auto timestamp=fs::last_write_time(fixture.file);
        Inputs original;
        rejects([&]{original.read(fixture.file,size-1);});
        check(original.files().empty(),"Failed source recorded");
        check(original.read(fixture.file,size)==bytes&&original.files().size()==1,"Incorrect read");
        check(original.unchanged()&&original.matches(),"Digest disagrees with imported bytes");
        WatchList versions;
        versions.add(original);
        versions.add(original);
        check(versions.size()==1&&!versions.poll(),"Duplicate source");
        WatchList metadata,second;
        metadata.add(fixture.file,original.files().front().state);
        second.add(original);
        check(versions==second&&versions!=metadata,"Dependency identity must include admitted content");
        bytes.back()^=0x80;
        write(fixture.other,bytes);
        fs::last_write_time(fixture.other,timestamp);
        fs::rename(fixture.other,fixture.file);
        check(fs::last_write_time(fixture.file)==timestamp&&fs::file_size(fixture.file)==size,
              "Different timestamp or length");
        check(!original.matches()&&!original.unchanged(),"Stale file identity");
        Inputs changed;
        check(changed.read(fixture.file,size)==bytes&&changed.matches()&&
              changed.files().front().content!=original.files().front().content,"Changed tail ignored");
        rejects([&]{versions.add(changed);});
        check(versions.poll()&&!versions.poll(),"Replacement notification missed or repeated");
        WatchList fresh;
        fresh.add(changed);
        check(fresh!=versions,"Observation alone admitted a replacement");
        versions.add(changed);
        check(fresh==versions&&versions!=second,"Failed to publish a new dependency set");
        fs::remove(fixture.file);
        check(versions.poll()&&!versions.poll()&&!changed.unchanged(),"Lost deletion notification");
        rejects([&]{changed.matches();});
    }
    std::cout<<"asset admission, exact limits, changed tail, observation and deletion PASS\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
