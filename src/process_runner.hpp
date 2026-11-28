#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace tornado {

struct ProcessResult {
    int exit_code = -1;
    bool cancelled = false;
    std::string stdout_text;
    std::string stderr_text;
};

using LineCallback = std::function<void(const std::string& line)>;

ProcessResult run_process(
    const std::vector<std::string>& args,
    const std::atomic<bool>& cancel_flag,
    const LineCallback& on_line = nullptr,
    bool capture_stdout = true
);

}  // namespace tornado
