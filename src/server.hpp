#pragma once

#include "config.hpp"
#include "job_manager.hpp"

namespace tornado {

int run_server(const Config& cfg, JobManager& manager);

}  // namespace tornado
