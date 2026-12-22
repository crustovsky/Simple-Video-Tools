// Audio sync on synthetic recordings with known offsets and clock rates,
// plus one pass through real files made with ffmpeg.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "paths.h"
#include "support.h"
#include "project.h"
#include "subprocess.h"
#include "sync.h"

using Catch::Approx;

namespace {

constexpr int RATE = audiosync::SAMPLE_RATE;

// Something like a stage: bursts of band-limited noise of random length
// and level with random pauses, never repeating.
std::vector<float> programme(double seconds, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> uni(0.0f, 1.0f);
    std::vector<float> out(static_cast<size_t>(seconds * RATE));
    float lp1 = 0, lp2 = 0, level = 0;
    size_t until = 0;
    for (size_t i = 0; i < out.size(); i++) {
        if (i >= until) {
            level = uni(rng) < 0.3f ? 0.0f : 0.2f + 0.8f * uni(rng);
            until = i + static_cast<size_t>((0.05f + 0.35f * uni(rng)) * RATE);
        }
        lp1 += 0.25f * (uni(rng) * 2 - 1 - lp1);
        lp2 += 0.25f * (lp1 - lp2);
        out[i] = level * lp2 * 4;
    }
    return out;
}

// What a second device hears: the programme from `offset` seconds on, its
// clock running at `rate`, quieter, with its own noise on top.
std::vector<float> record(const std::vector<float> &ref, double offset,
                          double seconds, double rate, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
    std::vector<float> out(static_cast<size_t>(seconds * RATE));
    for (size_t j = 0; j < out.size(); j++) {
        const double at =
            (offset + static_cast<double>(j) / RATE / rate) * RATE;
        const long i = static_cast<long>(std::floor(at));
        float s = 0;
        if (i >= 0 && i + 1 < static_cast<long>(ref.size())) {
            const float f = static_cast<float>(at - static_cast<double>(i));
            s = ref[i] * (1 - f) + ref[i + 1] * f;
        }
        out[j] = 0.5f * s + 0.03f * uni(rng);
    }
    return out;
}

// The same recording as heard in a hall: the direct sound followed by
// reflections that together carry more energy than it does.
std::vector<float> in_a_hall(const std::vector<float> &dry, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> uni(0.0f, 1.0f);
    std::vector<float> out = dry;
    for (int tap = 0; tap < 60; tap++) {
        const float delay_s = 0.004f + 0.6f * uni(rng);
        const size_t delay = static_cast<size_t>(delay_s * RATE);
        const float gain = (uni(rng) < 0.5f ? -1.0f : 1.0f) * 0.45f *
                           std::exp(-delay_s / 0.25f);
        for (size_t i = delay; i < out.size(); i++)
            out[i] += gain * dry[i - delay];
    }
    return out;
}

}  // namespace

TEST_CASE("a match in a reverberant hall is confident, and still exact") {
    // No single window's peak stands far out there; the windows agree.
    const std::vector<float> ref = in_a_hall(programme(400, 21), 22);
    const audiosync::Alignment a = audiosync::align(
        ref, in_a_hall(record(programme(400, 21), 133.37, 150, 1.0, 23), 24));
    CHECK(a.offset == Approx(133.37).margin(0.01));
    CHECK(a.confidence > 10.0);
    CHECK(a.windows > 5);
    // Unrelated audio in the same hall still does not match.
    CHECK(audiosync::align(ref, in_a_hall(programme(150, 25), 26)).confidence <
          audiosync::MIN_CONFIDENCE);
}

TEST_CASE("a few seconds are found near where a clock says they are") {
    const std::vector<float> dry = programme(1200, 27);
    const std::vector<float> ref = in_a_hall(dry, 28);
    const std::vector<float> clip =
        in_a_hall(record(dry, 700.123, 5, 1.0, 29), 30);
    // The clock is a second and a half out; the sound settles it.
    const audiosync::Alignment a =
        audiosync::align_near(ref, clip, 701.6, 3.0);
    CHECK(a.offset == Approx(700.123).margin(0.01));
    // Outside the reference altogether: nothing, not a guess.
    CHECK(audiosync::align_near(ref, clip, 5000.0, 3.0).confidence == 0.0);
}

TEST_CASE("clocks that drift further than one search reaches are followed") {
    // 400 ppm over 25 minutes is 0.6 s; each window searches 0.5 s.
    const std::vector<float> ref = programme(1600, 31);
    const audiosync::Alignment a =
        audiosync::align(ref, record(ref, 10.0, 1500, 1.0004, 32));
    CHECK(a.rate == Approx(1.0004).margin(5e-6));
    CHECK(a.offset == Approx(10.0).margin(0.005));
    CHECK(a.windows > 80);
}

TEST_CASE("a clip is found on the reference to well under a millisecond") {
    const std::vector<float> ref = programme(300, 1);
    const audiosync::Alignment a =
        audiosync::align(ref, record(ref, 47.3217, 120, 1.0, 2));
    CHECK(a.offset == Approx(47.3217).margin(0.0005));
    CHECK(a.rate == Approx(1.0).margin(5e-6));
    CHECK(a.confidence > 3.0);
    CHECK(a.windows > 5);
}

TEST_CASE("a clock running fast is measured to a few ppm") {
    const std::vector<float> ref = programme(600, 3);
    const audiosync::Alignment a =
        audiosync::align(ref, record(ref, 20.0, 500, 1.00005, 4));
    CHECK(a.offset == Approx(20.0).margin(0.001));
    CHECK(a.rate == Approx(1.00005).margin(3e-6));
    CHECK(a.confidence > 3.0);
}

TEST_CASE("a clip that started before the reference gets a negative offset") {
    const std::vector<float> ref = programme(100, 5);
    const audiosync::Alignment a =
        audiosync::align(ref, record(ref, -30.0, 90, 1.0, 6));
    CHECK(a.offset == Approx(-30.0).margin(0.0005));
    CHECK(a.confidence > 3.0);
}

TEST_CASE("a short clip is placed, with its rate left at 1") {
    const std::vector<float> ref = programme(300, 7);
    const audiosync::Alignment a =
        audiosync::align(ref, record(ref, 201.4, 20, 1.00005, 8));
    CHECK(a.offset == Approx(201.4).margin(0.001));
    CHECK(a.rate == 1.0);
    CHECK(a.confidence > 3.0);
}

TEST_CASE("unrelated or silent audio comes back as low confidence") {
    const std::vector<float> ref = programme(300, 9);
    CHECK(audiosync::align(ref, programme(120, 10)).confidence <
          audiosync::MIN_CONFIDENCE);
    CHECK(audiosync::align(ref, std::vector<float>(60 * RATE, 0.0f)).confidence <
          audiosync::MIN_CONFIDENCE);
    CHECK(audiosync::align(ref, {}).confidence == 0.0);
}

TEST_CASE("recordings that only share a click at the start don't match") {
    // Two different programmes, each opening with the same loud click:
    // the onset envelopes line up on it, the audio itself does not.
    std::vector<float> ref = programme(120, 12), other = programme(60, 13);
    for (int i = 0; i < 40; i++)
        ref[i] = other[i] = i % 2 ? 8.0f : -8.0f;
    CHECK(audiosync::align(ref, other).confidence < audiosync::MIN_CONFIDENCE);
}

TEST_CASE("a clip of a few seconds still gets a fine offset") {
    const std::vector<float> ref = programme(120, 14);
    const audiosync::Alignment a = audiosync::align(ref, record(ref, 63.21, 4, 1.0, 15));
    CHECK(a.offset == Approx(63.21).margin(0.001));
    CHECK(a.windows > 0);
    CHECK(a.confidence >= audiosync::MIN_CONFIDENCE);
}

TEST_CASE("files made with ffmpeg import and sync end to end") {
    namespace fs = std::filesystem;
    std::string ffmpeg;
    try {
        ffmpeg = paths::binary_path("ffmpeg");
        paths::binary_path("ffprobe");
    } catch (const std::exception &) {
        SKIP_UNLESS_REQUIRED("ffmpeg/ffprobe not found");
    }
    const support::TmpDir tmp("multicam-sync-test");
    const fs::path &dir = tmp.path;
    fs::create_directories(dir / "camA");
    fs::create_directories(dir / "phone");
    fs::create_directories(dir / "rec");

    const std::vector<float> ref = programme(150, 11);
    const std::string raw = (dir / "ref.f32").string();
    std::ofstream(raw, std::ios::binary)
        .write(reinterpret_cast<const char *>(ref.data()),
               static_cast<std::streamsize>(ref.size() * sizeof(float)));
    auto make = [&](std::vector<std::string> args) {
        std::vector<std::string> cmd = {ffmpeg, "-v", "error", "-y"};
        cmd.insert(cmd.end(), args.begin(), args.end());
        const subprocess::RunResult r = subprocess::run(cmd);
        if (r.status != 0)
            SKIP_UNLESS_REQUIRED("ffmpeg could not build the test media: " + r.err);
    };
    const std::vector<std::string> pcm = {"-f", "f32le", "-ar", "8000",
                                          "-ac", "1"};
    auto from = [&](const std::string &ss) {
        std::vector<std::string> in = pcm;
        in.insert(in.end(), {"-ss", ss, "-i", raw});
        return in;
    };
    // The recorder hears everything; camA joins 12.5 s in for 100 s; a
    // 30 fps phone joins at 40 s for 30 s.
    std::vector<std::string> a = from("0");
    a.push_back((dir / "rec" / "rec.wav").string());
    make(a);
    a = from("12.5");
    a.insert(a.end(), {"-f", "lavfi", "-i", "testsrc2=s=320x180:r=25",
                       "-t", "100", "-c:v", "libx264", "-preset",
                       "ultrafast", "-c:a", "aac", "-b:a", "128k",
                       (dir / "camA" / "C0001.mp4").string()});
    make(a);
    a = from("40");
    a.insert(a.end(), {"-f", "lavfi", "-i", "testsrc2=s=180x320:r=30",
                       "-t", "30", "-c:v", "libx264", "-preset",
                       "ultrafast", "-c:a", "aac", "-b:a", "128k",
                       (dir / "phone" / "clip.mp4").string()});
    make(a);

    multicam::Project p = multicam::import_sources({
        {"", (dir / "rec" / "rec.wav").string()},
        {"", (dir / "camA" / "C0001.mp4").string()},
        {"", (dir / "phone" / "clip.mp4").string()},
    });
    CHECK(p.main_device == "camA");
    CHECK(p.master_audio == "rec");
    CHECK(p.fps_num == 25);
    CHECK(p.width == 320);
    CHECK(multicam::devices(p) ==
          std::vector<std::string>{"camA", "phone"});

    multicam::sync_sources(p);
    const multicam::Source &rec = *p.source("rec"),
                           &cam = *p.source("C0001"),
                           &phone = *p.source("clip");
    CHECK(cam.confidence >= audiosync::MIN_CONFIDENCE);
    CHECK(phone.confidence >= audiosync::MIN_CONFIDENCE);
    CHECK(cam.rate == 1.0);
    CHECK(cam.offset * 25 == Approx(std::round(cam.offset * 25)));
    // The same instant (50 s into the recording) in each file.
    const double g = multicam::global_time(rec, 50.0);
    CHECK(multicam::source_time(cam, g) == Approx(37.5).margin(0.003));
    CHECK(multicam::source_time(phone, g) == Approx(10.0).margin(0.003));
    CHECK(multicam::programme_frames(p) == 150 * 25);
    CHECK(multicam::coverage(p, "phone", 30 * 25) == nullptr);
    CHECK(multicam::coverage(p, "phone", 50 * 25) == &phone);

    const std::string file = (dir / "play.multicam.json").string();
    multicam::save(p, file);
    const multicam::Project q = multicam::load(file);
    CHECK(q.source("C0001")->path == cam.path);
    CHECK(q.source("clip")->offset == phone.offset);

    // A recording that turns up after editing has begun: synced into the
    // project as it stands, with the reference nudged and cuts made,
    // and nothing that was there moves.
    fs::create_directories(dir / "late");
    a = from("70");
    a.insert(a.end(), {"-f", "lavfi", "-i", "testsrc2=s=320x180:r=30",
                       "-t", "20", "-c:v", "libx264", "-preset",
                       "ultrafast", "-c:a", "aac", "-b:a", "128k",
                       (dir / "late" / "L1.mp4").string()});
    make(a);
    multicam::Project e = multicam::load(file);
    e.cuts = {{0, "camA"}, {1100, "phone"}, {1400, "camA"}};
    for (multicam::Source &s : e.sources)
        if (s.id == "rec")
            s.nudge = 0.2;
    const multicam::Project before = e;
    const std::vector<std::string> added = multicam::add_sources(
        e, dir.string(),
        {{"", (dir / "late" / "L1.mp4").string()},
         {"", (dir / "phone" / "clip.mp4").string()}});  // already there
    CHECK(added == std::vector<std::string>{"L1"});
    REQUIRE(e.sources.size() == before.sources.size() + 1);
    for (size_t i = 0; i < before.sources.size(); i++) {
        CHECK(e.sources[i].offset == before.sources[i].offset);
        CHECK(e.sources[i].rate == before.sources[i].rate);
        CHECK(e.sources[i].nudge == before.sources[i].nudge);
    }
    CHECK(e.cuts == before.cuts);
    CHECK(multicam::programme_frames(e) == multicam::programme_frames(before));
    CHECK(multicam::devices(e) ==
          std::vector<std::string>{"camA", "phone", "late"});
    const multicam::Source &late = *e.source("L1");
    CHECK(late.confidence >= audiosync::MIN_CONFIDENCE);
    // 80 s into the recorder, as the nudged project now plays it, is
    // 10 s into the new clip.
    const double g2 = multicam::global_time(*e.source("rec"), 80.0);
    CHECK(multicam::source_time(late, g2) == Approx(10.0).margin(0.003));
    // Again: nothing new, nothing changed.
    CHECK(multicam::add_sources(e, dir.string(),
                                {{"", (dir / "late" / "L1.mp4").string()}})
              .empty());
    CHECK(e.sources.size() == before.sources.size() + 1);
}
