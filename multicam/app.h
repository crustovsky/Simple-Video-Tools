// The multicam editor window.

#pragma once

#include <string>

namespace multicam {

// Open the project and run the UI until the window closes. Returns the
// process exit code.
//
// With a non-empty `smoke_ppm` this is the UI's self-test: the window
// stays hidden, the last frame drawn is written there as a PPM, and the
// function returns. Without a script it plays three seconds; with one
// (see Script in app.cpp: key names and millisecond waits) it presses
// those keys and stops when they are done.
int run_app(const std::string &project_path, const std::string &smoke_ppm,
            const std::string &smoke_script);

}  // namespace multicam
