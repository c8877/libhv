#pragma once
// RTNP v1 —— 反向通道协议（见 rtunnel/docs/design/rtunnel.md）
//
// 帧头固定 16 字节，大端：
//   magic[4] "RTNP" | version(1) | type(1) | flags(2) | stream_id(4) | length(2) | reserved(2)
// 字符串编码：u16 len + bytes（无 NUL）。

#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace rtnp {

// 帧格式版本：帧头布局变化时才 +1，解码器要求两端完全一致。
constexpr int      VERSION       = 1;
// 语义/载荷版本：HELLO 携带，relay 接受 >= PROTO_MIN_VERSION 的对端。
// 新增可选字段、新增帧类型不改这个版本；只有破坏性改动才 +1，并把
// PROTO_MIN_VERSION 抬到新值，让旧端明确知道不能再连。
constexpr int      PROTO_VERSION     = 2;
constexpr int      PROTO_MIN_VERSION = 1;
constexpr size_t   HEADER_SIZE   = 16;
constexpr uint16_t MAX_PAYLOAD   = 32768;   // 单帧 payload 上限（HELLO_ACK.max_payload）
constexpr uint32_t DEFAULT_CREDIT = 128 * 1024;
constexpr uint32_t LOW_WATER      = 64 * 1024;
constexpr uint32_t CONN_INFLIGHT  = 512 * 1024;
constexpr char     MAGIC[4]      = {'R', 'T', 'N', 'P'};

// ---------------------------------------------------------------- 帧头
// 布局只在这里定义：codec 的解帧器和管理面代理（proxy_util）都调这两个函数。
// 之前代理侧自己拼 "RTNP"+1，版本一改就会静默不兼容。

inline void put16be(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
inline void put32be(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}
inline uint16_t get16be(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
inline uint32_t get32be(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// 写帧头（out 至少 HEADER_SIZE 字节）；payload 由调用方紧跟其后写。
inline void encodeHeader(uint8_t* out, uint8_t type, uint16_t flags, uint32_t sid, uint16_t len) {
    memcpy(out, MAGIC, 4);
    out[4] = (uint8_t)VERSION;
    out[5] = type;
    put16be(out + 6, flags);
    put32be(out + 8, sid);
    put16be(out + 12, len);
    put16be(out + 14, 0);
}

// 校验并解析帧头；magic/version/reserved/长度上限任一不对返回 false。
inline bool decodeHeader(const uint8_t* in, uint8_t& type, uint16_t& flags, uint32_t& sid,
                         uint16_t& len) {
    if (memcmp(in, MAGIC, 4) != 0) return false;
    if (in[4] != (uint8_t)VERSION) return false;
    flags = get16be(in + 6);
    sid = get32be(in + 8);
    len = get16be(in + 12);
    if (get16be(in + 14) != 0) return false;
    if (len > MAX_PAYLOAD) return false;
    type = in[5];
    return true;
}

// type
enum Type : uint8_t {
    HELLO          = 0x01,
    HELLO_ACK      = 0x02,
    AUTH           = 0x03,
    AUTH_OK        = 0x04,
    AUTH_FAIL      = 0x05,
    PING           = 0x06,
    PONG           = 0x07,
    DEVICE_QUERY   = 0x08,
    DEVICE_STATUS  = 0x09,
    ERROR          = 0x0F,

    OPEN           = 0x10,
    OPEN_OK        = 0x11,
    OPEN_FAIL      = 0x12,
    DATA           = 0x13,
    WINDOW         = 0x14,
    CLOSE          = 0x15,
    RESET          = 0x16,
    RESIZE         = 0x17,   // 会话级：u16 cols + u16 rows（shell 终端尺寸）
    SPAWN_AGENT    = 0x18,   // 连接级：str devid
    SYSINFO_REQ    = 0x19,   // 连接级：空，B 要求 C 立即上报系统信息
    SYSINFO        = 0x1A,   // 连接级：str json（设备运行时/系统快照）
    CONFIG_SET     = 0x1B,   // 连接级：str json {ports?,shell?}，sid 作请求号
    CONFIG_ACK     = 0x1C,   // 连接级：str json {ok,...}，sid 回显请求号
    FILE_BEGIN     = 0x1D,   // B→C：str name + u64 size + str sha256；sid=传输号
    FILE_DATA      = 0x1E,   // B→C：原始字节；sid=传输号
    FILE_END       = 0x1F,   // B→C：str sha256；sid=传输号
    FILE_ACK       = 0x20,   // C→B：str json {ok,received,error}；sid 回显
    FILE_CHECK_REQ = 0x21,   // B→C：str dir + str name；sid=检查号
    FILE_CHECK_ACK = 0x22,   // C→B：str json {exists,size,sha256,error}
    TTY_LIST_REQ   = 0x29,   // B→C：无载荷
    TTY_LIST_ACK   = 0x2A,   // C→B：str json [{path,by_id}]
    TTY_CFG_SET    = 0x2B,   // B→C：str json [{path,enabled,baud,data_bits,parity,stop_bits}]
    METRICS_CFG    = 0x2C,   // B→C：str json 采样配置
    METRICS_STATUS = 0x2D,   // C→B：str json {applied,error}
    METRICS_QUERY  = 0x2E,   // B→C：str json {series,since_ts}
    METRICS_DATA   = 0x2F,   // C→B：str json {series,points,...}
    OTA_APPLY      = 0x30,   // B→C：str json {path,version,size,sha256}；sid=安装号
    OTA_APPLY_ACK  = 0x31,   // C→B：str json {ok,phase,error}（phase=verified|installed）
    OTA_CANCEL     = 0x32,   // B→C：无载荷（安装开始前有效）
    NET_REQ        = 0x33,   // B→C：str json {scope,proc,page,page_size,q,listen,utype,ipc_kind,refresh}；sid=请求号
    NET_INFO       = 0x34,   // C→B：str json 网络/IPC 快照；sid 回显请求号
    PROC_REQ       = 0x35,   // B→C：str json {op,sort,q,kernel,page,page_size,refresh,pid,signal}；sid=请求号
    PROC_INFO      = 0x36,   // C→B：str json 进程列表/详情/信号结果；sid 回显请求号
    WARM_REQ       = 0x37,   // B→C：str json {ttl_ms}；详情页打开期间续期，agent 后台预热缓存
    POWER_REQ      = 0x38,   // B→C：str json {action:"reboot"|"poweroff",delay_ms,password}；sid=请求号
    POWER_ACK      = 0x39,   // C→B：str json {ok,action,delay_ms,error}；sid 回显
    DIAG_REQ       = 0x3A,   // B→C：str json {max_mb}；sid=请求号
    DIAG_INFO      = 0x3B,   // C→B：str json {ok,name,size,sha256,error}；sid 回显
    DIAG_DATA      = 0x3C,   // C→B：原始字节（顺序拼接）；sid 回显
    DIAG_END       = 0x3D,   // C→B：str json {ok,size,sha256,error}；sid 回显
    STORAGE_REQ    = 0x3E,   // B→C：str json {mount,path,depth,force}；sid=请求号。
                             //   新 agent 只负责「确保后台任务在跑」，立即回当前快照
    STORAGE_INFO   = 0x3F,   // C→B：str json {ok,mount,total_kb,used_kb,...,error}；sid 回显
    STORAGE_DATA   = 0x40,   // C→B：原始字节，首字节 \\1=gzip / \\0=明文，顺序拼接；sid 回显
    STORAGE_END    = 0x41,   // C→B：str json {ok,size,error}；sid 回显
    RELAY_LIST     = 0x42,   // B→C：str json {servers,rev,allow_leave}；连接级
    RELAY_LIST_ACK = 0x43,   // C→B：str json {ok,rev,count,current,switching,error}
    EXEC_REQ       = 0x44,   // B→C：str json {argv,cwd,timeout_ms,max_bytes}；sid=请求号，不经过 shell
    EXEC_DATA      = 0x45,   // C→B：原始字节，首字节 0=stdout 1=stderr，顺序拼接；sid 回显
    EXEC_END       = 0x46,   // C→B：str json {ok,exit_code,signal,duration_ms,stdout_bytes,
                             //                     stderr_bytes,truncated,timed_out,error}；sid 回显
    // C→B：大分区后台扫描主动上报。分块是 u32 gen + u16 part + u16 total +
    //       u8 flags(bit0=gzip,bit1=done) + str key + bytes chunk，按 key 组装，gen 变了就重来。
    // 只在扫描中/完成时推，relay 按设备缓存，页面直接读 relay 不用等设备。
    STORAGE_SNAP   = 0x4B,
    SYSOP_REQ      = 0x4C,   // B→C：str json {op,params}；sid=请求号
    SYSOP_INFO     = 0x4D,   // C→B：str json {ok,op,data|error}；sid 回显
    // A→B：空载荷或 str json {q,offset,limit}；只返回该接入账号有权访问的在线设备
    DEVICE_LIST_REQ = 0x4E,
    // B→A：str json {total,offset,items:[{devid,online,version,arch,board,caps,...}]}
    DEVICE_LIST     = 0x4F,
    // A→B：str devid；返回单个设备的完整能力（含串口/允许端口/本地页）
    DEVICE_INFO_REQ = 0x50,
    DEVICE_INFO     = 0x51,  // B→A：str json {ok,device|error}
};

// 错误码
enum Err : uint16_t {
    OK                 = 0,
    UNAUTHORIZED       = 1,
    DEVICE_OFFLINE     = 2,
    TARGET_REFUSED     = 3,
    TIMEOUT            = 4,
    PROTOCOL_ERROR     = 5,
    LIMIT_EXCEEDED     = 6,
    ACL_DENIED         = 7,
    DEVICE_REPLACED    = 8,
    TARGET_NOT_ALLOWED = 9,
    CLOSE_TIMEOUT      = 10,
    CANCELLED          = 11,
    // 账号 Token（auth_type=2）
    TOKEN_EXPIRED      = 12,
    TOKEN_DISABLED     = 13,
    QUOTA_EXCEEDED     = 14,
    RATE_LIMITED       = 15,
    SESSION_LIMIT      = 16,
};

enum Role : uint8_t {
    ROLE_AGENT  = 1,
    ROLE_CLIENT = 2,
};

// AUTH 帧里的凭证类型（不是 TLS 状态，mTLS 由连接层单独判断）：
//   0 = 无凭证，仅 relay 拉起的按需 agent(a:<user>) 用
//   1 = 接入令牌 rtk-（client）；3 = 管理台内部代理（进程内密钥）
//   2 = 设备令牌 dtk-（agent），必须与设备指纹一起通过签到
constexpr uint8_t AUTH_RTK = 0x01;
constexpr uint8_t AUTH_DTK = 0x02;
constexpr uint8_t AUTH_INTERNAL_PROXY = 0x03;

struct Frame {
    uint8_t        type;
    uint16_t       flags;
    uint32_t       sid;
    uint16_t       len;
    const uint8_t* payload;
};

} // namespace rtnp
