// agent 进程内的小工具：单调时钟、线程命名、CPU 采样。跨文件使用，声明放这里。
#pragma once

#include <cstdint>

struct AgentApp;

// 墙钟毫秒（上报时间戳用）；与单调时钟分开，设备校时会跳变
uint64_t wallMs();
uint64_t agentMonotonicMs();
void agentThreadName(const char* name);
void agentSampleCpu(AgentApp* app);
