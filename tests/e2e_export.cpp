// Export driver for tests/e2e.sh: runs the same probe/scan/export calls
// as the app on one source, then checks that every exported frame shows
// the source frame it should. Stream-copied frames can be checked by
// hash (e2e.sh does), re-encoded ones only by picture: each output frame
// is matched against its neighbourhood in the source on a small gray
// copy, and the nearest source frame must be the expected one.
//
// Usage: trimmer_e2e SOURCE OUT_DIR IN:OUT [IN:OUT ...]
// Exit: 0 ok, 1 wrong frames, 3 export refused or failed.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "cutter.h"
#include "paths.h"
#include "subprocess.h"

namespace {

constexpr size_t FRAME_BYTES = 64 * 36;
constexpr int WINDOW = 45;  // frames searched either side of the expected

std::string gray_frames(const std::string &path) {
    subprocess::RunResult r = subprocess::run(
        {paths::binary_path("ffmpeg"), "-v", "error", "-i", path, "-map",
         "0:v:0", "-vf", "scale=64:36,format=gray", "-fps_mode",
         "passthrough", "-f", "rawvideo", "-"});
    if (r.status != 0)
        throw std::runtime_error("decode of " + path + " failed: " + r.err);
    return r.out;
}

double distance(std::string_view a, std::string_view b) {
    double sum = 0.0;
    for (size_t i = 0; i < FRAME_BYTES; i++) {
        double d = static_cast<unsigned char>(a[i]) -
                   static_cast<unsigned char>(b[i]);
        sum += d * d;
    }
    return sum;
}

// Number of frames of `out_path` that are not the expected source frame.
int misplaced(const std::string &src, const std::string &out_path,
              const std::vector<Segment> &segments) {
    std::string out = gray_frames(out_path);
    std::vector<int> want;
    for (const Segment &s : segments)
        for (int f = s.in_frame; f < s.out_frame; f++)
            want.push_back(f);
    const int n_src = static_cast<int>(src.size() / FRAME_BYTES);
    const size_t n_out = out.size() / FRAME_BYTES;
    int bad = n_out == want.size() ? 0 : 1;
    int first_bad = -1, first_got = -1;
    for (size_t i = 0; i < n_out && i < want.size(); i++) {
        std::string_view frame(out.data() + i * FRAME_BYTES, FRAME_BYTES);
        int best = -1;
        double best_d = 0.0;
        for (int k = std::max(0, want[i] - WINDOW);
             k < std::min(n_src, want[i] + WINDOW + 1); k++) {
            double d = distance(
                frame, std::string_view(src.data() + k * FRAME_BYTES,
                                        FRAME_BYTES));
            if (best < 0 || d < best_d) {
                best = k;
                best_d = d;
            }
        }
        if (best != want[i]) {
            if (bad++ == 0 || first_bad < 0) {
                first_bad = static_cast<int>(i);
                first_got = best;
            }
        }
    }
    std::printf("placement %s: %zu frames, expected %zu, %d wrong", out_path.c_str(),
                n_out, want.size(), bad);
    if (first_bad >= 0)
        std::printf(" (frame %d shows source %d, not %d)", first_bad,
                    first_got, want[first_bad]);
    std::printf("\n");
    return bad;
}

}  // namespace

// How many video frames of `path` are not exactly one frame after the
// one before, by presentation time. Placement alone can't see this: a
// file can hold every frame in the right order and still stamp two of
// them with the same time, or leave a hole, where its parts were joined.
int unevenly_timed(const std::string &path, double fps) {
    subprocess::RunResult r = subprocess::run(
        {paths::binary_path("ffprobe"), "-v", "error", "-select_streams",
         "v:0", "-show_entries", "packet=pts_time", "-of", "csv=p=0", path});
    if (r.status != 0)
        throw std::runtime_error("ffprobe of " + path + " failed: " + r.err);
    std::vector<double> pts;
    size_t at = 0;
    while (at < r.out.size()) {
        size_t end = r.out.find('\n', at);
        if (end == std::string::npos)
            end = r.out.size();
        if (end > at)
            pts.push_back(std::atof(r.out.substr(at, end - at).c_str()));
        at = end + 1;
    }
    std::sort(pts.begin(), pts.end());
    int bad = 0;
    for (size_t i = 1; i < pts.size(); i++)
        // Matroska rounds to the millisecond.
        if (std::abs(pts[i] - pts[i - 1] - 1.0 / fps) > 0.0016)
            bad++;
    std::printf("timing %s: %zu frames, %d not one frame after the last\n",
                path.c_str(), pts.size(), bad);
    return bad;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SOURCE OUT_DIR IN:OUT...\n", argv[0]);
        return 2;
    }
    std::string source = argv[1], out_dir = argv[2];
    std::vector<Segment> segments;
    for (int i = 3; i < argc; i++) {
        char *end = nullptr;
        int in = static_cast<int>(std::strtol(argv[i], &end, 10));
        int out = *end == ':' ? std::atoi(end + 1) : 0;
        segments.push_back({in, out});
    }
    std::string merged;
    std::vector<std::string> separate;
    double fps = 0.0;
    try {
        cutter::VideoInfo info = cutter::probe(source);
        std::vector<double> kfs = cutter::keyframes(source);
        info.open_gop = cutter::is_open_gop(source, info.vcodec);
        fps = info.fps;
        std::printf("frames=%d keyframes=%zu open_gop=%d dropped=[%s]\n",
                    info.total_frames, kfs.size(), info.open_gop,
                    info.dropped_streams.c_str());
        std::filesystem::create_directories(out_dir);
        std::string ext = std::filesystem::path(source).extension().string();
        merged = cutter::export_merged(source, segments, info, kfs,
                                       out_dir + "/merged" + ext);
        separate =
            cutter::export_separate(source, segments, info, kfs, out_dir);
    } catch (const std::exception &e) {
        std::printf("export failed: %s\n", e.what());
        return 3;
    }
    try {
        std::string src = gray_frames(source);
        int bad = misplaced(src, merged, segments);
        for (size_t i = 0; i < separate.size(); i++)
            bad += misplaced(src, separate[i], {segments[i]});
        bad += unevenly_timed(merged, fps);
        for (const std::string &path : separate)
            bad += unevenly_timed(path, fps);
        return bad ? 1 : 0;
    } catch (const std::exception &e) {
        std::printf("check failed: %s\n", e.what());
        return 1;
    }
}
