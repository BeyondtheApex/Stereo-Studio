#include "Port.hpp"
#include <windows.h>
#include <array>
#include <chrono>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace studio::control {
namespace {
[[noreturn]] void fail(const char* where){
    throw std::system_error(int(GetLastError()),std::system_category(),where);
}
struct Handle {
    HANDLE value{};
    explicit Handle(HANDLE h):value(h){
        if(!h||h==INVALID_HANDLE_VALUE)fail("Open local control handle");
    }
    ~Handle(){CloseHandle(value);}
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
};

HANDLE localPipe(std::string_view channel){
    if(!validChannel(channel))throw std::invalid_argument("Invalid IPC channel");
    const std::wstring name=LR"(\\.\pipe\stereo-studio.)"+std::wstring(channel.begin(),channel.end());

    // The logon SID excludes other sessions of this account. Grant byte I/O,
    // not GENERIC_WRITE (which also allows creating another pipe instance).
    HANDLE h{};
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&h))fail("Read process token");
    Handle token(h);
    DWORD bytes{};
    GetTokenInformation(token.value,TokenLogonSid,nullptr,0,&bytes);
    if(!bytes||GetLastError()!=ERROR_INSUFFICIENT_BUFFER)fail("Size local logon SID");
    std::vector<std::byte> storage(bytes);
    auto* groups=reinterpret_cast<TOKEN_GROUPS*>(storage.data());
    if(!GetTokenInformation(token.value,TokenLogonSid,groups,bytes,&bytes))fail("Read local logon SID");
    if(groups->GroupCount!=1)throw std::runtime_error("Local control needs a logon SID");
    auto sid=groups->Groups[0].Sid;
    alignas(ACL) std::byte aclBytes[sizeof(ACL)+sizeof(ACCESS_ALLOWED_ACE)+SECURITY_MAX_SID_SIZE];
    auto* acl=reinterpret_cast<ACL*>(aclBytes);
    SECURITY_DESCRIPTOR sd{};
    if(!InitializeAcl(acl,sizeof(aclBytes),ACL_REVISION)||
       !AddAccessAllowedAce(acl,ACL_REVISION,FILE_READ_DATA|FILE_READ_ATTRIBUTES|FILE_WRITE_DATA|SYNCHRONIZE,sid)||
       !InitializeSecurityDescriptor(&sd,SECURITY_DESCRIPTOR_REVISION)||
       !SetSecurityDescriptorDacl(&sd,TRUE,acl,FALSE))fail("Restrict local control");
    SECURITY_ATTRIBUTES access{sizeof(SECURITY_ATTRIBUTES),&sd,FALSE};
    auto pipe=CreateNamedPipeW(name.c_str(),
        PIPE_ACCESS_DUPLEX|FILE_FLAG_FIRST_PIPE_INSTANCE|FILE_FLAG_OVERLAPPED,
        PIPE_REJECT_REMOTE_CLIENTS|PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT,
        1,16384,4096,1000,&access);
    if(pipe==INVALID_HANDLE_VALUE)fail("Create local IPC channel");
    return pipe;
}

enum class Transfer { Done, Timer, Closed };
// Keep the OVERLAPPED, event and caller buffer alive until cancellation
// completes. A subscription tick can leave a read in flight during a write.
class Operation {
    Handle event{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    HANDLE pipe,stop;
    OVERLAPPED io{};
    bool pending=false;
    void reset(){
        io={};
        io.hEvent=event.value;
        ResetEvent(io.hEvent);
    }
    Transfer complete(DWORD timeout){
        HANDLE events[]={stop,event.value};
        auto result=WaitForMultipleObjects(2,events,FALSE,timeout);
        if(result==WAIT_TIMEOUT)return Transfer::Timer;
        if(result!=WAIT_OBJECT_0+1)return Transfer::Closed;
        pending=false;
        return GetOverlappedResult(pipe,&io,&bytes,FALSE)?Transfer::Done:Transfer::Closed;
    }
public:
    DWORD bytes{};
    Operation(HANDLE pipe,HANDLE stop):pipe(pipe),stop(stop){}
    ~Operation(){
        if(pending){
            CancelIoEx(pipe,&io);
            GetOverlappedResult(pipe,&io,&bytes,TRUE);
        }
    }
    bool connect(){
        reset();
        if(ConnectNamedPipe(pipe,&io))return true;
        const auto error=GetLastError();
        if(error==ERROR_PIPE_CONNECTED)return true;
        if(error!=ERROR_IO_PENDING)return false;
        pending=true;
        return complete(INFINITE)==Transfer::Done;
    }
    Transfer read(char* buffer,DWORD size,DWORD timeout){
        if(!pending){
            reset();
            if(ReadFile(pipe,buffer,size,&bytes,&io))return Transfer::Done;
            if(GetLastError()!=ERROR_IO_PENDING)return Transfer::Closed;
            pending=true;
        }
        return complete(timeout);
    }
    bool write(std::string_view message){
        while(!message.empty()){
            reset();
            if(!WriteFile(pipe,message.data(),DWORD(message.size()),&bytes,&io)){
                if(GetLastError()!=ERROR_IO_PENDING)return false;
                pending=true;
                if(complete(2000)!=Transfer::Done)return false;
            }
            if(!bytes)return false;
            message.remove_prefix(bytes);
        }
        return true;
    }
};
struct BatchItem {
    Request request{};
    Reply reply{};
    bool sent=false;
};
} // namespace

struct Port::Transport {
    Port& port;
    Handle pipe;
    Handle stop{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    std::jthread worker;
    Transport(Port& owner,std::string_view channel)
        :port(owner),pipe(localPipe(channel)),worker([this]{serve();}){}
    ~Transport(){
        SetEvent(stop.value);
        worker.join();
    }
    bool stopped(DWORD timeout=0)const{
        return WaitForSingleObject(stop.value,timeout)!=WAIT_TIMEOUT;
    }
    void session(std::uint64_t connection){
        std::array<char,4096> input{};
        std::string pending,output;
        Operation reader(pipe.value,stop.value),writer(pipe.value,stop.value);
        if(!reader.connect())return;
        port.connected.store(connection,std::memory_order_release);
        std::uint32_t lastId=0;
        Time interval{},due{},received{};
        Command subscription{};
        while(!stopped()){
            auto clock=now();
            if(pending.find('\n')==pending.npos){
                if(pending.size()>maxLine)return;
                // Even if subscription deadlines are shorter than a frame,
                // give an already completed request a chance in every batch.
                const auto delay=!interval?INFINITE:clock>=due?0u:DWORD((due-clock+999)/1000);
                auto result=reader.read(input.data(),DWORD(input.size()),delay);
                if(result==Transfer::Closed)return;
                if(result==Transfer::Done){
                    if(!reader.bytes)return;
                    received=now();
                    pending.append(input.data(),reader.bytes);
                }
            }
            // Backpressure stops here. Only one batch may occupy the two
            // rings, including the request for a coalesced telemetry sample.
            std::array<BatchItem,capacity> batch{};
            std::size_t count=0,consumed=0;
            clock=now();
            if(interval&&clock>=due){
                auto& pulse=batch[count++];
                pulse.request={subscription,clock,connection};
                pulse.sent=true;
                due=clock+interval;
            }
            while(count<capacity){
                const auto end=pending.find('\n',consumed);
                if(end==pending.npos)break;
                auto& item=batch[count++];
                auto line=std::string_view(pending).substr(consumed,end-consumed);
                consumed=end+1;
                item.reply.result=Result::Invalid;
                item.reply.clockUs=clock;
                try{
                    auto command=decode(line);
                    if(command.id<=lastId){
                        item.reply.id=command.id;
                        item.reply.result=Result::Duplicate;
                        continue;
                    }
                    lastId=command.id;
                    item.request={command,received,connection};
                    item.sent=true;
                }catch(const std::exception&){ /* malformed wire value, no world access */ }
            }
            pending.erase(0,consumed);
            if(!count)continue;
            for(auto& item:batch)if(item.sent&&!port.requests.try_push(item.request)){
                item.sent=false;
                item.reply.id=item.request.command.id;
                item.reply.result=Result::Busy;
            }
            bool disconnected=false;
            for(std::size_t i=0;i<count;++i){
                auto& item=batch[i];
                if(!item.sent)continue;
                while(!port.answers.try_pop(item.reply)){
                    if(stopped(2))return;
                    if(!disconnected&&!PeekNamedPipe(pipe.value,nullptr,0,nullptr,nullptr,nullptr)){
                        port.connected.store(0,std::memory_order_release);
                        disconnected=true;
                    }
                }
                // A port belongs to one epoch. Deliver its terminal sample
                // once and stop. A later world may reuse its numeric slot.
                if(!item.request.command.id&&item.request.command.port&&
                   (item.reply.result==Result::Stale||item.reply.result==Result::Disabled))interval=0;
                if(item.reply.result!=Result::Applied)continue;
                const auto& command=item.request.command;
                if(command.op==Op::Unsubscribe)interval=0;
                if(command.op==Op::Subscribe){
                    subscription={};
                    if(command.port){
                        subscription.port=command.port;subscription.row=command.row;subscription.slot=command.slot;
                        subscription.epoch=command.epoch;
                    }
                    interval=Time(*command.intervalMs)*1000;
                    due=now()+interval;
                }
            }
            if(disconnected)return;
            output.clear();
            for(std::size_t i=0;i<count;++i)output+=encode(batch[i].reply);
            if(!writer.write(output))return;
        }
    }
    void serve()noexcept{
        for(std::uint64_t id=1;!stopped();++id){
            try{session(id);}
            catch(const std::exception&){
                // Fatal local transport errors retire this endpoint only.
                port.connected.store(0,std::memory_order_release);
                DisconnectNamedPipe(pipe.value);
                return;
            }
            port.connected.store(0,std::memory_order_release);
            DisconnectNamedPipe(pipe.value);
        }
    }
};
Port::Port(std::string_view channel):transport(std::make_unique<Transport>(*this,channel)){}
Port::~Port()=default;
} // namespace studio::control
