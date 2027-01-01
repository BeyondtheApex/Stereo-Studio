#include "Records.hpp"
#include <stdexcept>
namespace studio::bridge {
Records::Records(Device& d,const render::Plan& plan,std::string_view port,const runtime::Host& host,
        std::string_view column,std::string_view layout,uint32_t stride,uint32_t pages,std::string_view countPort)
    :table_(d,plan,port,stride,pages,render::Tail::Zero,countPort){
    column_=host.column(column,layout,stride,table_.capacity());
}
std::optional<render::TableView> Records::sample(const runtime::Host& host){
    auto rows=host.records(column_);
    render::Revision revision{rows.version.generation,rows.version.sequence};
    if(auto existing=table_.latest(revision))return existing;
    return table_.write(revision,rows.data);
}
render::Input deviceInput(uint32_t port,gpu::BufferView view,gpu::Producer producer,resources::Version version,
        std::shared_ptr<const void> lease,render::Select select){
    if(!version||version.revision||!lease||!view.handle||!view.bytes||producer.origin!=version.world||
       producer.generation!=version.generation||producer.version!=version.sequence)
        throw std::invalid_argument("Device stream does not match the selected Runtime publication");
    render::Input in{port,view,producer,std::move(lease)};
    in.select=select;
    return in;
}
}
