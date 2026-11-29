// 文件上传：分片、状态、整包，及 .uploading 清理
#include "core/admin_server.hpp"
#include "core/hash_util.hpp"
#include "device/proxy_util.hpp"
#include "common/logging.hpp"
#include "cpputil/json.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <ctime>

using nlohmann::json;

// 上传实现：仓库上传与部署包上传共用（见 admin_types.hpp 的声明）
static int handleFileUploadImpl(const AdminDeps& d, const HttpContextPtr& ctx,
                                const std::string& role, const std::string& forced_dir) {
    std::string name = urlDecode(ctx->param("name"));
    if (d.cfg->file_dir.empty() || !adminValidFileName(name)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad file name\"}");
        return (int)ctx->response->status_code;
    }
    size_t max_ul = (size_t)d.settings->intOf("file.max_upload_mb", 32) * 1024 * 1024;
    mkdir(d.cfg->file_dir.c_str(), 0700);
    std::string dir = forced_dir.empty() ? urlDecode(ctx->param("dir")) : forced_dir;
    std::string base;
    if (!adminRepoPath(d.cfg->file_dir, dir, base)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad dir\"}");
        return (int)ctx->response->status_code;
    }
    struct stat dstat{};
    if (stat(base.c_str(), &dstat) != 0 || !S_ISDIR(dstat.st_mode)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"目录不存在\"}");
        return (int)ctx->response->status_code;
    }
    std::string path = base + "/" + name;
    std::string uid = ctx->param("upload");
    if (!uid.empty() &&
        (uid.size() > 64 || uid.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad upload id\"}");
        return (int)ctx->response->status_code;
    }
    bool chunked_req = (ctx->param("append") == "1" || ctx->param("finalize") == "1");
    if (chunked_req && uid.empty()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"missing upload id\"}");
        return (int)ctx->response->status_code;
    }
    std::string tmp = base + "/." + name + (uid.empty() ? ".uploading" : "." + uid + ".uploading");

    // 分片上传：?append=1&offset=N 追加到临时文件；?finalize=1 落盘
    if (ctx->param("finalize") == "1") {
        if (rename(tmp.c_str(), path.c_str()) != 0) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"no upload in progress\"}");
            return (int)ctx->response->status_code;
        }
        struct stat st{};
        long long sz = (stat(path.c_str(), &st) == 0) ? (long long)st.st_size : 0;
        std::string sha = adminSha256File(path);
        std::string rel = dir;
        if (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
        std::string metaKey = rel.empty() ? name : (rel + "/" + name);
        if (!sha.empty()) d.db->fileMetaPut(metaKey, sz, (long long)st.st_mtime * 1000, sha);
        ctx->send("{\"name\":\"" + name + "\",\"size\":" + std::to_string(sz) +
                  ",\"sha256\":\"" + sha + "\"}");
        return (int)ctx->response->status_code;
    }
    if (ctx->param("append") == "1") {
        size_t off = (size_t)strtoull(ctx->param("offset", "0").c_str(), NULL, 10);
        const std::string& body = ctx->body();
        if (off + body.size() > max_ul) {
            unlink(tmp.c_str());
            ctx->response->status_code = HTTP_STATUS_PAYLOAD_TOO_LARGE;
            ctx->send("{\"error\":\"file too large (max " +
                      std::to_string(d.settings->intOf("file.max_upload_mb", 32)) + "MiB)\"}");
            return (int)ctx->response->status_code;
        }
        FILE* fp = fopen(tmp.c_str(), off ? "r+b" : "wb");
        if (!fp) {
            ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
            ctx->send("{\"error\":\"write failed\"}");
            return (int)ctx->response->status_code;
        }
        if (off) {
            fseek(fp, 0, SEEK_END);
            if ((size_t)ftell(fp) != off) {
                fclose(fp);
                unlink(tmp.c_str());
                ctx->response->status_code = HTTP_STATUS_CONFLICT;
                ctx->send("{\"error\":\"offset mismatch\"}");
                return (int)ctx->response->status_code;
            }
        }
        size_t written = body.empty() ? 0 : fwrite(body.data(), 1, body.size(), fp);
        long long sz = (long long)ftell(fp);
        fclose(fp);
        if (written != body.size()) {
            unlink(tmp.c_str());
            ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
            ctx->send("{\"error\":\"short write\"}");
            return (int)ctx->response->status_code;
        }
        ctx->send("{\"name\":\"" + name + "\",\"received\":" + std::to_string(sz) + "}");
        return (int)ctx->response->status_code;
    }

    std::string clen = ctx->header("Content-Length");
    if (!clen.empty() && strtoull(clen.c_str(), NULL, 10) > max_ul) {
        ctx->response->status_code = HTTP_STATUS_PAYLOAD_TOO_LARGE;
        ctx->send("{\"error\":\"file too large (max " +
                  std::to_string(d.settings->intOf("file.max_upload_mb", 32)) + "MiB)\"}");
        return (int)ctx->response->status_code;
    }
    const std::string& body = ctx->body();
    const size_t MAX_SINGLE = 8 * 1024 * 1024;
    if (body.size() > MAX_SINGLE) {
        ctx->response->status_code = HTTP_STATUS_PAYLOAD_TOO_LARGE;
        ctx->send("{\"error\":\"use chunked upload for files > 8MiB\"}");
        return (int)ctx->response->status_code;
    }
    if (body.size() > max_ul) {
        ctx->response->status_code = HTTP_STATUS_PAYLOAD_TOO_LARGE;
        ctx->send("{\"error\":\"file too large (max " +
                  std::to_string(d.settings->intOf("file.max_upload_mb", 32)) + "MiB)\"}");
        return (int)ctx->response->status_code;
    }
    FILE* fp = fopen(tmp.c_str(), "wb");
    if (!fp) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"write failed\"}");
        return (int)ctx->response->status_code;
    }
    size_t written = body.empty() ? 0 : fwrite(body.data(), 1, body.size(), fp);
    fclose(fp);
    if (written != body.size()) {
        unlink(tmp.c_str());
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"short write\"}");
        return (int)ctx->response->status_code;
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"rename failed\"}");
        return (int)ctx->response->status_code;
    }
    writeAudit(d, role, "files.upload", name + " size=" + std::to_string(body.size()));
    json j;
    j["name"] = name;
    j["size"] = body.size();
    ctx->send(j.dump());
    return (int)ctx->response->status_code;
}

int adminUploadStatus(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string name = urlDecode(ctx->param("name"));
    std::string dir = urlDecode(ctx->param("dir"));
    std::string uid = ctx->param("upload");
    std::string base;
    if (d.cfg->file_dir.empty() || !adminValidFileName(name) || uid.empty() ||
        !adminRepoPath(d.cfg->file_dir, dir, base) ||
        uid.size() > 64 || uid.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad request\"}");
        return (int)ctx->response->status_code;
    }
    struct stat st{};
    long long sz = 0;
    std::string tmp = base + "/." + name + "." + uid + ".uploading";
    if (stat(tmp.c_str(), &st) == 0) sz = (long long)st.st_size;
    ctx->send("{\"received\":" + std::to_string(sz) + "}");
    return (int)ctx->response->status_code;
}


static void cleanupUploadsIn(const std::string& dir, time_t cutoff) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        std::string path = dir + "/" + n;
        struct stat st{};
        if (lstat(path.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { cleanupUploadsIn(path, cutoff); continue; }
        if (n.size() < 11 || n.compare(n.size() - 10, 10, ".uploading") != 0) continue;
        if (st.st_mtime < cutoff) unlink(path.c_str());
    }
    closedir(d);
}

void cleanupUploadsNow(const AdminDeps& d) {
    if (d.cfg->file_dir.empty()) return;
    cleanupUploadsIn(d.cfg->file_dir, time(NULL) - 3600);
}

void AdminServer::cleanupUploads() { cleanupUploadsNow(deps()); }

// ---- 对外入口（api_files / api_deploy 调用）----
int adminFileUpload(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role,
                    const std::string& forced_dir) {
    return handleFileUploadImpl(d, ctx, role, forced_dir);
}

int adminFileUpload(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    return handleFileUploadImpl(d, ctx, role, std::string());
}
