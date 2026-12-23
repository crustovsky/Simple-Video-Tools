#include "proxy.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <sys/stat.h>

#include "cutter.h"
#include "paths.h"
#include "subprocess.h"

namespace multicam {

namespace fs = std::filesystem;

namespace {

std::string fmt(const char *format, double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, format, v);
    return buf;
}

std::string fps_text(const Project &p) {
    return std::to_string(p.fps_num) + "/" + std::to_string(p.fps_den);
}

// One EDL entry. The %N% form takes the next N bytes as the file name
// whatever they contain (commas, semicolons, spaces).
std::string entry(const std::string &path, double start, double length) {
    return "%" + std::to_string(path.size()) + "%" + path + "," +
           fmt("%.6f", start) + "," + fmt("%.6f", length) + "\n";
}

// Where on the timeline the stream changes file for frame k: a hair
// before it. A boundary exactly on a frame's timestamp is decided by
// float rounding, and mpv then shows the old file one frame too long.
// Frames themselves must stay on the grid: a stream half a frame out of
// step makes the stack filter emit twice as many frames.
constexpr double HAIR = 0.001;
double edge(int k, double fps) {
    return k <= 0 ? 0.0 : k / fps - HAIR;
}

// Black for frames [from, to) of the timeline.
std::string filler(const std::string &black, int from, int to, double fps) {
    const int chunk = static_cast<int>(std::floor(FILLER_SECONDS * fps)) - 2;
    std::string out;
    for (; from < to; from += chunk) {
        const int next = std::min(to, from + chunk);
        // Entered at its second frame, a hair early, like a clip.
        out += entry(black, from == 0 ? 0.0 : 1 / fps - HAIR,
                     edge(next, fps) - edge(from, fps));
    }
    return out;
}

// Run ffmpeg writing to a hidden temp name, renamed into place only on
// success. `tail` holds everything from the output format on.
void render(std::vector<std::string> cmd, const std::string &format,
            const std::string &out, const std::atomic<bool> *cancel,
            const std::function<void(int)> &on_frame) {
    const std::string tmp = out + ".part";
    cmd.insert(cmd.end(), {"-f", format, tmp});
    try {
        cutter::run_ffmpeg(std::move(cmd), cancel, on_frame);
        fs::rename(tmp, out);
    } catch (...) {
        std::error_code ec;
        fs::remove(tmp, ec);
        throw;
    }
}

const std::vector<std::string> H264 = {
    // Short GOP and no B-frames: every seek lands within half a second
    // of decoding, which is what makes the grid scrub.
    "-c:v", "libx264", "-preset", "veryfast", "-crf", "23",
    "-g", "12", "-bf", "0", "-pix_fmt", "yuv420p"};

// Every preview copy says the same about its colour, the black filler
// included. Where a tile goes from one file to the next and the two
// differ (a camera's clip tagged BT.709 after filler tagged nothing),
// mpv rebuilds the filter graph, and a seek that lands on the last frame
// before the change never completes: the playhead is pinned there for
// good. Tags only; the pixels are what they were. (As a filter: the
// encoder takes these from the frames, not from output options.)
const std::string TAGS =
    "setparams=colorspace=bt709:color_primaries=bt709:color_trc=bt709:"
    "range=tv";

// The same for a copy made before that rule: its tags rewritten in
// place of an encode (a second, where the encode took minutes).
void retag(const std::string &old, const std::string &out,
           const std::atomic<bool> *cancel) {
    render({paths::binary_path("ffmpeg"), "-v", "error", "-y", "-i", old,
            "-map", "0:v:0", "-c", "copy", "-bsf:v",
            "h264_metadata=colour_primaries=1:transfer_characteristics=1:"
            "matrix_coefficients=1:video_full_range_flag=0",
            "-colorspace", "bt709", "-color_primaries", "bt709",
            "-color_trc", "bt709", "-color_range", "tv"},
           "matroska", out, cancel, nullptr);
    std::error_code ec;
    fs::remove(old, ec);
}

void build_video(const Project &p, const Grid &g, const Source &s,
                 const std::string &out, const std::atomic<bool> *cancel,
                 const std::function<void(int)> &on_frame) {
    std::vector<std::string> cmd = {
        paths::binary_path("ffmpeg"), "-v", "error", "-y", "-i", s.path,
        "-map", "0:v:0", "-an", "-sn", "-vf",
        // Clock rate first, then constant frame rate from time 0 (a video
        // stream that starts late is padded with its first frame, so
        // proxy time stays source time), then the tile. The picture is
        // what the export will make of it, before any look: turned if
        // the clip is marked so, and HDR brought down to the output's
        // range, since a look is judged and matched on this.
        "setpts=PTS/" + fmt("%.9f", s.rate) + ",fps=" + fps_text(p) +
            ":start_time=0," + turn_filter(s.turn) +
            (is_hdr(s.color_transfer) && !p.hdr_output()
                 ? tonemap_filter(s.color_transfer)
                 : std::string()) +
            fit_filter(g.tile_w, g.tile_h) + "," + TAGS};
    cmd.insert(cmd.end(), H264.begin(), H264.end());
    render(std::move(cmd), "matroska", out, cancel, on_frame);
}

void build_black(const Project &p, const Grid &g, const std::string &out,
                 const std::atomic<bool> *cancel) {
    std::vector<std::string> cmd = {
        paths::binary_path("ffmpeg"), "-v", "error", "-y", "-f", "lavfi",
        "-i",
        "color=black:s=" + std::to_string(g.tile_w) + "x" +
            std::to_string(g.tile_h) + ":r=" + fps_text(p) +
            ":d=" + std::to_string(FILLER_SECONDS),
        "-vf", TAGS};
    cmd.insert(cmd.end(), H264.begin(), H264.end());
    render(std::move(cmd), "matroska", out, cancel, nullptr);
}

void build_audio(const Project &p, const Source &s, const std::string &out,
                 const std::atomic<bool> *cancel) {
    render({paths::binary_path("ffmpeg"), "-v", "error", "-y", "-i", s.path,
            "-map", "0:a:0", "-vn", "-af", programme_audio_filter(p, s),
            "-c:a", "flac"},
           "flac", out, cancel, nullptr);
}

}  // namespace

std::string hash_hex(const std::string &text) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : text) {
        h ^= c;
        h *= 1099511628211ull;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx",
                  static_cast<unsigned long long>(h));
    return buf;
}

std::string file_key(const std::string &path,
                     const std::string &project_dir) {
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec)
        throw std::runtime_error("Cannot read " + path +
                                 " (moved, or its drive not connected?)");
    return fs::path(path).lexically_relative(project_dir).generic_string() +
           "|" + std::to_string(size);
}

std::string fit_filter(int width, int height) {
    const std::string size =
        std::to_string(width) + ":" + std::to_string(height);
    return "scale=" + size + ":force_original_aspect_ratio=decrease,pad=" +
           size + ":-1:-1,setsar=1";
}

std::string programme_audio_filter(const Project &p, const Source &s) {
    const double length = programme_frames(p) / p.fps();
    // After the rate change sample time is source_time / rate, which is
    // global time minus this:
    const double shift = global_time(s, 0.0);
    std::string af =
        "aresample=48000:async=1:first_pts=" +
        std::to_string(std::lround(s.start_time * 48000)) +
        ",asetrate=" + fmt("%.6f", 48000 * s.rate) + ",aresample=48000,";
    if (shift > 0)
        af += "adelay=" + fmt("%.3f", shift * 1000) + ":all=1,";
    else if (shift < 0)
        af += "atrim=start=" + fmt("%.6f", -shift) +
              ",asetpts=PTS-STARTPTS,";
    return af + "apad=whole_dur=" + fmt("%.6f", length) + ",atrim=end=" +
           fmt("%.6f", length);
}

Grid grid_for(const Project &p) {
    Grid g;
    g.devices = devices(p);
    const int n = static_cast<int>(g.devices.size());
    g.tile_h = n <= 4 ? 540 : 360;
    g.tile_w = p.height > 0
                   ? static_cast<int>(std::lround(
                         g.tile_h * static_cast<double>(p.width) /
                         p.height / 2)) * 2
                   : g.tile_h * 16 / 9;
    g.cols = static_cast<int>(std::ceil(std::sqrt(std::max(n, 1))));
    g.rows = (std::max(n, 1) + g.cols - 1) / g.cols;
    return g;
}

ProxySet proxy_paths(const Project &p, const Grid &g,
                     const std::string &project_dir) {
    ProxySet set;
    set.dir = (fs::path(project_dir) / "proxies").string();
    const std::string tile = std::to_string(g.tile_w) + "x" +
                             std::to_string(g.tile_h) + "@" + fps_text(p);
    auto in_dir = [&](const std::string &name) {
        return (fs::path(set.dir) / name).string();
    };
    for (const Source &s : p.sources) {
        if (!s.has_video) {
            set.video.push_back("");
            set.legacy.push_back("");
            continue;
        }
        const std::string key =
            file_key(s.path, project_dir) + "|" + tile + "|" +
            fmt("%.9f", s.rate) +
            (s.turn ? "|turn" + std::to_string(s.turn) : "") +
            (is_hdr(s.color_transfer) && !p.hdr_output() ? "|sdr2" : "");
        // "|709": uniformly tagged (see H264). The name without it is
        // the same picture from before that, which is retagged.
        set.video.push_back(
            in_dir(s.id + "-" + hash_hex(key + "|709") + ".mkv"));
        set.legacy.push_back(in_dir(s.id + "-" + hash_hex(key) + ".mkv"));
    }
    if (const Source *master = p.source(p.master_audio))
        set.audio = in_dir(
            master->id + "-" +
            hash_hex(file_key(master->path, project_dir) + "|" +
                     fmt("%.9f", master->rate) + "|" +
                     fmt("%.6f", global_time(*master, 0.0)) + "|" +
                     std::to_string(programme_frames(p)) + "@" +
                     fps_text(p)) +
            ".flac");
    std::string safe = tile;
    std::replace(safe.begin(), safe.end(), '/', '_');
    set.black = in_dir("black-" + safe + "-709.mkv");
    set.edl = in_dir("preview.edl");
    return set;
}

void build_proxies(const Project &p, const Grid &g, const ProxySet &set,
                   const Progress &progress,
                   const std::atomic<bool> *cancel) {
    fs::create_directories(set.dir);
    struct Job {
        const Source *source;
        std::string out;
        int frames;
    };
    std::vector<Job> jobs;
    int total = 0;
    for (size_t i = 0; i < p.sources.size(); i++) {
        const Source &s = p.sources[i];
        if (set.video[i].empty() || fs::exists(set.video[i]))
            continue;
        if (i < set.legacy.size() && fs::exists(set.legacy[i])) {
            if (progress)
                progress(0, 0, fs::path(s.path).filename().string());
            retag(set.legacy[i], set.video[i], cancel);
            continue;
        }
        jobs.push_back({&s, set.video[i],
                        static_cast<int>(s.duration / s.rate * p.fps())});
        total += jobs.back().frames;
    }
    auto report = [&](int done, const std::string &label) {
        if (progress)
            progress(std::min(done, total), total, label);
    };

    if (!fs::exists(set.black)) {
        report(0, "filler");
        build_black(p, g, set.black, cancel);
        // The filler of before the tags, which nothing plays any more.
        std::string old = set.black;
        const std::string mark = "-709.mkv";
        old.replace(old.size() - mark.size(), mark.size(), ".mkv");
        std::error_code ec;
        fs::remove(old, ec);
    }
    const Source *master = p.source(p.master_audio);
    if (master && !fs::exists(set.audio)) {
        report(0, "audio");
        build_audio(p, *master, set.audio, cancel);
    }
    int done = 0;
    for (const Job &job : jobs) {
        const std::string label =
            fs::path(job.source->path).filename().string();
        report(done, label);
        build_video(p, g, *job.source, job.out, cancel,
                    [&](int frame) { report(done + frame, label); });
        done += job.frames;
    }

    const std::string tmp = set.edl + ".tmp";
    std::ofstream(tmp, std::ios::binary | std::ios::trunc)
        << edl_text(p, g, set);
    fs::rename(tmp, set.edl);
}

std::string edl_text(const Project &p, const Grid &g, const ProxySet &set) {
    const double fps = p.fps();
    const int end = programme_frames(p);
    std::string out = "# mpv EDL v0\n";
    for (size_t d = 0; d < g.devices.size(); d++) {
        if (d)
            out += "!new_stream\n";
        // This device's clips in programme order, as [first, last) frames.
        struct Clip {
            int first, last;
            const std::string *path;
            int covered;  // the first frame the export has a picture on
        };
        std::vector<Clip> clips;
        for (size_t i = 0; i < p.sources.size(); i++) {
            const Source &s = p.sources[i];
            if (s.device != g.devices[d] || !s.has_video)
                continue;
            // One frame short of the end: a proxy can come out a frame
            // shorter than its source, and an entry running past its
            // file would pull everything after it earlier.
            clips.push_back(
                {static_cast<int>(std::lround(global_time(s, 0.0) * fps)),
                 static_cast<int>(
                     std::floor(global_time(s, s.duration) * fps)) - 1,
                 &set.video[i], clip_frames(p, s).first});
        }
        std::sort(clips.begin(), clips.end(),
                  [](const Clip &a, const Clip &b) {
                      return a.first < b.first;
                  });
        int pos = 0;
        for (const Clip &c : clips) {
            const int last = std::min(c.last, end);
            // A clip that begins inside the programme gives up its first
            // frame, so that it too can be entered a hair early.
            // Never before the export has a picture (a clip that begins
            // a fraction of a frame into the programme).
            const int first =
                c.first > pos ? c.first + 1 : std::max(pos, c.covered);
            if (last <= first)
                continue;
            out += filler(set.black, pos, first, fps);
            const int into = first - c.first;  // clip frame shown first
            out += entry(*c.path,
                         first == 0 ? into / fps : into / fps - HAIR,
                         edge(last, fps) - edge(first, fps));
            pos = last;
        }
        // Past the end too, so the last frame is black, not frozen.
        out += filler(set.black, pos,
                      end + static_cast<int>(std::ceil(fps)), fps);
    }
    if (!set.audio.empty()) {
        out += "!new_stream\n";
        out += "%" + std::to_string(set.audio.size()) + "%" + set.audio +
               "\n";
    }
    return out;
}

Look match_devices(const Project &p, const ProxySet &set,
                   const std::string &from, const std::string &to,
                   const std::atomic<bool> *cancel) {
    constexpr int WANT = 16;  // moments compared, spread over the overlap
    const int total = programme_frames(p);
    std::vector<int> both;
    for (int f = 0; f < total; f += std::max(1, static_cast<int>(p.fps())))
        if (coverage(p, from, f) && coverage(p, to, f))
            both.push_back(f);
    if (both.empty())
        throw std::runtime_error(from + " and " + to +
                                 " never record at the same time, so "
                                 "there is nothing to compare.");
    auto frame_of = [&](const std::string &device, int f,
                        ColourStats into) {
        const Source *s = coverage(p, device, f);
        const size_t index = static_cast<size_t>(s - p.sources.data());
        if (!fs::exists(set.video[index]))
            throw std::runtime_error("The preview copy of " + s->id +
                                     " is not built yet.");
        // Proxy time is source time with the clock rate taken out.
        const subprocess::RunResult r = subprocess::run_streaming(
            {paths::binary_path("ffmpeg"), "-v", "error", "-ss",
             fmt("%.6f", source_time(*s, f / p.fps()) / s->rate), "-i",
             set.video[index], "-frames:v", "1", "-vf",
             "scale=96:54,format=rgb24", "-f", "rawvideo", "-"},
            nullptr, cancel, nullptr);
        if (cancel && cancel->load())
            throw cutter::ExportCancelled();
        if (r.status != 0)
            throw std::runtime_error("Could not read a frame of " + s->id +
                                     ":\n" + r.err);
        return colour_stats(
            std::vector<unsigned char>(r.out.begin(), r.out.end()), into);
    };
    ColourStats a, b;
    const size_t step = std::max<size_t>(1, both.size() / WANT);
    for (size_t i = step / 2; i < both.size(); i += step) {
        a = frame_of(from, both[i], a);
        b = frame_of(to, both[i], b);
    }
    return match_look(a, b);
}

std::string lavfi_graph(const Grid &g, bool has_audio,
                        const std::map<std::string, Look> &looks) {
    const size_t n = g.devices.size();
    // Each tile through its device's look first, if it has one.
    std::string graph;
    std::vector<std::string> pads;
    for (size_t i = 0; i < n; i++) {
        const std::string in = "[vid" + std::to_string(i + 1) + "]";
        const auto it = looks.find(g.devices[i]);
        std::string f =
            it == looks.end() ? "" : look_filter(it->second, false);
        if (f.empty()) {
            pads.push_back(in);
            continue;
        }
        f.pop_back();  // the trailing comma
        const std::string out = "[look" + std::to_string(i + 1) + "]";
        graph += in + f + out + ";";
        pads.push_back(out);
    }
    if (n == 1) {
        graph += pads[0] + "null[vo]";
    } else {
        std::string layout;
        for (size_t i = 0; i < n; i++) {
            graph += pads[i];
            layout += (i ? "|" : "") +
                      std::to_string((i % g.cols) * g.tile_w) + "_" +
                      std::to_string((i / g.cols) * g.tile_h);
        }
        graph += "xstack=inputs=" + std::to_string(n) + ":layout=" + layout +
                 ":fill=black[vo]";
    }
    if (has_audio)
        graph += ";[aid1]anull[ao]";
    return graph;
}

}  // namespace multicam
