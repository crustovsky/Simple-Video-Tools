// The multicam editor window.

#pragma once

#include <string>

struct GLFWwindow;

namespace multicam {

// Open the project and run the UI until the window closes. Returns the
// process exit code.
//
// With a non-empty `smoke_ppm` this is the UI's self-test: the window
// stays hidden, the last frame drawn is written there as a PPM, and the
// function returns. Without a script it plays three seconds; with one
// (see Script in app.cpp: key names and millisecond waits) it presses
// those keys and stops when they are done.
//
// Returns REOPEN when the project changed in a way the running session
// cannot take in (recordings were added: another camera in the grid,
// other preview copies): it has been saved, and the caller runs the
// editor on it again.
inline constexpr int REOPEN = 75;
int run_app(const std::string &project_path, const std::string &smoke_ppm,
            const std::string &smoke_script);

// The window for starting without a project: make one from recordings
// or open one. Returns the project to open, or empty if the window was
// closed. With `smoke_ppm` it draws a few hidden frames, writes the last
// as a PPM and returns empty.
std::string run_launcher(const std::string &smoke_ppm);

// A small window with `text` and a Close button: for a failure that
// would otherwise only reach a terminal nobody is looking at.
void show_error(const std::string &text);


}  // namespace multicam
