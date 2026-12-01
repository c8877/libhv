#include "storage_service.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <queue>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace rtstorage {

namespace {

long long monoMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// 一个回传节点。bytes 一律来自 du（按块计），和 `du -sh` 的数字一致。
struct Node {
    std::string path;
    uint64_t bytes = 0;
    uint64_t count = 0; // 小文件聚合行的文件数
    long long mtime = 0;
    char kind = 'd'; // d=目录 f=文件 o=小文件聚合
    int depth = 0;   // 相对本次统计根的层级（depth>1 时用来挑最上面几层）
    bool has_kids = false;
};

// 直接子项：du 的一行输出对应一个
struct Child {
    std::string path;
    bool dir = false;
    bool reg = false;
    dev_t dev = 0;
    long long mtime = 0;
    uint64_t bytes = 0;
    bool seen = false;
};

struct Ctx {
    const Options& opt;
    const std::atomic<bool>& cancel;
    std::vector<Node> nodes; // nodes[0] 是本次统计的根
    uint64_t entries = 0;    // 已完成的统计项（进度用）
    uint64_t files = 0;
    uint64_t dirs = 0;
    dev_t root_dev = 0;      // 统计根所在设备；其它挂载点不展开（和 du -x / 一致）
    uint64_t total_kb = 0;   // 分区容量（statvfs），进度快照也要带上，页面据此画条
    uint64_t used_kb = 0;
    uint64_t free_kb = 0;
    uint64_t reserved_kb = 0;
    uint64_t own = 0;        // 根目录自身的块占用（du 也把它算进去）
    uint64_t kid_bytes = 0;  // 已统计的直接子项合计
    size_t agg_idx = (size_t)-1; // 小文件聚合节点下标
    uint64_t agg_bytes = 0;
    uint64_t agg_count = 0;
    uint64_t file_nodes = 0;
    size_t cap = 0;          // 本次阶段允许回传的节点上限（0 = 不限制）
    bool truncated = false;
    bool cancelled = false;
    std::string reason;
    std::vector<std::string> skipped;
    long long t0 = 0;
    long long last_emit = 0;

    Ctx(const Options& o, const std::atomic<bool>& c) : opt(o), cancel(c) {}

    long long elapsedMs() const { return monoMs() - t0; }
};

std::string joinPath(const std::string& dir, const char* name) {
    std::string s = dir;
    if (s.empty() || s.back() != '/') s += '/';
    s += name;
    return s;
}

// path 是否是 root 的直接子项（用于把 du 的累计值加进根合计）
bool isDirectChild(const std::string& root, const std::string& path) {
    std::string prefix = root == "/" ? std::string("/") : root + "/";
    if (path.size() <= prefix.size()) return false;
    if (path.compare(0, prefix.size(), prefix) != 0) return false;
    return path.find('/', prefix.size()) == std::string::npos;
}

bool dirNonEmpty(const std::string& path) {
    DIR* d = ::opendir(path.c_str());
    if (d == nullptr) return false;
    bool found = false;
    struct dirent* de;
    while ((de = ::readdir(d)) != nullptr) {
        const char* n = de->d_name;
        if (n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0))) continue;
        found = true;
        break;
    }
    ::closedir(d);
    return found;
}

// du/find 的子进程。stdout 可以接管道（逐行读），也可以直接重定向到文件。
struct Proc {
    pid_t pid = -1;
    int out = -1;
    int err = -1;
    bool reaped = false;
    int status = 0;
    std::string errbuf;

    Proc() = default;
    Proc(const Proc&) = delete;
    Proc& operator=(const Proc&) = delete;
    ~Proc() { killNow(); }

    void killNow() {
        if (pid > 0 && !reaped) {
            ::kill(-pid, SIGKILL);
            ::kill(pid, SIGKILL);
            int st = 0;
            while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
            }
            reaped = true;
        }
        closeFds();
    }

    void closeFds() {
        if (out >= 0) {
            ::close(out);
            out = -1;
        }
        if (err >= 0) {
            ::close(err);
            err = -1;
        }
    }
};

bool spawnProc(const std::vector<std::string>& args, int stdin_fd, int stdout_fd, Proc& p,
               std::string& err) {
    int op[2] = {-1, -1};
    int ep[2] = {-1, -1};
    if (stdout_fd < 0) {
        if (::pipe(op) != 0) {
            err = std::string("pipe: ") + strerror(errno);
            return false;
        }
    }
    if (::pipe(ep) != 0) {
        if (op[0] >= 0) ::close(op[0]);
        if (op[1] >= 0) ::close(op[1]);
        err = std::string("pipe: ") + strerror(errno);
        return false;
    }
    pid_t pid = ::fork();
    if (pid < 0) {
        for (int fd : {op[0], op[1], ep[0], ep[1]})
            if (fd >= 0) ::close(fd);
        err = std::string("fork: ") + strerror(errno);
        return false;
    }
    if (pid == 0) {
        ::setsid();
        int in = stdin_fd >= 0 ? stdin_fd : ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (in >= 0) {
            ::dup2(in, 0);
            if (in != 0) ::close(in);
        }
        int out = stdout_fd >= 0 ? stdout_fd : op[1];
        ::dup2(out, 1);
        ::dup2(ep[1], 2);
        for (int fd : {op[0], op[1], ep[0], ep[1]})
            if (fd > 2) ::close(fd);
        ::setenv("LC_ALL", "C", 1);
        ::setenv("LANG", "C", 1);
        std::vector<char*> av;
        av.reserve(args.size() + 1);
        for (const auto& a : args) av.push_back(const_cast<char*>(a.c_str()));
        av.push_back(nullptr);
        ::execvp(av[0], av.data());
        _exit(127);
    }
    if (stdout_fd < 0) {
        ::close(op[1]);
        p.out = op[0];
        ::fcntl(p.out, F_SETFL, ::fcntl(p.out, F_GETFL) | O_NONBLOCK);
    }
    ::close(ep[1]);
    p.pid = pid;
    p.err = ep[0];
    ::fcntl(p.err, F_SETFL, ::fcntl(p.err, F_GETFL) | O_NONBLOCK);
    return true;
}

void drainErrors(Proc& p) {
    char buf[4096];
    for (;;) {
        ssize_t n = ::read(p.err, buf, sizeof buf);
        if (n > 0) {
            if (p.errbuf.size() < 8192) p.errbuf.append(buf, (size_t)n);
            continue;
        }
        break;
    }
}

// 读子进程输出直到结束。on_line 逐行回调（p.out < 0 时不读），tick 返回 true 表示中止。
int runProc(Proc& p, const std::function<void(const std::string&)>& on_line,
            const std::function<bool()>& tick) {
    std::string obuf;
    bool killed = false;
    for (;;) {
        // stdout 直接重定向到文件时没有管道可读，靠 WNOHANG 判断子进程结束
        if (p.out < 0) {
            int st = 0;
            pid_t w = ::waitpid(p.pid, &st, WNOHANG);
            if (w == p.pid) {
                p.status = st;
                p.reaped = true;
                break;
            }
        }
        struct pollfd fds[2];
        int nfds = 0;
        int oi = -1, ei = -1;
        if (p.out >= 0) {
            oi = nfds;
            fds[nfds].fd = p.out;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            ++nfds;
        }
        ei = nfds;
        fds[nfds].fd = p.err;
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        ++nfds;

        int pr = ::poll(fds, (nfds_t)nfds, 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            killed = true;
            break;
        }
        if (pr > 0) {
            if (oi >= 0 && (fds[oi].revents & (POLLIN | POLLHUP))) {
                char buf[16384];
                ssize_t n = ::read(p.out, buf, sizeof buf);
                if (n > 0) {
                    obuf.append(buf, (size_t)n);
                    size_t pos;
                    while ((pos = obuf.find('\n')) != std::string::npos) {
                        std::string line = obuf.substr(0, pos);
                        obuf.erase(0, pos + 1);
                        if (!line.empty() && line.back() == '\r') line.pop_back();
                        if (!line.empty() && on_line) on_line(line);
                    }
                }
                else if (n == 0) {
                    if (!obuf.empty() && on_line) on_line(obuf);
                    obuf.clear();
                    // stdout 关了，进程马上退出：把 stderr 读完再等
                    for (int i = 0; i < 10; ++i) {
                        struct pollfd f = {p.err, POLLIN, 0};
                        if (::poll(&f, 1, 50) <= 0) break;
                        drainErrors(p);
                    }
                    break;
                }
                else if (errno != EAGAIN && errno != EINTR) {
                    killed = true;
                    break;
                }
            }
            if (fds[ei].revents & (POLLIN | POLLHUP)) drainErrors(p);
        }
        if (tick && tick()) {
            killed = true;
            break;
        }
    }
    if (killed) {
        p.killNow();
        return -1;
    }
    if (!p.reaped) {
        int st = 0;
        while (::waitpid(p.pid, &st, 0) < 0 && errno == EINTR) {
        }
        p.status = st;
        p.reaped = true;
    }
    drainErrors(p);
    p.closeFds();
    if (WIFEXITED(p.status)) return WEXITSTATUS(p.status);
    return -1;
}

// du 完全没跑起来（没装、不支持参数）时要明确报错，别让页面显示一棵空树；
// 有输出说明只是部分目录无权限，du 退出码非 0 也照常返回。
bool procFailed(int code, uint64_t entries, const std::string& errbuf, std::string& err) {
    if (code == 0 || entries > 0) return false;
    size_t nl = errbuf.find('\n');
    std::string why = errbuf.substr(0, nl == std::string::npos ? errbuf.size() : nl);
    if (code == 127) why = "du not found";
    err = why.empty() ? "du failed (code " + std::to_string(code) + ")" : why;
    return true;
}

void addSkipped(Ctx& c, const std::string& text) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        std::string line =
            text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = (nl == std::string::npos) ? text.size() : nl + 1;
        // 只收集「无权限」：du 也会抱怨文件刚好被删掉（No such file or directory），
        // 那不是权限问题，页面提示会误导。
        if (line.find("Permission denied") == std::string::npos) continue;
        size_t q1 = line.find('\'');
        if (q1 == std::string::npos) continue;
        size_t q2 = line.find('\'', q1 + 1);
        if (q2 == std::string::npos) continue;
        std::string path = line.substr(q1 + 1, q2 - q1 - 1);
        if (c.skipped.size() < 8 &&
            std::find(c.skipped.begin(), c.skipped.end(), path) == c.skipped.end())
            c.skipped.push_back(std::move(path));
    }
}

void fillResult(Ctx& c, Result& r, bool done) {
    if (!c.nodes.empty()) {
        c.nodes[0].bytes = c.own + c.kid_bytes;
        if (c.nodes.size() > 1) c.nodes[0].has_kids = true;
    }
    r = Result();
    r.ok = true;
    r.mount = c.opt.mount;
    r.path = c.nodes.empty() ? std::string() : c.nodes[0].path;
    r.total_kb = c.total_kb;
    r.used_kb = c.used_kb;
    r.free_kb = c.free_kb;
    r.reserved_kb = c.reserved_kb;
    r.bytes = c.own + c.kid_bytes;
    r.files = c.files;
    r.dirs = c.dirs;
    r.entries = c.entries;
    long long ms = c.elapsedMs();
    r.scan_ms = (int)(ms > 0 ? ms : 0);
    r.truncated = c.truncated;
    r.truncated_reason = c.reason;
    r.skipped = c.skipped;
    r.done = done;
    nlohmann::json arr = nlohmann::json::array();
    for (const Node& n : c.nodes) {
        nlohmann::json o = {{"p", n.path},        {"b", n.bytes}, {"n", n.count},
                            {"d", 0},             {"m", n.mtime},
                            {"t", std::string(1, n.kind)}};
        if (n.has_kids) o["c"] = 1;
        arr.push_back(std::move(o));
    }
    r.nodes = std::move(arr);
}

// 扫描心跳：取消/超时/节点超上限就中止，到点就把「截至目前」推给上层。
bool tick(Ctx& c) {
    if (c.cancel.load(std::memory_order_relaxed)) {
        c.cancelled = true;
        return true;
    }
    if (c.cap > 0 && c.nodes.size() > c.cap) {
        c.truncated = true;
        if (c.reason.empty()) c.reason = "nodes";
        return true;
    }
    long long ms = c.elapsedMs();
    if (c.opt.on_progress && ms - c.last_emit >= c.opt.progress_ms) {
        c.last_emit = ms;
        Result r;
        fillResult(c, r, false);
        c.opt.on_progress(r);
    }
    if (ms > (long long)c.opt.max_seconds * 1000) {
        c.truncated = true;
        if (c.reason.empty()) c.reason = "time";
        return true;
    }
    return false;
}

void addChild(Ctx& c, const Child& k) {
    if (k.dir) {
        Node n;
        n.path = k.path;
        n.bytes = k.bytes;
        n.mtime = k.mtime;
        n.kind = 'd';
        n.has_kids = dirNonEmpty(k.path);
        c.nodes.push_back(std::move(n));
        ++c.dirs;
        return;
    }
    if (!k.reg) return; // 符号链接/设备/fifo：du 记 0，不单独成行
    ++c.files;
    if (k.bytes >= c.opt.min_file_bytes && c.file_nodes < c.opt.max_file_nodes) {
        Node n;
        n.path = k.path;
        n.bytes = k.bytes;
        n.mtime = k.mtime;
        n.kind = 'f';
        c.nodes.push_back(std::move(n));
        ++c.file_nodes;
        return;
    }
    c.agg_bytes += k.bytes;
    ++c.agg_count;
    if (c.agg_idx == (size_t)-1) {
        Node n;
        n.path = joinPath(c.nodes[0].path, "\x01" "files");
        n.mtime = c.nodes[0].mtime;
        n.kind = 'o';
        c.agg_idx = c.nodes.size();
        c.nodes.push_back(std::move(n));
    }
    c.nodes[c.agg_idx].bytes = c.agg_bytes;
    c.nodes[c.agg_idx].count = c.agg_count;
}

// 一层：把每个直接子项交给一次 du，和 `du -sh <path>/*` 完全同源。
bool scanLevel(Ctx& c, const std::string& start, std::string& err) {
    DIR* d = ::opendir(start.c_str());
    if (d == nullptr) {
        err = "open failed: " + std::string(strerror(errno));
        return false;
    }
    std::vector<Child> kids;
    struct dirent* de;
    while ((de = ::readdir(d)) != nullptr) {
        const char* name = de->d_name;
        if (name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0))) continue;
        Child ch;
        ch.path = joinPath(start, name);
        struct stat cs;
        if (::lstat(ch.path.c_str(), &cs) != 0) continue;
        ch.dir = S_ISDIR(cs.st_mode);
        ch.reg = S_ISREG(cs.st_mode);
        ch.dev = cs.st_dev;
        ch.mtime = (long long)cs.st_mtime;
        kids.push_back(std::move(ch));
    }
    ::closedir(d);
    if (kids.empty()) return true;

    // 其它分区（/disk4、/boot…）不展开、也不计入本分区：du 是按「命令行参数所在的
    // 文件系统」判 -x 的，把挂载点逐个传进去会把整块盘算进来，和 df 对不上。
    // 它们在挂载点列表里本来就是独立的条目，这里直接略过（和 du -x / 一致）。
    std::vector<Child> walk;
    walk.reserve(kids.size());
    for (Child& k : kids) {
        if (k.dir && k.dev != c.root_dev) continue;
        walk.push_back(std::move(k));
    }
    if (walk.empty()) return true;

    // 名字清单走临时文件，交给 du --files0-from，避免 argv 过长
    FILE* list = ::tmpfile();
    if (list == nullptr) {
        err = "tmpfile failed: " + std::string(strerror(errno));
        return false;
    }
    for (const Child& k : walk) {
        ::fwrite(k.path.data(), 1, k.path.size(), list);
        ::fputc('\0', list);
    }
    ::fflush(list);
    int lfd = ::fileno(list);
    ::lseek(lfd, 0, SEEK_SET);

    std::unordered_map<std::string, size_t> pos;
    pos.reserve(walk.size() * 2);
    for (size_t i = 0; i < walk.size(); ++i) pos.emplace(walk[i].path, i);

    Proc p;
    if (!spawnProc({"du", "-skx", "--files0-from=-"}, lfd, -1, p, err)) {
        ::fclose(list);
        return false;
    }
    int code = runProc(
        p,
        [&](const std::string& line) {
            size_t tab = line.find('\t');
            if (tab == std::string::npos) return;
            auto it = pos.find(line.substr(tab + 1));
            if (it == pos.end()) return;
            Child& k = walk[it->second];
            if (k.seen) return;
            k.seen = true;
            k.bytes = (uint64_t)::strtoull(line.c_str(), nullptr, 10) * 1024;
            ++c.entries;
            c.kid_bytes += k.bytes;
            addChild(c, k);
        },
        [&]() { return tick(c); });
    ::fclose(list);
    addSkipped(c, p.errbuf);
    return !procFailed(code, c.entries, p.errbuf, err);
}

struct NodeDepthLess {
    bool operator()(const Node& a, const Node& b) const { return a.depth < b.depth; }
};

// 整棵子树（depth>1）：目录用 du --max-depth 一次算完，大文件再单独取一次大小。
//
// du 是后序遍历（子项先出、父项最后出），直接按输出顺序截断会只剩一堆没有父节点的
// 深层目录，前端一棵都挂不上。所以这里不按顺序截断，而是只保留最上面的几层：
// 堆里按层级维持上限，后来的浅节点挤掉已有的深节点，最后一定是一棵从根连得起来的树。
bool scanTree(Ctx& c, const std::string& start, std::string& err) {
    int depth = c.opt.emit_depth;
    if (depth > 64) depth = 64;
    const size_t base_depth = (size_t)std::count(start.begin(), start.end(), '/');
    // 大顶堆：堆顶是当前保留节点里最深的一个
    std::priority_queue<Node, std::vector<Node>, NodeDepthLess> top;
    bool evicted = false;

    auto keep = [&](Node&& n) {
        if (top.size() < c.opt.max_nodes) {
            top.push(std::move(n));
            return;
        }
        if (n.depth < top.top().depth) {
            top.pop();
            top.push(std::move(n));
        }
        evicted = true;
    };

    {
        Proc p;
        if (!spawnProc({"du", "-kx", "--max-depth=" + std::to_string(depth), "--", start}, -1,
                       -1, p, err))
            return false;
        int code = runProc(
            p,
            [&](const std::string& line) {
                size_t tab = line.find('\t');
                if (tab == std::string::npos) return;
                std::string path = line.substr(tab + 1);
                if (path == start) return;
                Node n;
                n.path = path;
                n.bytes = (uint64_t)::strtoull(line.c_str(), nullptr, 10) * 1024;
                struct stat ns;
                n.mtime = ::lstat(path.c_str(), &ns) == 0 ? (long long)ns.st_mtime : 0;
                n.kind = 'd';
                n.has_kids = true;
                n.depth = (int)((size_t)std::count(path.begin(), path.end(), '/') - base_depth);
                ++c.entries;
                ++c.dirs;
                if (n.depth == 1) c.kid_bytes += n.bytes;
                keep(std::move(n));
            },
            [&]() { return tick(c); });
        addSkipped(c, p.errbuf);
        if (procFailed(code, c.entries, p.errbuf, err)) return false;
    }
    while (!top.empty()) {
        c.nodes.push_back(top.top());
        top.pop();
    }
    if (evicted) {
        c.truncated = true;
        if (c.reason.empty()) c.reason = "nodes";
    }
    if (c.truncated) return true; // 节点已经到上限，文件不必再取

    // 大文件清单：find 只挑 >= min_file_bytes 的，再让 du 逐个算（和目录分开跑，
    // 免得 du 认为「已经在父目录里统计过」而直接跳过）。
    FILE* list = ::tmpfile();
    if (list == nullptr) return true;
    uint64_t minb = c.opt.min_file_bytes > 0 ? c.opt.min_file_bytes - 1 : 0;
    {
        Proc p;
        if (!spawnProc({"find", start, "-xdev", "-maxdepth", std::to_string(depth), "-type", "f",
                        "-size", "+" + std::to_string(minb) + "c", "-print0"},
                       -1, ::fileno(list), p, err)) {
            ::fclose(list);
            return true;
        }
        runProc(p, nullptr, [&]() { return tick(c); });
    }
    if (c.truncated) {
        ::fclose(list);
        return true;
    }
    int lfd = ::fileno(list);
    ::lseek(lfd, 0, SEEK_SET);
    Proc p;
    if (!spawnProc({"du", "-skx", "--files0-from=-"}, lfd, -1, p, err)) {
        ::fclose(list);
        return true;
    }
    runProc(
        p,
        [&](const std::string& line) {
            if (c.file_nodes >= c.opt.max_file_nodes) return;
            size_t tab = line.find('\t');
            if (tab == std::string::npos) return;
            uint64_t kb = (uint64_t)::strtoull(line.c_str(), nullptr, 10);
            if (kb == 0) return; // 稀疏文件：find 按 st_size 选中，du 记 0 块，不占空间就不列
            Node n;
            n.path = line.substr(tab + 1);
            n.bytes = kb * 1024;
            struct stat ns;
            n.mtime = ::lstat(n.path.c_str(), &ns) == 0 ? (long long)ns.st_mtime : 0;
            n.kind = 'f';
            n.depth = (int)((size_t)std::count(n.path.begin(), n.path.end(), '/') - base_depth);
            ++c.entries;
            ++c.files;
            ++c.file_nodes;
            if (n.depth == 1) c.kid_bytes += n.bytes;
            c.nodes.push_back(std::move(n));
        },
        [&]() { return tick(c); });
    ::fclose(list);
    addSkipped(c, p.errbuf);
    return true;
}

// 只要这个目录本身的合计（depth=0）
bool scanOnly(Ctx& c, const std::string& start, std::string& err) {
    Proc p;
    if (!spawnProc({"du", "-skx", "--", start}, -1, -1, p, err)) return false;
    int code = runProc(
        p,
        [&](const std::string& line) {
            size_t tab = line.find('\t');
            if (tab == std::string::npos) return;
            if (line.substr(tab + 1) != start) return;
            c.own = (uint64_t)::strtoull(line.c_str(), nullptr, 10) * 1024;
            c.kid_bytes = 0;
            c.entries = 1;
        },
        [&]() { return tick(c); });
    addSkipped(c, p.errbuf);
    return !procFailed(code, c.entries, p.errbuf, err);
}

std::string normalizeMount(const std::string& in) {
    if (in.empty()) return "/";
    std::string s = in;
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    if (s.empty() || s[0] != '/') s = "/" + s;
    return s;
}

} // namespace

bool scan(const Options& opt_in, const std::atomic<bool>& cancel, Result& out) {
    Options opt = opt_in;
    opt.mount = normalizeMount(opt.mount);
    out = Result();
    out.mount = opt.mount;

    // 子树根必须是 mount 内的绝对路径；拒绝 .. 与空字节，避免越界读取
    std::string start = opt.mount;
    if (!opt.path.empty()) {
        if (opt.path[0] != '/' || opt.path.size() > 1024 ||
            opt.path.find('\0') != std::string::npos ||
            opt.path.find("/../") != std::string::npos ||
            (opt.path.size() >= 3 && opt.path.compare(opt.path.size() - 3, 3, "/..") == 0)) {
            out.error = "bad path";
            return false;
        }
        start = opt.path;
        while (start.size() > 1 && start.back() == '/') start.pop_back();
        // 合并重复斜杠，保证节点路径与前端拼出来的一致
        std::string clean;
        clean.reserve(start.size());
        for (char ch : start) {
            if (ch == '/' && !clean.empty() && clean.back() == '/') continue;
            clean += ch;
        }
        start.swap(clean);
        if (opt.mount != "/" && start != opt.mount && start.rfind(opt.mount + "/", 0) != 0) {
            out.error = "path outside mount";
            return false;
        }
    }
    out.path = start;

    struct statvfs vfs;
    if (::statvfs(opt.mount.c_str(), &vfs) != 0) {
        out.error = "statvfs failed: " + std::string(strerror(errno));
        return false;
    }
    uint64_t frsize = vfs.f_frsize ? vfs.f_frsize : vfs.f_bsize;
    out.total_kb = (uint64_t)vfs.f_blocks * frsize / 1024;
    out.used_kb = (uint64_t)(vfs.f_blocks - vfs.f_bfree) * frsize / 1024;
    out.free_kb = (uint64_t)vfs.f_bavail * frsize / 1024;
    uint64_t reserved = vfs.f_bfree > vfs.f_bavail ? vfs.f_bfree - vfs.f_bavail : 0;
    out.reserved_kb = reserved * frsize / 1024;

    int mfd = ::open(opt.mount.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (mfd < 0) {
        out.error = "open mount failed: " + std::string(strerror(errno));
        return false;
    }
    struct stat mst;
    if (::fstat(mfd, &mst) != 0) {
        int e = errno;
        ::close(mfd);
        out.error = "stat mount failed: " + std::string(strerror(e));
        return false;
    }
    ::close(mfd);
    struct stat st;
    if (::lstat(start.c_str(), &st) != 0) {
        out.error = "stat failed: " + std::string(strerror(errno));
        return false;
    }
    if (st.st_dev != mst.st_dev) {
        out.error = "path is on another filesystem";
        return false;
    }

    Ctx c(opt, cancel);
    c.root_dev = st.st_dev;
    c.total_kb = out.total_kb;
    c.used_kb = out.used_kb;
    c.free_kb = out.free_kb;
    c.reserved_kb = out.reserved_kb;
    c.cap = opt.max_nodes;
    c.t0 = monoMs();
    c.last_emit = 0; // elapsed 口径，从 0 开始
    Node root;
    root.path = start;
    root.mtime = (long long)st.st_mtime;
    root.kind = 'd';
    c.nodes.push_back(std::move(root));
    c.own = (uint64_t)st.st_blocks * 512; // du 会把目录自身占的块也算进合计

    std::string err;
    bool ok = false;
    if (opt.emit_depth <= 0)
        ok = scanOnly(c, start, err);
    else if (opt.emit_depth == 1)
        ok = scanLevel(c, start, err);
    else
        ok = scanTree(c, start, err);

    if (c.cancelled) {
        out.error = "cancelled";
        return false;
    }
    if (!ok) {
        out.error = err.empty() ? std::string("scan failed") : err;
        out.nodes = nlohmann::json::array();
        out.scan_ms = (int)c.elapsedMs();
        return false;
    }
    fillResult(c, out, true);
    return true;
}

std::string toJson(const Result& r) {
    nlohmann::json j;
    j["ok"] = r.ok;
    if (!r.error.empty()) j["error"] = r.error;
    j["mount"] = r.mount;
    j["path"] = r.path;
    j["total_kb"] = r.total_kb;
    j["used_kb"] = r.used_kb;
    j["free_kb"] = r.free_kb;
    j["reserved_kb"] = r.reserved_kb;
    j["bytes"] = r.bytes;
    j["files"] = r.files;
    j["dirs"] = r.dirs;
    j["entries"] = r.entries;
    j["scan_ms"] = r.scan_ms;
    j["ts_ms"] = r.ts_ms;
    j["truncated"] = r.truncated;
    j["truncated_reason"] = r.truncated_reason;
    j["state"] = r.done ? "done" : "running";
    j["skipped"] = r.skipped;
    j["nodes"] = r.nodes;
    return j.dump();
}

} // namespace rtstorage
