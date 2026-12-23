// Export: the plan as pure logic, then a real render from generated
// sources, checked frame by frame against what each cut should show.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "cutter.h"
#include "edit.h"
#include "export.h"
#include "support.h"
#include "paths.h"
#include "project.h"
#include "subprocess.h"

namespace fs = std::filesystem;
using multicam::Piece;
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

TEST_CASE("pieces follow the cuts and split where clips begin and end") {
    Project p;
    p.width = 1920;
    p.height = 1080;
    p.main_device = "A";
    // 20 s programme. A covers 2 s to 18 s; B has two clips with a gap.
    p.sources = {clip("x", "X", 0, 20), clip("a", "A", 2, 16),
                 clip("b1", "B", 1, 5), clip("b2", "B", 10, 4)};
    p.cuts = {{0, "A"}, {100, "B"}, {300, "A"}};
    const Source *a = &p.sources[1], *b1 = &p.sources[2],
                 *b2 = &p.sources[3];
    const std::vector<Piece> pieces = multicam::plan_pieces(p);
    CHECK(pieces == std::vector<Piece>{
                        {0, 50, nullptr},     // A hasn't started
                        {50, 100, a},
                        {100, 150, b1},       // b1 ends at 6 s
                        {150, 250, nullptr},  // between B's clips
                        {250, 300, b2},
                        {300, 450, a},
                        {450, 500, nullptr},  // A stopped at 18 s
                    });
    // Always a gapless tiling of the programme.
    int at = 0;
    for (const Piece &piece : pieces) {
        CHECK(piece.first == at);
        CHECK(piece.last > piece.first);
        at = piece.last;
    }
    CHECK(at == multicam::programme_frames(p));

    // A cut between two segments on one angle does not split a piece.
    p.cuts = {{0, "A"}, {100, "B"}, {300, "A"}, {350, "A"}, {400, "A"}};
    CHECK(multicam::plan_pieces(p) == pieces);
}

TEST_CASE("track, cut rules and export agree on a clip's edge frames") {
    // Clips that begin and end between frames, with clocks that run
    // fast and slow: whatever the rounding, every part of the program
    // must draw the same edge.
    for (const double offset : {0.0, 1.0, 1.016, 1.02, 1.0399, 1.04, 2.5})
        for (const double rate : {1.0, 1.00005, 0.99996, 1.5})
            for (const double duration : {3.0, 3.01, 3.0399, 7.77}) {
                CAPTURE(offset, rate, duration);
                Project p;
                p.width = 1920;
                p.height = 1080;
                p.main_device = "X";
                p.sources = {clip("x", "X", 0, 20), clip("b", "B", offset,
                                                         duration)};
                p.sources[1].rate = rate;
                p.master_audio = "x";
                p.cuts = {{0, "B"}};
                const Source &b = p.sources[1];
                const auto [first, last] = multicam::clip_frames(p, b);
                REQUIRE(first < last);
                // The frame's own time is inside the clip, and the
                // frames just outside are not.
                CHECK(multicam::source_time(b, first / 25.0) > -1e-4);
                CHECK(multicam::source_time(b, (first - 1) / 25.0) < 1e-4);
                CHECK(multicam::source_time(b, (last - 1) / 25.0) <
                      duration + 1e-4);
                CHECK(multicam::source_time(b, last / 25.0) >
                      duration - 1e-4);
                int differ = 0;
                for (int f = 0; f < multicam::programme_frames(p); f++)
                    differ += (multicam::coverage(p, "B", f) != nullptr) !=
                              (f >= first && f < last);
                CHECK(differ == 0);
                CHECK(multicam::covered_ranges(p, "B") ==
                      std::vector<std::pair<int, int>>{{first, last}});
                std::vector<Piece> want;
                if (first > 0)
                    want.push_back({0, first, nullptr});
                want.push_back({first, last, &b});
                if (last < 500)
                    want.push_back({last, 500, nullptr});
                CHECK(multicam::plan_pieces(p) == want);
            }
}

TEST_CASE("export shows the right frame of the right angle throughout") {
    std::string ffmpeg, ffprobe;
    try {
        ffmpeg = paths::binary_path("ffmpeg");
        ffprobe = paths::binary_path("ffprobe");
    } catch (const std::exception &) {
        SKIP_UNLESS_REQUIRED("ffmpeg/ffprobe not found");
    }
    const support::TmpDir tmp("multicam-export-test");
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
    // Frame N is black with a white bar three pixels wide at x = 3N. A
    // keyframe every 10 frames, so the main camera's segments mix stream
    // copies with re-encoded edges.
    auto coded = [&](const std::string &name, const std::string &size,
                     int fps, int frames, int bframes) {
        run({ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
             "color=c=black:s=" + size + ":r=" + std::to_string(fps) +
                 ",geq=lum='if(between(X,3*N,3*N+2),235,16)':cb=128:cr=128",
             "-frames:v", std::to_string(frames), "-c:v", "libx264", "-crf",
             "12", "-g", "10", "-keyint_min", "10", "-sc_threshold", "0",
             "-bf", std::to_string(bframes), "-pix_fmt", "yuv420p", (dir / name).string()});
    };
    // The main camera has no B-frames, as many cameras don't: its copied
    // parts then decode with no lead while the re-encoded ones lead by
    // two frames, which is what used to mistime every join.
    coded("a.mp4", "320x180", 25, 90, 0);
    coded("b.mp4", "320x180", 25, 50, 2);
    coded("c.mp4", "180x320", 30, 60, 2);  // a phone: portrait, 30 fps
    run({ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
         "sine=f=440:d=4", (dir / "rec.wav").string()});

    generating = false;
    Project p = multicam::import_sources({
        {"", (dir / "rec.wav").string()},
        {"A", (dir / "a.mp4").string()},
        {"B", (dir / "b.mp4").string()},
        {"B", (dir / "b.mp4").string()},
        {"C", (dir / "c.mp4").string()},
    });
    p.main_device = "A";
    // Placed by hand: A from frame 10, B at 25 and again at 80, C from
    // half a second before the programme.
    p.sources[1].offset = 0.4;
    p.sources[2].offset = 1.0;
    p.sources[3].offset = 3.2;
    p.sources[4].offset = -0.5;
    REQUIRE(multicam::programme_frames(p) == 100);
    // Includes pieces of two frames and of one, which need the join to
    // notice a part far shorter than ffmpeg's default threshold.
    p.cuts = {{0, "A"},  {13, "C"}, {20, "A"}, {22, "C"}, {30, "A"},
              {47, "B"}, {60, "A"}, {61, "B"}, {86, "A"}};

    // What frame n of the output must be: 'A' or 'B' with a source frame,
    // 'C' with a source time in frames, or black (source -1).
    struct Want {
        char angle;
        double frame;
    };
    auto want = [](const Project &p, int n) -> Want {
        const std::string &angle = p.cuts[multicam::cut_at(p, n)].angle;
        if (angle == "A")
            return {'A', n >= 10 ? n - 10.0 : -1};
        if (angle == "B")
            return {'B', n >= 25 && n < 75 ? n - 25.0
                         : n >= 80         ? n - 80.0
                                           : -1};
        // 60 frames at 30 fps from -0.5 s: gone after 1.5 s. Its clock
        // rate says how fast its own time runs against the programme's.
        const double t = (n / 25.0 + 0.5) * p.sources[4].rate;
        return {'C', t < 2.0 - 1e-9 && n < 37 ? t * 30 : -1};
    };
    // Each frame's bar position (centre of the bright columns), or -1.
    auto bars = [&](const std::string &video) {
        const std::string raw = video + ".gray";
        run({ffmpeg, "-v", "error", "-y", "-i", video, "-vf",
             "scale=320:2:flags=area", "-pix_fmt", "gray", "-f", "rawvideo",
             raw});
        std::ifstream f(raw, std::ios::binary);
        const std::vector<unsigned char> px(
            (std::istreambuf_iterator<char>(f)),
            std::istreambuf_iterator<char>());
        std::vector<double> out;
        for (size_t at = 0; at + 640 <= px.size(); at += 640) {
            double sum = 0, weight = 0;
            for (int x = 0; x < 320; x++)
                if (px[at + x] > 80) {
                    sum += x * static_cast<double>(px[at + x]);
                    weight += px[at + x];
                }
            out.push_back(weight > 0 ? sum / weight : -1.0);
        }
        return out;
    };
    // Frames [first, first + count) of the programme, as exported.
    auto check_video = [&](const Project &p, const std::string &video,
                           int first = 0, int count = 100) {
        // Decodes without a complaint, and has exactly the programme's
        // frames at its rate, with the master audio alongside.
        const subprocess::RunResult decode = subprocess::run(
            {ffmpeg, "-v", "error", "-i", video, "-f", "null", "-"});
        CHECK(decode.status == 0);
        CHECK(decode.err == "");
        CHECK(run({ffprobe, "-v", "error", "-show_entries",
                   "stream=codec_name,r_frame_rate", "-of", "csv=p=0",
                   video}) == "h264,25/1\naac,0/0\n");
        const std::string duration =
            run({ffprobe, "-v", "error", "-show_entries",
                 "format=duration", "-of", "csv=p=0", video});
        CHECK(std::abs(std::stod(duration) - count / 25.0) < 0.03);

        // Presentation times are one frame apart from start to end: no
        // part overlaps its neighbour or leaves a hole.
        std::istringstream lines(
            run({ffprobe, "-v", "error", "-select_streams", "v",
                 "-show_entries", "packet=pts_time", "-of", "csv=p=0",
                 video}));
        std::vector<double> pts;
        for (std::string line; std::getline(lines, line);)
            if (!line.empty())
                pts.push_back(std::stod(line));
        std::sort(pts.begin(), pts.end());
        REQUIRE(static_cast<int>(pts.size()) == count);
        int uneven = 0;
        for (int n = 0; n < count; n++)
            uneven += std::abs(pts[n] - pts[0] - n / 25.0) > 0.001;
        CHECK(uneven == 0);
        // The picture starts with the audio, not a reorder delay later.
        CHECK(std::abs(pts[0]) < 0.001);
        CHECK(run({ffprobe, "-v", "error", "-select_streams", "a",
                   "-show_entries", "stream=start_time", "-of", "csv=p=0",
                   video}) == "0.000000\n");

        const std::vector<double> bar = bars(video);
        REQUIRE(static_cast<int>(bar.size()) == count);
        int wrong = 0;
        for (int n = 0; n < count; n++) {
            const Want w = want(p, first + n);
            bool ok;
            if (w.frame < 0) {
                ok = bar[n] < 0;
            } else if (w.angle == 'C') {
                // Pillarboxed: 180x320 becomes 101x180 from x = 109, and
                // 30 fps becomes 25, so within a source frame or so.
                const double c = (bar[n] - 109) * 180 / 101 / 3;
                ok = bar[n] >= 0 && std::abs(c - w.frame) <= 1.3;
            } else {
                // Same size and rate as the output: exact.
                ok = bar[n] >= 0 &&
                     std::lround((bar[n] - 1) / 3) == std::lround(w.frame);
            }
            if (!ok) {
                wrong++;
                UNSCOPED_INFO("frame " << first + n << ": bar at " << bar[n]
                                       << ", want " << w.angle << " "
                                       << w.frame);
            }
        }
        CHECK(wrong == 0);
    };
    auto cache = [&] {
        std::set<std::string> names;
        for (const auto &e : fs::directory_iterator(dir / "proxies/render"))
            names.insert(e.path().filename().string());
        return names;
    };

    const std::string out = (dir / "out.mp4").string();
    int reports = 0, last_done = -1, last_total = 0;
    multicam::export_programme(
        p, dir.string(), out, [&](int done, int total, const std::string &) {
            reports++;
            last_done = done;
            last_total = total;
        });
    CHECK(reports > 0);
    CHECK(last_done == 100);
    CHECK(last_total == 100);
    check_video(p, out);
    // Nothing left behind next to the output.
    for (const auto &e : fs::directory_iterator(dir))
        CHECK(e.path().filename().string().find(".part") ==
              std::string::npos);
    for (const auto &e : fs::directory_iterator(dir))
        CHECK(e.path().filename().string().rfind(".multicam-export", 0) != 0);

    // Move one cut and export again, to mkv: still right, and the parts
    // the change didn't touch come from the cache.
    const std::set<std::string> before = cache();
    REQUIRE(!before.empty());
    p.cuts[8].frame = 90;
    const std::string out2 = (dir / "out2.mkv").string();
    multicam::export_programme(p, dir.string(), out2);
    check_video(p, out2);
    const std::set<std::string> after = cache();
    int kept = 0;
    for (const std::string &name : before)
        kept += after.contains(name);
    CHECK(kept == static_cast<int>(before.size()));
    // Only B's last stretch changed (it now runs four frames longer).
    CHECK(after.size() == before.size() + 1);

    // A long edit has more parts than the join can be handed at once
    // and goes through one file first: the same result, and the cached
    // parts it read are still there afterwards.
    const std::string out3 = (dir / "out3.mp4").string();
    multicam::export_programme(p, dir.string(), out3, nullptr, nullptr, 2);
    check_video(p, out3);
    CHECK(cache() == after);
    for (const auto &e : fs::directory_iterator(dir))
        CHECK(e.path().filename().string().rfind(".multicam-export", 0) != 0);

    // A camera whose clock runs at another speed: its pieces follow that
    // speed all the way through, not only at their first frame. (Far
    // more than a real clock is off, so that a few frames show it.)
    p.sources[4].rate = 1.5;
    const std::string out4 = (dir / "out4.mp4").string();
    multicam::export_programme(p, dir.string(), out4);
    check_video(p, out4);
    p.sources[4].rate = 1.0;

    // A stretch on its own: those frames and no others, from the parts
    // the whole export left behind where they are the same.
    const std::string out5 = (dir / "out5.mp4").string();
    multicam::export_programme(p, dir.string(), out5, nullptr, nullptr, 200,
                               18, 63);
    check_video(p, out5, 18, 45);
    CHECK_THROWS(multicam::export_programme(p, dir.string(), out5, nullptr,
                                            nullptr, 200, 40, 40));

    // A main camera that records open GOPs (many do) cannot be copied:
    // its pieces are encoded like any other angle's, and are right.
    CHECK(multicam::main_copy_blocker(p) == "");
    run({ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
         "color=c=black:s=320x180:r=25,"
         "geq=lum='if(between(X,3*N,3*N+2),235,16)':cb=128:cr=128",
         "-frames:v", "90", "-c:v", "libx264", "-crf", "12", "-g", "10",
         "-keyint_min", "10", "-sc_threshold", "0", "-bf", "2",
         "-x264-params", "open-gop=1", "-pix_fmt", "yuv420p",
         (dir / "a.mp4").string()});
    CHECK(multicam::main_copy_blocker(p) != "");
    const std::string out6 = (dir / "out6.mp4").string();
    multicam::export_programme(p, dir.string(), out6);
    check_video(p, out6);

    // Refusals leave nothing behind.
    CHECK_THROWS(multicam::export_programme(
        p, dir.string(), (dir / "a.mp4").string()));
    CHECK(fs::file_size(dir / "a.mp4") > 1000);
    CHECK_THROWS(multicam::export_programme(
        p, dir.string(), (dir / "out.webm").string()));
    CHECK(!fs::exists(dir / "out.webm"));
}

TEST_CASE("export puts the master audio where the sync says") {
    std::string ffmpeg;
    try {
        ffmpeg = paths::binary_path("ffmpeg");
    } catch (const std::exception &) {
        SKIP_UNLESS_REQUIRED("ffmpeg not found");
    }
    const support::TmpDir tmp("multicam-export-audio-test");
    const fs::path &dir = tmp.path;
    bool generating = true;
    auto run = [&](std::vector<std::string> cmd) {
        const subprocess::RunResult r = subprocess::run(cmd);
        if (r.status != 0 && generating)
            SKIP_UNLESS_REQUIRED("could not run " + subprocess::join(cmd) +
                                 ": " + r.err);
        if (r.status != 0)
            FAIL("could not run " + subprocess::join(cmd) + ": " + r.err);
    };
    // Silence with two clicks (5 ms of tone) at 1.0 s and 2.5 s of the
    // recording: where they land in the export is where the audio is.
    run({ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
         "aevalsrc='if(between(t,1,1.005)+between(t,2.5,2.505),"
         "0.8*sin(2*PI*2000*t),0)':s=48000:d=4",
         (dir / "rec.wav").string()});
    run({ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
         "testsrc=s=320x180:r=25", "-frames:v", "125", "-c:v", "libx264",
         "-g", "10", "-pix_fmt", "yuv420p", (dir / "a.mp4").string()});
    generating = false;

    Project p = multicam::import_sources({
        {"", (dir / "rec.wav").string()},
        {"A", (dir / "a.mp4").string()},
    });
    p.main_device = "A";
    p.sources[1].offset = 0.0;
    p.cuts = {{0, "A"}};
    REQUIRE(p.master_audio == p.sources[0].id);

    // Where each click starts in the exported audio, in seconds.
    auto clicks = [&](const std::string &video) {
        const std::string raw = video + ".s16";
        run({ffmpeg, "-v", "error", "-y", "-i", video, "-vn", "-ac", "1",
             "-ar", "48000", "-f", "s16le", raw});
        std::ifstream f(raw, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(f)),
                                std::istreambuf_iterator<char>());
        std::vector<double> at;
        long quiet_until = 0;
        for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
            const int v = static_cast<int16_t>(
                static_cast<unsigned char>(bytes[i]) |
                static_cast<unsigned char>(bytes[i + 1]) << 8);
            const long n = static_cast<long>(i / 2);
            // A quarter of the click's level: above what the codec
            // smears ahead of it.
            if (std::abs(v) > 6500 && n >= quiet_until) {
                at.push_back(n / 48000.0);
                quiet_until = n + 4800;
            }
        }
        return at;
    };
    struct Case {
        double offset, nudge, rate;
    };
    int n = 0;
    for (const Case c : {Case{0.0, 0.0, 1.0}, Case{0.3, 0.0, 1.0},
                         Case{-0.4, 0.0, 1.0}, Case{0.3, 0.2, 1.0},
                         Case{0.0, 0.0, 1.01}}) {
        CAPTURE(c.offset, c.nudge, c.rate);
        Source &master = p.sources[0];
        master.offset = c.offset;
        master.nudge = c.nudge;
        master.rate = c.rate;
        const std::string out =
            (dir / ("out" + std::to_string(n++) + ".mp4")).string();
        multicam::export_programme(p, dir.string(), out);
        const std::vector<double> found = clicks(out);
        REQUIRE(found.size() == 2);
        // Within 3 ms: a seventh of a frame, far below what is heard
        // as out of sync, and above the codec's own smear.
        CHECK(found[0] ==
              Catch::Approx(multicam::global_time(master, 1.0)).margin(0.003));
        CHECK(found[1] ==
              Catch::Approx(multicam::global_time(master, 2.5)).margin(0.003));
    }
}

TEST_CASE("a long piece is rendered in stretches that survive a moved cut") {
    std::string ffmpeg;
    try {
        ffmpeg = paths::binary_path("ffmpeg");
    } catch (const std::exception &) {
        SKIP_UNLESS_REQUIRED("ffmpeg not found");
    }
    const support::TmpDir tmp("multicam-export-chunk-test");
    const fs::path &dir = tmp.path;
    auto make = [&](const std::string &name) {
        const subprocess::RunResult r = subprocess::run(
            {ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
             "testsrc=s=160x90:r=25", "-f", "lavfi", "-i", "sine=f=300",
             "-frames:v", "2000", "-shortest", "-c:v", "libx264", "-preset",
             "ultrafast", "-g", "25", "-x264-params", "open-gop=1", "-bf",
             "2", "-pix_fmt", "yuv420p", "-c:a", "aac",
             (dir / name).string()});
        if (r.status != 0)
            SKIP_UNLESS_REQUIRED("could not make a test clip: " + r.err);
    };
    make("a.mp4");
    make("b.mp4");
    Project p = multicam::import_sources({
        {"A", (dir / "a.mp4").string()},
        {"B", (dir / "b.mp4").string()},
    });
    p.main_device = "A";
    p.cuts = {{0, "A"}, {1000, "B"}};
    auto parts = [&] {
        std::set<std::string> names;
        for (const auto &e : fs::directory_iterator(dir / "proxies/render"))
            if (e.path().extension() == ".ts")
                names.insert(e.path().filename().string());
        return names;
    };
    const std::string out = (dir / "out.mp4").string();
    multicam::export_programme(p, dir.string(), out);
    // 2000 frames in stretches of 750, broken at the cut too:
    // 0-750, 750-1000 | 1000-1500, 1500-2000.
    const std::set<std::string> before = parts();
    CHECK(before.size() == 4);
    const subprocess::RunResult count = subprocess::run(
        {paths::binary_path("ffprobe"), "-v", "error", "-count_packets",
         "-select_streams", "v", "-show_entries", "stream=nb_read_packets",
         "-of", "csv=p=0", out});
    CHECK(count.out == "2000\n");

    // The cut moved: only the two stretches that touch it are rendered
    // (750-900 and 900-1500); the other two are found again. The two
    // no longer used stay for now (an undo may want them).
    p.cuts[1].frame = 900;
    multicam::export_programme(p, dir.string(), out);
    const std::set<std::string> after = parts();
    int kept = 0;
    for (const std::string &name : before)
        kept += after.contains(name);
    CHECK(kept == 4);
    CHECK(after.size() == 6);
}

TEST_CASE("phone-style angles come out upright and on time") {
    std::string ffmpeg;
    try {
        ffmpeg = paths::binary_path("ffmpeg");
    } catch (const std::exception &) {
        SKIP_UNLESS_REQUIRED("ffmpeg not found");
    }
    const support::TmpDir tmp("multicam-export-phone-test");
    const fs::path &dir = tmp.path;
    bool generating = true;
    auto run = [&](std::vector<std::string> cmd) {
        const subprocess::RunResult r = subprocess::run(cmd);
        if (r.status != 0 && generating)
            SKIP_UNLESS_REQUIRED("could not run " + subprocess::join(cmd) +
                                 ": " + r.err);
        if (r.status != 0)
            FAIL("could not run " + subprocess::join(cmd) + ": " + r.err);
    };
    // Each angle is black with a white bar at x = 60 px per second of
    // its own time, so a frame of the export says which moment it shows.
    const std::string bar =
        ",geq=lum='if(between(X,60*T,60*T+2),235,16)':cb=128:cr=128";
    auto encode = [&](std::vector<std::string> in, const std::string &name) {
        std::vector<std::string> cmd = {ffmpeg, "-v", "error", "-y"};
        cmd.insert(cmd.end(), in.begin(), in.end());
        cmd.insert(cmd.end(), {"-c:v", "libx264", "-crf", "12", "-g", "15",
                               "-pix_fmt", "yuv420p", (dir / name).string()});
        run(cmd);
    };
    encode({"-f", "lavfi", "-i", "color=c=black:s=320x180:r=25" + bar, "-t",
            "4"},
           "a.mp4");
    // 29.97 frames a second.
    encode({"-f", "lavfi", "-i",
            "color=c=black:s=320x180:r=30000/1001" + bar, "-t", "3"},
           "n.mp4");
    // Stored on its side with a rotation tag, as a phone held upright
    // stores a picture: turned a quarter clockwise, to be shown turned
    // back.
    encode({"-f", "lavfi", "-i",
            "color=c=black:s=320x180:r=30" + bar + ",transpose=clock", "-t",
            "3"},
           "r0.mp4");
    run({ffmpeg, "-v", "error", "-y", "-display_rotation", "90", "-i",
         (dir / "r0.mp4").string(), "-c", "copy", (dir / "r.mp4").string()});
    // A frame rate that changes part way: 30 a second, then 60.
    encode({"-f", "lavfi", "-i",
            "color=c=black:s=320x180:r=60" + bar +
                ",select='not(mod(n,2))+gt(n,90)'",
            "-t", "3", "-fps_mode", "vfr"},
           "v.mp4");
    run({ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i", "sine=f=440:d=4",
         (dir / "rec.wav").string()});
    generating = false;

    CHECK(cutter::probe((dir / "v.mp4").string()).vfr);
    CHECK(!cutter::probe((dir / "n.mp4").string()).vfr);
    CHECK(cutter::probe((dir / "r.mp4").string()).rotation.value_or(0) != 0);

    Project p = multicam::import_sources({
        {"", (dir / "rec.wav").string()},
        {"A", (dir / "a.mp4").string()},
        {"N", (dir / "n.mp4").string()},
        {"R", (dir / "r.mp4").string()},
        {"V", (dir / "v.mp4").string()},
    });
    p.main_device = "A";
    const double offsets[] = {0.0, 0.0, 0.8, 0.5, 0.2};
    for (size_t i = 0; i < p.sources.size(); i++)
        p.sources[i].offset = offsets[i];
    REQUIRE(multicam::programme_frames(p) == 100);
    p.cuts = {{0, "A"}, {22, "R"}, {41, "V"}, {63, "N"}, {84, "A"}};

    const std::string out = (dir / "out.mp4").string();
    multicam::export_programme(p, dir.string(), out);
    const std::string raw = out + ".gray";
    run({ffmpeg, "-v", "error", "-y", "-i", out, "-vf",
         "scale=320:2:flags=area", "-pix_fmt", "gray", "-f", "rawvideo",
         raw});
    std::ifstream f(raw, std::ios::binary);
    const std::vector<unsigned char> px((std::istreambuf_iterator<char>(f)),
                                        std::istreambuf_iterator<char>());
    REQUIRE(px.size() == 100 * 640);
    int wrong = 0;
    for (int n = 0; n < 100; n++) {
        double sum = 0, weight = 0;
        for (int x = 0; x < 320; x++)
            if (px[n * 640 + x] > 80) {
                sum += x * static_cast<double>(px[n * 640 + x]);
                weight += px[n * 640 + x];
            }
        const std::string &angle = p.cuts[multicam::cut_at(p, n)].angle;
        const Source &s = *multicam::coverage(p, angle, n);
        // The moment shown, read back from the bar (its centre is one
        // pixel into it): the clip's frame nearest in time, so within
        // half a frame of its own rate (30 a second at the slowest),
        // and a little for reading the bar.
        const double shown = weight > 0 ? (sum / weight - 1) / 60 : -1;
        const double want = multicam::source_time(s, n / 25.0);
        if (shown < 0 || std::abs(shown - want) > 0.022) {
            wrong++;
            UNSCOPED_INFO("frame " << n << " (" << angle << "): shows "
                                   << shown << " s, want " << want);
        }
    }
    CHECK(wrong == 0);
}

TEST_CASE("a 29.97 main camera is copied frame for frame") {
    std::string ffmpeg;
    try {
        ffmpeg = paths::binary_path("ffmpeg");
    } catch (const std::exception &) {
        SKIP_UNLESS_REQUIRED("ffmpeg not found");
    }
    const support::TmpDir tmp("multicam-export-ntsc-test");
    const fs::path &dir = tmp.path;
    const subprocess::RunResult made = subprocess::run(
        {ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
         "color=c=black:s=320x180:r=30000/1001,"
         "geq=lum='if(between(X,3*N,3*N+2),235,16)':cb=128:cr=128",
         "-f", "lavfi", "-i", "sine=f=440", "-frames:v", "90", "-shortest",
         "-c:v", "libx264", "-crf", "12", "-g", "10", "-keyint_min", "10",
         "-sc_threshold", "0", "-bf", "0", "-pix_fmt", "yuv420p", "-c:a",
         "aac", (dir / "a.mp4").string()});
    if (made.status != 0)
        SKIP_UNLESS_REQUIRED("could not make a test clip: " + made.err);
    Project p =
        multicam::import_sources({{"A", (dir / "a.mp4").string()}});
    CHECK(p.fps_num == 30000);
    CHECK(p.fps_den == 1001);
    const int frames = multicam::programme_frames(p);
    CHECK(frames >= 89);
    p.cuts = {{0, "A"}, {37, "A"}};
    CHECK(multicam::main_copy_blocker(p) == "");
    const std::string out = (dir / "out.mp4").string();
    multicam::export_programme(p, dir.string(), out);
    const std::string raw = out + ".gray";
    REQUIRE(subprocess::run({ffmpeg, "-v", "error", "-y", "-i", out, "-vf",
                             "scale=320:2:flags=area", "-pix_fmt", "gray",
                             "-f", "rawvideo", raw})
                .status == 0);
    std::ifstream f(raw, std::ios::binary);
    const std::vector<unsigned char> px((std::istreambuf_iterator<char>(f)),
                                        std::istreambuf_iterator<char>());
    REQUIRE(static_cast<int>(px.size()) == frames * 640);
    int wrong = 0;
    for (int n = 0; n < frames; n++) {
        double sum = 0, weight = 0;
        for (int x = 0; x < 320; x++)
            if (px[n * 640 + x] > 80) {
                sum += x * static_cast<double>(px[n * 640 + x]);
                weight += px[n * 640 + x];
            }
        wrong += weight <= 0 || std::lround((sum / weight - 1) / 3) != n;
    }
    CHECK(wrong == 0);
}

TEST_CASE("a slower angle in a faster programme has no hiccup at a join") {
    std::string ffmpeg;
    try {
        ffmpeg = paths::binary_path("ffmpeg");
    } catch (const std::exception &) {
        SKIP_UNLESS_REQUIRED("ffmpeg not found");
    }
    const support::TmpDir tmp("multicam-export-rate-test");
    const fs::path &dir = tmp.path;
    auto make = [&](const std::string &name, const std::string &rate) {
        // A bar that crosses 300 pixels every two seconds of the clip's
        // own time: one pixel is under 7 ms.
        const subprocess::RunResult r = subprocess::run(
            {ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
             "color=c=black:s=320x180:r=" + rate +
                 ",geq=lum='if(between(X,mod(150*T,300),mod(150*T,300)+2),"
                 "235,16)':cb=128:cr=128",
             "-f", "lavfi", "-i", "sine=f=300", "-t", "17", "-c:v",
             "libx264", "-preset", "ultrafast", "-g", "25", "-pix_fmt",
             "yuv420p", "-c:a", "aac", (dir / name).string()});
        if (r.status != 0)
            SKIP_UNLESS_REQUIRED("could not make a test clip: " + r.err);
    };
    make("a.mp4", "50");
    make("b.mp4", "25");
    Project p = multicam::import_sources({
        {"A", (dir / "a.mp4").string()},
        {"B", (dir / "b.mp4").string()},
    });
    p.main_device = "A";
    REQUIRE(p.fps_num == 50);
    // B's frames fall between the programme's, and it is on screen
    // across the join of two rendered stretches (frame 750).
    p.sources[1].offset = 0.013;
    p.cuts = {{0, "A"}, {700, "B"}};
    const std::string out = (dir / "out.mp4").string();
    multicam::export_programme(p, dir.string(), out, nullptr, nullptr, 200,
                               720, 780);
    const std::string raw = out + ".gray";
    REQUIRE(subprocess::run({ffmpeg, "-v", "error", "-y", "-i", out, "-vf",
                             "scale=320:2:flags=area", "-pix_fmt", "gray",
                             "-f", "rawvideo", raw})
                .status == 0);
    std::ifstream f(raw, std::ios::binary);
    const std::vector<unsigned char> px((std::istreambuf_iterator<char>(f)),
                                        std::istreambuf_iterator<char>());
    REQUIRE(px.size() == 60 * 640);
    int wrong = 0;
    for (int n = 0; n < 60; n++) {
        double sum = 0, weight = 0;
        for (int x = 0; x < 320; x++)
            if (px[n * 640 + x] > 80) {
                sum += x * static_cast<double>(px[n * 640 + x]);
                weight += px[n * 640 + x];
            }
        const double want = std::fmod(
            multicam::source_time(p.sources[1], (720 + n) / 50.0), 2.0);
        const double shown = weight > 0 ? (sum / weight - 1) / 150 : -1;
        // The clip's frame nearest in time: within half of its 40 ms,
        // and a pixel for where the bar is drawn.
        double off = std::abs(shown - want);
        off = std::min(off, 2.0 - off);
        if (shown < 0 || off > 0.028) {
            wrong++;
            UNSCOPED_INFO("frame " << 720 + n << ": shows " << shown
                                   << " s, want " << want);
        }
    }
    CHECK(wrong == 0);
}
