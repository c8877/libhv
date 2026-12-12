# 从 relay/admin/web/dist 生成内嵌资源表（配置期运行，供 rtunnel-relay-embedded 使用）。
#
# 产物包含：每个文件的字节数组（优先用构建期预压缩的 .gz，缺失时嵌原文）、
# 以及一张 { 相对路径, 数据, 长度, 是否 gzip, Content-Type } 表。
# 用法:
#   cmake -DADMIN_DIST=<web/dist> -DOUT=<generated/admin_web_assets_data.hpp> -P gen_admin_web.cmake

if(NOT DEFINED ADMIN_DIST OR NOT DEFINED OUT)
    message(FATAL_ERROR "gen_admin_web.cmake: 需要 -DADMIN_DIST=<dir> -DOUT=<header>")
endif()

file(GLOB_RECURSE files RELATIVE "${ADMIN_DIST}" "${ADMIN_DIST}/*")
list(SORT files)

# 内容指纹：这个脚本会被每次构建调用一次（见 CMakeLists 里的 rtunnel-admin-web-embed）。
# 指纹没变就直接退出，不重写头文件——否则每次 make 都会让 admin_web_embedded.cpp
# 重编一遍。反过来，只要 dist 里任何文件内容变了（包括新增/删除/改名），指纹就会变，
# 不会再出现「换了前端但内嵌表还是旧的」这种静默问题。
set(sig_src "")
foreach(f ${files})
    if(f MATCHES "\\.(br|gz)$")
        continue()
    endif()
    file(SHA256 "${ADMIN_DIST}/${f}" h)
    string(APPEND sig_src "${f}:${h};")
endforeach()
string(SHA256 sig "${sig_src}")

if(EXISTS "${OUT}")
    file(READ "${OUT}" probe LIMIT 512)
    string(FIND "${probe}" "sig:${sig}" at)
    if(NOT at EQUAL -1)
        message(STATUS "rtunnel-admin-web: dist 未变化，跳过内嵌表重建")
        return()
    endif()
endif()

function(asset_ctype name out)
    # 取最后一段扩展名。不能用 get_filename_component EXT：它返回最长扩展名，
    # `runtime-dom.esm-bundler-xxx.js` 会得到 `.esm-bundler-xxx.js`，匹配不到 .js，
    # 浏览器按 octet-stream 拒绝执行 module script，表现为首页全白。
    # 旧版 CMake 也没有 LASTEXT，用正则统一取最后一段。
    string(REGEX MATCH "\\.[A-Za-z0-9]+$" ext "${name}")
    string(TOLOWER "${ext}" ext)
    if(ext STREQUAL ".html" OR ext STREQUAL ".htm")
        set(ct "text/html; charset=utf-8")
    elseif(ext STREQUAL ".js" OR ext STREQUAL ".mjs")
        set(ct "application/javascript; charset=utf-8")
    elseif(ext STREQUAL ".css")
        set(ct "text/css; charset=utf-8")
    elseif(ext STREQUAL ".json" OR ext STREQUAL ".map")
        set(ct "application/json")
    elseif(ext STREQUAL ".svg")
        set(ct "image/svg+xml")
    elseif(ext STREQUAL ".png")
        set(ct "image/png")
    elseif(ext STREQUAL ".ico")
        set(ct "image/x-icon")
    elseif(ext STREQUAL ".woff2")
        set(ct "font/woff2")
    elseif(ext STREQUAL ".woff")
        set(ct "font/woff")
    elseif(ext STREQUAL ".ttf")
        set(ct "font/ttf")
    elseif(ext STREQUAL ".txt")
        set(ct "text/plain; charset=utf-8")
    else()
        set(ct "application/octet-stream")
    endif()
    set(${out} "${ct}" PARENT_SCOPE)
endfunction()

set(body "// 由 rtunnel/cmake/gen_admin_web.cmake 从 web/dist 生成，勿手改。 sig:${sig}\n")
set(rows "")
set(idx 0)
foreach(f ${files})
    if(f MATCHES "\\.(br|gz)$")
        continue()
    endif()
    set(src "${ADMIN_DIST}/${f}")
    set(is_gzip false)
    if(EXISTS "${src}.gz")
        set(src "${src}.gz")
        set(is_gzip true)
    endif()
    file(READ "${src}" hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," hex "${hex}")
    file(SIZE "${src}" sz)
    asset_ctype("${f}" ct)
    # 已知前端类型绝不允许落到 octet-stream：浏览器会拒绝执行 module script，
    # 页面直接全白，而且只有浏览器控制台能看出来。在打包阶段拦下。
    string(TOLOWER "${f}" flower)
    if(ct STREQUAL "application/octet-stream" AND
       flower MATCHES "\\.(js|mjs|css|html?|json|map|svg|png|ico|woff2?|ttf|txt)$")
        message(FATAL_ERROR "gen_admin_web.cmake: ${f} 的 Content-Type 被判成 octet-stream")
    endif()
    string(APPEND body "static const unsigned char kAW${idx}[] = {${hex}};\n")
    string(APPEND rows "    {\"${f}\", kAW${idx}, ${sz}, ${is_gzip}, \"${ct}\"},\n")
    math(EXPR idx "${idx}+1")
endforeach()

if(idx EQUAL 0)
    # 空目录也要生成合法代码；条目数为 0，查找永远失败
    string(APPEND body "static const unsigned char kAWEmpty[1] = {0};\n")
    string(APPEND rows "    {\"\", kAWEmpty, 0, false, \"application/octet-stream\"},\n")
endif()

string(APPEND body "static const AdminWebEntry kAdminWebEntries[] = {\n${rows}};\n")
string(APPEND body "static const unsigned int kAdminWebEntryCount = ${idx};\n")
file(WRITE "${OUT}" "${body}")
message(STATUS "rtunnel-admin-web: 内嵌 ${idx} 个文件 -> ${OUT}")
