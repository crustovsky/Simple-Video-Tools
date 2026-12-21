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
void export_programme(const Project &p, const std::string &project_dir,
                      const std::string &out_path,
                      const Progress &progress = nullptr,
                      const std::atomic<bool> *cancel = nullptr,
                      size_t join_limit = 200);

}  // namespace multicam
