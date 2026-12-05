#ifdef RTUNNEL_ROOT_HELPER
#include "sysop_service.hpp"
#include <cstdio>
#include <cstring>
#include <string>
int main(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "--helper-id") == 0) {
        puts(rtsysop::rootHelperId());
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        puts(rtsysop::rootHelperId());
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "--sysop-root") == 0 && strcmp(argv[2], "--socket") == 0)
        return rtsysop::runRootHelper(argv[3]);
    fputs("仅支持 --sysop-root --socket PATH 或 --helper-id\n", stderr);
    return 2;
}
#else
#include "agent_app.hpp"
int main(int argc, char** argv) {
    AgentApp app;
    return app.run(argc, argv);
}
#endif
