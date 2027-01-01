#pragma once
#include "contracts/generated/Outputs.hpp"
#include <chrono>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace studio::control {
using Command=wire::RuntimeCommand;
using Reply=wire::RuntimeReply;
using Status=wire::RuntimeStatus;
using Op=wire::RuntimeOp;
using Result=wire::RuntimeResult;
using Time=std::int64_t;
inline Time now()noexcept{
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

inline constexpr std::size_t maxLine=1024;
inline constexpr std::size_t capacity=8;
struct Request {
    Command command;
    Time receivedUs{};
    std::uint64_t connection{};
};
static_assert(std::is_trivially_copyable_v<Request> && std::is_trivially_copyable_v<Reply>);

inline bool validChannel(std::string_view name)noexcept{
    return !name.empty()&&name.size()<=64&&name.find_first_not_of(
        "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_")==name.npos;
}
bool validArguments(const Command&)noexcept;
Command decode(std::string_view);
std::string encode(const Reply&);
} // namespace studio::control
