// Shared by the tests that run real ffmpeg and mpv.

#pragma once

#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>

#include <stdlib.h>

#include <catch2/catch_test_macros.hpp>

namespace support {

// A directory of its own for one test, removed afterwards. mkdtemp, so
// two runs at once (ctest here, makepkg's check() there) never share one.
struct TmpDir {
    std::filesystem::path path;
    explicit TmpDir(const std::string &prefix) {
        std::string tmpl =
            (std::filesystem::temp_directory_path() / (prefix + "-XXXXXX"))
                .string();
        if (!mkdtemp(tmpl.data()))
            throw std::runtime_error("mkdtemp failed");
        path = tmpl;
    }
    ~TmpDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    TmpDir(const TmpDir &) = delete;
    TmpDir &operator=(const TmpDir &) = delete;
};

// A test that cannot get its tools or build its media is skipped on a
// developer's machine, but must fail where the tools are known to be
// there (CI sets SVT_REQUIRE_TOOLS): a skip there would hide a broken
// build behind a green check.
#define SKIP_UNLESS_REQUIRED(why)                                          \
    do {                                                                   \
        if (std::getenv("SVT_REQUIRE_TOOLS"))                              \
            FAIL(why);                                                     \
        SKIP(why);                                                         \
    } while (0)

}  // namespace support
