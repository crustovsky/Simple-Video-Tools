// Editing the cut list. Every operation leaves it sorted, with the first
// cut at frame 0. A cut may only be made to an angle that has a picture
// at that frame.
//
// A cut stays until it is removed: giving a segment the angle of its
// neighbour leaves two segments on one angle, so the place can still be
// given another angle later. Only remove_cut and a live pass over it
// take a cut away. The export joins such neighbours (plan_pieces).
//
// Nothing here touches time: cuts move and change angle, the programme
// never gets shorter or longer. Trimming is the trimmer's job.

#pragma once

#include <string>
#include <utility>
#include <vector>

#include "project.h"

namespace multicam {

// Change the angle from `frame` on, up to the next cut: what pressing a
// number while paused does. Adds a cut unless one is already there.
// False (and no change) when the angle has no picture at `frame` or is
// already the one showing.
bool cut_to(Project &p, int frame, const std::string &device);

// Change the angle of the whole segment that cut `index` starts. False
// when the angle has no picture at the segment's first frame or is
// already its angle.
bool set_angle(Project &p, int index, const std::string &device);

// Move cut `index` (never the first) toward `frame`. It stops short of
// its neighbours, and of the nearest frame where its angle has a
// picture. Returns the frame it ended on.
int move_cut(Project &p, int index, int frame);

// Remove cut `index` (never the first); its segment takes the previous
// one's angle.
bool remove_cut(Project &p, int index);

// Write a live-switching pass into the cut list: `switches` (in order,
// frames increasing) replace everything from the first of them up to
// `stop`, where the angle that was there before resumes.
void record_pass(Project &p, const std::vector<Cut> &switches, int stop);

// Frame ranges [first, last) in which `device` has a picture, in order.
std::vector<std::pair<int, int>> covered_ranges(const Project &p,
                                                const std::string &device);

// Shift a source by `delta` seconds of its own time. Video is nudged in
// whole frames by the caller; this takes whatever it is given.
bool nudge_source(Project &p, const std::string &id, double delta);

// Undo and redo over what editing can change: the cuts, the nudges,
// the turns and the looks.
class History {
public:
    // Call before a change. A drag calls it once, on its first change.
    void checkpoint(const Project &p);
    bool undo(Project &p);
    bool redo(Project &p);

private:
    struct State {
        std::vector<Cut> cuts;
        std::vector<double> nudges;  // parallel to Project::sources
        std::vector<int> turns;      // likewise
        std::map<std::string, Look> looks;
    };
    static State capture(const Project &p);
    static void restore(Project &p, const State &s);
    std::vector<State> undo_, redo_;
};

}  // namespace multicam
