// AI 助手的路由注册：装饰器（权限点）集中在这里，handler 在各自文件。
#include "ai/ai_internal.hpp"

void AdminServer::registerAiRoutes() {
    AdminDeps d = deps();
    // AI 助手：配置按账号隔离，改的是自己的，所以只需要 ai.chat（不再有 ai.config）
    onRoute(d, "ai.chat", "GET", "/api/v1/ai/config", ::handleAiConfigGet);
    onRoleRoute(d, "ai.chat", "PUT", "/api/v1/ai/config", ::handleAiConfigSet);
    onRoleRoute(d, "ai.chat", "PUT", "/api/v1/ai/key", ::handleAiKeySet);
    onRoleRoute(d, "ai.chat", "DELETE", "/api/v1/ai/key", ::handleAiKeyClear);
    // 对话是流式的：handler 自己接管响应，返回 NEXT
    onRoleRouteAsync(d, "ai.chat", "POST", "/api/v1/ai/chat", ::handleAiChat);
    // 会话记录：按账号隔离、永久保留（列表/新建/读取/改名/删除）
    onRoute(d, "ai.chat", "GET", "/api/v1/ai/sessions", ::handleAiSessions);
    onRoute(d, "ai.chat", "GET", "/api/v1/ai/sessions/:id", ::handleAiSessionGet);
    onRoute(d, "ai.chat", "POST", "/api/v1/ai/sessions", ::handleAiSessionCreate);
    onRoute(d, "ai.chat", "PUT", "/api/v1/ai/sessions/:id", ::handleAiSessionRename);
    onRoute(d, "ai.chat", "DELETE", "/api/v1/ai/sessions/:id", ::handleAiSessionDelete);
    // 连通性测试：发一次最小请求，把上游错误原文带回来
    onRouteAsync(d, "ai.chat", "POST", "/api/v1/ai/test", ::handleAiTest);
    // 表单辅助：给定字段与已加载的上下文，返回逐字段建议（只生成草稿，不执行）
    onRouteAsync(d, "ai.chat", "POST", "/api/v1/ai/assist", ::handleAiAssist);
    // 填表提示词库：按 form_key（url + 表单 id）取提示词与字段定义；
    // 读给所有人（要能对话），改是系统级内容（settings.write）
    onRoute(d, "ai.chat", "GET", "/api/v1/ai/forms", ::handleAiForms);
    onRoute(d, "ai.chat", "GET", "/api/v1/ai/forms/:key", ::handleAiFormGet);
    onActorRoute(d, "settings.write", "PUT", "/api/v1/ai/forms/:key", ::handleAiFormPut);
    onActorRoute(d, "settings.write", "DELETE", "/api/v1/ai/forms/:key", ::handleAiFormReset);
    // 改动历史与回滚：改坏了能看回改之前是什么
    onRoute(d, "ai.chat", "GET", "/api/v1/ai/forms/:key/versions", ::handleAiFormVersions);
    onActorRoute(d, "settings.write", "PUT", "/api/v1/ai/forms/:key/versions/:id",
                 ::handleAiFormRestore);
    // 采纳回执：只用于统计哪张表的建议真被用了（采纳率 = adopt / assist）
    onActorRoute(d, "ai.chat", "POST", "/api/v1/ai/assist/adopt", ::handleAiAssistAdopt);
    // 提交回执：用来算「改后编辑率」，看提示词给的值是不是被用户改掉了
    onActorRoute(d, "ai.chat", "POST", "/api/v1/ai/assist/edited", ::handleAiAssistEdited);
}
