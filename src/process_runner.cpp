#include "process_runner.hpp"

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace tornado {

namespace {

void set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

void emit_lines(std::string& buffer, const LineCallback& cb) {
    size_t pos = 0;
    while (true) {
        size_t nl = buffer.find_first_of("\r\n", pos);
        if (nl == std::string::npos) {
            if (pos > 0) {
                buffer.erase(0, pos);
            }
            return;
        }
        std::string line = buffer.substr(pos, nl - pos);
        if (!line.empty() && cb) {
            cb(line);
        }
        pos = nl + 1;
        while (pos < buffer.size() && (buffer[pos] == '\r' || buffer[pos] == '\n')) {
            ++pos;
        }
    }
}

}  // namespace

ProcessResult run_process(
    const std::vector<std::string>& args,
    const std::atomic<bool>& cancel_flag,
    const LineCallback& on_line,
    bool capture_stdout
) {
    ProcessResult result;
    if (args.empty()) {
        result.stderr_text = "Empty argument list.";
        return result;
    }

    int stdout_pipe[2] = {-1, -1};
    int stderr_pipe[2] = {-1, -1};
    if (pipe(stdout_pipe) != 0 || pipe(stderr_pipe) != 0) {
        if (stdout_pipe[0] >= 0) {
            close(stdout_pipe[0]);
            close(stdout_pipe[1]);
        }
        result.stderr_text = "Failed to create process pipes.";
        return result;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(stdout_pipe[0]);
        close(stdout_pipe[1]);
        close(stderr_pipe[0]);
        close(stderr_pipe[1]);
        result.stderr_text = "fork() failed.";
        return result;
    }

    if (pid == 0) {
        // Isolate child in its own process group so cancel kills ffmpeg/subprocesses cleanly.
        setpgid(0, 0);
        dup2(stdout_pipe[1], STDOUT_FILENO);
        dup2(stderr_pipe[1], STDERR_FILENO);
        close(stdout_pipe[0]);
        close(stdout_pipe[1]);
        close(stderr_pipe[0]);
        close(stderr_pipe[1]);

        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const std::string& a : args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);

        execvp(argv[0], argv.data());
        _exit(127);
    }

    setpgid(pid, pid);
    close(stdout_pipe[1]);
    close(stderr_pipe[1]);
    set_nonblocking(stdout_pipe[0]);
    set_nonblocking(stderr_pipe[0]);

    bool out_open = true;
    bool err_open = true;
    bool sent_term = false;
    auto term_sent_at = std::chrono::steady_clock::time_point{};
    std::string line_buf;

    char buf[8192];
    while (out_open || err_open) {
        if (cancel_flag.load(std::memory_order_relaxed)) {
            result.cancelled = true;
            if (!sent_term) {
                kill(-pid, SIGTERM);
                sent_term = true;
                term_sent_at = std::chrono::steady_clock::now();
            } else if (std::chrono::steady_clock::now() - term_sent_at > std::chrono::seconds(2)) {
                kill(-pid, SIGKILL);
            }
        }

        struct pollfd pfds[2];
        nfds_t nfds = 0;
        if (out_open) {
            pfds[nfds++] = {stdout_pipe[0], POLLIN, 0};
        }
        if (err_open) {
            pfds[nfds++] = {stderr_pipe[0], POLLIN, 0};
        }

        int rc = poll(pfds, nfds, 100);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        for (nfds_t i = 0; i < nfds; ++i) {
            if ((pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
                continue;
            }
            int fd = pfds[i].fd;
            while (true) {
                ssize_t n = read(fd, buf, sizeof(buf));
                if (n > 0) {
                    if (fd == stdout_pipe[0]) {
                        if (capture_stdout) {
                            result.stdout_text.append(buf, static_cast<size_t>(n));
                        }
                        if (on_line) {
                            line_buf.append(buf, static_cast<size_t>(n));
                            emit_lines(line_buf, on_line);
                        }
                    } else {
                        if (result.stderr_text.size() < 65536) {
                            result.stderr_text.append(buf, static_cast<size_t>(n));
                        }
                        if (on_line) {
                            line_buf.append(buf, static_cast<size_t>(n));
                            emit_lines(line_buf, on_line);
                        }
                    }
                } else if (n == 0) {
                    if (fd == stdout_pipe[0]) {
                        out_open = false;
                    } else {
                        err_open = false;
                    }
                    break;
                } else {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    }
                    if (fd == stdout_pipe[0]) {
                        out_open = false;
                    } else {
                        err_open = false;
                    }
                    break;
                }
            }
        }
    }

    if (on_line && !line_buf.empty()) {
        on_line(line_buf);
    }

    close(stdout_pipe[0]);
    close(stderr_pipe[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }

    if (WIFEXITED(status)) {
        result.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        result.exit_code = 128 + WTERMSIG(status);
    }

    return result;
}

}  // namespace tornado
