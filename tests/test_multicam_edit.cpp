// Cut-list editing: every operation keeps the list normalised and never
// cuts to an angle without a picture.

#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "edit.h"

using multicam::Cut;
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

// 40 s at 25 fps = 1000 frames. A covers everything, B frames 250-750,
// C two clips: 0-200 and 500-600.
Project sample() {
    Project p;
    p.main_device = "A";
    p.sources = {clip("a", "A", 0, 40), clip("b", "B", 10, 20),
                 clip("c1", "C", 0, 8), clip("c2", "C", 20, 4)};
    p.cuts = {{0, "A"}};
    return p;
}

using Cuts = std::vector<Cut>;

}  // namespace

TEST_CASE("cut_to changes the angle from the playhead to the next cut") {
    Project p = sample();
    CHECK(multicam::cut_to(p, 300, "B"));
    CHECK(p.cuts == Cuts{{0, "A"}, {300, "B"}});
    CHECK(multicam::cut_to(p, 400, "A"));
    CHECK(p.cuts == Cuts{{0, "A"}, {300, "B"}, {400, "A"}});

    SECTION("on an existing cut it changes that cut") {
        CHECK(multicam::cut_to(p, 300, "A"));  // back to A: the cuts stay
        CHECK(p.cuts == Cuts{{0, "A"}, {300, "A"}, {400, "A"}});
    }
    SECTION("the angle already showing is not a cut") {
        CHECK_FALSE(multicam::cut_to(p, 350, "B"));
        CHECK(p.cuts.size() == 3);
    }
    SECTION("an angle without a picture there is refused") {
        CHECK_FALSE(multicam::cut_to(p, 100, "B"));   // B starts at 250
        CHECK_FALSE(multicam::cut_to(p, 300, "C"));   // between C's clips
        CHECK_FALSE(multicam::cut_to(p, 1000, "A"));  // past the end
        CHECK(p.cuts.size() == 3);
    }
    SECTION("a cut back to the following angle keeps the next cut") {
        CHECK(multicam::cut_to(p, 350, "A"));
        CHECK(p.cuts == Cuts{{0, "A"}, {300, "B"}, {350, "A"}, {400, "A"}});
    }
}

TEST_CASE("set_angle changes a whole segment and keeps its cuts") {
    Project p = sample();
    p.cuts = {{0, "A"}, {300, "B"}, {520, "C"}, {580, "A"}};
    CHECK_FALSE(multicam::set_angle(p, 1, "C"));  // no C picture at 300
    CHECK(multicam::set_angle(p, 2, "B"));
    CHECK(p.cuts == Cuts{{0, "A"}, {300, "B"}, {520, "B"}, {580, "A"}});
    CHECK(multicam::set_angle(p, 1, "A"));
    CHECK(p.cuts == Cuts{{0, "A"}, {300, "A"}, {520, "B"}, {580, "A"}});
    // The place is still there to be given another angle.
    CHECK(multicam::set_angle(p, 1, "B"));
    CHECK(p.cuts == Cuts{{0, "A"}, {300, "B"}, {520, "B"}, {580, "A"}});
}

TEST_CASE("move_cut stops at its neighbours and at the end of coverage") {
    Project p = sample();
    p.cuts = {{0, "A"}, {300, "B"}, {400, "A"}};
    CHECK(multicam::move_cut(p, 1, 310) == 310);
    CHECK(multicam::move_cut(p, 1, 5000) == 399);  // one frame of B stays
    CHECK(multicam::move_cut(p, 1, 100) == 250);   // B has no picture before
    CHECK(multicam::move_cut(p, 2, 0) == 251);     // stops after the B cut
    CHECK(multicam::move_cut(p, 2, 5000) == 999);
    CHECK(multicam::move_cut(p, 0, 10) == -1);     // the first cut stays
    CHECK(p.cuts == Cuts{{0, "A"}, {250, "B"}, {999, "A"}});
}

TEST_CASE("remove_cut gives the segment to the previous one") {
    Project p = sample();
    p.cuts = {{0, "A"}, {300, "B"}, {400, "A"}};
    CHECK_FALSE(multicam::remove_cut(p, 0));
    CHECK(multicam::remove_cut(p, 1));  // A, then A again: that cut stays
    CHECK(p.cuts == Cuts{{0, "A"}, {400, "A"}});
    CHECK(multicam::remove_cut(p, 1));
    CHECK(p.cuts == Cuts{{0, "A"}});
}

TEST_CASE("a recording pass replaces what it played over, then resumes") {
    Project p = sample();
    p.cuts = {{0, "A"}, {300, "B"}, {400, "A"}, {520, "C"}, {580, "A"}};

    SECTION("stopping inside an old segment resumes its angle") {
        multicam::record_pass(p, {{280, "B"}, {350, "A"}, {450, "B"}}, 540);
        CHECK(p.cuts == Cuts{{0, "A"}, {280, "B"}, {350, "A"}, {450, "B"},
                             {540, "C"}, {580, "A"}});
    }
    SECTION("a pass ending on the angle that resumes leaves no cut") {
        multicam::record_pass(p, {{280, "B"}, {320, "A"}}, 450);
        CHECK(p.cuts == Cuts{{0, "A"}, {280, "B"}, {320, "A"}, {520, "C"},
                             {580, "A"}});
    }
    SECTION("a pass to the end of the programme") {
        multicam::record_pass(p, {{600, "B"}}, 1000);
        CHECK(p.cuts == Cuts{{0, "A"}, {300, "B"}, {400, "A"}, {520, "C"},
                             {580, "A"}, {600, "B"}});
    }
    SECTION("no switches, no change") {
        const Cuts before = p.cuts;
        multicam::record_pass(p, {}, 900);
        CHECK(p.cuts == before);
    }
}

TEST_CASE("covered_ranges lists where a device has a picture") {
    const Project p = sample();
    using Ranges = std::vector<std::pair<int, int>>;
    CHECK(multicam::covered_ranges(p, "A") == Ranges{{0, 1000}});
    CHECK(multicam::covered_ranges(p, "B") == Ranges{{250, 750}});
    CHECK(multicam::covered_ranges(p, "C") == Ranges{{0, 200}, {500, 600}});
    // They agree with coverage() at the edges.
    CHECK(multicam::coverage(p, "B", 249) == nullptr);
    CHECK(multicam::coverage(p, "B", 250) != nullptr);
    CHECK(multicam::coverage(p, "B", 749) != nullptr);
    CHECK(multicam::coverage(p, "B", 750) == nullptr);
}

TEST_CASE("history undoes and redoes cuts and nudges") {
    Project p = sample();
    multicam::History h;
    CHECK_FALSE(h.undo(p));

    h.checkpoint(p);
    multicam::cut_to(p, 300, "B");
    h.checkpoint(p);
    multicam::nudge_source(p, "b", 0.04);
    CHECK(p.sources[1].nudge == 0.04);

    CHECK(h.undo(p));
    CHECK(p.sources[1].nudge == 0.0);
    CHECK(p.cuts.size() == 2);
    CHECK(h.undo(p));
    CHECK(p.cuts == Cuts{{0, "A"}});
    CHECK(h.redo(p));
    CHECK(h.redo(p));
    CHECK(p.sources[1].nudge == 0.04);
    CHECK_FALSE(h.redo(p));

    // A new edit after an undo drops the redo branch.
    h.undo(p);
    h.checkpoint(p);
    multicam::cut_to(p, 500, "C");
    CHECK_FALSE(h.redo(p));
}
