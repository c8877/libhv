#pragma once
// rtunnel-client client-plugin：操作本机客户端插件（统一插件运行时 kind=client）。
// list/call/doc/生命周期动作直接作用于本机插件目录；install 从管理面仓库下载
// tar.gz 安装包后按统一包校验写入本机插件目录。

int clientPluginHostMain(int argc, char** argv);
