// agent 进程内的小工具：单调时钟、线程命名、CPU 采样、命令抓取与写文件。跨文件使用，声明放这里。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct AgentApp;

// 墙钟毫秒（上报时间戳用）；与单调时钟分开，设备校时会跳变
uint64_t wallMs();
uint64_t agentMonotonicMs();
void agentThreadName(const char* name);
void agentSampleCpu(AgentApp* app);

// 跑一条 shell 命令抓 stdout，最多 cap 字节（多出的读完丢弃但不追加，避免子进程写满管道阻塞）。
// 超时/权限控制由命令自身（timeout / 路径）负责，调用方只拿输出。
std::string agentRunCmd(const std::string& cmd, size_t cap = 1 << 20);
// 覆盖写文本文件；返回是否完整写入。
bool agentWriteFile(const std::string& path, const std::string& data);
// 按分隔符切分并丢弃空段（allow_tty 用逗号、allow_exec 用分号，JSON 上报与判断共用）。
std::vector<std::string> agentSplitList(const std::string& s, char sep);
