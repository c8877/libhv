// 流写作辅助：本机多路复用时把 shell/串口的输出同时抄给监看端。
#pragma once

#include "agent_app.hpp"

#include <cstddef>

void teeToMonitors(AgentApp* app, LocalStream* s, const char* p, size_t n);
