// SQLite 语句的 RAII 封装。
//
// 仓库里 300 多处手工 prepare/finalize：每条提前返回的路径都要记得释放，绑定还要自己
// 维护 idx，改 SQL 时很容易错位。这里只消除这一层样板，SQL 与取值方式都不变：
//   DbStmt q(db_, sql);   if (!q.ok()) return false;
//   q.b(name).b(id);      while (q.row()) { ... dbColText(q.get(), 0) ... }
#pragma once

#include "sqlite3.h"

#include <string>

class DbStmt {
public:
    DbStmt(sqlite3* db, const std::string& sql) {
        ok_ = sqlite3_prepare_v2(db, sql.c_str(), -1, &st_, nullptr) == SQLITE_OK;
    }
    ~DbStmt() {
        if (st_) sqlite3_finalize(st_);
    }
    DbStmt(const DbStmt&) = delete;
    DbStmt& operator=(const DbStmt&) = delete;

    bool ok() const { return ok_; }
    sqlite3_stmt* get() const { return st_; }

    // 依次绑定：序号自己数，不用再维护 idx；超过 SQL 里的占位符数时 sqlite 会忽略
    DbStmt& b(const std::string& v) {
        if (st_) sqlite3_bind_text(st_, ++n_, v.c_str(), -1, SQLITE_TRANSIENT);
        return *this;
    }
    DbStmt& b(const char* v) {
        if (st_) sqlite3_bind_text(st_, ++n_, v ? v : "", -1, SQLITE_TRANSIENT);
        return *this;
    }
    DbStmt& b(long long v) {
        if (st_) sqlite3_bind_int64(st_, ++n_, v);
        return *this;
    }
    DbStmt& b(int v) { return b((long long)v); }

    // 取一行 / 执行完（语义同 sqlite3_step 的返回值）
    bool row() { return st_ && sqlite3_step(st_) == SQLITE_ROW; }
    bool done() { return st_ && sqlite3_step(st_) == SQLITE_DONE; }

private:
    sqlite3_stmt* st_ = nullptr;
    int           n_ = 0;
    bool          ok_ = false;
};
