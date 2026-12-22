// Looks: the colour correction's arithmetic, matching one camera to
// another, and that ffmpeg does to a pixel what the arithmetic says.

#include <array>
#include <cmath>
#include <random>
#include <string>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "look.h"
#include "paths.h"
#include "project.h"
#include "proxy.h"
#include "subprocess.h"
#include "support.h"

using Catch::Approx;
using multicam::Look;

namespace {

// A varied scene: random colours, mid-range so that a look can
// be applied without any of it clipping (clipping loses what was there).
std::vector<std::array<double, 3>> scene(unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> uni(0.3, 0.6);
    std::vector<std::array<double, 3>> out(4000);
    for (auto &px : out)
        px = {uni(rng), uni(rng), uni(rng)};
    return out;
}

std::vector<unsigned char> packed(const std::vector<std::array<double, 3>> &s,
                                  const Look &look) {
    std::vector<unsigned char> out;
    for (const auto &px : s)
        for (double v : multicam::apply_look(look, px))
            out.push_back(static_cast<unsigned char>(std::lround(v * 255)));
    return out;
}

}  // namespace

TEST_CASE("a neutral look is no filter at all") {
    CHECK(multicam::look_filter({}, true) == "");
    CHECK(multicam::look_filter({}, false) == "");
    const std::array<double, 3> px = {0.2, 0.5, 0.8};
    CHECK(multicam::apply_look({}, px) == px);
    CHECK(multicam::turn_filter(0) == "");
    CHECK(multicam::turn_filter(4) == "");
    CHECK(multicam::turn_filter(-1) == multicam::turn_filter(3));
}

TEST_CASE("warmth and tint change colour, not exposure") {
    Look l;
    l.warmth = 0.6;
    l.tint = -0.3;
    const std::array<double, 3> grey =
        multicam::apply_look(l, {0.4, 0.4, 0.4});
    CHECK(grey[0] > grey[2]);  // warmer: red over blue
    CHECK(0.2126 * grey[0] + 0.7152 * grey[1] + 0.0722 * grey[2] ==
          Approx(0.4).margin(1e-9));
    l = {};
    l.saturation = 0.0;
    const std::array<double, 3> flat =
        multicam::apply_look(l, {0.9, 0.2, 0.1});
    CHECK(flat[0] == Approx(flat[1]));
    CHECK(flat[1] == Approx(flat[2]));
}

TEST_CASE("matching recovers the look that separates two cameras") {
    // Camera B is camera A seen through a known look; matching A to B
    // must find it again.
    Look truth;
    truth.warmth = -0.25;
    truth.tint = 0.1;
    truth.brightness = 0.05;
    truth.contrast = 1.2;
    truth.saturation = 0.85;
    const auto s = scene(1);
    const Look found = multicam::match_look(
        multicam::colour_stats(packed(s, {})),
        multicam::colour_stats(packed(s, truth)));
    CHECK(found.warmth == Approx(truth.warmth).margin(0.04));
    CHECK(found.tint == Approx(truth.tint).margin(0.04));
    CHECK(found.brightness == Approx(truth.brightness).margin(0.03));
    CHECK(found.contrast == Approx(truth.contrast).margin(0.08));
    CHECK(found.saturation == Approx(truth.saturation).margin(0.1));
    // The same camera against itself needs nothing.
    const Look same = multicam::match_look(
        multicam::colour_stats(packed(s, {})),
        multicam::colour_stats(packed(s, {})));
    CHECK(same.warmth == Approx(0.0).margin(1e-6));
    CHECK(same.contrast == Approx(1.0).margin(1e-6));
    CHECK(same.saturation == Approx(1.0).margin(1e-6));
    // Nothing to compare: nothing changed.
    CHECK(multicam::match_look({}, {}).neutral());
}

TEST_CASE("looks and turns survive the project file") {
    multicam::Project p;
    p.main_device = "cam";
    p.width = 1920;
    p.height = 1080;
    multicam::Source s;
    s.id = "A";
    s.device = "cam";
    s.path = "/x/cam/A.mp4";
    s.has_video = true;
    s.duration = 10;
    s.fps_num = 25;
    s.turn = 3;
    p.sources.push_back(s);
    p.cuts = {{0, "cam"}};
    Look l;
    l.warmth = -0.4;
    l.saturation = 1.2;
    p.looks["cam"] = l;
    p.looks["gone"] = l;  // not a device of the project: dropped on load
    const multicam::Project q =
        multicam::from_json(multicam::to_json(p, "/x"), "/x");
    CHECK(q.sources[0].turn == 3);
    CHECK(q.looks.size() == 1);
    CHECK(q.look("cam") == l);
    CHECK(q.look("other").neutral());
    // A project without either reads as before.
    p.looks.clear();
    p.sources[0].turn = 0;
    const std::string plain = multicam::to_json(p, "/x");
    CHECK(plain.find("looks") == std::string::npos);
    CHECK(plain.find("turn") == std::string::npos);
}

TEST_CASE("the preview graph runs a tile through its device's look") {
    multicam::Grid g;
    g.tile_w = 960;
    g.tile_h = 540;
    g.cols = 2;
    g.rows = 1;
    g.devices = {"wide", "phone"};
    Look l;
    l.warmth = 0.3;
    const std::string plain = multicam::lavfi_graph(g, true);
    CHECK(plain.find("colorchannelmixer") == std::string::npos);
    const std::string with =
        multicam::lavfi_graph(g, true, {{"phone", l}});
    CHECK(with.find("[vid2]scale=") == 0);
    CHECK(with.find("[look2];[vid1][look2]xstack") != std::string::npos);
    CHECK(with.find(",[look2]") == std::string::npos);  // no dangling comma
}

TEST_CASE("ffmpeg does to a pixel what the look's arithmetic says") {
    std::string ffmpeg;
    try {
        ffmpeg = paths::binary_path("ffmpeg");
    } catch (const std::exception &) {
        SKIP_UNLESS_REQUIRED("ffmpeg not found");
    }
    Look l;
    l.warmth = -0.5;
    l.tint = 0.15;
    l.brightness = 0.04;
    l.contrast = 1.15;
    l.saturation = 0.9;
    for (const bool fine : {false, true}) {
        // One flat colour in, as BT.709 video; one pixel out.
        std::string vf = multicam::look_filter(l, fine) +
                         "scale=in_color_matrix=bt709:in_range=tv,"
                         "format=rgb24";
        const subprocess::RunResult r = subprocess::run(
            {ffmpeg, "-v", "error", "-f", "lavfi", "-i",
             "color=c=0xB08040:s=16x16,format=rgb24,"
             "scale=out_color_matrix=bt709:out_range=tv,format=yuv444p",
             "-frames:v", "1", "-vf", vf, "-f", "rawvideo", "-"});
        INFO(r.err);
        REQUIRE(r.status == 0);
        REQUIRE(r.out.size() == 16 * 16 * 3);
        const std::array<double, 3> want = multicam::apply_look(
            l, {0xB0 / 255.0, 0x80 / 255.0, 0x40 / 255.0});
        for (int c = 0; c < 3; c++) {
            INFO("channel " << c << (fine ? " fine" : " preview"));
            CHECK(static_cast<unsigned char>(r.out[c]) / 255.0 ==
                  Approx(want[c]).margin(0.015));
        }
    }
}
