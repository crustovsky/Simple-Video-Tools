// The multicam editor window.

#pragma once

#include <string>

namespace multicam {

// Open the project and run the UI until the window closes. With a
// non-empty `smoke_ppm` the window stays hidden, a second of playback
// runs, the last frame is written there as a PPM, and the function
// returns: the UI's self-test. Returns the process exit code.
int run_app(const std::string &project_path, const std::string &smoke_ppm);

}  // namespace multicam
