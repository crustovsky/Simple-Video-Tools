// How a camera's picture is corrected to sit with the others: a white
// balance shift and the basic tone controls, per device, plus a quarter
// turn per clip for recordings whose orientation tag is wrong.
//
// Numbers in the project file, never corrected copies of the footage:
// the preview applies them as it plays and the export as it renders.
// This is correction, not grading; there are no curves, masks or LUTs.

#pragma once

#include <array>
#include <string>
#include <vector>

namespace multicam {

struct Look {
    double warmth = 0.0;      // -1 cooler .. +1 warmer (red against blue)
    double tint = 0.0;        // -1 greener .. +1 more magenta
    double brightness = 0.0;  // added after contrast, -0.5 .. 0.5
    double contrast = 1.0;    // around mid grey, 0.5 .. 2
    double saturation = 1.0;  // 0 grey .. 2
    bool neutral() const { return *this == Look{}; }
    bool operator==(const Look &) const = default;
};

// The ffmpeg filter chain for a look, ending in a comma, or "" for a
// neutral one. The same chain runs in the preview and in the export,
// so what is judged in the editor is what comes out. `fine` works at
// 16 bits per channel (export); without it at 8 (preview, where the
// picture is small and must play in real time).
std::string look_filter(const Look &look, bool fine);

// The filter for `turns` extra quarter turns clockwise (any integer),
// ending in a comma, or "".
std::string turn_filter(int turns);

// HDR (PQ or HLG) down to SDR BT.709, ending in a comma. Needs ffmpeg
// built with zimg.
bool is_hdr(const std::string &transfer);
std::string tonemap_filter(const std::string &transfer);

// What the pixels of some pictures add up to, for matching one camera
// to another: sums, so that pictures can be added one at a time.
struct ColourStats {
    std::array<double, 3> sum{};   // of R, G, B, each 0..1
    std::array<double, 6> prod{};  // of RR, RG, RB, GG, GB, BB
    int samples = 0;
};

// Stats over packed RGB24 pixels; several pictures may be accumulated
// by passing the previous result as `into`.
ColourStats colour_stats(const std::vector<unsigned char> &rgb,
                         ColourStats into = {});

// The look that makes pictures with stats `from` resemble those with
// stats `to`: both taken at the same moments of the same scene, as two
// synced cameras give. A starting point to adjust by eye; the cameras
// frame the scene differently, so it cannot be exact.
Look match_look(const ColourStats &from, const ColourStats &to);

// What look_filter does to one pixel (R, G, B in 0..1), for tests and
// for matching.
std::array<double, 3> apply_look(const Look &look, std::array<double, 3> rgb);

}  // namespace multicam
