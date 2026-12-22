# netprobe（relay）

从relay 进程发起只读网络探测，不修改任何配置，不需要 root。

## 操作

- `tcp_connect`（host、port、timeout_ms）：做一次 TCP 连接并返回耗时。
- `http_get`（url、timeout_ms、max_bytes）：发送 HTTP/1.1 GET，返回状态码与响应体摘要（仅支持 `http://`）。
- `about`：返回插件与宿主版本信息。

## 权限

只读操作，需要 `plugin.read`；所有操作都不写审计。
