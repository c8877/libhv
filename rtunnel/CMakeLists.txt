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
                                 common/sha256.cpp common/token_util.cpp)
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
    ${RTUNNEL_ADMIN_BACKEND}/device/storage_cache.cpp
    ${RTUNNEL_ADMIN_BACKEND}/device/agent_exec.cpp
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
    ${RTUNNEL_ADMIN_BACKEND}/plugins/admin_db_plugin.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/api_plugins.cpp
    ${RTUNNEL_ADMIN_BACKEND}/plugins/plugin_scheduler.cpp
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
                           agent/plugin/plugin_manager.cpp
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
# 系统运维按功能拆成多个插件：每个插件只包含自己那组实现 + root helper 客户端。
# 隐藏内部符号，避免插件的 rtsysop::runGroup* 与可执行文件里的同名符号互相抢占。
set(RTUNNEL_SYSOP_GROUPS host proc svc sec net dev)
foreach(g ${RTUNNEL_SYSOP_GROUPS})
    add_library(rtunnel_sysop_${g}_plugin MODULE
                agent/plugins/sysop-${g}/plugin_${g}.cpp
                agent/sysop_${g}.cpp
                agent/exec_service.cpp
                agent/root_helper.cpp)
    target_include_directories(rtunnel_sysop_${g}_plugin PRIVATE
                               ${CMAKE_CURRENT_SOURCE_DIR}
                               ${CMAKE_CURRENT_SOURCE_DIR}/agent
                               ${CMAKE_CURRENT_SOURCE_DIR}/agent/plugin)
    # 插件只用 helper 客户端；服务端引 rtsysop::run，链进来会缺符号
    target_compile_definitions(rtunnel_sysop_${g}_plugin PRIVATE
                               RTUNNEL_HELPER_ID="${RTUNNEL_HELPER_ID}" RTUNNEL_PLUGIN_ONLY=1)
    set_target_properties(rtunnel_sysop_${g}_plugin PROPERTIES
                          OUTPUT_NAME sysop-${g}
                          LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/sysop-${g}"
                          CXX_VISIBILITY_PRESET hidden
                          VISIBILITY_INLINES_HIDDEN ON)
    # 元数据跟二进制放在一起：设备上的插件目录和开发树布局一致，
    # 说明文档（Markdown）也从这里读，不再依赖安装包的额外步骤。
    add_custom_command(TARGET rtunnel_sysop_${g}_plugin POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/agent/plugins/sysop-${g}/plugin.json"
                "${CMAKE_BINARY_DIR}/plugins/sysop-${g}/plugin.json"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/agent/plugins/sysop-${g}/README.md"
                "${CMAKE_BINARY_DIR}/plugins/sysop-${g}/README.md")
    target_link_libraries(rtunnel_sysop_${g}_plugin crypt dl)
    # 本机构建把 C++ 运行时打进去；交叉工具链的 sysroot 只有 libstdc++.so.6，
    # 目标板子自带该库，不能静态链接。
    if (NOT CMAKE_CROSSCOMPILING)
        # 静态链接的 libstdc++ 符号也进动态表，会和设备上其它 .so 抢符号；
        # --exclude-libs 把它们收回本地，只留 rt_plugin_* 三个导出。
        target_link_options(rtunnel_sysop_${g}_plugin PRIVATE
                            -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
    endif()
endforeach()

# 只读采集插件：进程快照、网络快照、分区目录统计。核心不再链接这些实现，
# PROC_REQ / NET_REQ / STORAGE_REQ 与本地页 /api/v1/{procs,net,storage}
# 都经 sysinfo_bridge 转到插件。
add_library(rtunnel_sysinfo_proc_plugin MODULE
            agent/plugins/sysinfo-proc/proc_plugin.cpp
            agent/proc_service.cpp)
add_library(rtunnel_sysinfo_net_plugin MODULE
            agent/plugins/sysinfo-net/net_plugin.cpp
            agent/net_service.cpp)
add_library(rtunnel_sysinfo_storage_plugin MODULE
            agent/plugins/sysinfo-storage/storage_plugin.cpp
            agent/storage_service.cpp
            agent/storage_jobs.cpp)
add_library(rtunnel_sysinfo_metrics_plugin MODULE
            agent/plugins/sysinfo-metrics/plugin_metrics.cpp)
foreach(t rtunnel_sysinfo_proc_plugin rtunnel_sysinfo_net_plugin rtunnel_sysinfo_storage_plugin rtunnel_sysinfo_metrics_plugin)
    target_include_directories(${t} PRIVATE
                               ${CMAKE_CURRENT_SOURCE_DIR}
                               ${CMAKE_CURRENT_SOURCE_DIR}/agent
                               ${CMAKE_CURRENT_SOURCE_DIR}/agent/plugin)
    set_target_properties(${t} PROPERTIES
                          CXX_VISIBILITY_PRESET hidden
                          VISIBILITY_INLINES_HIDDEN ON)
    target_link_libraries(${t} dl)
    if (NOT CMAKE_CROSSCOMPILING)
        target_link_options(${t} PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
    endif()
endforeach()
set_target_properties(rtunnel_sysinfo_proc_plugin PROPERTIES
                      OUTPUT_NAME sysinfo-proc
                      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/sysinfo-proc")
set_target_properties(rtunnel_sysinfo_net_plugin PROPERTIES
                      OUTPUT_NAME sysinfo-net
                      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/sysinfo-net")
set_target_properties(rtunnel_sysinfo_storage_plugin PROPERTIES
                      OUTPUT_NAME sysinfo-storage
                      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/sysinfo-storage")
set_target_properties(rtunnel_sysinfo_metrics_plugin PROPERTIES
                      OUTPUT_NAME sysinfo-metrics
                      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/sysinfo-metrics")
foreach(g proc net storage metrics)
    add_custom_command(TARGET rtunnel_sysinfo_${g}_plugin POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/agent/plugins/sysinfo-${g}/plugin.json"
                "${CMAKE_BINARY_DIR}/plugins/sysinfo-${g}/plugin.json"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/agent/plugins/sysinfo-${g}/README.md"
                "${CMAKE_BINARY_DIR}/plugins/sysinfo-${g}/README.md")
endforeach()

# 局域网：发现（内置 TCP/nmap 快扫）与 nmap 场景扫描拆成两个插件。
# 两个都由设备发起，管理台只转发结果；nmap 的长任务在插件自己线程里跑，
# 插件调用只返回作业号，避免占住查询线程与 30KB 单帧上限。
add_library(rtunnel_lan_scan_plugin MODULE
            agent/plugins/lan-scan/plugin_lan_scan.cpp
            common/net_scan.cpp
            common/nmap_run.cpp)
add_library(rtunnel_lan_nmap_plugin MODULE
            agent/plugins/lan-nmap/plugin_lan_nmap.cpp
            common/nmap_run.cpp
            common/net_scan.cpp)
foreach(t rtunnel_lan_scan_plugin rtunnel_lan_nmap_plugin)
    target_include_directories(${t} PRIVATE
                               ${CMAKE_CURRENT_SOURCE_DIR}
                               ${CMAKE_CURRENT_SOURCE_DIR}/agent
                               ${CMAKE_CURRENT_SOURCE_DIR}/agent/plugin)
    set_target_properties(${t} PROPERTIES
                          CXX_VISIBILITY_PRESET hidden
                          VISIBILITY_INLINES_HIDDEN ON)
    target_link_libraries(${t} dl)
    if (NOT CMAKE_CROSSCOMPILING)
        target_link_options(${t} PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
    endif()
endforeach()
foreach(g scan nmap)
    set_target_properties(rtunnel_lan_${g}_plugin PROPERTIES
                          OUTPUT_NAME lan-${g}
                          LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/lan-${g}")
    add_custom_command(TARGET rtunnel_lan_${g}_plugin POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/agent/plugins/lan-${g}/plugin.json"
                "${CMAKE_BINARY_DIR}/plugins/lan-${g}/plugin.json"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/agent/plugins/lan-${g}/README.md"
                "${CMAKE_BINARY_DIR}/plugins/lan-${g}/README.md")
endforeach()

# ---- 插件统一发布规范（与宿主构建类型解耦）------------------------------------
# 插件是独立分发的产物，不该跟着宿主工程的优化级别走：以前 x86_64 插件按 Release
# 出 -O3、ARM 插件按 MinSizeRel 出 -Os，同一个插件两种体积口径。这里固定成
# 「非 Debug 一律 -Os + 分节 + gc-sections」，Debug 保留 -O0 方便排查。
# strip 不在这里做：构建树要留着符号跑 UI 用例和回溯，发布/进包时由
# deploy/build_plugins.sh 统一 strip 并校验。
set(RTUNNEL_PLUGIN_TARGETS
    rtunnel_sysop_host_plugin rtunnel_sysop_proc_plugin rtunnel_sysop_svc_plugin
    rtunnel_sysop_sec_plugin rtunnel_sysop_net_plugin rtunnel_sysop_dev_plugin
    rtunnel_sysinfo_proc_plugin rtunnel_sysinfo_net_plugin rtunnel_sysinfo_storage_plugin
    rtunnel_sysinfo_metrics_plugin rtunnel_lan_scan_plugin rtunnel_lan_nmap_plugin)
foreach(t ${RTUNNEL_PLUGIN_TARGETS})
    target_compile_options(${t} PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-Os>
        $<$<NOT:$<CONFIG:Debug>>:-ffunction-sections>
        $<$<NOT:$<CONFIG:Debug>>:-fdata-sections>)
    target_link_options(${t} PRIVATE $<$<NOT:$<CONFIG:Debug>>:-Wl,--gc-sections>)
endforeach()

# 版本只有一个来源：plugin.json。kDesc 里的字符串是编译进 .so 的副本，两边不一致时
# 仓库里显示 1.2.3、设备上却是 1.2.2，排查会绕远路，所以配置期就拦住。
set(RTUNNEL_PLUGIN_DESCS
    "sysop-host|agent/plugins/sysop-host/plugin_host.cpp"
    "sysop-proc|agent/plugins/sysop-proc/plugin_proc.cpp"
    "sysop-svc|agent/plugins/sysop-svc/plugin_svc.cpp"
    "sysop-sec|agent/plugins/sysop-sec/plugin_sec.cpp"
    "sysop-net|agent/plugins/sysop-net/plugin_net.cpp"
    "sysop-dev|agent/plugins/sysop-dev/plugin_dev.cpp"
    "sysinfo-proc|agent/plugins/sysinfo-proc/proc_plugin.cpp"
    "sysinfo-net|agent/plugins/sysinfo-net/net_plugin.cpp"
    "sysinfo-storage|agent/plugins/sysinfo-storage/storage_plugin.cpp"
    "sysinfo-metrics|agent/plugins/sysinfo-metrics/plugin_metrics.cpp"
    "lan-scan|agent/plugins/lan-scan/plugin_lan_scan.cpp"
    "lan-nmap|agent/plugins/lan-nmap/plugin_lan_nmap.cpp")
foreach(entry ${RTUNNEL_PLUGIN_DESCS})
    string(REPLACE "|" ";" parts "${entry}")
    list(GET parts 0 pid)
    list(GET parts 1 psrc)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/agent/plugins/${pid}/plugin.json" pjson)
    string(REGEX MATCH "\"version\"[ \t\r\n]*:[ \t\r\n]*\"([^\"]+)\"" _match "${pjson}")
    set(pver "${CMAKE_MATCH_1}")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/${psrc}" psrc_txt)
    string(REGEX MATCH "const rt_plugin_desc kDesc = \\{([^}]*)\\}" _desc "${psrc_txt}")
    string(REGEX MATCHALL "\"([^\"]*)\"" _strs "${CMAKE_MATCH_1}")
    list(LENGTH _strs _n)
    if (_n LESS 3)
        message(FATAL_ERROR "${pid}: ${psrc} 里找不到 kDesc 的 id/name/version 三个字符串")
    endif()
    list(GET _strs 2 _verline)
    string(REPLACE "\"" "" pcode_ver "${_verline}")
    if (NOT pcode_ver STREQUAL pver)
        message(FATAL_ERROR
                "${pid}: plugin.json 版本 ${pver} 与 kDesc 里的 ${pcode_ver} 不一致；"
                "改版本时两处一起改，界面和仓库才对得上")
    endif()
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
               client/client_repo.cpp client/client_web.cpp client/client_store.cpp)
target_include_directories(rtunnel-client PRIVATE
                           "${CMAKE_CURRENT_BINARY_DIR}/generated"
                           "${CMAKE_CURRENT_SOURCE_DIR}/3rd/sqlite3")
# 插件运行时：生命周期、白名单、安装校验（用构建出的 libsysop.so 当样本）
add_executable(rtunnel-plugin-test tests/plugin_host_test.cpp agent/plugin/plugin_manager.cpp)
target_include_directories(rtunnel-plugin-test PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/agent
                           ${CMAKE_CURRENT_SOURCE_DIR}/agent/plugin)
target_compile_definitions(rtunnel-plugin-test PRIVATE RTUNNEL_HELPER_ID="${RTUNNEL_HELPER_ID}")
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
target_link_libraries(rtunnel-relay  rtnp rtunnel_sqlite rtunnel_gzip rtunnel_ssh2 OpenSSL::Crypto)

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
target_link_libraries(rtunnel-client rtunnel_common rtunnel_sqlite)
target_link_libraries(rtnp-codec-test rtnp)
target_link_libraries(rtunnel-endpoint-test rtunnel_common)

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
# 部署目录与部署包只放静态单文件：BUILD_SHARED=ON 的产物 NEEDED libhv.so、RUNPATH 指向
# 构建机，装到目标机上直接起不来；更隐蔽的是 --version 由动态库里的 hv_version() 提供，
# 在构建机会打印构建树里的版本，install.sh 的版本自检在构建机通过、到设备失败。
# 所以这里不做「警告后照常生成」，而是让目标失败并给出正确命令。
set(RTUNNEL_DEPLOY_BLOCKED ${BUILD_SHARED})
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
# agent/ 与 agent-web/ 里的二进制只由 build_mp135.sh 写（交叉产物）；宿主构建不要碰，
# 否则同一个暂存目录被两边轮流覆盖，打出来的包架构取决于最后一次构建。
set(RTUNNEL_STRIP_ARGS "")
if(CMAKE_STRIP)
    list(APPEND RTUNNEL_STRIP_ARGS
        COMMAND ${CMAKE_STRIP} --strip-all "${RTUNNEL_DEPLOY_DIR}/relay/bin/rtunnel-relay"
        COMMAND ${CMAKE_STRIP} --strip-all "${RTUNNEL_DEPLOY_DIR}/relay/bin/rtunnel-client")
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
if(RTUNNEL_DEPLOY_BLOCKED)
    add_custom_target(rtunnel-deploy
        COMMAND ${CMAKE_COMMAND} -E echo "rtunnel-deploy 拒绝在共享构建（BUILD_SHARED=ON）里生成部署产物："
        COMMAND ${CMAKE_COMMAND} -E echo "  cmake -S ${CMAKE_SOURCE_DIR} -B build_static -DBUILD_SHARED=OFF -DRTUNNEL_ADMIN_WEB=ON"
        COMMAND ${CMAKE_COMMAND} -E echo "  cmake --build build_static --target rtunnel-deploy"
        COMMAND ${CMAKE_COMMAND} -E echo "部署与 OTA 只发静态单文件，动态链接的包到设备上起不来。"
        COMMAND sh -c "exit 1"
        COMMENT "rtunnel-deploy: 请改用静态构建")
else()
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
    COMMENT "assembling rtunnel deploy directory (agent: build_mp135.sh)")
endif()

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
