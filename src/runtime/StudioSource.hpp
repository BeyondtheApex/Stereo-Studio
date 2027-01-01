#pragma once
// Cold admission and preservation of the exact author document. No frame
// subsystem or graph compiler depends on an encoded JSON representation.
#include "Program.hpp"
#include "core/Document.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include "core/Check.hpp"
#include <fstream>

namespace studio {
class StudioSource {
    nlohmann::json document;
    static bool graphSection(std::string_view key){
        // Feature stamps are checked before comparison. Moving between a
        // preset and an explicit transform may alter the contract marker.
        return key=="outputs"||key=="compute"||key=="presentation"||key=="views"||key=="contract";
    }
public:
    StudioSource()=default;
    explicit StudioSource(nlohmann::json&& input):document(std::move(input)){}
    wire::StudioDocument read()const{
        auto input=document.get<wire::StudioDocument>();
        const auto& version=input.contract;
        if(input.presentation)ensure(version&&version->presentation,"Missing presentation contract");
        else ensure(!version||!version->presentation,"Unexpected presentation contract");
        if(input.runtime)ensure(version&&version->startup,"Missing startup contract");
        else ensure(!version||!version->startup,"Presentation startup contract mismatch");
        if(input.views||!input.outputs)
            ensure(input.views&&(*input.views)[0]=="left"&&(*input.views)[1]=="right",
                   "Expected an ordered stereo view group");
        return input;
    }
    bool sameStage(const StudioSource& next)const{
        const auto a=document.find("world"),b=next.document.find("world");
        if(a==document.end())return b==next.document.end();
        return b!=next.document.end()&&*a==*b;
    }
    bool sameRuntime(const StudioSource& next)const{
        size_t remaining=0;
        for(const auto& [key,value]:next.document.items())remaining+=!graphSection(key);
        for(const auto& [key,value]:document.items()){
            if(graphSection(key))continue;
            const auto item=next.document.find(key);
            if(item==next.document.end()||*item!=value)return false;
            --remaining;
        }
        return !remaining;
    }
    bool operator==(const StudioSource&)const=default;
    // Explicit editing boundary. Export always returns a detached copy.
    static nlohmann::json exportDocument(const Program& program){
        return program.source().document;
    }
    static nlohmann::json readDocument(const fs::path& file){
        return core::Document::read(file,Program::maxSourceBytes).take();
    }
    static Program compile(const fs::path& file,nlohmann::json document){
        return Program::compile(file,StudioSource(std::move(document)));
    }
    void save(const std::filesystem::path& file)const{
        std::ofstream output(file,std::ios::binary);
        output<<document.dump(2)<<'\n';
        output.close();
        ensure(output.good(),"Writing program failed");
    }
};
}
