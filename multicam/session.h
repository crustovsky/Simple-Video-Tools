// One editing session on a project, without a window: the project, undo
// and redo, the live switching pass, the export marks, and whether and
// how the work is kept (dirty, save, autosave). What the editor's keys
// and buttons do to the edit is here, so that it can be tested without
// opening a window; app.cpp draws, plays and asks.

#pragma once

#include <chrono>
#include <functional>
#include <string>
#include <vector>

#include "edit.h"
#include "project.h"

namespace multicam {

// What an action has to tell the user; empty text for nothing.
struct Note {
    std::string text;
    bool error = false;
};

class Session {
public:
    using Clock = std::chrono::steady_clock;

    // Opens the project at `path`. With `autosaving`, unsaved work is
    // written beside it (`path` + ".autosave") every `autosave_every`
    // and removed on a save or a deliberate discard; one found there at
    // the start, newer than the project, is from a session that did not
    // end properly, and is carried on from (restored()).
    Session(std::string path, bool autosaving,
            Clock::duration autosave_every = std::chrono::seconds(20));
    // Leaving with everything saved or discarded takes the autosave
    // along; leaving any other way (a crash, an exception) keeps it.
    ~Session();
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    const Project &project() const { return project_; }
    const std::string &path() const { return path_; }
    // The project's folder, absolute.
    const std::string &dir() const { return dir_; }
    bool dirty() const { return dirty_; }
    bool restored() const { return restored_; }

    // --- edits ---------------------------------------------------------
    // Try a change on a copy; keep it, as one undo step, if it took.
    bool edit(const std::function<bool(Project &)> &change);
    // A drag (a cut along the track, a slider) is many changes and one
    // undo step: begin_drag() when it starts, drag() for the project to
    // change each time something moves.
    void begin_drag() { drag_recorded_ = false; }
    Project &drag();
    // The export quality: kept in the project, not an undo step.
    void set_quality(int crf);
    // `relayout`: a nudge or a turn came or went with the step, so the
    // preview has to be laid out again.
    struct Step {
        bool done = false, relayout = false;
    };
    Step undo() { return step(false); }
    Step redo() { return step(true); }

    // Cut to `device` at `frame`, or with `whole_segment` change the
    // camera of the segment `frame` is in.
    Note cut_to(int frame, const std::string &device, bool whole_segment);
    // Move the cut that begins the segment `frame` is in by `by` frames.
    // Returns the frame it is on afterwards, or -1 if it cannot move.
    int nudge_cut(int frame, int by, Note &note);
    Note remove_cut(int frame);

    // --- the live pass ---------------------------------------------------
    // Switches made while playing wait here until playback stops, and
    // are then written into the cuts as one undo step.
    // Switch to `device` at `frame` (the caller has already allowed for
    // the hand being late). Never before the switch made last.
    Note switch_live(int frame, const std::string &device);
    bool recording() const { return !pass_.empty(); }
    size_t switches() const { return pass_.size(); }
    // Playback stopped at `stop`: write the pass into the cuts.
    Note commit_pass(int stop);
    // The project as it would be if the pass ended at `stop`: what is
    // on air and on the track while recording.
    Project with_pass(int stop) const;

    // --- marks: a range to export alone -----------------------------------
    // Frames [mark_in, mark_out); -1 for not set. Not kept in the
    // project. In stays before out: setting one past the other drops
    // the other.
    int mark_in() const { return mark_in_; }
    int mark_out() const { return mark_out_; }
    bool marked() const { return mark_in_ >= 0 && mark_out_ > mark_in_; }
    void set_mark_in(int frame);
    void set_mark_out(int last_frame);  // the last frame included
    void clear_marks() { mark_in_ = mark_out_ = -1; }

    // --- keeping the work ---------------------------------------------------
    // Throws if the file cannot be written; the session stays dirty.
    void save();
    // Closing without saving: the changes are let go, the autosave too.
    void discard();
    // Call often. Writes the autosave when it is due and the work has
    // changed since the last one. The note says why if it could not.
    Note autosave(Clock::time_point now = Clock::now());
    const std::string &autosave_path() const { return autosave_path_; }

private:
    Step step(bool redo);
    void remove_autosave();

    std::string path_, dir_, autosave_path_;
    Project project_;
    History history_;
    std::vector<Cut> pass_;
    bool dirty_ = false, restored_ = false, drag_recorded_ = false;
    int mark_in_ = -1, mark_out_ = -1;

    bool autosaving_;
    Clock::duration autosave_every_;
    Clock::time_point autosave_at_;
    std::string autosaved_;  // the JSON last written there
    bool autosave_exists_ = false;
};

}  // namespace multicam
