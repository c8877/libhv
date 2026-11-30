// agent_util 的实现：只放与业务无关的小函数。
#include "agent_util.hpp"

#include "agent_app.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include <pthread.h>

uint64_t wallMs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

uint64_t agentMonotonicMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

// 给 worker 线程起名，ps -L / proc 里能直接看出用途
void agentThreadName(const char* name) {
#if defined(__linux__)
    pthread_setname_np(pthread_self(), name);
#else
    (void)name;
#endif
}

void agentSampleCpu(AgentApp* app) {
    std::ifstream f("/proc/stat");
    if (!f) return;
    std::string line;
    std::vector<unsigned long long> tot, idl;
    while (std::getline(f, line)) {
        if (line.rfind("cpu", 0) != 0) break;
        unsigned long long v[8] = {0};
        int n = sscanf(line.c_str(), "%*s %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
        if (n < 4) continue;
        unsigned long long t = 0;
        for (int i = 0; i < 8; ++i) t += v[i];
        tot.push_back(t);
        idl.push_back(v[3] + v[4]);
    }
    if (tot.empty()) return;
    if (app->cpu_last_tot.size() == tot.size()) {
        app->cpu_usage = 0;
        app->cpu_cores.clear();
        for (size_t i = 0; i < tot.size(); ++i) {
            unsigned long long dt = tot[i] - app->cpu_last_tot[i];
            unsigned long long di = idl[i] - app->cpu_last_idle[i];
            double u = dt > 0 ? 100.0 * (double)(dt - di) / (double)dt : 0.0;
            if (i == 0)
                app->cpu_usage = u;
            else
                app->cpu_cores.push_back(u);
        }
    }
    app->cpu_last_tot = tot;
    app->cpu_last_idle = idl;
}
