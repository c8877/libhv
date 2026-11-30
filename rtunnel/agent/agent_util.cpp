// agent_util 的实现：只放与业务无关的小函数。
#include "agent_util.hpp"

#include <chrono>

uint64_t wallMs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}
