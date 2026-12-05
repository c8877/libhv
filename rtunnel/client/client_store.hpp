#pragma once
// client 本地配置：~/.rtunnel/client.db（SQLite）。
// 只存控制台可编辑的参数；令牌按明文保存，目录 0700、文件 0600。

#include <string>
#include <utility>
#include <vector>

struct sqlite3;

struct ClientStoredForward {
    std::string host;
    int         listen_port = 0;
    std::string devid;
    int         target_port = 0;
};

// 开发者自己收进 client.db 的设备（relay 只报在线设备，离线设备靠这张表留档）。
struct ClientStoredDevice {
    std::string devid;
    std::string name;       // 备注名，列表优先显示
    std::string note;
    std::string last_seen;  // 最近一次看到在线的墙钟时间（YYYY-MM-DD HH:MM:SS）
    std::string last_ip;
    std::string prefs;      // 每台设备上次使用的参数（JSON 对象字符串）
    long long   saved_at = 0;
};

struct ClientStoredConfig {
    std::string token;
    std::string server;     // "host:port,host2:port2"（tunnel_format_endpoints 的格式）
    int         port = 18443;   // relay 隧道端口；部署包统一 18443（管理台是 9443）
    std::string socks;      // "127.0.0.1:1080" / "unix:/path"，空=未启用
    std::string tty;        // devid:/dev/ttyUSB0@115200,8N1:/tmp/link
    std::vector<ClientStoredForward> forwards;
};

std::string clientDefaultDbPath();

class ClientStore {
public:
    ~ClientStore();

    bool open(const std::string& path, std::string& err);
    bool load(ClientStoredConfig& cfg, std::string& err);
    bool set(const std::string& key, const std::string& value, std::string& err);
    bool setMany(const std::vector<std::pair<std::string, std::string>>& items, std::string& err);
    bool saveForwards(const std::vector<ClientStoredForward>& forwards, std::string& err);
    bool loadDevices(std::vector<ClientStoredDevice>& out, std::string& err);
    // devid 已存在时只更新名字/备注/参数与最近一次在线信息，saved_at 保留首次收藏时间
    bool saveDevice(const ClientStoredDevice& d, std::string& err);
    bool deleteDevice(const std::string& devid, std::string& err);
    const std::string& path() const { return path_; }

private:
    bool exec(const char* sql, std::string& err);
    bool begin(std::string& err);
    void rollback();

    sqlite3*    db_ = nullptr;
    std::string path_;
};
