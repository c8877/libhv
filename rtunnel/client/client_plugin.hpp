#pragma once

// rtunnel-client plugin <sub>：relay 插件仓库（列表/下载/发布/入库/批量部署）的 HTTP(S) 客户端。
// 与 repo 子命令一样只依赖 libhv HttpClient，不建立隧道；鉴权用 atk- 管理令牌。
int clientPluginMain(int argc, char** argv);
