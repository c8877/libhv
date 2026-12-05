#pragma once
// A 侧本地控制台：只监听回环地址（或显式配令牌的非回环地址），
// 页面本身内嵌在 rtunnel-client 里，不依赖外部文件。
//
// 用法：rtunnel-client ... --web 127.0.0.1:8081 [--web-token TOKEN]

#include <string>

class ClientApp;

int  clientWebStart(ClientApp* app, const std::string& listen, const std::string& token,
                    std::string& err);
void clientWebStop();
