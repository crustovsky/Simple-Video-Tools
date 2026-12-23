// The preview pipeline: EDL layout as text, then the real thing: proxies
// built with ffmpeg, played through mpv's EDL + lavfi-complex grid, and
// every tile checked frame by frame.

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "paths.h"
#include "support.h"
#include "project.h"
#include "proxy.h"
#include "subprocess.h"

namespace fs = std::filesystem;
using multicam::Project;
using multicam::Source;

namespace {

Source clip(const std::string &id, const std::string &device, double offset,
            double duration) {
    Source s;
    s.id = id;
    s.device = device;
    s.has_video = true;
    s.duration = duration;
    s.offset = offset;
    s.fps_num = 25;
    return s;
}

}  // namespace

TEST_CASE("grid is as square as the angles allow") {
    Project p;
    p.width = 1920;
    p.height = 1080;
    auto grid = [&](int n) {
        p.sources.clear();
        for (int i = 0; i < n; i++)
            p.sources.push_back(clip("s" + std::to_string(i),
                                     "d" + std::to_string(i), 0, 10));
        return multicam::grid_for(p);
    };
    CHECK(grid(1).cols == 1);
    CHECK(grid(2).cols == 2);
    CHECK(grid(2).rows == 1);
    CHECK(grid(3).rows == 2);
    CHECK(grid(4).tile_w == 960);
    CHECK(grid(5).cols == 3);
    CHECK(grid(5).tile_h == 360);
    CHECK(grid(5).tile_w == 640);
    CHECK(multicam::lavfi_graph(grid(1), false) == "[vid1]null[vo]");
    CHECK(multicam::lavfi_graph(grid(3), true) ==
          "[vid1][vid2][vid3]xstack=inputs=3:layout=0_0|960_0|0_540"
          ":fill=black[vo];[aid1]anull[ao]");
}

TEST_CASE("EDL places clips with filler and trims what falls outside") {
    Project p;
    p.width = 1920;
    p.height = 1080;
    // No master audio: the programme runs to the last source's end, 20 s.
    p.sources = {clip("a", "A", 0, 20), clip("b1", "B", 2, 4),
                 clip("b2", "B", 10, 4), clip("c", "C", -3, 8)};
    const multicam::Grid g = multicam::grid_for(p);
    multicam::ProxySet set;
    set.video = {"/p/a.mkv", "/p/b,1.mkv", "/p/b2.mkv", "/p/c.mkv"};
    set.black = "/p/black.mkv";
    CHECK(multicam::edl_text(p, g, set) ==
          "# mpv EDL v0\n"
          // A: the whole programme less the safety frame, then filler.
          // Every change of file sits 1 ms before its frame, and what
          // follows is entered at its second frame, 1 ms early.
          "%8%/p/a.mkv,0.000000,19.959000\n"
          "%12%/p/black.mkv,0.039000,1.040000\n"
          "!new_stream\n"
          // B: two clips with gaps; a comma in a name survives.
          "%12%/p/black.mkv,0.000000,2.039000\n"
          "%10%/p/b,1.mkv,0.039000,3.920000\n"
          "%12%/p/black.mkv,0.039000,4.080000\n"
          "%9%/p/b2.mkv,0.039000,3.920000\n"
          "%12%/p/black.mkv,0.039000,7.040000\n"
          "!new_stream\n"
          // C started 3 s before the programme: enter it 3 s in.
          "%8%/p/c.mkv,3.000000,4.959000\n"
          "%12%/p/black.mkv,0.039000,16.040000\n");
}

TEST_CASE("the grid shows every angle on the right frame") {
    std::string ffmpeg, mpv;
    try {
        ffmpeg = paths::binary_path("ffmpeg");
        paths::binary_path("ffprobe");
        mpv = paths::binary_path("mpv");
    } catch (const std::exception &) {
        SKIP_UNLESS_REQUIRED("ffmpeg/ffprobe/mpv not found");
    }
    const support::TmpDir tmp("multicam-proxy-test");
    const fs::path &dir = tmp.path;
    bool generating = true;
    auto run = [&](std::vector<std::string> cmd) {
        const subprocess::RunResult r = subprocess::run(cmd);
        // Building the test media may fail for want of an encoder; once
        // the code under test has run, a failing command is a failure.
        if (r.status != 0 && generating)
            SKIP_UNLESS_REQUIRED("could not run " + subprocess::join(cmd) +
                                 ": " + r.err);
        if (r.status != 0)
            FAIL("could not run " + subprocess::join(cmd) + ": " + r.err);
        return r.out;
    };
    // Frame N is black with a white bar three pixels wide at x = 3N, so
    // a picture says which frame it is even after a lossy proxy.
    auto coded = [&](const std::string &name, const std::string &size,
                     int fps, int frames) {
        run({ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
             "color=c=black:s=" + size + ":r=" + std::to_string(fps) +
                 ",geq=lum='if(between(X,3*N,3*N+2),235,16)':cb=128:cr=128",
             "-frames:v", std::to_string(frames), "-c:v", "libx264",
             "-qp", "0", "-pix_fmt", "yuv420p", (dir / name).string()});
    };
    coded("a.mp4", "320x180", 25, 90);
    coded("b.mp4", "320x180", 25, 50);
    coded("c.mp4", "180x320", 30, 60);  // a phone: portrait, 30 fps
    run({ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
         "sine=f=440:d=4", (dir / "rec.wav").string()});

    Project p = multicam::import_sources({
        {"", (dir / "rec.wav").string()},
        {"A", (dir / "a.mp4").string()},
        {"B", (dir / "b.mp4").string()},
        {"B", (dir / "b.mp4").string()},
        {"C", (dir / "c.mp4").string()},
    });
    REQUIRE(p.master_audio == "rec");
    p.main_device = "A";
    // Placed by hand: A from frame 10, B at 25 and again at 80, C from
    // half a second before the programme.
    p.sources[1].offset = 0.4;
    p.sources[2].offset = 1.0;
    p.sources[3].offset = 3.2;
    p.sources[4].offset = -0.5;
    REQUIRE(multicam::programme_frames(p) == 100);

    const multicam::Grid g = multicam::grid_for(p);
    const multicam::ProxySet set =
        multicam::proxy_paths(p, g, dir.string());
    generating = false;
    int reports = 0;
    multicam::build_proxies(
        p, g, set, [&](int, int, const std::string &) { reports++; });
    CHECK(reports > 0);
    for (const std::string &v : {set.video[1], set.video[4], set.black,
                                 set.audio, set.edl})
        CHECK(fs::exists(v));
    // A second build finds everything in place.
    const auto stamp = fs::last_write_time(set.video[1]);
    multicam::build_proxies(p, g, set);
    CHECK(fs::last_write_time(set.video[1]) == stamp);

    const std::string out = (dir / "grid.mkv").string();
    run({mpv, "--no-config", "--msg-level=all=error", set.edl,
         "--lavfi-complex=" + multicam::lavfi_graph(g, true), "--o=" + out,
         "--ovc=libx264", "--ovcopts=qp=0,preset=ultrafast", "--oac=aac"});
    CHECK(run({paths::binary_path("ffprobe"), "-v", "error",
               "-select_streams", "a", "-show_entries", "stream=codec_name",
               "-of", "csv=p=0", out})
              .find("aac") != std::string::npos);

    // Four rows of 640: each 960x540 tile becomes 320 wide and 2 high.
    const std::string raw = (dir / "grid.gray").string();
    run({ffmpeg, "-v", "error", "-y", "-i", out, "-vf",
         "scale=640:4:flags=area", "-pix_fmt", "gray", "-f", "rawvideo",
         raw});
    std::ifstream f(raw, std::ios::binary);
    const std::vector<unsigned char> px((std::istreambuf_iterator<char>(f)),
                                        std::istreambuf_iterator<char>());
    REQUIRE(px.size() >= 100 * 2560);
    // Where the bar is in one tile (centre of the bright columns, in
    // tile pixels of 320), or -1 for a black tile.
    auto bar = [&](int frame, int col, int row) {
        const unsigned char *line =
            px.data() + frame * 2560 + row * 2 * 640 + col * 320;
        double sum = 0, weight = 0;
        for (int x = 0; x < 320; x++)
            if (line[x] > 80) {
                sum += x * static_cast<double>(line[x]);
                weight += line[x];
            }
        return weight > 0 ? sum / weight : -1.0;
    };
    int wrong = 0;
    for (int n = 0; n < 100; n++) {
        // The 25 fps angles, exact to the frame: the bar's centre is at
        // 3N + 1.
        auto frame_of = [](double x) {
            return x < 0 ? -1 : static_cast<int>(std::lround((x - 1) / 3));
        };
        const int a = frame_of(bar(n, 0, 0)), b = frame_of(bar(n, 1, 0));
        // A clip entering mid-programme gives up its first frame, and
        // every clip its last (see edl_text).
        const int want_a = n >= 11 && n < 99 ? n - 10 : -1;
        const int want_b = n >= 26 && n < 74 ? n - 25
                           : n >= 81         ? n - 80
                                             : -1;
        // The 30 fps portrait phone sits pillarboxed in its tile (the
        // picture starts at x = 328 of 960 and is scaled by 540/320), is
        // resampled to 25 fps, and started half a second early: within a
        // source frame of the right moment while it lasts, black after.
        const double cx = bar(n, 0, 1);
        const double c = cx < 0 ? -1 : (3 * cx - 330.5) / 5.0625;
        const double want_c = (n / 25.0 + 0.5) * 30;
        const bool c_ok = n < 35   ? std::abs(c - want_c) <= 1.2
                          : n > 38 ? cx < 0
                                   : true;
        if (a != want_a || b != want_b || !c_ok || bar(n, 1, 1) >= 0) {
            wrong++;
            UNSCOPED_INFO("frame " << n << ": A " << a << "/" << want_a
                                   << " B " << b << "/" << want_b << " C "
                                   << c << "/" << want_c);
        }
    }
    CHECK(wrong == 0);
}

TEST_CASE("every preview copy says the same about its colour") {
    // mpv never finishes a seek to the last frame before a tile changes
    // from a file with one set of colour tags to a file with another,
    // which pinned the playhead one frame before a clip tagged BT.709.
    std::string ffmpeg, ffprobe;
    try {
        ffmpeg = paths::binary_path("ffmpeg");
        ffprobe = paths::binary_path("ffprobe");
    } catch (const std::exception &) {
        SKIP_UNLESS_REQUIRED("ffmpeg/ffprobe not found");
    }
    const support::TmpDir tmp("multicam-proxy-tags-test");
    const fs::path &dir = tmp.path;
    auto clip = [&](const std::string &name,
                    const std::vector<std::string> &tags) {
        std::vector<std::string> cmd = {
            ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
            "testsrc2=s=320x180:r=25:d=2", "-f", "lavfi", "-i",
            "sine=f=440:d=2", "-c:v", "libx264", "-preset", "ultrafast",
            "-pix_fmt", "yuv420p", "-c:a", "aac"};
        cmd.insert(cmd.end(), tags.begin(), tags.end());
        cmd.push_back((dir / name).string());
        const subprocess::RunResult r = subprocess::run(cmd);
        if (r.status != 0)
            SKIP_UNLESS_REQUIRED("could not make a test clip: " + r.err);
    };
    clip("a.mp4", {"-colorspace", "bt709", "-color_primaries", "bt709",
                   "-color_trc", "iec61966-2-4"});
    clip("b.mp4", {});
    Project p = multicam::import_sources({
        {"A", (dir / "a.mp4").string()},
        {"B", (dir / "b.mp4").string()},
    });
    p.main_device = "A";
    p.sources[1].offset = 1.0;
    const multicam::Grid g = multicam::grid_for(p);
    const multicam::ProxySet set =
        multicam::proxy_paths(p, g, dir.string());
    multicam::build_proxies(p, g, set);
    auto tags = [&](const std::string &file) {
        const subprocess::RunResult r = subprocess::run(
            {ffprobe, "-v", "error", "-select_streams", "v",
             "-show_entries",
             "stream=color_range,color_space,color_transfer,color_primaries",
             "-of", "csv=p=0", file});
        REQUIRE(r.status == 0);
        return r.out.substr(0, r.out.find('\n'));
    };
    CHECK(tags(set.black) == "tv,bt709,bt709,bt709");
    CHECK(tags(set.video[0]) == tags(set.black));
    CHECK(tags(set.video[1]) == tags(set.black));

    // A copy from before this rule is given the tags, not encoded anew:
    // the same pictures under the new name, and the old file gone.
    REQUIRE(set.legacy[0] != set.video[0]);
    const subprocess::RunResult old = subprocess::run(
        {ffmpeg, "-v", "error", "-y", "-i", set.video[0], "-c", "copy",
         "-bsf:v",
         "h264_metadata=colour_primaries=2:transfer_characteristics=2:"
         "matrix_coefficients=2",
         "-colorspace", "unknown", "-color_primaries", "unknown",
         "-color_trc", "unknown", "-f", "matroska", set.legacy[0]});
    REQUIRE(old.status == 0);
    auto md5 = [&](const std::string &file) {
        return subprocess::run({ffmpeg, "-v", "error", "-i", file, "-f",
                                "md5", "-"})
            .out;
    };
    const std::string before = md5(set.video[0]);
    fs::remove(set.video[0]);
    multicam::build_proxies(p, g, set);
    CHECK(!fs::exists(set.legacy[0]));
    CHECK(tags(set.video[0]) == "tv,bt709,bt709,bt709");
    CHECK(md5(set.video[0]) == before);
}
