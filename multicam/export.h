// Export: the whole programme, cut by cut, rendered from the originals.
//
// The main camera's segments go through core's smart render (stream copy
// between keyframes, re-encode only at the edges). Other angles are
// re-encoded to match the main camera, scaled and padded to its frame.
// Stretches with no picture are black. Every part is an MPEG-TS file of
// an exact frame count; they are joined with the concat: protocol and
// the master audio is laid over the result.

#pragma once

#include <atomic>
#include <cstddef>
#include <string>
#include <vector>

#include "project.h"

namespace multicam {

// A run of output frames [first, last) that comes from one place: a clip,
// or nowhere (black).
struct Piece {
    int first, last;
    const Source *source;  // null: no angle has a picture here
    bool operator==(const Piece &) const = default;
};

// The programme as pieces: each cut segment, split where its angle's
// clips begin and end. They tile [0, programme_frames) exactly.
std::vector<Piece> plan_pieces(const Project &p);

// Render the programme to `out_path` (.mp4, .mkv or .mov). Re-encoded
// parts are kept in <project_dir>/proxies/render and reused by the next
// export, so after a tweak only what changed is rendered again.
// progress(done, total, label) counts output frames. Throws
// cutter::ExportCancelled when *cancel fires, std::runtime_error on
// anything else; a failed export leaves no output file.
//
// More than `join_limit` parts are laid end to end in one file before
// the join (see join_inputs in export.cpp); tests lower it.
// `first` and `last` export only frames [first, last) of the programme
// (last < 0: to the end), for a quick look at one stretch.
void export_programme(const Project &p, const std::string &project_dir,
                      const std::string &out_path,
                      const Progress &progress = nullptr,
                      const std::atomic<bool> *cancel = nullptr,
                      size_t join_limit = 200, int first = 0, int last = -1);

// Why the main camera's picture is encoded anew in an export instead of
// copied, leaving looks and turns aside; empty when it can be copied.
// Reads the start of its longest clip (a second or so).
std::string main_copy_blocker(const Project &p,
                              const std::atomic<bool> *cancel = nullptr);

// Re-encoded pieces are rendered in stretches of this many programme
// frames at most, each its own cached part, so that moving a cut renders
// again only the stretches next to it.
inline constexpr int RENDER_CHUNK = 750;

}  // namespace multicam
