// The multicam project: sources placed on one timeline, and the cut list.
//
// Global time runs on the main camera's clock, with 0 at the start of
// the programme and the main camera's clips sitting on whole output
// frames. That is what lets the export stream-copy the main camera:
// copied video can be neither rate-corrected nor shifted by part of a
// frame, so every other source (the master audio included) is fitted to
// it instead.
//
// Cuts are output frame numbers; sync offsets are seconds.

#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "look.h"
#include "sync.h"

namespace multicam {

inline constexpr int SCHEMA_VERSION = 1;

struct Source {
    std::string id;      // unique within the project
    std::string device;  // the angle; a device's clips share one tile
    std::string path;    // absolute in memory, relative in the file

    // From the probe. Source time counts from the file's start_time, as
    // mpv and ffmpeg's -ss do.
    bool has_video = false;
    bool has_audio = false;
    double duration = 0.0;
    double start_time = 0.0;
    int fps_num = 0, fps_den = 1;
    int width = 0, height = 0;  // as displayed, rotation applied
    std::string color_transfer;  // e.g. "bt709", "arib-std-b67" (HLG)
    // When the device says the recording began, seconds since 1970, or
    // 0 when the file doesn't say. Only differences between clips of
    // one device mean anything: every device's clock is set differently.
    double created = 0.0;

    // Placement: source_time = (t - offset) * rate + nudge.
    double offset = 0.0;      // global time of the source's first frame
    double rate = 1.0;        // source seconds per global second
    double confidence = 0.0;  // see audiosync::MIN_CONFIDENCE
    double nudge = 0.0;       // manual correction, seconds
    // Placed from the device's clock relative to its other clips, the
    // sound alone having been too little to find it (a very short clip).
    bool by_clock = false;
    // Quarter turns clockwise on top of what the file's own tag says,
    // 0..3: for a clip recorded with the phone's orientation misread.
    int turn = 0;
};

struct Cut {
    int frame;          // output frame where the angle changes
    std::string angle;  // device shown from here to the next cut
    bool operator==(const Cut &) const = default;
};

struct Project {
    int fps_num = 25, fps_den = 1;
    int width = 0, height = 0;
    std::string main_device;     // sets the output format; stream-copied
    // Quality of what the export encodes (x264/x265 CRF: lower is
    // better and larger). 0: the default, 18.
    int crf = 0;
    std::string master_audio;    // source id; its span is the programme
    std::string sync_reference;  // source id the others were aligned to
    std::vector<Source> sources;
    std::vector<Cut> cuts;  // sorted; the first is at frame 0
    // Colour correction per device; a device not listed is untouched.
    std::map<std::string, Look> looks;

    const Look &look(const std::string &device) const;
    // Whether the output is HDR: the main camera's longest clip decides.
    bool hdr_output() const;

    double fps() const { return static_cast<double>(fps_num) / fps_den; }
    const Source *source(const std::string &id) const;
};

// The one place global time turns into source time and back.
double source_time(const Source &s, double t);
double global_time(const Source &s, double source_t);

// Devices that have video, in first-appearance order: the grid's tiles.
std::vector<std::string> devices(const Project &p);

// Length of the programme: the master audio's span, or without one the
// span up to the last source's end.
int programme_frames(const Project &p);

// The clip of `device` that has a picture at `frame`, or null. A cut may
// only be made to an angle that has one; where a segment outlives its
// clip the programme shows black.
// The frames [first, last) of the programme a clip has a picture for:
// the one answer for the track, the cut rules, the preview layout and
// the export. (Two of them rounding differently would put a frame of
// black, or of the wrong clip, at a clip's edge in one and not the
// other.)
std::pair<int, int> clip_frames(const Project &p, const Source &s);

const Source *coverage(const Project &p, const std::string &device,
                       int frame);

// Index into p.cuts of the cut in force at `frame`.
int cut_at(const Project &p, int frame);

// --- import -------------------------------------------------------------

// Probe one file: streams, duration, frame rate, displayed size.
Source probe_source(const std::string &path);

// Probe and group the files into a project with nothing synced yet.
// Each input is {device, path}; an empty device is derived: the parent
// folder's name when the files come from several folders (one folder
// per camera), otherwise the file's own name. The main device is the
// video device with the most footage (a landscape one with at least
// half as much is preferred to an upright one); the master audio is the
// longest audio-only source, or else the longest source with audio.
// These are guesses: choose_roles overrides them.
Project import_sources(
    const std::vector<std::pair<std::string, std::string>> &inputs);

// The guess at the main camera: the video device with the most footage,
// unless that one is upright and a landscape one has at least half as
// much. Throws when nothing has video.
std::string guess_main_device(const Project &p);

// Make `main_device` the main camera (its longest clip sets the output's
// frame rate and size) and `master_audio` (a source id; empty for none)
// the master audio and the sync reference. Before syncing only: it
// resets the cuts, and offsets are relative to the reference. Throws
// on a camera or recording that is not there.
void choose_roles(Project &p, const std::string &main_device,
                  const std::string &master_audio);

using Progress =
    std::function<void(int done, int total, const std::string &label)>;

// Align every source to the master audio and place them all on the
// timeline. Sources that can't be aligned keep confidence 0.
void sync_sources(Project &p, const Progress &progress = nullptr,
                  const std::atomic<bool> *cancel = nullptr);

// Add recordings to a project that is already being edited: probe the
// files, sync them against the project's reference and place them on
// its timeline. Nothing already there moves: not the other sources,
// their nudges, the cuts or the programme's length. Files the project
// already has are skipped. A file's device is DEVICE when given, else
// its folder's name (its own name when it lies beside the project).
// Returns the ids added; the caller saves.
std::vector<std::string> add_sources(
    Project &p, const std::string &project_dir,
    const std::vector<std::pair<std::string, std::string>> &inputs,
    const Progress &progress = nullptr,
    const std::atomic<bool> *cancel = nullptr);

// Import, sync and save in one go: what "new project" means. Inputs are
// {device, path} as for import_sources. Refuses to overwrite an existing
// project file unless `replace` (a save dialog has already asked).
// Returns the project it saved.
Project create_project(
    const std::vector<std::pair<std::string, std::string>> &inputs,
    const std::string &project_path, const Progress &progress = nullptr,
    const std::atomic<bool> *cancel = nullptr, bool replace = false,
    const std::string &main_device = "",
    const std::string &master_audio = "");

// The pure half of sync_sources: turn alignments against the reference
// (keyed by source id; the reference itself needs no entry) into
// offsets and rates on the main camera's clock.
void place_on_timeline(Project &p,
                       const std::map<std::string, audiosync::Alignment> &found);

// --- project file -------------------------------------------------------

// `dir` is the project file's folder; source paths are stored relative
// to it so the project travels with the media.
std::string to_json(const Project &p, const std::string &dir);
Project from_json(const std::string &text, const std::string &dir);

void save(const Project &p, const std::string &path);
Project load(const std::string &path);

}  // namespace multicam
