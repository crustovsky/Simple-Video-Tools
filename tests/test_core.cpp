// core/: the subprocess runner and the binary lookup, against /bin/sh.

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>

#include <signal.h>

#include <catch2/catch_test_macros.hpp>

#include "paths.h"
#include "subprocess.h"

namespace {

using Clock = std::chrono::steady_clock;

double seconds_since(Clock::time_point t) {
    return std::chrono::duration<double>(Clock::now() - t).count();
}

bool alive(const std::string &pid) {
    return kill(static_cast<pid_t>(std::stol(pid)), 0) == 0;
}

}  // namespace

TEST_CASE("run captures both streams and the exit status") {
    const subprocess::RunResult r =
        subprocess::run({"/bin/sh", "-c", "echo out; echo err >&2; exit 3"});
    CHECK(r.status == 3);
    CHECK(r.out == "out\n");
    CHECK(r.err == "err\n");
    // A lot on both at once: one loop drains them, so neither blocks.
    const subprocess::RunResult big = subprocess::run(
        {"/bin/sh", "-c",
         "i=0; while [ $i -lt 20000 ]; do echo 0123456789; "
         "echo 0123456789 >&2; i=$((i+1)); done"});
    CHECK(big.status == 0);
    CHECK(big.out.size() == 220000);
    CHECK(big.err.size() == 220000);
    CHECK(subprocess::run({"/nonexistent/binary"}).status == 127);
}

TEST_CASE("children get no terminal to read keys from") {
    CHECK(subprocess::run({"/bin/sh", "-c", "read x; echo \"[$x]\""}).out ==
          "[]\n");
}

TEST_CASE("cancel ends a child that is still running") {
    std::atomic<bool> cancel{false};
    bool cancelled = false;
    std::thread stop([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        cancel = true;
    });
    const Clock::time_point start = Clock::now();
    const subprocess::RunResult r = subprocess::run_streaming(
        {"/bin/sh", "-c", "exec sleep 30"}, nullptr, &cancel, &cancelled);
    stop.join();
    CHECK(cancelled);
    CHECK(r.status == 128 + SIGTERM);
    CHECK(seconds_since(start) < 5.0);
}

TEST_CASE("a child that ignores SIGTERM is killed two seconds later") {
    std::atomic<bool> cancel{false};
    bool cancelled = false;
    std::string pid;
    const Clock::time_point start = Clock::now();
    // It says its pid, ignores the polite signal and keeps writing, so
    // the wait loop turns over as fast as it can: the two seconds must
    // come from the clock, not from counting rounds.
    const subprocess::RunResult r = subprocess::run_streaming(
        {"/bin/sh", "-c",
         "trap '' TERM; echo $$; while :; do echo x; done"},
        [&](std::string_view line) {
            if (pid.empty())
                pid = std::string(line);
            cancel = true;
        },
        &cancel, &cancelled);
    const double took = seconds_since(start);
    CHECK(cancelled);
    CHECK(r.status == 128 + SIGKILL);
    CHECK(took > 1.5);
    CHECK(took < 6.0);
    REQUIRE(!pid.empty());
    CHECK_FALSE(alive(pid));
}

TEST_CASE("a callback that throws leaves no child behind") {
    std::string pid;
    CHECK_THROWS_AS(
        subprocess::run_streaming(
            {"/bin/sh", "-c", "echo $$; exec sleep 30"},
            [&](std::string_view line) {
                pid = std::string(line);
                throw std::runtime_error("from the callback");
            },
            nullptr, nullptr),
        std::runtime_error);
    REQUIRE(!pid.empty());
    CHECK_FALSE(alive(pid));  // killed and reaped, not left as a zombie
}

TEST_CASE("the binary lookup honours both override names") {
    unsetenv("SVT_FFMPEG");
    unsetenv("TRIMMER_FFMPEG");
    setenv("TRIMMER_FFMPEG", "/bin/sh", 1);
    CHECK(paths::binary_path("ffmpeg") == "/bin/sh");
    setenv("SVT_FFMPEG", "/bin/true", 1);  // the new name wins
    CHECK(paths::binary_path("ffmpeg") == "/bin/true");
    setenv("SVT_FFMPEG", "/nonexistent/ffmpeg", 1);
    CHECK_THROWS(paths::binary_path("ffmpeg"));
    unsetenv("SVT_FFMPEG");
    unsetenv("TRIMMER_FFMPEG");
    CHECK_THROWS(paths::binary_path("no-such-binary-anywhere"));
}
