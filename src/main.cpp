#include <curl/curl.h>

#include "config.hpp"
#include "job_manager.hpp"
#include "server.hpp"

int main() {
    curl_global_init(CURL_GLOBAL_ALL);
    tornado::Config cfg = tornado::Config::from_env();
    int rc = 0;
    {
        tornado::JobManager manager(cfg);
        rc = tornado::run_server(cfg, manager);
    }
    curl_global_cleanup();
    return rc;
}
