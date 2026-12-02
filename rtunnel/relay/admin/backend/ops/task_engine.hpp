// 任务引擎：一个线程、一张待办表、一组按顺序推进的阶段。
//
// 每一行任务的状态都在 tasks 表里：status + next_run_ms 决定这次该做什么，
// 所以 start（queued -> 起传输）与 poll（running -> 查进度）不是两个接口，
// 而是同一次 tick 内的状态分支。拆成接口要每 tick 扫两遍表、再加一套 claim
// 协议，行为不会变；见 rtunnel/docs/design/tasks.md §6。
//
// 阶段顺序固定：批次（batch=true）先跑，行级后跑。同一 tick 里刚被释放的
// 批次因此能立刻推进，不用等下一秒。
#pragma once

#include <functional>
#include <string>
#include <utility>
#include <vector>

struct TaskStage {
    std::string                        name;
    bool                               batch;
    std::function<void(long long now)> tick;

    // C++11 里带默认成员初始化的结构不是聚合，显式构造
    TaskStage(std::string n, bool b, std::function<void(long long)> f)
        : name(std::move(n)), batch(b), tick(std::move(f)) {}
};

class TaskEngine {
public:
    void add(TaskStage s) { stages_.push_back(std::move(s)); }

    // 按「批次 -> 行级」的顺序推进一次；每个阶段的异常各自隔离，
    // 一个 kind 抛异常不会拖住其他 kind 的下一次 tick。
    void tick(long long now);

    size_t size() const { return stages_.size(); }

private:
    std::vector<TaskStage> stages_;
};
