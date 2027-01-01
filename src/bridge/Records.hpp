#pragma once
#include "renderer/Table.hpp"
#include "runtime/Host.hpp"

namespace studio::bridge {
// Resolved once per source. Runtime handles include the world epoch and
// cannot silently reconnect to a replacement with a recycled row number.
class Records {
    runtime::Column column_;
    render::Table table_;
public:
    Records(Device&,const render::Plan&,std::string_view port,const runtime::Host&,std::string_view column,
            std::string_view layout,uint32_t stride,uint32_t pages=3,std::string_view countPort={});
    runtime::Column column()const{return column_;}
    void reserve(uint32_t pages){table_.reserve(pages);}
    std::optional<render::TableView> sample(const runtime::Host&);
    render::TransferCost costs()const{return table_.costs();}
};
// A device stream bypasses the host table entirely. The selected version
// and physical range must travel together, including their native lease.
render::Input deviceInput(uint32_t port,gpu::BufferView,gpu::Producer,
                          resources::Version,std::shared_ptr<const void>,
                          render::Select=render::Select::Completed);
}
