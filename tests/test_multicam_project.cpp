// Timeline mapping, placement of synced sources, coverage, project file.

#include <cmath>
#include <map>
#include <stdexcept>
#include <string>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "project.h"

using Catch::Approx;
using multicam::Project;
using multicam::Source;

namespace {

Source video(const std::string &id, const std::string &device,
             double duration) {
    Source s;
    s.id = id;
    s.device = device;
    s.path = "/media/" + id + ".mp4";
    s.has_video = s.has_audio = true;
    s.duration = duration;
    s.fps_num = 25;
    s.width = 1920;
    s.height = 1080;
    return s;
}

Source recorder(const std::string &id, double duration) {
    Source s = video(id, id, duration);
    s.path = "/media/" + id + ".wav";
    s.has_video = false;
    s.fps_num = 0;
    s.width = s.height = 0;
    return s;
}

// A recorder as reference, camA as main camera, a phone as second angle.
Project sample() {
    Project p;
    p.width = 1920;
    p.height = 1080;
    p.main_device = "camA";
    p.master_audio = p.sync_reference = "rec";
    p.sources = {recorder("rec", 600), video("camA", "camA", 500),
                 video("phone", "phone", 60)};
    p.cuts = {{0, "camA"}};
    return p;
}

audiosync::Alignment found(double offset, double rate = 1.0) {
    return {offset, rate, 10.0, 5};
}

}  // namespace

TEST_CASE("mapping applies offset, rate and nudge, and inverts") {
    Source s = video("a", "a", 100);
    s.offset = 10.0;
    s.rate = 1.0001;
    s.nudge = 0.04;
    CHECK(multicam::source_time(s, 10.0) == Approx(0.04));
    CHECK(multicam::source_time(s, 110.0) == Approx(100.0 * 1.0001 + 0.04));
    for (double t : {-5.0, 0.0, 10.0, 3600.0})
        CHECK(multicam::global_time(s, multicam::source_time(s, t)) ==
              Approx(t).margin(1e-9));
}

TEST_CASE("placement puts the programme on the main camera's clock") {
    Project p = sample();
    // camA starts 30.013 s into the recording and runs 40 ppm fast.
    multicam::place_on_timeline(
        p, {{"camA", found(30.013, 1.00004)}, {"phone", found(100.0)}});
    const Source &rec = p.sources[0], &cam = p.sources[1],
                 &phone = p.sources[2];

    SECTION("the main camera has rate 1 and sits on a whole frame") {
        CHECK(cam.rate == 1.0);
        CHECK(cam.offset * 25 == Approx(std::round(cam.offset * 25)));
        CHECK(cam.offset == Approx(30.0).margin(0.021));
    }
    SECTION("the master audio starts within half a frame of 0") {
        CHECK(std::abs(rec.offset) <= 0.02 + 1e-9);
        CHECK(rec.rate == Approx(1.0 / 1.00004));
    }
    SECTION("sync between sources survives the change of clock") {
        // The same instant in every source: recording time 130 s.
        const double g = multicam::global_time(rec, 130.0);
        CHECK(multicam::source_time(cam, g) ==
              Approx((130.0 - 30.013) * 1.00004).margin(1e-9));
        CHECK(multicam::source_time(phone, g) ==
              Approx(30.0).margin(1e-9));
    }
    SECTION("the programme is as long as the master audio") {
        CHECK(multicam::programme_frames(p) ==
              Approx(600 * 1.00004 * 25).margin(1.0));
    }
}

TEST_CASE("the main camera's other clips snap to the grid at rate 1") {
    Project p = sample();
    p.sources.push_back(video("camA2", "camA", 50));
    multicam::place_on_timeline(p, {{"camA", found(30.013)},
                                    {"camA2", found(540.007, 1.00001)},
                                    {"phone", found(100.0)}});
    const Source &second = p.sources[3];
    CHECK(second.rate == 1.0);
    CHECK(second.offset * 25 == Approx(std::round(second.offset * 25)));
    CHECK(second.offset == Approx(540.0).margin(0.021));
}

TEST_CASE("a main camera that failed to sync leaves the reference clock") {
    Project p = sample();
    multicam::place_on_timeline(p, {{"phone", found(100.0)}});
    CHECK(p.sources[0].offset == 0.0);
    CHECK(p.sources[0].rate == 1.0);
    CHECK(p.sources[1].confidence == 0.0);
    CHECK(p.sources[2].offset == Approx(100.0));
}

TEST_CASE("coverage finds the clip that has a picture at a frame") {
    Project p = sample();
    p.sources.push_back(video("phone2", "phone", 20));
    multicam::place_on_timeline(p, {{"camA", found(30.0)},
                                    {"phone", found(100.0)},
                                    {"phone2", found(200.0)}});
    using multicam::coverage;
    CHECK(coverage(p, "camA", 0) == nullptr);
    CHECK(coverage(p, "camA", 30 * 25)->id == "camA");
    CHECK(coverage(p, "camA", 530 * 25 - 1)->id == "camA");
    CHECK(coverage(p, "camA", 530 * 25) == nullptr);
    CHECK(coverage(p, "phone", 130 * 25)->id == "phone");
    CHECK(coverage(p, "phone", 180 * 25) == nullptr);  // between clips
    CHECK(coverage(p, "phone", 210 * 25)->id == "phone2");
    CHECK(coverage(p, "rec", 100) == nullptr);  // audio only
    CHECK(multicam::devices(p) ==
          std::vector<std::string>{"camA", "phone"});
}

TEST_CASE("project file round-trips with paths relative to its folder") {
    Project p = sample();
    multicam::place_on_timeline(
        p, {{"camA", found(30.013, 1.00004)}, {"phone", found(100.0)}});
    p.sources[2].nudge = -0.04;
    p.cuts = {{0, "camA"}, {1059, "phone"}, {1500, "camA"}};

    const std::string text = multicam::to_json(p, "/media");
    CHECK(text.find("\"path\": \"camA.mp4\"") != std::string::npos);
    const Project q = multicam::from_json(text, "/elsewhere");
    CHECK(q.sources[1].path == "/elsewhere/camA.mp4");
    CHECK(q.cuts == p.cuts);
    CHECK(q.main_device == "camA");
    CHECK(q.master_audio == "rec");
    CHECK(q.fps_num == 25);
    CHECK(q.sources[1].offset == p.sources[1].offset);
    CHECK(q.sources[0].rate == p.sources[0].rate);
    CHECK(q.sources[2].nudge == -0.04);
    CHECK_FALSE(q.sources[0].has_video);
    // Saving what was loaded changes nothing.
    CHECK(multicam::to_json(q, "/elsewhere") == text);
}

TEST_CASE("a broken project file fails loudly") {
    Project p = sample();
    auto reject = [&](const Project &bad) {
        CHECK_THROWS_AS(
            multicam::from_json(multicam::to_json(bad, "/media"), "/media"),
            std::runtime_error);
    };
    SECTION("cut to an unknown angle") {
        p.cuts.push_back({10, "nobody"});
        reject(p);
    }
    SECTION("cut to an audio-only source") {
        p.cuts.push_back({10, "rec"});
        reject(p);
    }
    SECTION("cuts out of order") {
        p.cuts = {{0, "camA"}, {50, "phone"}, {50, "camA"}};
        reject(p);
    }
    SECTION("first cut not at frame 0") {
        p.cuts = {{5, "camA"}};
        reject(p);
    }
    SECTION("unknown master audio") {
        p.master_audio = "gone";
        reject(p);
    }
    SECTION("not json, wrong version") {
        CHECK_THROWS_AS(multicam::from_json("nope", "/"),
                        std::runtime_error);
        CHECK_THROWS_AS(multicam::from_json("{\"version\": 2}", "/"),
                        std::runtime_error);
    }
}

TEST_CASE("the main camera guess prefers a camera to a long upright clip") {
    Project p;
    Source cam = video("c1", "camera", 600);
    cam.width = 1920;
    cam.height = 1080;
    Source phone = video("p1", "phone", 1000);
    phone.width = 1080;
    phone.height = 1920;
    p.sources = {cam, phone};
    // The phone ran longer, but the camera has more than half as much.
    CHECK(multicam::guess_main_device(p) == "camera");
    // A camera that only caught a few minutes does not win.
    p.sources[0].duration = 300;
    CHECK(multicam::guess_main_device(p) == "phone");
    // Among landscape devices, simply the most footage.
    p.sources[1].width = 1920;
    p.sources[1].height = 1080;
    p.sources[0].duration = 900;
    CHECK(multicam::guess_main_device(p) == "phone");
    p.sources.clear();
    CHECK_THROWS(multicam::guess_main_device(p));
}

TEST_CASE("choosing the main camera and the sound sets what follows") {
    Project p;
    Source cam = video("c1", "camera", 600);
    cam.width = 1920;
    cam.height = 1080;
    cam.fps_num = 25;
    cam.has_audio = true;
    Source phone = video("p1", "phone", 300);
    phone.width = 1080;
    phone.height = 1920;
    phone.fps_num = 30;
    phone.has_audio = true;
    Source mute = video("m1", "mute", 100);
    mute.has_audio = false;
    p.sources = {cam, phone, mute};
    multicam::choose_roles(p, "phone", "c1");
    CHECK(p.main_device == "phone");
    CHECK(p.fps_num == 30);
    CHECK(p.width == 1080);
    CHECK(p.height == 1920);
    CHECK(p.master_audio == "c1");
    CHECK(p.sync_reference == "c1");
    CHECK(p.cuts == std::vector<multicam::Cut>{{0, "phone"}});
    // No sound at all is allowed; a camera or a recording that is not
    // there, or one without sound as the sound, is not.
    multicam::choose_roles(p, "camera", "");
    CHECK(p.master_audio.empty());
    CHECK_THROWS(multicam::choose_roles(p, "nobody", "c1"));
    CHECK_THROWS(multicam::choose_roles(p, "camera", "nothing"));
    CHECK_THROWS(multicam::choose_roles(p, "camera", "m1"));
    CHECK(p.main_device == "camera");
}
