// Preview proxies and the mpv playlist that shows them as one grid.
//
// Every angle gets a small constant-frame-rate H.264 proxy with a short
// GOP, all the same tile size, the source's clock rate baked in. The
// master audio becomes one audio file spanning exactly the programme.
// Proxies are a cache next to the project (proxies/), named by a hash of
// what went into them; they are never exported.
//
// Preview is ONE mpv instance playing an EDL with a stream per device
// (clips placed by black filler) plus the audio, stacked by lavfi-complex.
// Separate players would run on separate clocks and drift.

#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "project.h"

namespace multicam {

// Black filler comes in chunks of this many seconds, repeated as needed.
inline constexpr int FILLER_SECONDS = 600;

struct Grid {
    int tile_w = 0, tile_h = 0;
    int cols = 0, rows = 0;
    std::vector<std::string> devices;  // tile order, row by row
};

// Tile size and arrangement: the output's aspect, 540 lines for up to
// four angles and 360 beyond, as square a grid as fits them.
Grid grid_for(const Project &p);

struct ProxySet {
    std::string dir;                  // <project dir>/proxies
    std::vector<std::string> video;   // parallel to Project::sources; ""
                                      // for sources without video
    std::vector<std::string> legacy;  // likewise: the name a copy made
                                      // by an earlier version would have
    std::string audio;                // "" without a master audio
    std::string black;
    std::string edl;
};

// Where each proxy lives. Names change when the source file, its sync
// rate, the tile size or the frame rate change, so stale ones are simply
// never found.
ProxySet proxy_paths(const Project &p, const Grid &g,
                     const std::string &project_dir);

// Build whatever is missing and write the EDL. progress(done, total,
// label) counts output frames across all the work. Throws
// cutter::ExportCancelled when *cancel fires; half-written files are
// removed.
void build_proxies(const Project &p, const Grid &g, const ProxySet &set,
                   const Progress &progress = nullptr,
                   const std::atomic<bool> *cancel = nullptr);

// The ffmpeg audio filter that turns the master audio source into the
// programme's audio: on the main camera's clock, starting at global
// time 0, exactly the programme long, 48 kHz. Preview and export share it.
std::string programme_audio_filter(const Project &p, const Source &master);

// Scale-and-pad filter fitting any picture into width x height.
std::string fit_filter(int width, int height);

// Identity of a file as far as a cache cares: where it is relative to
// the project, and its size. Not the absolute path and not the mtime,
// so a project folder that is moved or copied to another machine keeps
// its preview copies and rendered parts. Throws when the file is gone.
std::string file_key(const std::string &path, const std::string &project_dir);

// 16 hex digits of FNV-1a: enough to tell cache entries apart.
std::string hash_hex(const std::string &text);

// The mpv EDL: one video stream per device in grid order, then the
// master audio. Pure; build_proxies writes it to set.edl.
std::string edl_text(const Project &p, const Grid &g, const ProxySet &set);

// The lavfi-complex graph stacking vid1..vidN into the grid and routing
// the audio, if there is any. Each tile passes through its device's
// look on the way, so a look shows at once and needs no new proxies.
std::string lavfi_graph(const Grid &g, bool has_audio,
                        const std::map<std::string, Look> &looks = {});

// The look that brings device `from` to resemble device `to`, measured
// on their preview copies at moments both were recording (the sync
// says which those are). Throws when they never overlap or a preview
// copy is missing.
Look match_devices(const Project &p, const ProxySet &set,
                   const std::string &from, const std::string &to,
                   const std::atomic<bool> *cancel = nullptr);

}  // namespace multicam
