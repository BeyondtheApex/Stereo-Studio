#include "runtime/StudioSource.hpp"
#include "Reflection.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include <entt/meta/factory.hpp>
#include <entt/meta/resolve.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <set>
#include <utility>

namespace {
using namespace studio;
using test::Write;
using Json=nlohmann::json;
using Time=std::chrono::steady_clock;
using contract::properties;

void require(bool good,const char* message) {
    if(!good)throw std::runtime_error(message);
}

// The same generated field operation is used in all three paths. Reflection
// receives compile-time-specialized setters, with no second switch at runtime.
template<std::size_t I> void setter(Evaluation& state,glm::vec4 value) {
    (void)contract::assign(properties[I].slot,state,value);
}
template<std::size_t I> glm::vec4 getter(const Evaluation& state) {
    return contract::read(properties[I].slot,state).value_or(glm::vec4(0.f));
}
template<std::size_t... I> void registerFields(entt::meta_ctx& context,std::index_sequence<I...>) {
    entt::meta_factory<Evaluation> factory{context};
    (factory.data<&setter<I>,&getter<I>>(entt::id_type(properties[I].id)),...);
}
struct Batch {
    std::vector<Write> writes;
    std::vector<Evaluation> output;
    std::set<contract::PropertyId> fields;
    std::size_t performers{};
    explicit Batch(const fs::path& source) {
        auto program=Program::read(source);
        const auto ir=StudioSource::exportDocument(program);
        std::vector<Program> roles;
        std::vector<std::vector<const contract::Property*>> order;
        auto tracks=[&](const Json& record) {
            std::set<contract::PropertyId> unique;
            auto& sequence=order.emplace_back();
            for(const auto& track:record.at("tracks")) {
                const auto* field=contract::find(track.at("target").get_ref<const std::string&>());
                require(field&&unique.insert(field->id).second,"Missing or duplicated property");
                fields.insert(field->id);
                sequence.push_back(field);
            }
        };
        tracks(ir);
        if(ir.contains("cast"))for(const auto& role:ir.at("cast").at("roles")) {
            tracks(role);
            roles.push_back(Program::role(role.at("tracks").get<std::vector<wire::PropertyTrackInput>>(),role.at("duration").get<double>()));
        }
        performers=order.size();
        require(fields.size()>1,"Use a multi-track workload");
        // Resolve real track values outside the timed loop. One output row
        // per actor and time prevents later samples overwriting earlier ones.
        Evaluation sample;
        program.init(sample);
        constexpr int samples=128;
        for(int i=0;i<samples;++i) {
            const float normalized=float(i)/(samples-1);
            for(std::size_t who=0;who<performers;++who) {
                if(!who)program.evaluate(normalized*program.duration(),sample);
                else roles[who-1].sampleRole(normalized*roles[who-1].duration(),sample);
                const auto row=std::uint32_t(output.size());
                output.emplace_back();
                for(auto* field:order[who]) {
                    auto value=contract::read(field->slot,sample);
                    require(value.has_value(),"Unbound track");
                    writes.push_back({row,field->slot,field->id,*value});
                }
            }
        }
    }
};

enum class Path { Direct, Prepared, Lookup };
template<Path Mode> double measure(Batch& batch,const entt::meta_type& reflected,
                                    std::span<const entt::meta_data> cache) {
    std::fill(batch.output.begin(),batch.output.end(),Evaluation{});
    std::size_t count{};
    const auto start=Time::now();
    for(const auto& op:batch.writes) {
        auto& state=batch.output[op.row];
        if constexpr(Mode==Path::Direct)
            count+=contract::assign(op.slot,state,op.value);
        if constexpr(Mode==Path::Prepared)
            count+=cache[std::size_t(op.slot)].set(state,op.value);
        if constexpr(Mode==Path::Lookup)
            count+=reflected.data(entt::id_type(op.id),false).set(state,op.value);
    }
    const auto end=Time::now();
    require(count==batch.writes.size(),"Failed field assignment");
    return std::chrono::duration<double,std::nano>(end-start).count()/double(count);
}
void profile(const fs::path& source,int repeats) {
    Batch batch(source);
    entt::meta_ctx context;
    registerFields(context,std::make_index_sequence<properties.size()>{});
    auto reflected=entt::resolve<Evaluation>(context);
    std::vector<entt::meta_data> cache;
    for(auto& field:properties) {
        auto member=reflected.data(entt::id_type(field.id),false);
        require(member&&member.set_arity()==1&&std::size_t(field.slot)==cache.size(),"Mismatched contract");
        cache.push_back(member);
    }
    // Reference outside the timing window. Every output contributes to a
    // digest after every timed iteration and must match this reference.
    for(const auto& op:batch.writes)require(contract::assign(op.slot,batch.output[op.row],op.value),"Bad slot");
    const auto expected=test::observe(batch.output,batch.writes);
    std::array<const Write*,properties.size()> earliest{};
    bool detected=false;
    for(const auto& op:batch.writes) {
        const auto index=std::size_t(op.slot);
        if(!earliest[index])earliest[index]=&op;
        if(earliest[index]->value==op.value)continue;
        require(contract::assign(op.slot,batch.output[op.row],earliest[index]->value),"Mutation rejected");
        detected=test::observe(batch.output,batch.writes)!=expected;
        require(contract::assign(op.slot,batch.output[op.row],op.value),"Failed to restore a checked write");
        if(detected)break;
    }
    require(detected&&test::observe(batch.output,batch.writes)==expected,"Insensitive observation");
    Json result={{"mutation_detected",detected},{"input",source.filename().string()},{"repeats",repeats},{"actors",batch.performers},
                 {"hash",expected},{"distinct",batch.fields.size()},{"writes",batch.writes.size()},
                 {"rows",batch.output.size()},{"registered",cache.size()},{"row_bytes",sizeof(Evaluation)}};
    const char* names[]={"direct","prepared","lookup"};
    std::array<int,3> order{0,1,2};
    for(int i=-6;i<repeats;++i) {
        for(int mode:order) {
            double ns=mode==0?measure<Path::Direct>(batch,reflected,cache):
                      mode==1?measure<Path::Prepared>(batch,reflected,cache):
                              measure<Path::Lookup>(batch,reflected,cache);
            require(test::observe(batch.output,batch.writes)==expected,"Unequal reflected writes");
            if(i>=0)result[names[mode]].push_back(ns);
        }
        (void)std::next_permutation(order.begin(),order.end());
    }
    std::cout<<result.dump()<<'\n';
}
}
int main(int argc,char** argv)try {
    if(argc!=3)throw std::invalid_argument("studio_entities_meta INPUT.IR.JSON REPEATS");
    auto count=std::stoi(argv[2]);
    require(count>0&&count<=4096&&count%6==0,"Use complete sets of six permutations");
    profile(fs::absolute(argv[1]),count);
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
