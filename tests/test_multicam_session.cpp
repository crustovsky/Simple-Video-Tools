// The editing session without a window: what the keys do to the edit,
// what is one undo step, and when the work counts as kept.

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "session.h"
#include "support.h"

namespace fs = std::filesystem;
using multicam::Cut;
using multicam::Note;
using multicam::Project;
using multicam::Session;
using multicam::Source;
using Cuts = std::vector<Cut>;

namespace {

Source clip(const std::string &id, const std::string &device, double offset,
            double duration, const fs::path &dir) {
    Source s;
    s.id = id;
    s.device = device;
    s.path = (dir / (id + ".mp4")).string();
    s.has_video = true;
    s.duration = duration;
    s.offset = offset;
    s.fps_num = 25;
    return s;
}

// 40 s at 25 fps = 1000 frames. A covers everything, B frames 250-750.
// Written to a file, since a session is opened on one.
std::string sample(const fs::path &dir) {
    Project p;
    p.main_device = "A";
    p.sources = {clip("a", "A", 0, 40, dir), clip("b", "B", 10, 20, dir)};
    p.cuts = {{0, "A"}};
    const std::string path = (dir / "show.multicam.json").string();
    multicam::save(p, path);
    return path;
}

const auto LONG = std::chrono::hours(1);

}  // namespace

TEST_CASE("an edit is one undo step and makes the session dirty") {
    const support::TmpDir tmp("multicam-session-edit");
    Session s(sample(tmp.path), false);
    CHECK_FALSE(s.dirty());
    CHECK_FALSE(s.undo().done);

    Note n = s.cut_to(300, "B", false);
    CHECK(n.text == "Cut to B.");
    CHECK_FALSE(n.error);
    CHECK(s.dirty());
    CHECK(s.project().cuts == Cuts{{0, "A"}, {300, "B"}});

    SECTION("a camera with no picture there is refused, and says so") {
        n = s.cut_to(100, "B", false);
        CHECK(n.error);
        CHECK(n.text == "B has no picture here.");
        CHECK(s.project().cuts.size() == 2);
    }
    SECTION("the camera already on air is nothing to report") {
        n = s.cut_to(350, "B", false);
        CHECK(n.text.empty());
        CHECK(s.project().cuts.size() == 2);
    }
    SECTION("undo and redo") {
        CHECK(s.undo().done);
        CHECK(s.project().cuts == Cuts{{0, "A"}});
        CHECK(s.dirty());  // differs from the file only by coincidence
        CHECK(s.redo().done);
        CHECK(s.project().cuts == Cuts{{0, "A"}, {300, "B"}});
        CHECK_FALSE(s.redo().done);
    }
    SECTION("the whole segment changes camera") {
        s.cut_to(400, "A", false);
        n = s.cut_to(350, "A", true);
        CHECK(n.text == "Segment changed to A.");
        // A cut stays until it is removed, even between two of a kind.
        CHECK(s.project().cuts == Cuts{{0, "A"}, {300, "A"}, {400, "A"}});
    }
    SECTION("moving and removing the cut the playhead is in") {
        Note note;
        CHECK(s.nudge_cut(320, -10, note) == 290);
        CHECK(note.text.empty());
        CHECK(s.project().cuts[1].frame == 290);
        // Up against the start of B's clip it stops there.
        CHECK(s.nudge_cut(320, -100, note) == 250);
        // The first cut is the start of the programme.
        CHECK(s.nudge_cut(100, 5, note) == -1);
        CHECK(note.error);
        CHECK(s.remove_cut(100).error);
        CHECK(s.remove_cut(600).text == "Cut removed.");
        CHECK(s.project().cuts == Cuts{{0, "A"}});
    }
}

TEST_CASE("a drag is one undo step however far it goes") {
    const support::TmpDir tmp("multicam-session-drag");
    Session s(sample(tmp.path), false);
    s.cut_to(300, "B", false);
    s.begin_drag();
    for (int f = 301; f <= 340; f++)
        multicam::move_cut(s.drag(), 1, f);
    CHECK(s.project().cuts[1].frame == 340);
    CHECK(s.undo().done);
    CHECK(s.project().cuts[1].frame == 300);
    // The next drag is a step of its own.
    CHECK(s.redo().done);
    s.begin_drag();
    multicam::move_cut(s.drag(), 1, 350);
    CHECK(s.undo().done);
    CHECK(s.project().cuts[1].frame == 340);
}

TEST_CASE("undo says when the preview must be laid out again") {
    const support::TmpDir tmp("multicam-session-relayout");
    Session s(sample(tmp.path), false);
    s.cut_to(300, "B", false);
    CHECK(s.edit([](Project &p) {
        return multicam::nudge_source(p, "b", 0.04);
    }));
    Session::Step step = s.undo();  // the nudge
    CHECK(step.done);
    CHECK(step.relayout);
    step = s.undo();  // the cut
    CHECK(step.done);
    CHECK_FALSE(step.relayout);
    CHECK(s.redo().done);
    CHECK(s.redo().relayout);
}

TEST_CASE("switches made while playing land together when playback stops") {
    const support::TmpDir tmp("multicam-session-pass");
    Session s(sample(tmp.path), false);
    CHECK_FALSE(s.recording());
    CHECK(s.commit_pass(500).text.empty());  // nothing to write

    CHECK(s.switch_live(300, "B").text.empty());
    CHECK(s.recording());
    CHECK_FALSE(s.dirty());  // not in the cuts yet
    CHECK(s.project().cuts.size() == 1);
    // What is on air meanwhile: B from the switch, and the camera that
    // was on before from where playback stands.
    CHECK(s.with_pass(350).cuts == Cuts{{0, "A"}, {300, "B"}, {350, "A"}});

    // The same camera again is no switch; one without a picture is said.
    CHECK(s.switch_live(320, "B").text.empty());
    CHECK(s.switches() == 1);
    // A switch never lands before the one made last, however late the
    // hand was allowed to be.
    CHECK(s.switch_live(290, "A").text.empty());
    CHECK(s.with_pass(400).cuts == Cuts{{0, "A"}, {300, "B"}, {301, "A"}});
    CHECK(s.switch_live(800, "B").error);  // B ends at 750
    CHECK(s.switches() == 2);

    const Note n = s.commit_pass(400);
    CHECK(n.text == "2 switch(es) recorded.");
    CHECK_FALSE(s.recording());
    CHECK(s.dirty());
    CHECK(s.project().cuts == Cuts{{0, "A"}, {300, "B"}, {301, "A"}});
    // The whole pass is one step.
    CHECK(s.undo().done);
    CHECK(s.project().cuts == Cuts{{0, "A"}});
}

TEST_CASE("marks keep in before out") {
    const support::TmpDir tmp("multicam-session-marks");
    Session s(sample(tmp.path), false);
    CHECK_FALSE(s.marked());
    s.set_mark_in(100);
    CHECK_FALSE(s.marked());
    s.set_mark_out(199);  // the last frame included
    CHECK(s.marked());
    CHECK(s.mark_in() == 100);
    CHECK(s.mark_out() == 200);
    s.set_mark_in(300);  // past the out: the out goes
    CHECK(s.mark_out() == -1);
    s.set_mark_out(250);  // before the in: the in goes
    CHECK(s.mark_in() == -1);
    s.set_mark_in(250);  // one frame is a range
    CHECK(s.marked());
    s.clear_marks();
    CHECK_FALSE(s.marked());
    CHECK_FALSE(s.dirty());  // marks are not part of the project
}

TEST_CASE("save writes the project and the quality is kept in it") {
    const support::TmpDir tmp("multicam-session-save");
    const std::string path = sample(tmp.path);
    {
        Session s(path, false);
        s.cut_to(300, "B", false);
        s.set_quality(15);
        s.set_quality(15);  // no change, no harm
        CHECK(s.undo().done);  // the cut; the quality is not a step
        CHECK(s.project().crf == 15);
        s.redo();
        s.save();
        CHECK_FALSE(s.dirty());
    }
    const Project p = multicam::load(path);
    CHECK(p.cuts == Cuts{{0, "A"}, {300, "B"}});
    CHECK(p.crf == 15);
}

TEST_CASE("unsaved work is kept beside the project and picked up again") {
    const support::TmpDir tmp("multicam-session-autosave");
    const std::string path = sample(tmp.path);
    const std::string kept = path + ".autosave";
    const auto t0 = Session::Clock::now();
    {
        Session s(path, true, std::chrono::seconds(20));
        CHECK_FALSE(s.restored());
        s.cut_to(300, "B", false);
        CHECK(s.autosave(t0 + std::chrono::seconds(5)).text.empty());
        CHECK_FALSE(fs::exists(kept));  // not due yet
        CHECK(s.autosave(t0 + std::chrono::seconds(30)).text.empty());
        CHECK(fs::exists(kept));
        // Unchanged work is not written again.
        const auto stamp = fs::last_write_time(kept);
        s.autosave(t0 + std::chrono::seconds(60));
        CHECK(fs::last_write_time(kept) == stamp);
        // Left without saving or discarding, as a crash would.
    }
    REQUIRE(fs::exists(kept));
    // Newer than the project: the next session carries on from it.
    fs::last_write_time(kept, fs::last_write_time(path) +
                                  std::chrono::seconds(2));
    {
        Session s(path, true);
        CHECK(s.restored());
        CHECK(s.dirty());
        CHECK(s.project().cuts == Cuts{{0, "A"}, {300, "B"}});

        SECTION("saving takes it along") {
            s.save();
            CHECK_FALSE(fs::exists(kept));
            CHECK(multicam::load(path).cuts.size() == 2);
        }
        SECTION("so does discarding, and the project stays as it was") {
            s.discard();
            CHECK_FALSE(s.dirty());
            CHECK_FALSE(fs::exists(kept));
            CHECK(multicam::load(path).cuts.size() == 1);
        }
    }
    SECTION("a session that keeps none ignores one that is there") {
        Session s(path, false);
        CHECK_FALSE(s.restored());
        CHECK(s.project().cuts.size() == 1);
        s.cut_to(300, "B", false);
        s.autosave(Session::Clock::now() + LONG);
        CHECK(multicam::load(kept).cuts.size() == 2);  // the old one
    }
    SECTION("one older than the project is ignored") {
        fs::last_write_time(kept, fs::last_write_time(path) -
                                      std::chrono::seconds(60));
        Session s(path, true);
        CHECK_FALSE(s.restored());
    }
    SECTION("one that cannot be read is ignored") {
        std::ofstream(kept) << "{ not json";
        fs::last_write_time(kept, fs::last_write_time(path) +
                                      std::chrono::seconds(2));
        Session s(path, true);
        CHECK_FALSE(s.restored());
        CHECK(s.project().cuts.size() == 1);
    }
}

TEST_CASE("an autosave that cannot be written says so and goes on") {
    const support::TmpDir tmp("multicam-session-autosave-fail");
    const std::string path = sample(tmp.path);
    Session s(path, true, std::chrono::seconds(0));
    s.cut_to(300, "B", false);
    // A folder where the file should go.
    fs::create_directory(path + ".autosave");
    const Note n = s.autosave(Session::Clock::now() + LONG);
    CHECK(n.error);
    CHECK(n.text.rfind("Autosave failed: ", 0) == 0);
    CHECK(s.dirty());
    CHECK(s.project().cuts.size() == 2);
}
