// 系统配置的进程内缓存。
//
// 运行期读配置非常频繁（告警、上传上限、作业窗口、令牌策略…），每次都查 SQLite
// 既慢又会跟写事务抢锁，所以启动时整份读进内存，写入时「先落库再更新缓存」。
// 缓存的读写都在这一个对象里，外面只拿 intOf/strOf/snapshot 的副本。
#pragma once

#include <map>
#include <mutex>
#include <string>

class AdminDb;

class AdminSettings {
public:
    // 从库里重新读一遍。defaults 是 schema 里的缺省值（库里没有的键用它），
    // 也可以塞进「不在设置页展示、但要随重启恢复」的内部键。
    void load(AdminDb& db, const std::map<std::string, std::string>& defaults);

    // 写库 + 同步缓存；写库失败时缓存不动，保证内存与库一致
    bool set(AdminDb& db, const std::string& key, const std::string& val,
             const std::string& by);

    int         intOf(const std::string& key, int def) const;
    std::string strOf(const std::string& key, const std::string& def) const;

    // 整份副本（设置页 GET 要按权限过滤后再下发）
    std::map<std::string, std::string> snapshot() const;

private:
    mutable std::mutex mu_;
    std::map<std::string, std::string> map_;
};
