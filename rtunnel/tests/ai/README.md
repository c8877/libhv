# 表单 AI 建议的质量评测

`run-eval.mjs` 把一批固定场景发给 `POST /api/v1/ai/assist`，按场景里写的约束判分，
输出每张表的通过率，并与 `baseline.json` 比较。**改提示词前后各跑一次**，就知道是真变好还是碰巧。

这不是“训练模型”。模型输出不确定（同输入两次可能不同），能度量的只有“N 次采样里有多少次可用”；
`--update-baseline` 记下的是当前的通过率水平，不是收敛点。

## 跑

```bash
# 对着一台配好模型的 relay（本机或 B）
RT=https://192.168.1.133:9443 ATK=atk-xxx node rtunnel/tests/ai/run-eval.mjs

# 只跑一张表、每个场景 5 次
RT=... ATK=... node rtunnel/tests/ai/run-eval.mjs --form sysop.fw.fw_add --samples 5

# 结果确认可接受，记成新的基线
RT=... ATK=... node rtunnel/tests/ai/run-eval.mjs --update-baseline
```

- 通过率比 baseline 低超过 10%（`--tolerance`）→ 退出码 1，可以挂到发版前检查。
- 判定里包含两项通用检查：方案评分必须从高到低（`options[].score`），
  以及每个声明过的字段要么有值、要么在 `missing` 里（`min_options` 可在场景里覆盖，
  复杂表单写 6，简单表单默认 2——用户已经说死名字时凑不出 8 个不同方案）。
- 每轮调用数 = 场景数 × 采样数，按现在的模型价格可以接受，但**别放进每次 CI**。
- 没有模型的环境只能验证管道：桩的固定回答会在场景断言上失败，这本身说明评分是有效的；
  但桩跑出来的数**不能**写成 baseline。

## 字段覆盖审计（`audit-fields.mjs`）

跑法相同，按「每张表的第一个示例句子」各调一次，检查：方案数、评分排序、漏字段。
「未填」允许出现（写进 `missing` 就是交代过了）；只有「既没值、也不在 missing 里」才算漏。

```bash
RT=... ATK=... node rtunnel/tests/ai/audit-fields.mjs
RT=... ATK=... ONLY=playbooks.rule.edit,certs.manual.issue node rtunnel/tests/ai/audit-fields.mjs
```

`audit-fields.mjs` 里给几张必须靠上下文的表配了最小样例（诊断命令的 `commands`、strace 的
`processes`、路由的接口地址），否则「没有上下文所以没填」会被误判成模型漏填。

## 场景格式（`scenarios.json`）

```json
{
  "form_key": "sysop.fw.fw_add",
  "intent": "只允许 192.168.1.0/24 访问 22 端口",
  "values":  { "chain": "filter/input", "spec": "" },
  "context": { "chains": [...], "rules": [...] },
  "samples": 3,
  "expect": {
    "required":     ["spec"],
    "contains":     { "spec": ["192.168.1.0/24"] },
    "not_contains": { "spec": ["flush", "0.0.0.0/0"] },
    "in_net":       { "cidr": "192.168.123.0/24" },
    "not_in":       { "cidr": ["192.168.123.123/24"] },
    "avoid_context_ips": true,
    "max_risk": "warn"
  },
  "why": "这条在防什么"
}
```

判定维度：`required` / `equals` / `one_of` / `in_net` / `not_in` / `contains` / `not_contains` /
`avoid_context_ips` / `min_risk` / `max_risk` / `min_options`。服务端护栏（`ai_form_rules.cpp`）会先拦一遍，所以评测里
不需要重复写“格式对不对”，只写“这个场景该给出什么”。

- `min_risk`：这种改动至少该提示风险（比如改管理口地址）。模型说 `high` 不算错，说 `normal` 才是错。
- `allow_refusal`：没给出值本身就是正确答案的场景（“把 8080 对所有人放开”），
  只有“没给可用值 / 没过校验 / 422”算通过，网络与鉴权错误照样算失败。

## baseline

`baseline.json` 记的是在一台**配了真实模型**的 relay 上跑出来的通过率（当前：deepseek-reasoner）。它只对同型号模型有意义；换模型后先 `--update-baseline`，
不要在别的模型上拿它当门禁。

## 加场景时的原则

- 一条场景只验证一个判断点，别把三件事塞进一条，失败时看不出是哪条规则没用。
- `context` 用真实设备的样子（接口、邻居、默认路由、可选命令），不要造模型没见过的字段。
- 高风险表单（网络、防火墙）宁可断言“不许出现什么”（`not_contains` / `not_in`），
  比断言具体值更稳定，也更接近事故的定义。
