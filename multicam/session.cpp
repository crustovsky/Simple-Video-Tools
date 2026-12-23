#include "session.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace multicam {

namespace fs = std::filesystem;

namespace {

// What the preview copies and their layout depend on.
std::vector<double> layout_of(const Project &p) {
    std::vector<double> out;
    for (const Source &s : p.sources) {
        out.push_back(s.nudge);
        out.push_back(s.turn);
    }
    return out;
}

}  // namespace

Session::Session(std::string path, bool autosaving,
                 Clock::duration autosave_every)
    : path_(std::move(path)),
      dir_(fs::absolute(path_).lexically_normal().parent_path().string()),
      autosave_path_(path_ + ".autosave"),
      project_(load(path_)),
      autosaving_(autosaving),
      autosave_every_(autosave_every),
      autosave_at_(Clock::now()) {
    std::error_code ec;
    const auto kept = fs::last_write_time(autosave_path_, ec);
    if (!autosaving_ || ec || !(kept > fs::last_write_time(path_, ec)) || ec)
        return;
    try {
        project_ = load(autosave_path_);
        restored_ = dirty_ = autosave_exists_ = true;
        autosaved_ = to_json(project_, dir_);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "multicam: ignoring %s: %s\n",
                     autosave_path_.c_str(), e.what());
    }
}

Session::~Session() {
    if (!dirty_ && autosave_exists_)
        remove_autosave();
}

bool Session::edit(const std::function<bool(Project &)> &change) {
    Project trial = project_;
    if (!change(trial))
        return false;
    history_.checkpoint(project_);
    project_ = std::move(trial);
    dirty_ = true;
    return true;
}

Project &Session::drag() {
    if (!drag_recorded_) {
        history_.checkpoint(project_);
        drag_recorded_ = true;
    }
    dirty_ = true;
    return project_;
}

void Session::set_quality(int crf) {
    if (crf == project_.crf)
        return;
    project_.crf = crf;
    dirty_ = true;
}

Session::Step Session::step(bool redo) {
    const std::vector<double> before = layout_of(project_);
    if (!(redo ? history_.redo(project_) : history_.undo(project_)))
        return {};
    dirty_ = true;
    return {true, layout_of(project_) != before};
}

Note Session::cut_to(int frame, const std::string &device,
                     bool whole_segment) {
    const bool ok = edit([&](Project &p) {
        return whole_segment
                   ? set_angle(p, cut_at(p, frame), device)
                   : multicam::cut_to(p, frame, device);
    });
    if (ok)
        return {whole_segment ? "Segment changed to " + device + "."
                              : "Cut to " + device + "."};
    const int at = whole_segment
                       ? project_.cuts[cut_at(project_, frame)].frame
                       : frame;
    if (!coverage(project_, device, at))
        return {device + " has no picture here.", true};
    return {};  // on air there already
}

int Session::nudge_cut(int frame, int by, Note &note) {
    const int focus = cut_at(project_, frame);
    if (focus == 0) {
        note = {"The first cut can't move.", true};
        return -1;
    }
    const int from = project_.cuts[focus].frame;
    int landed = from;
    edit([&](Project &p) {
        landed = move_cut(p, focus, from + by);
        return landed != from;
    });
    return landed;
}

Note Session::remove_cut(int frame) {
    const int focus = cut_at(project_, frame);
    if (edit([&](Project &p) { return multicam::remove_cut(p, focus); }))
        return {"Cut removed."};
    return {"The first cut can't be removed.", true};
}

Note Session::switch_live(int frame, const std::string &device) {
    int f = std::max(0, frame);
    if (!pass_.empty())
        f = std::max(f, pass_.back().frame + 1);
    const std::string &on_air =
        pass_.empty() ? project_.cuts[cut_at(project_, f)].angle
                      : pass_.back().angle;
    if (on_air == device)
        return {};
    if (!coverage(project_, device, f))
        return {device + " has no picture here.", true};
    pass_.push_back({f, device});
    return {};
}

Note Session::commit_pass(int stop) {
    if (pass_.empty())
        return {};
    history_.checkpoint(project_);
    record_pass(project_, pass_, stop);
    Note note{std::to_string(pass_.size()) + " switch(es) recorded."};
    pass_.clear();
    dirty_ = true;
    return note;
}

Project Session::with_pass(int stop) const {
    Project p = project_;
    if (!pass_.empty())
        record_pass(p, pass_, stop);
    return p;
}

void Session::set_mark_in(int frame) {
    mark_in_ = frame;
    if (mark_out_ >= 0 && mark_out_ <= mark_in_)
        mark_out_ = -1;
}

void Session::set_mark_out(int last_frame) {
    mark_out_ = last_frame + 1;
    if (mark_in_ >= mark_out_)
        mark_in_ = -1;
}

void Session::save() {
    multicam::save(project_, path_);
    dirty_ = false;
    remove_autosave();
}

void Session::discard() {
    dirty_ = false;
    remove_autosave();
}

void Session::remove_autosave() {
    if (!autosave_exists_)
        return;
    std::error_code ec;
    fs::remove(autosave_path_, ec);
    autosave_exists_ = false;
    autosaved_.clear();
}

Note Session::autosave(Clock::time_point now) {
    if (!dirty_) {
        // Saved, or the changes were undone by hand.
        remove_autosave();
        return {};
    }
    if (!autosaving_ || now - autosave_at_ <= autosave_every_)
        return {};
    autosave_at_ = now;
    std::string json = to_json(project_, dir_);
    if (json == autosaved_)
        return {};
    try {
        multicam::save(project_, autosave_path_);
        autosaved_ = std::move(json);
        autosave_exists_ = true;
    } catch (const std::exception &e) {
        // A full or read-only disk: the session goes on, and says why
        // it is not being kept.
        return {std::string("Autosave failed: ") + e.what(), true};
    }
    return {};
}

}  // namespace multicam
