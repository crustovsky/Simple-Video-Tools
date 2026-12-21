#include "subprocess.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

namespace subprocess {

namespace {

// Both ends O_CLOEXEC from birth: another thread can fork() between our
// pipe creation and the parent-side closes, and a write end leaking into
// that unrelated child would hold off EOF on our read end for as long as
// it lives, hanging the poll loop below. dup2 in our own child clears the
// flag on the stdio copies, so exec still inherits those.
struct Pipe {
    int r = -1, w = -1;
    Pipe() {
        int fds[2];
        if (pipe2(fds, O_CLOEXEC) != 0)
            throw std::runtime_error("pipe2() failed");
        r = fds[0];
        w = fds[1];
    }
    ~Pipe() {
        close_end(r);
        close_end(w);
    }
    static void close_end(int &fd) {
        if (fd >= 0) {
            close(fd);
            fd = -1;
        }
    }
};

}  // namespace

std::string join(const std::vector<std::string> &cmd) {
    std::string s;
    for (const std::string &a : cmd) {
        if (!s.empty())
            s += ' ';
        s += a;
    }
    return s;
}

namespace {

// Shared engine: capture stderr, hand raw stdout chunks to on_stdout_data.
RunResult run_impl(
    const std::vector<std::string> &cmd,
    const std::function<void(std::string_view)> &on_stdout_data,
    const std::atomic<bool> *cancel, bool *cancelled);

}  // namespace

RunResult run(const std::vector<std::string> &cmd) {
    RunResult r = run_impl(
        cmd, nullptr, nullptr, nullptr);
    return r;
}

RunResult run_sink(
    const std::vector<std::string> &cmd,
    const std::function<void(std::string_view)> &on_stdout_data,
    const std::atomic<bool> *cancel, bool *cancelled) {
    return run_impl(cmd, on_stdout_data, cancel, cancelled);
}

RunResult run_streaming(
    const std::vector<std::string> &cmd,
    const std::function<void(std::string_view)> &on_stdout_line,
    const std::atomic<bool> *cancel, bool *cancelled) {
    std::string captured, line_buf;
    auto on_data = [&](std::string_view chunk) {
        captured.append(chunk);
        if (!on_stdout_line)
            return;
        line_buf.append(chunk);
        size_t nl;
        while ((nl = line_buf.find('\n')) != std::string::npos) {
            on_stdout_line(std::string_view(line_buf.data(), nl));
            line_buf.erase(0, nl + 1);
        }
    };
    RunResult r = run_impl(cmd, on_data, cancel, cancelled);
    r.out = std::move(captured);
    return r;
}

namespace {

RunResult run_impl(
    const std::vector<std::string> &cmd,
    const std::function<void(std::string_view)> &on_stdout_data,
    const std::atomic<bool> *cancel, bool *cancelled) {
    Pipe out_pipe, err_pipe;

    std::vector<char *> argv;
    argv.reserve(cmd.size() + 1);
    for (const std::string &a : cmd)
        argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);

    pid_t pid = fork();
    if (pid < 0)
        throw std::runtime_error("fork() failed");
    if (pid == 0) {
        dup2(out_pipe.w, STDOUT_FILENO);
        dup2(err_pipe.w, STDERR_FILENO);
        // ffmpeg reads keys from an inherited terminal ('q' quits, and it
        // switches the tty to raw mode); give children no stdin at all.
#ifdef __linux__
        // If the app dies (a crash, a kill), take the child with it.
        prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0)
            dup2(nul, STDIN_FILENO);
        // The originals (and the read ends) are O_CLOEXEC; exec drops them.
        execvp(argv[0], argv.data());
        std::fprintf(stderr, "exec %s: %s\n", argv[0], std::strerror(errno));
        _exit(127);
    }
    Pipe::close_end(out_pipe.w);
    Pipe::close_end(err_pipe.w);

    RunResult result{0, "", ""};
    bool terminated = false, killed = false;
    std::chrono::steady_clock::time_point terminated_at;
    // Whatever way this function is left with the child still running
    // (a callback that throws, poll failing), the child is killed and
    // reaped: never a zombie, never an ffmpeg rendering for nobody.
    struct Reaper {
        pid_t pid;
        bool armed = true;
        ~Reaper() {
            if (!armed)
                return;
            kill(pid, SIGKILL);
            int status = 0;
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
        }
    } reaper{pid};
    // Streams point at the Pipe fds, so any exit path (including the
    // poll-error break below) leaves cleanup to the Pipe destructors.
    struct Stream {
        int *fd;
        std::string *sink;
        bool is_stdout;
    } streams[2] = {{&out_pipe.r, &result.out, true},
                    {&err_pipe.r, &result.err, false}};
    int open_count = 2;

    while (open_count > 0) {
        if (cancel && cancel->load() && !terminated) {
            kill(pid, SIGTERM);
            terminated = true;
            terminated_at = std::chrono::steady_clock::now();
        }
        // A child stuck in uninterruptible IO (dead network mount) can
        // outlive SIGTERM; escalate after two seconds so a cancel can't
        // hang the caller forever. By the clock: poll returns at once
        // while the child is still writing, so rounds say nothing.
        if (terminated && !killed &&
            std::chrono::steady_clock::now() - terminated_at >
                std::chrono::seconds(2)) {
            kill(pid, SIGKILL);
            killed = true;
        }
        pollfd fds[2];
        int n = 0;
        for (Stream &s : streams)
            if (*s.fd >= 0)
                fds[n++] = {*s.fd, POLLIN, 0};
        if (poll(fds, n, 200) < 0) {
            if (errno == EINTR)
                continue;
            // Can't watch the child any more; don't wait on it blind.
            kill(pid, SIGKILL);
            break;
        }
        n = 0;
        for (Stream &s : streams) {
            if (*s.fd < 0)
                continue;
            pollfd &pfd = fds[n++];
            if (!(pfd.revents & (POLLIN | POLLHUP)))
                continue;
            char buf[65536];
            ssize_t got = read(*s.fd, buf, sizeof buf);
            if (got > 0) {
                std::string_view chunk(buf, static_cast<size_t>(got));
                if (s.is_stdout && on_stdout_data) {
                    if (!terminated)
                        on_stdout_data(chunk);
                } else {
                    s.sink->append(chunk);
                }
            } else if (got == 0 || (got < 0 && errno != EINTR)) {
                Pipe::close_end(*s.fd);
                open_count--;
            }
        }
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    reaper.armed = false;
    if (WIFEXITED(status))
        result.status = WEXITSTATUS(status);
    else if (WIFSIGNALED(status))
        result.status = 128 + WTERMSIG(status);
    if (cancelled)
        *cancelled = terminated;
    return result;
}

}  // namespace

}  // namespace subprocess
