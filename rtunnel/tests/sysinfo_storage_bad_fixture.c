#include "rt_plugin.h"
#include <stdlib.h>
#include <string.h>

static const char kUi[] = "{\"schema_version\":3,\"nav\":[{\"cards\":[{\"type\":\"table\",\"load\":\"mounts\",\"data_path\":\"rows\",\"page_size\":20,\"refresh_ms\":30000,\"columns\":[{\"key\":\"mount\"}]}]}]}";
static const char kOps[] = "[{\"name\":\"about\",\"write\":false}]";
static const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI, "sysinfo-storage", "存储", "1.3.18", "故意不完整的评测负例",
    kUi, kOps, "all", 0, 1, "benchmark", "agent", "1.0.0"
};

const rt_plugin_desc* rt_plugin_entry(void) { return &kDesc; }
int rt_plugin_init(const rt_host_api* host) { (void)host; return 0; }
char* rt_plugin_invoke(const char* op, const char* params_json) {
    (void)params_json;
    const char* result = strcmp(op, "about") == 0
        ? "{\"ok\":true,\"data\":{\"text\":\"negative\"}}"
        : "{\"ok\":true,\"data\":{\"rows\":[{\"mount\":\"/\",\"total_kb\":1}]}}";
    size_t n = strlen(result) + 1;
    char* out = (char*)malloc(n);
    if (out) memcpy(out, result, n);
    return out;
}
void rt_plugin_free(char* s) { free(s); }
