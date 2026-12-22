#include "edit.h"

#include <algorithm>
#include <cmath>

namespace multicam {

namespace {

constexpr size_t UNDO_LIMIT = 200;

}  // namespace

bool cut_to(Project &p, int frame, const std::string &device) {
    if (frame < 0 || frame >= programme_frames(p) ||
        !coverage(p, device, frame))
        return false;
    const int at = cut_at(p, frame);
    if (p.cuts[at].angle == device)
        return false;
    if (p.cuts[at].frame == frame)
        p.cuts[at].angle = device;
    else
        p.cuts.insert(p.cuts.begin() + at + 1, {frame, device});
    return true;
}

bool set_angle(Project &p, int index, const std::string &device) {
    if (index < 0 || index >= static_cast<int>(p.cuts.size()) ||
        p.cuts[index].angle == device ||
        !coverage(p, device, p.cuts[index].frame))
        return false;
    p.cuts[index].angle = device;
    return true;
}

int move_cut(Project &p, int index, int frame) {
    const int n = static_cast<int>(p.cuts.size());
    if (index <= 0 || index >= n)
        return -1;
    const int from = p.cuts[index].frame;
    const int lo = p.cuts[index - 1].frame + 1;
    const int hi =
        (index + 1 < n ? p.cuts[index + 1].frame : programme_frames(p)) - 1;
    frame = std::clamp(frame, lo, hi);
    // Walk back toward where it was until its angle has a picture.
    const int step = frame < from ? 1 : -1;
    while (frame != from && !coverage(p, p.cuts[index].angle, frame))
        frame += step;
    p.cuts[index].frame = frame;
    return frame;
}

bool remove_cut(Project &p, int index) {
    if (index <= 0 || index >= static_cast<int>(p.cuts.size()))
        return false;
    p.cuts.erase(p.cuts.begin() + index);
    return true;
}

void record_pass(Project &p, const std::vector<Cut> &switches, int stop) {
    if (switches.empty())
        return;
    const int start = switches.front().frame;
    stop = std::max(stop, switches.back().frame + 1);
    const std::string resume = p.cuts[cut_at(p, stop)].angle;
    std::vector<Cut> out;
    for (const Cut &c : p.cuts)
        if (c.frame < start)
            out.push_back(c);
    out.insert(out.end(), switches.begin(), switches.end());
    // The cut back is the pass's own, so it is only made where the
    // angle really changes. Cuts the user placed are never dropped.
    // (One already sitting on the stop frame is the user's and stays.)
    const bool cut_there =
        std::any_of(p.cuts.begin(), p.cuts.end(),
                    [&](const Cut &c) { return c.frame == stop; });
    if (stop < programme_frames(p) &&
        (cut_there || resume != switches.back().angle))
        out.push_back({stop, resume});
    for (const Cut &c : p.cuts)
        if (c.frame > stop)
            out.push_back(c);
    if (out.front().frame != 0)  // a pass that began on frame 0
        out.front().frame = 0;
    p.cuts = std::move(out);
}

std::vector<std::pair<int, int>> covered_ranges(const Project &p,
                                                const std::string &device) {
    const double fps = p.fps();
    const int end = programme_frames(p);
    std::vector<std::pair<int, int>> out;
    for (const Source &s : p.sources) {
        if (s.device != device || !s.has_video)
            continue;
        // The same edges coverage() draws: a frame counts when its start
        // time falls inside the clip.
        const int first = std::max(
            0, static_cast<int>(std::ceil(global_time(s, 0.0) * fps - 1e-6)));
        const int last = std::min(
            end, static_cast<int>(
                     std::ceil(global_time(s, s.duration) * fps - 1e-6)));
        if (first < last)
            out.emplace_back(first, last);
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool nudge_source(Project &p, const std::string &id, double delta) {
    for (Source &s : p.sources)
        if (s.id == id) {
            s.nudge += delta;
            return true;
        }
    return false;
}

History::State History::capture(const Project &p) {
    State s{p.cuts, {}, {}, p.looks};
    for (const Source &src : p.sources) {
        s.nudges.push_back(src.nudge);
        s.turns.push_back(src.turn);
    }
    return s;
}

void History::restore(Project &p, const State &s) {
    p.cuts = s.cuts;
    for (size_t i = 0; i < p.sources.size() && i < s.nudges.size(); i++) {
        p.sources[i].nudge = s.nudges[i];
        p.sources[i].turn = s.turns[i];
    }
    p.looks = s.looks;
}

void History::checkpoint(const Project &p) {
    undo_.push_back(capture(p));
    if (undo_.size() > UNDO_LIMIT)
        undo_.erase(undo_.begin());
    redo_.clear();
}

bool History::undo(Project &p) {
    if (undo_.empty())
        return false;
    redo_.push_back(capture(p));
    restore(p, undo_.back());
    undo_.pop_back();
    return true;
}

bool History::redo(Project &p) {
    if (redo_.empty())
        return false;
    undo_.push_back(capture(p));
    restore(p, redo_.back());
    redo_.pop_back();
    return true;
}

}  // namespace multicam
