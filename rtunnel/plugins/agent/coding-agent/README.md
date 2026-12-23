# 编程 Agent

在设备上执行编程 CLI，把输出解析成纯文本回复，供管理台 AI 助手与插件 IDE 使用。

## 能力

- **内置预设**：`codebuddy`（codebuddy-code）、`kimi`、`deepseek`（deepseek-harness）、`dsh`、`custom`。
- **可配置**：命令、参数模板（`{prompt}`/`{model}` 占位）、模型参数、默认模型、环境变量（含 PATH/HOME/API Key）、工作目录、超时。
- **探测**：`probe` 用 `--version` 短超时探测各命令是否可执行与版本。
- **执行**：`run` 用 fork+execve 启动独立进程组，并发读 stdout/stderr，超时杀进程组，输出按 UTF-8 截断。

## 限制

- 运行用户是 `rtunnel`（agent 账号），能否调用取决于该用户可执行的命令与 CLI 配置/认证；需要额外 PATH/环境变量时在「Agent 配置」里填 `env`。
- `run` 提示词上限 256KB；单次输出默认截断到 12000 字节（最大 16000），避免超过设备回传帧上限。
- 配置存于插件数据目录 `config.json`（0600），env 值不回显，只返回键名。

## op

| op | 写 | 说明 |
|---|---|---|
| `about` | 否 | 使用说明与配置路径 |
| `probe` | 否 | 探测各 Agent 命令可用性与版本 |
| `config_get` | 否 | 当前配置总览（env 只显示键名） |
| `config_set` | 是 | 修改某个 Agent 的配置、env、超时、默认 Agent |
| `run` | 是 | `{prompt, agent?, model?, timeout_ms?}` 执行并返回 reply/text |
