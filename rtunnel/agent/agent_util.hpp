// agent 进程内的小工具：单调时钟、线程命名、CPU 采样。跨文件使用，声明放这里。
#pragma once

#include <cstdint>

struct AgentApp;

uint64_t agentMonotonicMs();
void agentThreadName(const char* name);
void agentSampleCpu(AgentApp* app);
