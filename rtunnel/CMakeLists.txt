# rtunnel：A/B/C 三件套（协议见 rtunnel/docs/design/rtunnel.md）
# C++ 对象化结构：rtnp/ 协议库 + common/ 共享组件 + client|agent|relay 各自目录
if(NOT WITH_OPENSSL)
    message(STATUS "rtunnel: 需要 OpenSSL（SHA-256/HMAC/随机数/证书都复用 libssl），WITH_OPENSSL=OFF 时跳过")
    return()
endif()

include_directories(${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/base ${PROJECT_SOURCE_DIR}/event ${PROJECT_SOURCE_DIR}/ssl
                    ${PROJECT_SOURCE_DIR}/http ${PROJECT_SOURCE_DIR}/http/server ${PROJECT_SOURCE_DIR}/evpp ${PROJECT_SOURCE_DIR}/cpputil
                    ${CMAKE_CURRENT_SOURCE_DIR})

find_package(ZLIB REQUIRED)
add_library(rtunnel_gzip STATIC common/gzip_util.cpp)
target_link_libraries(rtunnel_gzip PUBLIC ZLIB::ZLIB)

add_library(rtnp STATIC rtnp/codec.cpp)
target_include_directories(rtnp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(rtnp PUBLIC ${HV_LIBRARIES})

add_library(rtunnel_common STATIC common/endpoint.cpp common/tunnel_link.cpp common/shell_spawn.cpp
                                 common/sha256.cpp common/token_util.cpp common/plugin_sign.cpp)
target_link_libraries(rtunnel_common PUBLIC rtnp rtunnel_gzip)

# 嵌入式目标静态链接 C++ 运行时（目标机无 libstdc++ 时使用，如 MP135）
option(RTUNNEL_STATIC_LIBGCC "静态链接 libstdc++/libgcc" OFF)

add_library(rtunnel_sqlite STATIC 3rd/sqlite3/sqlite3.c)
target_compile_definitions(rtunnel_sqlite PRIVATE SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION=1)
set_target_properties(rtunnel_sqlite PROPERTIES POSITION_INDEPENDENT_CODE ON)

# 部署用的 SSH/SFTP：libssh2 裁剪源码，加密后端复用 OpenSSL（relay 已经依赖它）
find_package(OpenSSL REQUIRED)
add_subdirectory(3rd/libssh2 EXCLUDE_FROM_ALL)

set(RTUNNEL_RELAY_SOURCES
               relay/main.cpp relay/relay_server.cpp relay/relay_token.cpp
                           relay/relay_registry.cpp relay/relay_file_push.cpp
                           relay/relay_frames.cpp relay/relay_conn.cpp relay/relay_auth.cpp
                           relay/relay_stream_frames.cpp relay/relay_device_ops.cpp relay/relay_list.cpp relay/relay_acl.cpp relay/relay_ota.cpp relay/relay_options.cpp
               relay/audit_log.cpp relay/usage_meter.cpp relay/relay_update.cpp
               relay/telemetry.cpp common/endpoint.cpp
               agent/ota_pkg.cpp
               common/sha256.cpp common/token_util.cpp
               common/net_scan.cpp
               common/device_fp.cpp
)

# 管理面后端（HTTP API、SQLite、前端资源）。数据面本身不依赖这些文件：
# RTUNNEL_ADMIN=OFF 时 rtunnel-relay 只剩余数据面，可以单独构建与压测。
# 按功能域分目录：一个模块的 handler、DB 访问和后台任务放在同一目录。
set(RTUNNEL_ADMIN_BACKEND relay/admin/backend)
set(RTUNNEL_ADMIN_SOURCES
    # core：服务生命周期、路由装饰器、事件总线、设置与通用工具
    ${RTUNNEL_ADMIN_BACKEND}/core/admin_db.cpp
    ${RTUNNEL_ADMIN_BACKEND}/core/db_schema.cpp
    ${RTUNNEL_ADMIN_BACKEND}/core/admin_deps.cpp
    ${RTUNNEL_ADMIN_BACKEND}/core/admin_routes.cpp
    ${RTUNNEL_ADMIN_BACKEND}/core/admin_runtime.cpp
    ${RTUNNEL_ADMIN_BACKEND}/core/admin_server.cpp
    ${RTUNNEL_ADMIN_BACKEND}/core/admin_settings.cpp
    ${RTUNNEL_ADMIN_BACKEND}/core/admin_util.cpp
    ${RTUNNEL_ADMIN_BACKEND}/core/api_settings.cpp
    ${RTUNNEL_ADMIN_BACKEND}/core/event_bus.cpp
    ${RTUNNEL_ADMIN_BACKEND}/core/hash_util.cpp
    # web：TLS、内嵌前端资源、WS 基础设施
    ${RTUNNEL_ADMIN_BACKEND}/web/admin_console_ws.cpp
    ${RTUNNEL_ADMIN_BACKEND}/web/admin_tls.cpp
    # auth：账号 / 权限组 / 令牌 / 租户 / 设备证书
    ${RTUNNEL_ADMIN_BACKEND}/auth/admin_authz.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/admin_db_accounts.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/admin_db_admin_tokens.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/admin_db_dict.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/perm_internal.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/perm_groups.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/perm_resources.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/perm_scope.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/admin_db_tenant.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/api_accounts.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/api_admin_tokens.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/api_certs.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/api_groups.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/api_permission.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/api_tenant.cpp
    ${RTUNNEL_ADMIN_BACKEND}/auth/api_users.cpp
    # device：设备列表与详情、设备代理、Web 终端
    ${RTUNNEL_ADMIN_BACKEND}/device/agents.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/agent_caps.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/device_poll.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/agent_query.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/admin_db_plugin_meta.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/plugin_meta.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/agent_exec.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/agent_upgrade.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/agent_routes.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/api_fs_ws.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/api_proxy.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/api_proxy_ws.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/api_plugin_rpc_ws.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/api_plugin_ws.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/proxy_util.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/terminal.cpp
    # deploy：部署主机与作业、一键安装、分发包
    ${RTUNNEL_ADMIN_BACKEND}/deploy/admin_db_deploy.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/admin_db_dist.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/deploy_util.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/dist_plan.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/agent_upgrade.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/api_deploy_hosts.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/api_deploy_jobs.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/api_deploy_routes.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/api_dist.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/api_install.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/deploy_ssh.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/dist_scheduler.cpp
    ${RTUNNEL_ADMIN_BACKEND}/deploy/install_acceptance.cpp
    # plugins：插件包仓库、批量部署与调度
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_repo.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_meta.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_rank.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/admin_db_plugin.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/admin_db_plugin_platform.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_service.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/api_plugins.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/api_plugin_developers.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/api_plugin_review.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/api_plugin_taxonomy.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/api_plugin_reviews.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/api_plugin_rank.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_ide.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_ide_history.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/admin_db_plugin_ide.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/admin_db_plugin_ide_ai.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_ide_prompts.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_ide_ai.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_ide_compile.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_ide_pipeline.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_ide_evaluation.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_ide_scheduler.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/api_plugin_ide.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/api_relay_plugins.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/relay/plugin_host.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_scheduler.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_signer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/common/plugin_sign.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin/plugin_host.cpp
    # files：文件仓库（上传 / 下载 / 列表）
    ${RTUNNEL_ADMIN_BACKEND}/files/api_files.cpp
    ${RTUNNEL_ADMIN_BACKEND}/files/api_upload.cpp
    # ops：会话 / 审计 / 作业 / 巡检 / 指标
    ${RTUNNEL_ADMIN_BACKEND}/ops/admin_db_ops.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/admin_db_playbook.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/api_events.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/task_core.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/task_engine.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/task_migrate.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/task_store.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/api_tasks.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/api_operations.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/api_ops.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/api_self_update.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/api_playbooks.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ops/api_streams.cpp
    # relay：中继列表与同步任务
    ${RTUNNEL_ADMIN_BACKEND}/relay/admin_db_relay.cpp
    ${RTUNNEL_ADMIN_BACKEND}/relay/api_relay.cpp
    ${RTUNNEL_ADMIN_BACKEND}/relay/relay_sync.cpp
    # ai：AI 助手（配置、工具、会话）
    ${RTUNNEL_ADMIN_BACKEND}/ai/admin_db_ai.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_prompt_library.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_common.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_tools.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_chat.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_cli.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_agent_plugin.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_assist.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_forms.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_form_rules.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_config.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_sessions.cpp
    ${RTUNNEL_ADMIN_BACKEND}/ai/ai_routes.cpp
    # billing：计费与用量
    ${RTUNNEL_ADMIN_BACKEND}/billing/admin_db_billing.cpp
    ${RTUNNEL_ADMIN_BACKEND}/billing/admin_db_usage.cpp
    ${RTUNNEL_ADMIN_BACKEND}/billing/api_billing.cpp
    ${RTUNNEL_ADMIN_BACKEND}/billing/api_usage.cpp
    # alerts：告警
    ${RTUNNEL_ADMIN_BACKEND}/alerts/admin_db_alert.cpp
    ${RTUNNEL_ADMIN_BACKEND}/alerts/alert_notifier.cpp
)

option(RTUNNEL_ADMIN "rtunnel-relay 内嵌管理面（HTTP API + 前端）" ON)
if (RTUNNEL_ADMIN)
    add_executable(rtunnel-relay ${RTUNNEL_RELAY_SOURCES} ${RTUNNEL_ADMIN_SOURCES}
                   ${RTUNNEL_ADMIN_BACKEND}/web/admin_web_stub.cpp)
    target_compile_definitions(rtunnel-relay PRIVATE RTUNNEL_WITH_ADMIN=1)
else()
    add_executable(rtunnel-relay ${RTUNNEL_RELAY_SOURCES})
endif()


# 独立发布 target：把管理台前端（web/dist，构建期已预压缩）内嵌进 relay。
# 默认关闭，日常构建仍是只读 --admin-docroot 的小二进制；发布包用
#   cmake .. -DRTUNNEL_ADMIN_WEB=ON && cmake --build . --target rtunnel-relay-embedded
option(RTUNNEL_ADMIN_WEB "构建 rtunnel-relay-embedded（内嵌管理台前端）" OFF)

# agent 两件套：rtunnel-agent 带本地设备详情页；rtunnel-agent-noweb 不含 Web 代码。
# 页面是内嵌单文件 HTML，无外部资源，适合离线设备。
option(RTUNNEL_AGENT_WEB "rtunnel-agent 内置本地 Web 设备详情页" ON)
set(RTUNNEL_AGENT_SOURCES agent/main.cpp agent/agent_app.cpp agent/agent_streams.cpp
                           agent/agent_config.cpp agent/agent_files.cpp agent/agent_snapshot.cpp
                           agent/agent_post.cpp agent/agent_query.cpp agent/agent_exec.cpp
                           agent/agent_power.cpp agent/agent_workers.cpp agent/agent_main.cpp
                           agent/agent_monitor.cpp agent/agent_util.cpp
                           agent/ota_install.cpp agent/ota_pkg.cpp
                           agent/fs_service.cpp agent/fs_session.cpp agent/fs_archive.cpp
                                                      agent/sysop_bridge.cpp agent/sysinfo_bridge.cpp
                           agent/sysop_route.cpp agent/root_helper.cpp agent/agent_plugin_api.cpp
                           plugin/plugin_host.cpp agent/plugin/plugin_manager.cpp
                           agent/exec_service.cpp
                           common/net_scan.cpp common/device_fp.cpp)
# 共享前端：fs-ui.js / table-ui.js 同时给本地 Web 和 relay-admin 使用。
# 本地 Web 在配置阶段把资源和设备页 HTML 压成 gzip，以字节数组嵌进二进制：
# 运行时直接发压缩体，不再额外占堆保存副本。没有 gzip 命令的平台退回原文嵌入。
set(RTUNNEL_FS_UI_JS "${CMAKE_CURRENT_SOURCE_DIR}/shared/web/fs-ui.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RTUNNEL_FS_UI_JS}")
set(RTUNNEL_TABLE_UI_JS "${CMAKE_CURRENT_SOURCE_DIR}/shared/web/table-ui.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RTUNNEL_TABLE_UI_JS}")
# 编辑器组件（CodeMirror IIFE）：由 npm run build:editor 生成，缺失时本地页编辑功能不可用。
set(RTUNNEL_CM_EDITOR_JS "${CMAKE_CURRENT_SOURCE_DIR}/shared/web/cm-editor.bundle.js")
if(NOT EXISTS "${RTUNNEL_CM_EDITOR_JS}")
    message(WARNING "rtunnel-agent: cm-editor.bundle.js 未构建，本地页的编辑功能不可用（先在 relay/admin/web 执行 npm run build:editor）")
endif()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")

find_program(RTUNNEL_GZIP_EXE gzip)
# 生成 { blob, len, isGzip } 三件套；源文件缺失时生成空资源，调用方无需判断。
function(rtunnel_embed_asset asset symbol header comment)
    if(NOT EXISTS "${asset}")
        file(WRITE "${header}" "#pragma once\n// ${comment} 缺失\nstatic const unsigned char ${symbol}[] = {0};\nstatic const unsigned int ${symbol}Len = 0;\nstatic const bool ${symbol}Gzip = false;\n")
        return()
    endif()
    set(blob "${asset}")
    set(is_gzip false)
    if(RTUNNEL_GZIP_EXE)
        set(gz "${CMAKE_CURRENT_BINARY_DIR}/generated/${symbol}.gz")
        execute_process(COMMAND "${RTUNNEL_GZIP_EXE}" -9 -n -c "${asset}" OUTPUT_FILE "${gz}" RESULT_VARIABLE rc)
        if(rc EQUAL 0)
            set(blob "${gz}")
            set(is_gzip true)
        endif()
    endif()
    file(READ "${blob}" hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," hex "${hex}")
    file(SIZE "${blob}" blob_size)
    set(tmp "${header}.tmp")
    file(WRITE "${tmp}" "#pragma once\n// 由 CMake 从 ${comment} 生成，勿手改。\nstatic const unsigned char ${symbol}[] = {${hex}};\nstatic const unsigned int ${symbol}Len = ${blob_size};\nstatic const bool ${symbol}Gzip = ${is_gzip};\n")
    # 内容不变时不更新时间戳，避免每次 configure 都重编 agent_web.cpp
    execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different "${tmp}" "${header}")
    file(REMOVE "${tmp}")
endfunction()

rtunnel_embed_asset("${RTUNNEL_FS_UI_JS}" kFsUiBlob "${CMAKE_CURRENT_BINARY_DIR}/generated/fs_ui_js.hpp" "shared/web/fs-ui.js")
rtunnel_embed_asset("${RTUNNEL_TABLE_UI_JS}" kTableUiBlob "${CMAKE_CURRENT_BINARY_DIR}/generated/table_ui_js.hpp" "shared/web/table-ui.js")
rtunnel_embed_asset("${RTUNNEL_CM_EDITOR_JS}" kCmEditorBlob "${CMAKE_CURRENT_BINARY_DIR}/generated/cm_editor_js.hpp" "shared/web/cm-editor.bundle.js")
set(RTUNNEL_AGENT_HTML "${CMAKE_CURRENT_SOURCE_DIR}/agent/web/index.html")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RTUNNEL_AGENT_HTML}")
rtunnel_embed_asset("${RTUNNEL_AGENT_HTML}" kAgentWebBlob "${CMAKE_CURRENT_BINARY_DIR}/generated/agent_web_html.hpp" "agent/web/index.html")

# A 侧客户端本地控制台：单文件 HTML，直接内嵌进 rtunnel-client。
set(RTUNNEL_CLIENT_HTML "${CMAKE_CURRENT_SOURCE_DIR}/client/web/index.html")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RTUNNEL_CLIENT_HTML}")
rtunnel_embed_asset("${RTUNNEL_CLIENT_HTML}" kClientWebBlob "${CMAKE_CURRENT_BINARY_DIR}/generated/client_web_html.hpp" "client/web/index.html")

# AI 助手的平台能力提示词库：随二进制发布，改 md 重新构建即可生效
set(RTUNNEL_AI_PROMPT "${CMAKE_CURRENT_SOURCE_DIR}/relay/admin/backend/ai/prompt_library.md")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RTUNNEL_AI_PROMPT}")
rtunnel_embed_asset("${RTUNNEL_AI_PROMPT}" kAiPromptBlob
                    "${CMAKE_CURRENT_BINARY_DIR}/generated/ai_prompt_library_blob.hpp"
                    "relay/admin/backend/ai/prompt_library.md")

# 插件 IDE 编译服务所需的 SDK 头文件：嵌入二进制，自更新后的 relay 也能独立编译插件。
set(RTUNNEL_IDE_SDK_PLUGIN "${CMAKE_CURRENT_SOURCE_DIR}/plugin/rt_plugin.h")
set(RTUNNEL_IDE_SDK_JSON "${CMAKE_CURRENT_SOURCE_DIR}/plugin/rt_plugin_json.hpp")
set(RTUNNEL_IDE_SDK_NLOHMANN "${PROJECT_SOURCE_DIR}/cpputil/json.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RTUNNEL_IDE_SDK_PLUGIN}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RTUNNEL_IDE_SDK_JSON}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RTUNNEL_IDE_SDK_NLOHMANN}")
rtunnel_embed_asset("${RTUNNEL_IDE_SDK_PLUGIN}" kIdeSdkRtPluginBlob
                    "${CMAKE_CURRENT_BINARY_DIR}/generated/ide_sdk_rt_plugin.hpp" "plugin/rt_plugin.h")
rtunnel_embed_asset("${RTUNNEL_IDE_SDK_JSON}" kIdeSdkRtPluginJsonBlob
                    "${CMAKE_CURRENT_BINARY_DIR}/generated/ide_sdk_rt_plugin_json.hpp" "plugin/rt_plugin_json.hpp")
rtunnel_embed_asset("${RTUNNEL_IDE_SDK_NLOHMANN}" kIdeSdkNlohmannJsonBlob
                    "${CMAKE_CURRENT_BINARY_DIR}/generated/ide_sdk_nlohmann_json.hpp" "cpputil/json.hpp")

# 独立 root helper 只编译运维实现；主 agent 的其它功能升级不改变兼容指纹。
# helper 源码及所链接的 rtunnel_common 实现变更都需要 root 重装，不靠版本号/编译时间。
set(RTUNNEL_HELPER_SOURCES agent/main.cpp agent/sysop_service.cpp
                            agent/sysop_host.cpp agent/sysop_proc.cpp agent/sysop_svc.cpp
                            agent/sysop_sec.cpp agent/sysop_net.cpp agent/sysop_dev.cpp
                            agent/sysop_route.cpp agent/root_helper.cpp agent/exec_service.cpp)
# 指纹输入 = helper 的全部实现源码 + 它们 include 的 .inc / 公共库。
# 以前只列了 main/sysop_service/root_helper：插件单独升级时改了 sysop_*.inc 或
# sysop_route.cpp，指纹不变，设备上仍是旧 helper，运行期报「不支持的操作」。
file(GLOB RTUNNEL_HELPER_INCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/agent/sysop_*.inc")
set(RTUNNEL_HELPER_INPUT "")
foreach(src ${RTUNNEL_HELPER_SOURCES}
            agent/sysop_service.hpp agent/sysop_common.hpp agent/sysop_groups.hpp
            ${RTUNNEL_HELPER_INCS}
            agent/root_helper.cpp agent/root_helper.hpp agent/exec_service.cpp agent/exec_service.hpp
            common/tunnel_link.cpp common/sha256.cpp common/token_util.cpp common/gzip_util.cpp rtnp/codec.cpp)
    # RTUNNEL_HELPER_SOURCES 里是相对路径，.inc 是绝对路径：统一补成绝对再取哈希
    if (NOT IS_ABSOLUTE "${src}")
        set(src "${CMAKE_CURRENT_SOURCE_DIR}/${src}")
    endif()
    file(SHA256 "${src}" input_sha)
    string(APPEND RTUNNEL_HELPER_INPUT "${input_sha}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${src}")
endforeach()
string(SHA256 RTUNNEL_HELPER_ID "${RTUNNEL_HELPER_INPUT}")
add_executable(rtunnel-agent-root ${RTUNNEL_HELPER_SOURCES})
target_compile_definitions(rtunnel-agent-root PRIVATE RTUNNEL_ROOT_HELPER=1 RTUNNEL_HELPER_ID="${RTUNNEL_HELPER_ID}")
target_link_libraries(rtunnel-agent-root rtunnel_common crypt)
# ---- 统一插件接入 -----------------------------------------------------------
# 规范只有一份：plugins/<kind>/<id>/plugin.json 是元数据唯一来源，CMake 配置期生成
# plugin_meta_generated.h 供插件 kDesc 引用；每个插件调用一次 rtunnel_add_plugin().
# kind = agent | relay | client，id 跨 kind 全局唯一。构建和打包脚本只认聚合目标
# rtunnel-plugins（以及按类别的 rtunnel-plugins-<kind>）。

function(rtunnel_plugin_field pid txt key outvar)
    string(REGEX MATCH "\"${key}\"[ \t\r\n]*:[ \t\r\n]*\"([^\"]+)\"" _m "${txt}")
    if (NOT _m)
        message(FATAL_ERROR "${pid}: plugin.json 缺少字段 ${key}")
    endif()
    set(_v "${CMAKE_MATCH_1}")
    string(REPLACE "\\" "\\\\" _v "${_v}")
    string(REPLACE "\"" "\\\"" _v "${_v}")
    set(${outvar} "${_v}" PARENT_SCOPE)
endfunction()

function(rtunnel_plugin_field_opt pid txt key outvar)
    string(REGEX MATCH "\"${key}\"[ \t\r\n]*:[ \t\r\n]*\"([^\"]*)\"" _m "${txt}")
    if (_m)
        set(_v "${CMAKE_MATCH_1}")
    else()
        set(_v "")
    endif()
    set(${outvar} "${_v}" PARENT_SCOPE)
endfunction()

set(RTUNNEL_PLUGIN_KINDS agent relay client)
set(RTUNNEL_PLUGIN_META_HDR "${CMAKE_CURRENT_BINARY_DIR}/generated/plugin_meta_generated.h")
file(WRITE "${RTUNNEL_PLUGIN_META_HDR}"
     "// 由 CMake 根据 plugins/<kind>/*/plugin.json 生成，不要手改。\n#pragma once\n\n")
file(GLOB RTUNNEL_PLUGIN_JSONS CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/plugins/*/*/plugin.json")
set(RTUNNEL_PLUGIN_META_KEYS "")
set(RTUNNEL_PLUGIN_SEEN_IDS "")
foreach(pjson ${RTUNNEL_PLUGIN_JSONS})
    get_filename_component(_pdir "${pjson}" DIRECTORY)
    get_filename_component(pid "${_pdir}" NAME)
    get_filename_component(_kdir "${_pdir}" DIRECTORY)
    get_filename_component(pkind "${_kdir}" NAME)
    list(FIND RTUNNEL_PLUGIN_KINDS "${pkind}" _ki)
    if (_ki EQUAL -1)
        message(FATAL_ERROR "${pjson}: 插件目录必须是 plugins/<agent|relay|client>/<id>/")
    endif()
    file(READ "${pjson}" _txt)
    rtunnel_plugin_field("${pid}" "${_txt}" id _v_id)
    if (NOT _v_id STREQUAL pid)
        message(FATAL_ERROR "${pid}: plugin.json 的 id 是 ${_v_id}，与目录名不一致")
    endif()
    list(FIND RTUNNEL_PLUGIN_SEEN_IDS "${pid}" _dup)
    if (NOT _dup EQUAL -1)
        message(FATAL_ERROR "${pid}: 插件 id 重复（跨 kind 必须全局唯一）")
    endif()
    list(APPEND RTUNNEL_PLUGIN_SEEN_IDS "${pid}")
    rtunnel_plugin_field("${pid}" "${_txt}" kind _v_kind)
    if (NOT _v_kind STREQUAL pkind)
        message(FATAL_ERROR "${pid}: plugin.json 的 kind 是 ${_v_kind}，与目录 ${pkind} 不一致")
    endif()
    rtunnel_plugin_field("${pid}" "${_txt}" name _v_name)
    rtunnel_plugin_field("${pid}" "${_txt}" version _v_version)
    rtunnel_plugin_field("${pid}" "${_txt}" description _v_description)
    rtunnel_plugin_field("${pid}" "${_txt}" arch _v_arch)
    rtunnel_plugin_field_opt("${pid}" "${_txt}" host_min _v_host_min)
    set(_v_default 0)
    string(REGEX MATCH "\"default_enabled\"[ \t\r\n]*:[ \t\r\n]*(true|false)" _m "${_txt}")
    if (_m AND CMAKE_MATCH_1 STREQUAL "true")
        set(_v_default 1)
    endif()
    string(REPLACE "-" "_" _ns "${pid}")
    file(APPEND "${RTUNNEL_PLUGIN_META_HDR}"
        "namespace rt_plugin_meta_${_ns} {\n"
        "static constexpr const char* id = \"${_v_id}\";\n"
        "static constexpr const char* kind = \"${_v_kind}\";\n"
        "static constexpr const char* name = \"${_v_name}\";\n"
        "static constexpr const char* version = \"${_v_version}\";\n"
        "static constexpr const char* description = \"${_v_description}\";\n"
        "static constexpr const char* arch = \"${_v_arch}\";\n"
        "static constexpr const char* host_min = \"${_v_host_min}\";\n"
        "static constexpr int default_enabled = ${_v_default};\n"
        "}  // namespace rt_plugin_meta_${_ns}\n\n")
    list(APPEND RTUNNEL_PLUGIN_META_KEYS "${pkind}/${pid}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pjson}")
endforeach()
file(APPEND "${RTUNNEL_PLUGIN_META_HDR}" "// end of generated plugin metadata\n")

function(rtunnel_add_plugin kind id)
    cmake_parse_arguments(ARG "" "" "LIBS" ${ARGN})
    string(REPLACE "-" "_" _tid "${id}")
    set(_target "rtunnel_${kind}_${_tid}_plugin")
    file(GLOB _plugin_srcs CONFIGURE_DEPENDS
         "${CMAKE_CURRENT_SOURCE_DIR}/plugins/${kind}/${id}/*.cpp")
    if (NOT _plugin_srcs)
        message(FATAL_ERROR "${id}: 找不到 plugins/${kind}/${id}/*.cpp")
    endif()
    add_library(${_target} MODULE ${_plugin_srcs} ${ARG_UNPARSED_ARGUMENTS})
    target_include_directories(${_target} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/${kind}
        ${CMAKE_CURRENT_SOURCE_DIR}/plugin
        "${CMAKE_CURRENT_BINARY_DIR}/generated")
    set_target_properties(${_target} PROPERTIES
        OUTPUT_NAME "${id}"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/${kind}/${id}"
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
    target_link_libraries(${_target} dl ${ARG_LIBS})
    if (NOT CMAKE_CROSSCOMPILING)
        target_link_options(${_target} PRIVATE
            -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
    endif()
    target_compile_options(${_target} PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-Os>
        $<$<NOT:$<CONFIG:Debug>>:-ffunction-sections>
        $<$<NOT:$<CONFIG:Debug>>:-fdata-sections>)
    target_link_options(${_target} PRIVATE $<$<NOT:$<CONFIG:Debug>>:-Wl,--gc-sections>)
    add_custom_command(TARGET ${_target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/plugins/${kind}/${id}/plugin.json"
                "${CMAKE_BINARY_DIR}/plugins/${kind}/${id}/plugin.json"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/plugins/${kind}/${id}/README.md"
                "${CMAKE_BINARY_DIR}/plugins/${kind}/${id}/README.md")
    set_property(GLOBAL APPEND PROPERTY RTUNNEL_PLUGIN_TARGETS "${_target}")
    set_property(GLOBAL APPEND PROPERTY RTUNNEL_PLUGIN_TARGETS_${kind} "${_target}")
    set_property(GLOBAL APPEND PROPERTY RTUNNEL_PLUGIN_KEYS "${kind}/${id}")
    set(RTUNNEL_PLUGIN_TARGET "${_target}" PARENT_SCOPE)
endfunction()

# 系统运维按功能拆成多个插件：每个插件只包含自己那组实现 + root helper 客户端。
set(RTUNNEL_SYSOP_GROUPS host proc svc sec net dev)
foreach(g ${RTUNNEL_SYSOP_GROUPS})
    rtunnel_add_plugin(agent sysop-${g}
        ${CMAKE_CURRENT_SOURCE_DIR}/agent/sysop_${g}.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/agent/exec_service.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/agent/root_helper.cpp
        LIBS crypt)
    target_compile_definitions(${RTUNNEL_PLUGIN_TARGET} PRIVATE
        RTUNNEL_HELPER_ID="${RTUNNEL_HELPER_ID}" RTUNNEL_PLUGIN_ONLY=1)
endforeach()

# 只读采集插件：进程/网络/分区/监控。核心不再链接这些实现，统一经桥接转插件。
rtunnel_add_plugin(agent sysinfo-proc ${CMAKE_CURRENT_SOURCE_DIR}/agent/proc_service.cpp)
rtunnel_add_plugin(agent sysinfo-net ${CMAKE_CURRENT_SOURCE_DIR}/agent/net_service.cpp)
rtunnel_add_plugin(agent sysinfo-storage)
rtunnel_add_plugin(agent sysinfo-metrics)

# 局域网：发现（内置 TCP/nmap 快扫）与 nmap 场景扫描。
rtunnel_add_plugin(agent lan-scan ${CMAKE_CURRENT_SOURCE_DIR}/common/net_scan.cpp ${CMAKE_CURRENT_SOURCE_DIR}/common/nmap_run.cpp)
rtunnel_add_plugin(agent lan-nmap ${CMAKE_CURRENT_SOURCE_DIR}/common/nmap_run.cpp ${CMAKE_CURRENT_SOURCE_DIR}/common/net_scan.cpp)
rtunnel_add_plugin(agent coding-agent)

# relay/client 插件（后续阶段补充）；有 plugin.json 没接入的目录直接报错。
rtunnel_add_plugin(relay relay-netprobe)
rtunnel_add_plugin(client client-netprobe)

get_property(_plugin_keys GLOBAL PROPERTY RTUNNEL_PLUGIN_KEYS)
foreach(key ${RTUNNEL_PLUGIN_META_KEYS})
    list(FIND _plugin_keys "${key}" _idx)
    if (_idx EQUAL -1)
        message(FATAL_ERROR "plugins/${key} 有 plugin.json 但没调用 rtunnel_add_plugin()")
    endif()
endforeach()
get_property(RTUNNEL_PLUGIN_TARGETS GLOBAL PROPERTY RTUNNEL_PLUGIN_TARGETS)
add_custom_target(rtunnel-plugins DEPENDS ${RTUNNEL_PLUGIN_TARGETS})
foreach(kind ${RTUNNEL_PLUGIN_KINDS})
    get_property(_kind_targets GLOBAL PROPERTY RTUNNEL_PLUGIN_TARGETS_${kind})
    add_custom_target(rtunnel-plugins-${kind} DEPENDS ${_kind_targets})
endforeach()

add_executable(rtunnel-agent ${RTUNNEL_AGENT_SOURCES})
target_compile_definitions(rtunnel-agent PRIVATE RTUNNEL_HELPER_ID="${RTUNNEL_HELPER_ID}")
target_link_libraries(rtunnel-agent dl)
if (RTUNNEL_AGENT_WEB)
    target_sources(rtunnel-agent PRIVATE agent/agent_web.cpp)
    target_compile_definitions(rtunnel-agent PRIVATE RTUNNEL_AGENT_WEB=1)
    target_include_directories(rtunnel-agent PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    add_executable(rtunnel-agent-noweb ${RTUNNEL_AGENT_SOURCES})
    target_compile_definitions(rtunnel-agent-noweb PRIVATE RTUNNEL_HELPER_ID="${RTUNNEL_HELPER_ID}")
    target_link_libraries(rtunnel-agent-noweb rtunnel_common crypt dl)
endif()

add_executable(rtunnel-client client/main.cpp client/client_app.cpp client/shell_client.cpp
               client/client_repo.cpp client/client_plugin.cpp client/client_plugin_host.cpp
               client/client_plugin_host_cli.cpp client/client_web.cpp client/client_store.cpp
               plugin/plugin_host.cpp
               relay/admin/backend/plugins/plugin_meta.cpp)
target_include_directories(rtunnel-client PRIVATE
                           "${CMAKE_CURRENT_BINARY_DIR}/generated"
                           "${CMAKE_CURRENT_SOURCE_DIR}/3rd/sqlite3"
                           ${CMAKE_CURRENT_SOURCE_DIR}/relay/admin/backend)
add_executable(rtunnel-plugin-test tests/plugin_host_test.cpp agent/plugin/plugin_manager.cpp
               plugin/plugin_host.cpp)
target_include_directories(rtunnel-plugin-test PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/plugin
                           ${CMAKE_CURRENT_SOURCE_DIR}/agent
                           ${CMAKE_CURRENT_SOURCE_DIR}/agent/plugin)
target_compile_definitions(rtunnel-plugin-test PRIVATE RTUNNEL_HELPER_ID="${RTUNNEL_HELPER_ID}")

# 单测夹具：同一份源码编成不同 kind/host_min/ABI 的 .so，供 rtunnel-plugin-test 验证校验路径
function(rtunnel_add_test_fixture name kind host_min abi)
    add_library(rtunnel-test-fixture-${name} MODULE tests/plugin_fixture.cpp)
    target_include_directories(rtunnel-test-fixture-${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/plugin")
    target_compile_definitions(rtunnel-test-fixture-${name} PRIVATE
        TEST_PLUGIN_ID="test-fixture" TEST_PLUGIN_KIND="${kind}"
        TEST_PLUGIN_HOST_MIN="${host_min}" TEST_PLUGIN_ABI=${abi})
    set_target_properties(rtunnel-test-fixture-${name} PROPERTIES
        PREFIX "" OUTPUT_NAME "fixture-${name}"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/plugins")
    set_target_properties(rtunnel-test-fixture-${name} PROPERTIES CXX_VISIBILITY_PRESET hidden)
endfunction()
rtunnel_add_test_fixture(agent agent 0.0.0 3)
rtunnel_add_test_fixture(relay relay 0.0.0 3)
rtunnel_add_test_fixture(hostmin agent 99.0.0 3)
rtunnel_add_test_fixture(abi2 agent 0.0.0 2)
add_dependencies(rtunnel-plugin-test rtunnel-test-fixture-agent rtunnel-test-fixture-relay
                 rtunnel-test-fixture-hostmin rtunnel-test-fixture-abi2)
target_compile_definitions(rtunnel-plugin-test PRIVATE
    RTUNNEL_TEST_PLUGIN_DIR="${CMAKE_BINARY_DIR}/tests/plugins")
target_link_libraries(rtunnel-plugin-test dl hv_static rtunnel_common)

add_executable(rtnp-codec-test tests/codec_test.cpp)
add_executable(rtunnel-endpoint-test tests/endpoint_test.cpp)
add_executable(rtunnel-ota-test tests/ota_tracker_test.cpp relay/relay_ota.cpp)
target_include_directories(rtunnel-ota-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# relay_ota.cpp 通过 common/logging.hpp 调 libhv 的 logger_*，需要静态 libhv
target_link_libraries(rtunnel-ota-test hv_static)
# OTA 包解包安全：路径越界、链接/设备条目、截断/超大、manifest 校验
add_executable(rtunnel-ota-pkg-test tests/ota_pkg_test.cpp agent/ota_pkg.cpp)
target_include_directories(rtunnel-ota-pkg-test PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/..)
# 管理面请求参数校验：只依赖 json，脱离 relay/DB 也能跑
# sysinfo-storage 1.3.18 等效评测：ABI runner + libc 夹具注入
add_executable(rtunnel-sysinfo-storage-abi-runner tests/sysinfo_storage_abi_runner.cpp)
target_include_directories(rtunnel-sysinfo-storage-abi-runner PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/plugin
                           ${CMAKE_CURRENT_SOURCE_DIR}/..
                           ${CMAKE_CURRENT_SOURCE_DIR}/cpputil)
target_link_libraries(rtunnel-sysinfo-storage-abi-runner dl)
add_library(rtunnel-sysinfo-storage-bad-fixture MODULE tests/sysinfo_storage_bad_fixture.c)
target_include_directories(rtunnel-sysinfo-storage-bad-fixture PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/plugin)
set_target_properties(rtunnel-sysinfo-storage-bad-fixture PROPERTIES
                      PREFIX "" OUTPUT_NAME "sysinfo-storage-bad-fixture"
                      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_library(rtunnel-sysinfo-storage-fixture-preload MODULE tests/sysinfo_storage_fixture_preload.c)
set_target_properties(rtunnel-sysinfo-storage-fixture-preload PROPERTIES
                      PREFIX "" OUTPUT_NAME "sysinfo-storage-fixture-preload"
                      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_executable(rtunnel-plugin-platform-test tests/plugin_platform_test.cpp
               relay/admin/backend/plugins/plugin_meta.cpp
               relay/admin/backend/plugins/plugin_rank.cpp)
target_include_directories(rtunnel-plugin-platform-test PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/relay/admin/backend
                           ${CMAKE_CURRENT_SOURCE_DIR}/..)
add_executable(rtunnel-api-input-test tests/api_input_test.cpp)
target_include_directories(rtunnel-api-input-test PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/relay/admin/backend
                           ${CMAKE_CURRENT_SOURCE_DIR}/..)
# 权限组求值：设备可见性、显式拒绝、令牌级规则、租户隔离
add_executable(rtunnel-acl-test tests/acl_test.cpp relay/relay_acl.cpp)
target_include_directories(rtunnel-acl-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(rtunnel-acl-test rtunnel_common)
# 目录归档流往返：fs_archive 写 → gzip 解压 → ota_pkg 解包，内容与权限一致
add_executable(rtunnel-fs-archive-test tests/fs_archive_test.cpp
               agent/fs_archive.cpp agent/ota_pkg.cpp)
target_include_directories(rtunnel-fs-archive-test PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(rtunnel-fs-archive-test rtunnel_gzip)
# 子进程捕获公共头：输出上限、超时杀进程组、取消与启动失败
add_executable(rtunnel-child-capture-test tests/child_capture_test.cpp)
target_include_directories(rtunnel-child-capture-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# 公共小工具：shell 引号 / URL 编解码 / 递归建目录与删除
add_executable(rtunnel-common-util-test tests/common_util_test.cpp)
target_include_directories(rtunnel-common-util-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# Cookie 请求头兜底解析：按名取值与空白/重复项规则
add_executable(rtunnel-cookie-util-test tests/cookie_util_test.cpp)
target_include_directories(rtunnel-cookie-util-test PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/relay/admin/backend)
# 分发任务行级规划：离线跳过 / OTA 冲突 / force / 目标路径
add_executable(rtunnel-dist-plan-test tests/dist_plan_test.cpp
               relay/admin/backend/deploy/dist_plan.cpp)
target_include_directories(rtunnel-dist-plan-test PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/relay/admin/backend)

target_include_directories(rtunnel-relay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/3rd/sqlite3
                            "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_include_directories(rtunnel-relay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/relay/admin/backend)
target_link_libraries(rtunnel-relay  rtnp rtunnel_sqlite rtunnel_gzip rtunnel_ssh2 OpenSSL::Crypto ${CMAKE_DL_LIBS})

if (RTUNNEL_ADMIN_WEB)
    set(RTUNNEL_ADMIN_DIST "${CMAKE_CURRENT_SOURCE_DIR}/relay/admin/web/dist")
    if (NOT EXISTS "${RTUNNEL_ADMIN_DIST}/index.html")
        message(WARNING "RTUNNEL_ADMIN_WEB=ON 但 ${RTUNNEL_ADMIN_DIST} 未构建；"
                        "先执行 (cd rtunnel/relay/admin/web && npm run build)，跳过 rtunnel-relay-embedded")
    else()
        # 每次构建都跑一次生成脚本，由脚本自己比对 dist 的内容指纹决定要不要重写头文件。
        # 用 add_custom_command(OUTPUT) + DEPENDS 会漏掉「dist 新增/改名文件」的情况：
        # 依赖列表是配置期展开的，旧头文件比新文件还新时就静默用了旧前端。
        set(RTUNNEL_ADMIN_DATA "${CMAKE_CURRENT_BINARY_DIR}/generated/admin_web_assets_data.hpp")
        add_custom_target(rtunnel-admin-web-embed
            COMMAND ${CMAKE_COMMAND} "-DADMIN_DIST=${RTUNNEL_ADMIN_DIST}"
                    "-DOUT=${RTUNNEL_ADMIN_DATA}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_admin_web.cmake"
            COMMENT "rtunnel-admin-web: embedding web/dist"
            VERBATIM)
        set_source_files_properties("${RTUNNEL_ADMIN_DATA}" PROPERTIES GENERATED TRUE)
        add_executable(rtunnel-relay-embedded ${RTUNNEL_RELAY_SOURCES} ${RTUNNEL_ADMIN_SOURCES}
                       ${RTUNNEL_ADMIN_BACKEND}/web/admin_web_embedded.cpp
                       "${RTUNNEL_ADMIN_DATA}")
        add_dependencies(rtunnel-relay-embedded rtunnel-admin-web-embed)
        target_compile_definitions(rtunnel-relay-embedded PRIVATE RTUNNEL_WITH_ADMIN=1)
        target_include_directories(rtunnel-relay-embedded PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/3rd/sqlite3
                                   "${CMAKE_CURRENT_BINARY_DIR}/generated"
                                   ${CMAKE_CURRENT_SOURCE_DIR}/relay/admin/backend)
        target_link_libraries(rtunnel-relay-embedded rtnp rtunnel_sqlite rtunnel_gzip
                              rtunnel_ssh2 OpenSSL::Crypto)
    endif()
endif()

target_link_libraries(rtunnel-agent  rtunnel_common crypt)
target_link_libraries(rtunnel-client rtunnel_common rtunnel_sqlite ${CMAKE_DL_LIBS})
target_link_libraries(rtnp-codec-test rtnp)
target_link_libraries(rtunnel-endpoint-test rtunnel_common)

# 统一 RUNPATH：构建树、部署包和装机布局里可执行文件都在 bin/，共享库在 ../lib/。
# 静态链接时该设置不起作用；动态链接（BUILD_SHARED=ON）时构建树与安装包都靠它
# 找到 libhv.so，不再依赖构建机的绝对路径。
foreach(_rt_bin rtunnel-relay rtunnel-relay-embedded rtunnel-agent rtunnel-agent-noweb
                rtunnel-agent-root rtunnel-client)
    if (TARGET ${_rt_bin})
        set_target_properties(${_rt_bin} PROPERTIES
            BUILD_WITH_INSTALL_RPATH TRUE
            INSTALL_RPATH "$ORIGIN/../lib")
    endif()
endforeach()

if (RTUNNEL_STATIC_LIBGCC)
    target_link_options(rtunnel-relay  PRIVATE -static-libstdc++ -static-libgcc)
    if (TARGET rtunnel-relay-embedded)
        target_link_options(rtunnel-relay-embedded PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    target_link_options(rtunnel-agent-root PRIVATE -static-libstdc++ -static-libgcc)
    target_link_options(rtunnel-agent  PRIVATE -static-libstdc++ -static-libgcc)
    if (TARGET rtunnel-agent-noweb)
        target_link_options(rtunnel-agent-noweb PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    target_link_options(rtunnel-client PRIVATE -static-libstdc++ -static-libgcc)
endif()

install(TARGETS rtunnel-relay rtunnel-agent rtunnel-client
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# ---------------------------------------------------------------- 部署目录
# build/deploy/relay/{bin,service,web/dist}
# build/deploy/agent/{bin,service}      不带本地 Web
# build/deploy/agent-web/{bin,service}  带本地 Web（页面内嵌，无需额外文件）
set(RTUNNEL_DEPLOY_DIR "${CMAKE_SOURCE_DIR}/build/deploy" CACHE PATH "rtunnel deploy output directory")
set(RTUNNEL_WEB_DIST "${CMAKE_CURRENT_SOURCE_DIR}/relay/admin/web/dist")
# 部署目录支持两种链接形态：静态单文件（BUILD_SHARED=OFF）把 libhv.a 编进可执行文件；
# 动态形态（BUILD_SHARED=ON）在 relay/lib/ 放 libhv.so，可执行文件通过 $ORIGIN/../lib 加载。
# 发布包命名与打包入口见 deploy/build.sh / deploy/build_packages.sh。
if(NOT EXISTS "${RTUNNEL_WEB_DIST}/admin.html")
    message(STATUS "rtunnel-deploy: ${RTUNNEL_WEB_DIST} 未构建，先执行 npm run build")
endif()
# 内嵌前端的发布变体：部署目录里只放一个二进制，不再带 web/dist
if (TARGET rtunnel-relay-embedded)
    set(RTUNNEL_DEPLOY_RELAY_TARGET rtunnel-relay-embedded)
else()
    set(RTUNNEL_DEPLOY_RELAY_TARGET rtunnel-relay)
endif()
# 只裁剪部署副本，保留构建目录里的调试符号
set(RTUNNEL_STRIP_ARGS "")
if(CMAKE_STRIP)
    list(APPEND RTUNNEL_STRIP_ARGS
        COMMAND ${CMAKE_STRIP} --strip-all "${RTUNNEL_DEPLOY_DIR}/relay/bin/rtunnel-relay"
        COMMAND ${CMAKE_STRIP} --strip-all "${RTUNNEL_DEPLOY_DIR}/relay/bin/rtunnel-client")
endif()
if (BUILD_SHARED)
    set(RTUNNEL_DEPLOY_LIB_ARGS
        COMMAND ${CMAKE_COMMAND} -E make_directory "${RTUNNEL_DEPLOY_DIR}/relay/lib"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:hv>" "${RTUNNEL_DEPLOY_DIR}/relay/lib/libhv.so")
else()
    set(RTUNNEL_DEPLOY_LIB_ARGS "")
endif()
# 内嵌版不再分发 web/dist，避免二进制与磁盘前端版本不一致
if (TARGET rtunnel-relay-embedded)
    set(RTUNNEL_DEPLOY_WEB_ARGS
        COMMAND ${CMAKE_COMMAND} -E remove_directory "${RTUNNEL_DEPLOY_DIR}/relay/web")
else()
    set(RTUNNEL_DEPLOY_WEB_ARGS
        COMMAND ${CMAKE_COMMAND} -E remove_directory "${RTUNNEL_DEPLOY_DIR}/relay/web/dist"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${RTUNNEL_WEB_DIST}" "${RTUNNEL_DEPLOY_DIR}/relay/web/dist")
endif()
add_custom_target(rtunnel-deploy
    COMMAND ${CMAKE_COMMAND} -E make_directory
            "${RTUNNEL_DEPLOY_DIR}/relay/bin"
            "${RTUNNEL_DEPLOY_DIR}/relay/service"
            "${RTUNNEL_DEPLOY_DIR}/relay/web"
            "${RTUNNEL_DEPLOY_DIR}/agent/bin"
            "${RTUNNEL_DEPLOY_DIR}/agent/etc"
            "${RTUNNEL_DEPLOY_DIR}/agent/service"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:${RTUNNEL_DEPLOY_RELAY_TARGET}> "${RTUNNEL_DEPLOY_DIR}/relay/bin/rtunnel-relay"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:rtunnel-client> "${RTUNNEL_DEPLOY_DIR}/relay/bin/rtunnel-client"
    ${RTUNNEL_DEPLOY_LIB_ARGS}
    ${RTUNNEL_STRIP_ARGS}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/deploy/relay/rtunnel-relay.service"
            "${RTUNNEL_DEPLOY_DIR}/relay/service/rtunnel-relay.service"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/deploy/agent/rtunnel-agent.service"
            "${RTUNNEL_DEPLOY_DIR}/agent/service/rtunnel-agent.service"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/deploy/agent/rtunnel-agent-root.service"
            "${RTUNNEL_DEPLOY_DIR}/agent/service/rtunnel-agent-root.service"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/deploy/agent/install.sh"
            "${RTUNNEL_DEPLOY_DIR}/agent/install.sh"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/deploy/agent/agent-boot-check.sh"
            "${RTUNNEL_DEPLOY_DIR}/agent/bin/agent-boot-check.sh"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/deploy/agent/rtunnel-agent.json"
            "${RTUNNEL_DEPLOY_DIR}/agent/etc/rtunnel-agent.json"
    ${RTUNNEL_DEPLOY_WEB_ARGS}
    DEPENDS ${RTUNNEL_DEPLOY_RELAY_TARGET} rtunnel-client
    COMMENT "assembling rtunnel deploy directory (agent: deploy/build.sh)")

if (RTUNNEL_AGENT_WEB)
    add_custom_target(rtunnel-deploy-web
        COMMAND ${CMAKE_COMMAND} -E make_directory
                "${RTUNNEL_DEPLOY_DIR}/agent-web/bin"
                "${RTUNNEL_DEPLOY_DIR}/agent-web/etc"
                "${RTUNNEL_DEPLOY_DIR}/agent-web/service"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/deploy/agent/rtunnel-agent.service"
                "${RTUNNEL_DEPLOY_DIR}/agent-web/service/rtunnel-agent.service"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/deploy/agent/rtunnel-agent-root.service"
                "${RTUNNEL_DEPLOY_DIR}/agent-web/service/rtunnel-agent-root.service"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/deploy/agent/install.sh"
                "${RTUNNEL_DEPLOY_DIR}/agent-web/install.sh"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/deploy/agent/agent-boot-check.sh"
                "${RTUNNEL_DEPLOY_DIR}/agent-web/bin/agent-boot-check.sh"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/deploy/agent/rtunnel-agent.json"
                "${RTUNNEL_DEPLOY_DIR}/agent-web/etc/rtunnel-agent.json"
        DEPENDS rtunnel-agent rtunnel-client
        COMMENT "assembling rtunnel agent-web deploy directory")
endif()
