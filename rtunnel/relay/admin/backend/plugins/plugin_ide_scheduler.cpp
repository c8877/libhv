#include "core/admin_server.hpp"
#include "plugins/plugin_ide_pipeline.hpp"

void AdminServer::idePipelineTick(long long now) {
    pluginidepipeline::tick(deps(), now, ide_requests_, ide_workers_);
}
