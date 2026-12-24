# 编程 Agent

在设备上安装、更新、配置并执行编程 CLI（codebuddy-code / kimi / deepseek-harness），把输出解析成纯文本回复，供管理台 AI 助手、表单辅助与插件 IDE 使用。

## 能力

- **默认预设**：`codebuddy`（codebuddy-code）、`kimi`（kimi-code）、`deepseek`（deepseek-harness / dsh）、`custom`。
- **安装/更新**：`install` / `update` 通过 `npm --prefix <插件数据目录>/agents/<agent>` 安装到托管目录（无需 root），
  或执行管理员在配置里写的 `install_command`（支持 `{prefix}`/`{version}`/`{package}` 占位）；
  安装后自动定位可执行文件、执行 `--version` 并回写 command 与安装信息。
- **可配置**：命令、参数模板（`{prompt}`/`{model}` 占位）、模型参数、默认模型、环境变量（含 PATH/HOME/API Key）、
  工作目录、超时、npm 包/可执行文件名/安装命令。
- **探测**：`probe` 展示每个 Agent 的可用性、解析路径、探测版本、已安装版本、托管状态与安装包。
- **执行**：`run` 用 fork+exec 启动独立进程组，并发读 stdout/stderr，超时杀进程组，输出按 UTF-8 截断。

## 限制

- 运行用户是 `rtunnel`（agent 账号）；托管安装落在插件数据目录下，不需要 root。
- `run` 提示词上限 256KB；单次输出默认上限 65536 字节（可在配置里调小）。
- 配置存于插件数据目录 `config.json`（0600，schema=2），env 值不回显，只返回键名。

## op

| op | 写 | 说明 |
|---|---|---|
| `about` | 否 | 使用说明与配置路径 |
| `probe` | 否 | 探测各 Agent 可用性、版本与托管状态 |
| `config_get` | 否 | 当前配置总览（env 只显示键名） |
| `config_set` | 是 | 修改配置、env、超时、默认 Agent、npm 包/安装命令 |
| `install` | 是 | `{agent, version?}` 安装到托管目录并写回命令 |
| `update` | 是 | `{agent, version?}` 更新托管目录中的命令 |
| `run` | 是 | `{prompt, agent?, model?, timeout_ms?}` 执行并返回 reply/text |
