#include "app.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <epoxy/gl.h>
#include <GLFW/glfw3.h>

#include <imgui.h>
#include <nfd.h>

#include "cutter.h"
#include "fonts.h"
#include "edit.h"
#include "export.h"
#include "mpv_view.h"
#include "project.h"
#include "proxy.h"
#include "window.h"

namespace multicam {

namespace fs = std::filesystem;

namespace {

// One colour per angle, shared by the tile frames and the cut track.
const ImU32 ANGLE_COLOURS[] = {
    IM_COL32(86, 156, 214, 255),  IM_COL32(220, 163, 74, 255),
    IM_COL32(106, 190, 120, 255), IM_COL32(204, 102, 119, 255),
    IM_COL32(170, 130, 210, 255), IM_COL32(90, 190, 190, 255),
    IM_COL32(210, 200, 100, 255), IM_COL32(200, 130, 170, 255),
    IM_COL32(150, 170, 190, 255),
};
ImU32 angle_colour(size_t i) {
    return ANGLE_COLOURS[i % std::size(ANGLE_COLOURS)];
}
ImU32 faded(ImU32 c, int alpha) {
    return (c & ~IM_COL32_A_MASK) | (static_cast<ImU32>(alpha) << 24);
}

const ImGuiKey NUMBER_KEYS[] = {ImGuiKey_1, ImGuiKey_2, ImGuiKey_3,
                                ImGuiKey_4, ImGuiKey_5, ImGuiKey_6,
                                ImGuiKey_7, ImGuiKey_8, ImGuiKey_9};
const ImGuiKey KEYPAD_KEYS[] = {ImGuiKey_Keypad1, ImGuiKey_Keypad2,
                                ImGuiKey_Keypad3, ImGuiKey_Keypad4,
                                ImGuiKey_Keypad5, ImGuiKey_Keypad6,
                                ImGuiKey_Keypad7, ImGuiKey_Keypad8,
                                ImGuiKey_Keypad9};

const char *HELP =
    "Space            play / pause\n"
    "Left / Right     step one frame (Shift: one second)\n"
    "Home / End       start / end of the programme\n"
    "Up / Down        previous / next cut\n"
    "\n"
    "1-9 playing      switch angle live; the pass is written when you stop\n"
    "1-9 paused       cut to that angle at the playhead\n"
    "Shift+1-9        change the angle of the whole segment\n"
    "click a tile     same as its number (Shift: whole segment)\n"
    "\n"
    ", / .            move the cut one frame earlier / later (Shift: ten)\n"
    "Enter            replay the cut\n"
    "Delete           remove the cut; the segment joins the previous one\n"
    "drag a cut       move it on the track\n"
    "right click      on a segment: use another camera there, or remove its cut\n"
    "\n"
    "Scroll, + / -    zoom the track    \\  fit\n"
    "Ctrl+Z           undo      Ctrl+Shift+Z / Ctrl+Y  redo\n"
    "Ctrl+S           save\n"
    "I / O            mark a range (from / to the playhead) to export alone\n"
    "Ctrl+E           export the programme, or the marked range\n"
    "F1 / F2          this list / sync and settings\n"
    "\n"
    "\"The cut\" is the one that starts the segment under the playhead.";

std::string timecode(int frame, double fps) {
    const int per = std::max(1, static_cast<int>(std::lround(fps)));
    const int s = frame / per;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02d:%02d:%02d:%02d", s / 3600,
                  s / 60 % 60, s % 60, frame % per);
    return buf;
}

// Long work on a worker thread: the proxy build, an export.
struct Job {
    using Work = std::function<void(const Progress &,
                                    const std::atomic<bool> *)>;
    std::atomic<bool> cancel{false};
    std::atomic<int> done{0}, total{0};
    std::mutex mutex;
    std::string label;
    // Last, so it is destroyed first: its destructor waits for the
    // worker, which uses everything above.
    std::future<std::string> result;  // error text; empty on success

    // Leaving by an exception must not wait out a whole render.
    ~Job() { cancel = true; }

    void start(Work work, std::string cancelled) {
        cancel = false;
        done = total = 0;
        result = std::async(std::launch::async, [this, work, cancelled] {
            try {
                work(
                    [this](int d, int t, const std::string &l) {
                        done = d;
                        total = t;
                        std::lock_guard<std::mutex> lock(mutex);
                        label = l;
                    },
                    &cancel);
            } catch (const cutter::ExportCancelled &) {
                return cancelled;
            } catch (const std::exception &e) {
                return std::string(e.what());
            }
            return std::string();
        });
    }
    bool running() const {
        return result.valid() &&
               result.wait_for(std::chrono::seconds(0)) !=
                   std::future_status::ready;
    }
    // A centred progress window with a Cancel button.
    void draw(const char *title) {
        ImGui::OpenPopup(title);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal(title, nullptr,
                                    ImGuiWindowFlags_AlwaysAutoResize |
                                        ImGuiWindowFlags_NoMove))
            return;
        std::string text;
        {
            std::lock_guard<std::mutex> lock(mutex);
            text = label;
        }
        const int of = total;
        ImGui::TextUnformatted(text.c_str());
        ImGui::ProgressBar(of > 0 ? static_cast<float>(done) / of : 0.0f,
                           ImVec2(ImGui::GetFontSize() * 22, 0));
        if (ImGui::Button("Cancel"))
            cancel = true;
        ImGui::EndPopup();
    }
};

// Ask where to save the export. Blocks, so it runs off the UI thread.
// Empty when the dialog was cancelled or could not be shown.
std::string pick_export_path(const std::string &dir,
                             const std::string &default_name) {
    nfdchar_t *out = nullptr;
    const nfdfilteritem_t filter[] = {{"Video", "mp4,mkv,mov"}};
    std::string path;
    if (NFD_SaveDialog(&out, filter, 1, dir.c_str(),
                       default_name.c_str()) == NFD_OKAY) {
        path = out;
        NFD_FreePath(out);
        if (fs::path(path).extension().empty())
            path += ".mp4";
    }
    return path;
}

// Recordings to add to the project: any number of files. In a scripted
// run, the files named in MULTICAM_SMOKE_ADD (one a line).
std::vector<std::string> pick_recordings(const std::string &dir,
                                         bool dialogs) {
    std::vector<std::string> out;
    if (!dialogs) {
        if (const char *named = std::getenv("MULTICAM_SMOKE_ADD")) {
            std::istringstream lines(named);
            for (std::string line; std::getline(lines, line);)
                if (!line.empty())
                    out.push_back(line);
        }
        return out;
    }
    const nfdpathset_t *set = nullptr;
    if (NFD_OpenDialogMultiple(&set, nullptr, 0, dir.c_str()) != NFD_OKAY)
        return out;
    nfdpathsetsize_t count = 0;
    NFD_PathSet_GetCount(set, &count);
    for (nfdpathsetsize_t i = 0; i < count; i++) {
        nfdchar_t *path = nullptr;
        if (NFD_PathSet_GetPath(set, i, &path) == NFD_OKAY) {
            out.push_back(path);
            NFD_PathSet_FreePath(path);
        }
    }
    NFD_PathSet_Free(set);
    return out;
}

// What a session that ended in REOPEN wants said when the next begins.
std::string reopen_note;

}  // namespace

namespace {

// Smoke runs can drive the UI: a script of key names and waits, e.g.
// "500 2 800 1 space up comma 3000 ctrl+s". A number waits that many
// milliseconds; "click@X,Y" clicks there and "rclick@X,Y" right-clicks
// (window coordinates); "close" asks the window to close; anything
// else is a key press, with optional ctrl+ and shift+ in front.
class Script {
public:
    explicit Script(const std::string &text) {
        size_t at = 0;
        while (at < text.size()) {
            const size_t end = std::min(text.find(' ', at), text.size());
            if (end > at)
                steps_.push_back(text.substr(at, end - at));
            at = end + 1;
        }
    }
    bool done() const { return next_ >= steps_.size() && !held_; }
    // True once after a "close" step.
    bool take_close() { return std::exchange(close_, false); }

    // Call once per UI frame, before the frame begins.
    void tick() {
        ImGuiIO &io = ImGui::GetIO();
        if (held_) {  // release what the last frame pressed
            if (key_ == ImGuiKey_None)
                io.AddMouseButtonEvent(button_, false);
            else
                io.AddKeyEvent(key_, false);
            io.AddKeyEvent(ImGuiMod_Ctrl, false);
            io.AddKeyEvent(ImGuiMod_Shift, false);
            held_ = false;
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (next_ >= steps_.size() || now < wake_)
            return;
        std::string step = steps_[next_++];
        if (step == "close") {  // as if the window's close button
            close_ = true;
            return;
        }
        if (std::isdigit(static_cast<unsigned char>(step[0])) &&
            step.size() > 1) {
            wake_ = now + std::chrono::milliseconds(std::stoi(step));
            return;
        }
        for (;;) {
            if (step.starts_with("ctrl+")) {
                io.AddKeyEvent(ImGuiMod_Ctrl, true);
                step.erase(0, 5);
            } else if (step.starts_with("shift+")) {
                io.AddKeyEvent(ImGuiMod_Shift, true);
                step.erase(0, 6);
            } else {
                break;
            }
        }
        if (step.starts_with("click@") || step.starts_with("rclick@")) {
            button_ = step[0] == 'r' ? ImGuiMouseButton_Right
                                     : ImGuiMouseButton_Left;
            const size_t at = step.find('@') + 1;
            const size_t comma = step.find(',');
            io.AddMousePosEvent(std::stof(step.substr(at, comma - at)),
                                std::stof(step.substr(comma + 1)));
            io.AddMouseButtonEvent(button_, true);
            key_ = ImGuiKey_None;
        } else {
            key_ = key_named(step);
            io.AddKeyEvent(key_, true);
        }
        held_ = true;
    }

private:
    static ImGuiKey key_named(const std::string &name) {
        static const std::pair<const char *, ImGuiKey> NAMES[] = {
            {"space", ImGuiKey_Space},   {"left", ImGuiKey_LeftArrow},
            {"right", ImGuiKey_RightArrow}, {"up", ImGuiKey_UpArrow},
            {"down", ImGuiKey_DownArrow}, {"home", ImGuiKey_Home},
            {"end", ImGuiKey_End},       {"comma", ImGuiKey_Comma},
            {"period", ImGuiKey_Period}, {"enter", ImGuiKey_Enter},
            {"delete", ImGuiKey_Delete}, {"f1", ImGuiKey_F1},
            {"f2", ImGuiKey_F2},         {"s", ImGuiKey_S},
            {"y", ImGuiKey_Y},           {"e", ImGuiKey_E},           {"z", ImGuiKey_Z},
            {"backslash", ImGuiKey_Backslash}, {"equal", ImGuiKey_Equal},
            {"minus", ImGuiKey_Minus},   {"i", ImGuiKey_I},
            {"o", ImGuiKey_O},
        };
        if (name.size() == 1 && name[0] >= '1' && name[0] <= '9')
            return NUMBER_KEYS[name[0] - '1'];
        for (const auto &[n, k] : NAMES)
            if (name == n)
                return k;
        throw std::runtime_error("smoke script: unknown key " + name);
    }

    std::vector<std::string> steps_;
    size_t next_ = 0;
    bool held_ = false;
    ImGuiKey key_ = ImGuiKey_None;
    int button_ = ImGuiMouseButton_Left;
    bool close_ = false;
    std::chrono::steady_clock::time_point wake_{};
};

// Tick spacing in seconds for a ruler showing `span` seconds in `width`
// pixels: the smallest round step whose labels don't crowd.
double ruler_step(double span, float width, float label_width) {
    const double want = span * label_width * 1.6 / std::max(1.0f, width);
    for (double step : {0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 30.0, 60.0, 120.0,
                        300.0, 600.0, 1800.0, 3600.0})
        if (step >= want)
            return step;
    return 7200.0;
}

}  // namespace

int run_app(const std::string &project_path, const std::string &smoke_ppm,
            const std::string &smoke_script) {
    const bool smoke = !smoke_ppm.empty();
    Project project = load(project_path);
    // Unsaved work is written beside the project every little while and
    // removed on a save or a deliberate discard, so one that is still
    // there, and newer than the project, is from a session that did not
    // end properly (a crash, a power cut): carry on from it.
    const std::string autosave_path = project_path + ".autosave";
    // Scripted runs leave it alone unless asked, so that one test's
    // edits never turn up in the next.
    const bool autosaving =
        !smoke || std::getenv("MULTICAM_SMOKE_AUTOSAVE") != nullptr;
    bool restored = false;
    {
        std::error_code ec;
        const auto kept = fs::last_write_time(autosave_path, ec);
        if (autosaving && !ec &&
            kept > fs::last_write_time(project_path, ec) && !ec) {
            try {
                project = load(autosave_path);
                restored = true;
            } catch (const std::exception &e) {
                std::fprintf(stderr, "multicam: ignoring %s: %s\n",
                             autosave_path.c_str(), e.what());
            }
        }
    }
    const std::string dir =
        fs::absolute(project_path).lexically_normal().parent_path().string();
    const Grid grid = grid_for(project);
    // Throws when a recording is missing; main() shows that in a window.
    ProxySet proxies = proxy_paths(project, grid, dir);
    const double fps = project.fps();
    const int second = std::max(1, static_cast<int>(std::lround(fps)));
    int total_frames = std::max(1, programme_frames(project));

    const std::string name = fs::path(project_path).filename().string();
    ui::Window window("multicam", (name + " - multicam").c_str(), 1280, 800,
                      !smoke);
    // lavfi-complex takes CPU frames, so no hardware decoding; the
    // proxies are small enough not to need it.
    ui::MpvView view({{"pause", "yes"}, {"hwdec", "no"}});

    Job build;
    auto start_build = [&] {
        build.start(
            [p = project, grid, proxies](const Progress &progress,
                                         const std::atomic<bool> *cancel) {
                build_proxies(p, grid, proxies, progress, cancel);
            },
            "Proxy build cancelled.");
    };
    start_build();

    // Export: a save dialog (skipped in the self-test, and when the
    // desktop has no file-dialog portal), then the render.
    const bool dialogs = !smoke && NFD_Init() == NFD_OKAY;
    std::string whole_name = name;
    if (const size_t at = whole_name.rfind(".multicam.json");
        at != std::string::npos)
        whole_name.erase(at);
    else
        whole_name = fs::path(name).stem().string();
    whole_name += ".mp4";
    Job exporting;
    // A range of the programme to export alone (I and O), for a look at
    // one stretch without rendering everything. Frames [in, out); -1:
    // not set. Not kept in the project.
    int mark_in = -1, mark_out = -1;
    bool show_export = false;
    bool export_marked = false;  // the export window's choice
    int export_first = 0, export_last = -1;  // of the export being picked
    // Why the main camera cannot be copied into an export, if it can't:
    // found out in the background, it reads the start of a file.
    std::string copy_blocker;
    std::future<std::string> finding_blocker = std::async(
        std::launch::async, [p = project]() -> std::string {
            try {
                return main_copy_blocker(p);
            } catch (const std::exception &) {
                return "";
            }
        });
    std::future<std::string> picking;
    // Adding recordings: pick, then sync them against the project. The
    // result is saved and the editor opened on it again (REOPEN).
    std::future<std::vector<std::string>> picking_add;
    Job adding;
    std::shared_ptr<size_t> added = std::make_shared<size_t>(0);
    bool reopen = false;
    std::string export_path;
    bool want_export = false;
    bool loaded = false;      // mpv has a preview to show
    bool build_failed = false;  // the last preview build did; offer a retry
    bool stale = false;       // a nudge changed what the preview must show
    int reload_frame = 0;     // where to come back after a rebuild

    History history;
    bool dirty = restored;
    bool title_dirty = false;
    std::string autosaved = restored ? to_json(project, dir) : "";
    bool autosave_exists = restored;
    auto autosave_at = std::chrono::steady_clock::now();
    const auto autosave_every =
        smoke ? std::chrono::seconds(1) : std::chrono::seconds(20);
    std::string status = "Building proxies...";
    bool status_error = false;
    auto say = [&](std::string text, bool error = false) {
        status = std::move(text);
        status_error = error;
    };

    int target = -1;         // frame of a seek not yet landed, or -1
    bool want_seek = false;  // target still has to be sent to mpv
    bool play_on_land = false;
    int settle = 0;  // frames waited for a sent seek to show up

    std::vector<Cut> pass;  // live switches not yet written to the cuts

    // Replaying a cut: play from before it to after it, then come back.
    struct {
        bool active = false;
        int stop = 0, back = 0;
    } review;
    int reaction = static_cast<int>(std::lround(0.2 * fps));  // frames
    float pre_roll = 2.0f, post_roll = 1.0f;                  // seconds

    double view0 = 0.0, view1 = total_frames;  // frames the track shows
    int drag_cut = -1;
    int menu_cut = -1;  // the segment the right-click menu is for
    bool drag_recorded = false;

    bool show_help = false, show_sync = false, ask_close = false;
    bool show_look = false;
    // The looks the preview graph was last built with, and when: the
    // graph follows the project a few times a second while a slider
    // moves, and after an undo.
    std::map<std::string, Look> shown_looks = project.looks;
    std::chrono::steady_clock::time_point looks_shown_at{};
    bool look_recorded = false;  // this slider drag has its undo step
    std::map<std::string, int> match_target;  // per device: index chosen
    struct Matched {
        std::string device, error;
        Look look;
    };
    std::future<Matched> matching;
    std::chrono::steady_clock::time_point smoke_started{};
    Script script(smoke_script);
    const bool scripted = smoke && !smoke_script.empty();

    while (!window.should_close() || ask_close) {
        if (scripted && loaded)
            script.tick();
        if (script.take_close())
            window.set_should_close(true);
        window.begin_frame();
        if (!view.pump_events())
            break;
        // mpv could not open or play what it was given (a preview copy
        // deleted under it, a graph it rejects).
        if (const std::string error = view.take_error(); !error.empty()) {
            loaded = false;
            build_failed = true;
            say("The preview could not be played: " + error, true);
            if (smoke && !scripted) {
                std::fprintf(stderr, "multicam: %s\n", error.c_str());
                return 1;
            }
        }
        // Closing asks first while there is something to lose: unsaved
        // cuts, or an export that closing would cancel.
        if (window.should_close() && (dirty || exporting.running()) &&
            (!smoke || scripted)) {
            window.set_should_close(false);
            ask_close = true;
        }
        if (title_dirty != dirty) {
            title_dirty = dirty;
            window.set_title((dirty ? "*" : "") + name + " - multicam");
        }

        // --- preview (re)builds ----------------------------------------
        if (build.result.valid() && !build.running()) {
            const std::string error = build.result.get();
            build_failed = !error.empty();
            if (!error.empty()) {
                say(error, true);
                if (smoke) {
                    std::fprintf(stderr, "multicam: %s\n", error.c_str());
                    return 1;
                }
            } else {
                char start[32];
                std::snprintf(start, sizeof start, "%.6f",
                              reload_frame / fps);
                view.set("start", start);
                view.set("lavfi-complex",
                         lavfi_graph(grid, !proxies.audio.empty(),
                                     project.looks));
                view.command({"loadfile", proxies.edl});
                loaded = true;
                say(std::exchange(restored, false)
                        ? "Carried on from unsaved work of the last "
                          "session, which did not end properly. Save to "
                          "keep it."
                        : std::exchange(reopen_note, ""));
                if (smoke && !scripted)
                    view.set_flag("pause", false);
                smoke_started = std::chrono::steady_clock::now();
            }
        }
        const bool busy = build.running();

        // --- autosave ---------------------------------------------------
        if (autosaving && dirty &&
            std::chrono::steady_clock::now() - autosave_at >
                autosave_every) {
            autosave_at = std::chrono::steady_clock::now();
            std::string now = to_json(project, dir);
            if (now != autosaved) {
                try {
                    save(project, autosave_path);
                    autosaved = std::move(now);
                    autosave_exists = true;
                } catch (const std::exception &e) {
                    // A full or read-only disk: the session goes on,
                    // and says why it is not being kept.
                    say(std::string("Autosave failed: ") + e.what(), true);
                }
            }
        } else if (!dirty && autosave_exists) {
            // Saved, or the changes were undone by hand.
            std::error_code ec;
            fs::remove(autosave_path, ec);
            autosave_exists = false;
            autosaved.clear();
        }

        // --- export -----------------------------------------------------
        if (picking.valid() &&
            picking.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready) {
            export_path = picking.get();
            if (!export_path.empty())
                exporting.start(
                    [p = project, dir, out = export_path,
                     first = export_first, last = export_last](
                        const Progress &progress,
                        const std::atomic<bool> *cancel) {
                        export_programme(p, dir, out, progress, cancel, 200,
                                         first, last);
                    },
                    "Export cancelled.");
        }
        if (finding_blocker.valid() &&
            finding_blocker.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready)
            copy_blocker = finding_blocker.get();
        if (exporting.result.valid() && !exporting.running()) {
            const std::string error = exporting.result.get();
            if (error.empty())
                say("Exported " + export_path);
            else
                say(error, true);
        }
        if (picking_add.valid() &&
            picking_add.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready) {
            std::vector<std::pair<std::string, std::string>> inputs;
            for (const std::string &path : picking_add.get())
                inputs.emplace_back("", path);
            if (!inputs.empty())
                adding.start(
                    [p = project, dir, inputs, project_path, added](
                        const Progress &progress,
                        const std::atomic<bool> *cancel) mutable {
                        *added =
                            add_sources(p, dir, inputs, progress, cancel)
                                .size();
                        if (*added > 0)
                            save(p, project_path);
                    },
                    "Adding cancelled.");
        }
        if (adding.result.valid() && !adding.running()) {
            const std::string error = adding.result.get();
            if (!error.empty())
                say(error, true);
            else if (*added == 0)
                say("Those recordings are in the project already.");
            else {
                // Saved with the session's unsaved edits in it.
                reopen_note = "Added " + std::to_string(*added) +
                              " recording(s). Their preview copies are "
                              "being made.";
                dirty = false;
                reopen = true;
                window.set_should_close(true);
            }
        }
        const bool working = exporting.running() || picking.valid() ||
                             picking_add.valid() || adding.running();

        // --- transport state --------------------------------------------
        const bool paused = view.get_flag("pause");
        const bool seeking = view.get_flag("seeking");
        const int mpv_frame = std::clamp(
            static_cast<int>(std::lround(view.get_double("time-pos") * fps)),
            0, total_frames - 1);
        // One seek in flight at a time: the newest target wins instead of
        // queueing behind slow decodes.
        if (want_seek && !seeking) {
            char ts[32];
            std::snprintf(ts, sizeof ts, "%.6f", target / fps);
            view.command({"seek", ts, "absolute+exact"});
            want_seek = false;
            settle = 0;
        } else if (!want_seek && !seeking && target >= 0 &&
                   (target == mpv_frame || ++settle > 15)) {
            // Landed; or mpv settled somewhere else (the very end, say)
            // and waiting longer would pin the playhead for good.
            target = -1;
            if (play_on_land) {
                play_on_land = false;
                view.set_flag("pause", false);
            }
        }
        // The playhead as drawn: where the user put it, until mpv lands.
        int frame = target >= 0 ? target : mpv_frame;

        auto seek = [&](int f) {
            target = std::clamp(f, 0, total_frames - 1);
            want_seek = true;
        };
        // Write the live pass into the cut list.
        auto commit_pass = [&](int stop) {
            if (pass.empty())
                return;
            history.checkpoint(project);
            record_pass(project, pass, stop);
            say(std::to_string(pass.size()) + " switch(es) recorded.");
            pass.clear();
            dirty = true;
        };
        // Every way of stopping playback goes through here.
        auto pause = [&] {
            commit_pass(mpv_frame);
            play_on_land = false;
            review.active = false;
            view.set_flag("pause", true);
        };
        auto play = [&] {
            target = -1;
            want_seek = false;
            view.set_flag("pause", false);
        };
        // Try an edit on a copy; keep it, with an undo step, if it took.
        auto edit = [&](const std::function<bool(Project &)> &change) {
            Project trial = project;
            if (!change(trial))
                return false;
            history.checkpoint(project);
            project = std::move(trial);
            dirty = true;
            return true;
        };
        auto start_review = [&](int cut_frame) {
            pause();
            review.active = true;
            review.back = cut_frame;
            review.stop = std::min(
                total_frames - 1,
                cut_frame + static_cast<int>(post_roll * fps));
            seek(cut_frame - static_cast<int>(pre_roll * fps));
            play_on_land = true;
        };
        // What the preview copies and their layout depend on.
        auto nudges = [&] {
            std::vector<double> out;
            for (const Source &s : project.sources) {
                out.push_back(s.nudge);
                out.push_back(s.turn);
            }
            return out;
        };
        // Undo or redo; the preview is laid out again only if a nudge
        // came or went with it.
        auto step_history = [&](bool redo) {
            pause();
            const std::vector<double> before = nudges();
            if (!(redo ? history.redo(project) : history.undo(project)))
                return;
            dirty = true;
            stale = stale || nudges() != before;
            say(redo ? "Redone." : "Undone.");
        };

        // Playback ran into the end, or a review reached its stop.
        if (!pass.empty() && paused && !busy)
            commit_pass(mpv_frame);
        if (review.active && !paused && target < 0 &&
            mpv_frame >= review.stop) {
            const int back = review.back;
            pause();
            seek(back);
            frame = back;
        }

        // A nudge moved something: lay the preview out again, and rebuild
        // the audio if it was the master that moved.
        if (stale && !busy && paused) {
            stale = false;
            try {
                // Throws when a recording has gone missing (a drive
                // unplugged): say so and keep the session and its cuts.
                proxies = proxy_paths(project, grid, dir);
                total_frames = std::max(1, programme_frames(project));
                view1 = std::min(view1, static_cast<double>(total_frames));
                reload_frame = std::min(frame, total_frames - 1);
                target = -1;
                want_seek = false;
                start_build();
                say("Updating the preview...");
            } catch (const std::exception &e) {
                build_failed = true;
                say(e.what(), true);
            }
        }

        // Edits made while a cut is replaying belong to that cut, not to
        // wherever the replay happens to be.
        const int edit_frame = review.active ? review.back : frame;

        // Number key or tile click.
        auto choose = [&](size_t i, bool whole_segment) {
            if (i >= grid.devices.size() || !loaded)
                return;
            const std::string &device = grid.devices[i];
            if (!paused && !review.active) {
                // Live: the hand is late, so the cut goes a little
                // earlier, but never before the previous switch.
                int f = std::max(0, mpv_frame - reaction);
                if (!pass.empty())
                    f = std::max(f, pass.back().frame + 1);
                const std::string &on_air =
                    pass.empty() ? project.cuts[cut_at(project, f)].angle
                                 : pass.back().angle;
                if (on_air == device)
                    return;
                if (!coverage(project, device, f)) {
                    say(device + " has no picture here.", true);
                    return;
                }
                pass.push_back({f, device});
                return;
            }
            const int at = edit_frame;
            if (review.active) {
                pause();
                seek(at);
            }
            const bool ok = edit([&](Project &p) {
                return whole_segment ? set_angle(p, cut_at(p, at), device)
                                     : cut_to(p, at, device);
            });
            if (ok)
                say(whole_segment ? "Segment changed to " + device + "."
                                  : "Cut to " + device + ".");
            else if (!coverage(project, device,
                               whole_segment
                                   ? project.cuts[cut_at(project, at)].frame
                                   : at))
                say(device + " has no picture here.", true);
        };

        // --- keys -------------------------------------------------------
        ImGuiIO &io = ImGui::GetIO();
        const bool modal = busy || ask_close || working;
        const bool chord = io.KeyAlt || io.KeySuper;
        if (loaded && !modal && !io.WantTextInput && !chord &&
            drag_cut < 0) {
            auto pressed = [](ImGuiKey k, bool repeat = false) {
                return ImGui::IsKeyPressed(k, repeat);
            };
            const int focus = cut_at(project, edit_frame);  // "the cut"
            auto nudge_cut = [&](int by) {
                if (focus == 0) {
                    say("The first cut can't move.", true);
                    return;
                }
                int landed = -1;
                edit([&](Project &p) {
                    landed = move_cut(p, focus, p.cuts[focus].frame + by);
                    return landed != project.cuts[focus].frame;
                });
                if (landed >= 0)
                    start_review(landed);
            };
            if (io.KeyCtrl) {
                if (pressed(ImGuiKey_S)) {
                    pause();
                    try {
                        save(project, project_path);
                        dirty = false;
                        say("Saved.");
                    } catch (const std::exception &e) {
                        say(e.what(), true);
                    }
                }
                if (pressed(ImGuiKey_E))
                    want_export = true;
                if (pressed(ImGuiKey_Y) ||
                    (pressed(ImGuiKey_Z) && io.KeyShift)) {
                    step_history(true);
                } else if (pressed(ImGuiKey_Z)) {
                    step_history(false);
                }
            } else {
                if (pressed(ImGuiKey_Space)) {
                    if (paused && !review.active)
                        play();
                    else
                        pause();
                }
                const int step = io.KeyShift ? second : 1;
                if (pressed(ImGuiKey_LeftArrow, true)) {
                    pause();
                    seek(edit_frame - step);
                }
                if (pressed(ImGuiKey_RightArrow, true)) {
                    pause();
                    seek(edit_frame + step);
                }
                if (pressed(ImGuiKey_Home)) {
                    pause();
                    seek(0);
                }
                if (pressed(ImGuiKey_End)) {
                    pause();
                    seek(total_frames - 1);
                }
                if (pressed(ImGuiKey_UpArrow, true)) {
                    pause();
                    // On a cut already: go to the one before it.
                    const int at = project.cuts[focus].frame == edit_frame
                                       ? std::max(0, focus - 1)
                                       : focus;
                    seek(project.cuts[at].frame);
                }
                if (pressed(ImGuiKey_DownArrow, true)) {
                    pause();
                    if (focus + 1 < static_cast<int>(project.cuts.size()))
                        seek(project.cuts[focus + 1].frame);
                }
                // Marks keep in before out: setting one past the other
                // drops the other.
                if (pressed(ImGuiKey_I)) {
                    mark_in = edit_frame;
                    if (mark_out >= 0 && mark_out <= mark_in)
                        mark_out = -1;
                }
                if (pressed(ImGuiKey_O)) {
                    mark_out = edit_frame + 1;
                    if (mark_in >= mark_out)
                        mark_in = -1;
                }
                if (pressed(ImGuiKey_Comma, true))
                    nudge_cut(io.KeyShift ? -10 : -1);
                if (pressed(ImGuiKey_Period, true))
                    nudge_cut(io.KeyShift ? 10 : 1);
                if (pressed(ImGuiKey_Enter) ||
                    pressed(ImGuiKey_KeypadEnter)) {
                    if (focus > 0)
                        start_review(project.cuts[focus].frame);
                }
                if (pressed(ImGuiKey_Delete) ||
                    pressed(ImGuiKey_Backspace)) {
                    pause();
                    if (edit([&](Project &p) {
                            return remove_cut(p, focus);
                        }))
                        say("Cut removed.");
                    else
                        say("The first cut can't be removed.", true);
                }
                for (size_t i = 0; i < std::size(NUMBER_KEYS); i++)
                    if (pressed(NUMBER_KEYS[i]) || pressed(KEYPAD_KEYS[i]))
                        choose(i, io.KeyShift);
                if (pressed(ImGuiKey_Backslash)) {
                    view0 = 0.0;
                    view1 = total_frames;
                }
                if (pressed(ImGuiKey_F1))
                    show_help = !show_help;
                if (pressed(ImGuiKey_F2))
                    show_sync = !show_sync;
            }
        }

        // What is on air and on the track right now: the cut list, plus
        // the pass being recorded. Worked out after the keys, which may
        // have changed either.
        Project live_copy;
        const Project *shown = &project;
        if (!pass.empty()) {
            live_copy = project;
            record_pass(live_copy, pass, mpv_frame + 1);
            shown = &live_copy;
        }
        frame = target >= 0 ? target : mpv_frame;

        // --- layout -----------------------------------------------------
        const ImGuiViewport *vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("multicam", nullptr,
                     ImGuiWindowFlags_NoDecoration |
                         ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);
        const ImGuiStyle &style = ImGui::GetStyle();

        ImGui::BeginDisabled(!loaded || modal);
        if (ImGui::Button(paused ? "Play" : "Pause")) {
            if (paused && !review.active)
                play();
            else
                pause();
        }
        ImGui::SetItemTooltip("Space");
        ImGui::SameLine();
        if (ImGui::Button("Save")) {
            pause();
            try {
                save(project, project_path);
                dirty = false;
                say("Saved.");
            } catch (const std::exception &e) {
                say(e.what(), true);
            }
        }
        ImGui::SetItemTooltip("Ctrl+S");
        ImGui::SameLine();
        if (ImGui::Button("Undo"))
            step_history(false);
        ImGui::SetItemTooltip("Ctrl+Z");
        ImGui::SameLine();
        if (ImGui::Button("Redo"))
            step_history(true);
        ImGui::SetItemTooltip("Ctrl+Shift+Z");
        ImGui::SameLine();
        bool export_clicked = false;
        if (ImGui::Button("Export"))
            export_clicked = true;
        ImGui::SetItemTooltip("Render the programme to a video file "
                              "(Ctrl+E)");
        const bool marked = mark_in >= 0 && mark_out > mark_in;
        // Scripted runs have no window to answer: Ctrl+E exports at
        // once there, the marked range if there is one. (The button
        // opens the window even then, so that it can be looked at.)
        if (export_clicked || (want_export && !smoke)) {
            want_export = false;
            pause();
            show_export = true;
            export_marked = marked;
        }
        bool go_export = false;
        if (show_export) {
            ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                                    ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
            if (ImGui::Begin("Export", &show_export,
                             ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoCollapse)) {
                if (ImGui::RadioButton("The whole programme",
                                       !export_marked))
                    export_marked = false;
                ImGui::BeginDisabled(!marked);
                const std::string range =
                    marked ? "The marked range, " +
                                 timecode(mark_in, fps) + " to " +
                                 timecode(mark_out, fps)
                           : std::string("A marked range (press I and O "
                                         "on the track to mark one)");
                if (ImGui::RadioButton(range.c_str(),
                                       export_marked && marked))
                    export_marked = true;
                ImGui::EndDisabled();
                if (mark_in >= 0 || mark_out >= 0) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Clear marks")) {
                        mark_in = mark_out = -1;
                        export_marked = false;
                    }
                }
                ImGui::Spacing();
                static const std::pair<int, const char *> QUALITY[] = {
                    {0, "Standard"},
                    {15, "High (larger file)"},
                    {12, "Very high (much larger file)"}};
                const char *current = QUALITY[0].second;
                for (const auto &[crf, label] : QUALITY)
                    if (crf == project.crf)
                        current = label;
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18);
                if (ImGui::BeginCombo("quality", current)) {
                    for (const auto &[crf, label] : QUALITY)
                        if (ImGui::Selectable(label, crf == project.crf) &&
                            crf != project.crf) {
                            project.crf = crf;
                            dirty = true;
                        }
                    ImGui::EndCombo();
                }
                ImGui::SetItemTooltip(
                    "Of the picture that is encoded for the export. Kept "
                    "in the project.");
                ImGui::Spacing();
                const bool changed =
                    !project.look(project.main_device).neutral();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
                if (!copy_blocker.empty())
                    ImGui::TextDisabled(
                        "%s is encoded anew like the other cameras, not "
                        "copied: %s. What was rendered before is kept, so "
                        "after a change only the stretches around it are "
                        "rendered again.",
                        project.main_device.c_str(), copy_blocker.c_str());
                else if (changed)
                    ImGui::TextDisabled(
                        "%s has a colour correction, so it is encoded anew "
                        "instead of copied.",
                        project.main_device.c_str());
                else if (!finding_blocker.valid())
                    ImGui::TextDisabled(
                        "%s is copied as it is wherever it is on screen; "
                        "only the other cameras are encoded.",
                        project.main_device.c_str());
                ImGui::PopTextWrapPos();
                ImGui::Spacing();
                if (ImGui::Button("Export...")) {
                    go_export = true;
                    show_export = false;
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel"))
                    show_export = false;
            }
            ImGui::End();
        }
        if (want_export && smoke) {
            want_export = false;
            go_export = true;
            export_marked = marked;
        }
        if (go_export) {
            pause();
            say("");
            export_first = export_marked && marked ? mark_in : 0;
            export_last = export_marked && marked ? mark_out : -1;
            std::string export_name = whole_name;
            if (export_last >= 0)
                export_name.insert(export_name.rfind('.'), " (part)");
            if (dialogs)
                picking = std::async(std::launch::async, pick_export_path,
                                     dir, export_name);
            else {
                std::promise<std::string> chosen;
                chosen.set_value((fs::path(dir) / export_name).string());
                picking = chosen.get_future();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Sync & settings"))
            show_sync = !show_sync;
        ImGui::SetItemTooltip(
            "Sync confidence, manual nudges, switching and replay timing "
            "(F2)");
        ImGui::SameLine();
        if (ImGui::Button("Look"))
            show_look = !show_look;
        ImGui::SetItemTooltip(
            "Colour correction per camera, to make them sit together");
        ImGui::SameLine();
        if (ImGui::Button("Help"))
            show_help = !show_help;
        ImGui::SetItemTooltip("F1");
        ImGui::EndDisabled();
        if (build_failed && !busy && !modal) {
            ImGui::SameLine();
            if (ImGui::Button("Try the preview again")) {
                build_failed = false;
                stale = true;
            }
        }
        ImGui::SameLine();
        ImGui::Text("  %s / %s", timecode(frame, fps).c_str(),
                    timecode(total_frames, fps).c_str());
        if (!pass.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.3f, 1.0f),
                               "  REC %zu", pass.size());
        }

        const float ruler_h = ImGui::GetTextLineHeight() + 4;
        const float bar_h = ImGui::GetFrameHeight() * 1.6f;
        const float track_h = ruler_h + bar_h;
        const float bottom = track_h + ImGui::GetTextLineHeightWithSpacing() +
                             style.ItemSpacing.y * 2;
        ImVec2 avail = ImGui::GetContentRegionAvail();
        const ImVec2 area(avail.x, avail.y - bottom);

        // One picture from mpv feeds both halves: the programme on the
        // left is the tile on air, cropped out of the grid on the right,
        // so it changes on the very frame the cut does. It is rendered
        // for whichever half shows a tile larger, but no larger than the
        // preview copies are.
        const float gap = style.ItemSpacing.x;
        const ImVec2 half((area.x - gap) / 2, area.y);
        auto fit = [](ImVec2 box, float aspect) {
            ImVec2 size(box.x, box.x / aspect);
            if (size.y > box.y)
                size = ImVec2(box.y * aspect, box.y);
            return size;
        };
        const float tile_aspect = static_cast<float>(grid.tile_w) /
                                  static_cast<float>(grid.tile_h);
        const ImVec2 prog_size = fit(half, tile_aspect);
        const ImVec2 grid_size =
            fit(half, tile_aspect * grid.cols / grid.rows);
        const ImVec2 area_pos = ImGui::GetCursorPos();
        ImTextureID tex = 0;
        if (half.x > 16 && half.y > 16) {
            const float fb = window.framebuffer_scale();
            const float want =
                std::max(prog_size.x, grid_size.x / grid.cols) * fb;
            const int tw = std::clamp(static_cast<int>(want), 1, grid.tile_w);
            const int th = std::max(
                1, static_cast<int>(std::lround(tw / tile_aspect)));
            tex = view.texture(tw * grid.cols, th * grid.rows);
        }

        // --- the programme: the camera on air, alone --------------------
        if (half.x > 16 && half.y > 16) {
            const std::string &device =
                shown->cuts[cut_at(*shown, frame)].angle;
            size_t at = 0;
            while (at < grid.devices.size() && grid.devices[at] != device)
                at++;
            const ImVec2 size = prog_size;
            ImGui::SetCursorPos(
                ImVec2(area_pos.x + (half.x - size.x) / 2,
                       area_pos.y + (half.y - size.y) / 2));
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            if (loaded && at < grid.devices.size()) {
                const float u = 1.0f / grid.cols, v = 1.0f / grid.rows;
                const float u0 = u * (at % grid.cols), v0 = v * (at / grid.cols);
                ImGui::Image(tex, size, ImVec2(u0, v0),
                             ImVec2(u0 + u, v0 + v));
            } else {
                ImGui::Dummy(size);
            }
            std::string label = "Output:  ";
            label += at < grid.devices.size()
                         ? std::to_string(at + 1) + "  " + device
                         : device;
            if (!coverage(project, device, frame))
                label += "  (no picture)";
            ImDrawList *draw = ImGui::GetWindowDrawList();
            const ImVec2 text = ImGui::CalcTextSize(label.c_str());
            const ImVec2 pad = style.FramePadding;
            const ImVec2 la(origin.x + 8, origin.y + 8);
            const ImVec2 lb(la.x + text.x + pad.x * 2 + 3,
                            la.y + text.y + pad.y * 2);
            draw->AddRectFilled(la, lb, IM_COL32(0, 0, 0, 170), 3.0f);
            draw->AddRectFilled(la, ImVec2(la.x + 3, lb.y), angle_colour(at));
            draw->AddText(ImVec2(la.x + pad.x + 3, la.y + pad.y),
                          IM_COL32(235, 235, 235, 255), label.c_str());
        }

        // --- the grid ---------------------------------------------------
        if (half.x > 16 && half.y > 16) {
            const ImVec2 size = grid_size;
            const ImVec2 cur = area_pos;
            ImGui::SetCursorPos(
                ImVec2(cur.x + half.x + gap + (half.x - size.x) / 2,
                       cur.y + (half.y - size.y) / 2));
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            if (loaded)
                ImGui::Image(tex, size);
            else
                ImGui::Dummy(size);
            const bool clicked = !modal && ImGui::IsItemHovered() &&
                                 ImGui::IsMouseClicked(ImGuiMouseButton_Left);

            ImDrawList *draw = ImGui::GetWindowDrawList();
            const ImVec2 tile(size.x / grid.cols, size.y / grid.rows);
            for (size_t i = 0; i < grid.devices.size(); i++) {
                const std::string &device = grid.devices[i];
                const ImVec2 a(origin.x + tile.x * (i % grid.cols),
                               origin.y + tile.y * (i / grid.cols));
                const ImVec2 b(a.x + tile.x, a.y + tile.y);
                if (clicked && io.MousePos.x >= a.x && io.MousePos.x < b.x &&
                    io.MousePos.y >= a.y && io.MousePos.y < b.y)
                    choose(i, io.KeyShift);
                // (A click just above may have changed the cuts.)
                if (shown->cuts[cut_at(*shown, frame)].angle == device)
                    draw->AddRect(ImVec2(a.x + 2, a.y + 2),
                                  ImVec2(b.x - 2, b.y - 2), angle_colour(i),
                                  0.0f, 0, 4.0f);
                // "1 camA", plus what is wrong with it if anything.
                std::string label = std::to_string(i + 1) + "  " + device;
                bool warn = false;
                if (const Source *s = coverage(project, device, frame)) {
                    if (s->id != project.sync_reference &&
                        s->confidence < audiosync::MIN_CONFIDENCE) {
                        label += "  check sync";
                        warn = true;
                    }
                } else {
                    label += "  (no picture)";
                }
                const ImVec2 text = ImGui::CalcTextSize(label.c_str());
                const ImVec2 pad = style.FramePadding;
                const ImVec2 la(a.x + 8, a.y + 8);
                const ImVec2 lb(la.x + text.x + pad.x * 2 + 3,
                                la.y + text.y + pad.y * 2);
                draw->AddRectFilled(la, lb, IM_COL32(0, 0, 0, 170), 3.0f);
                draw->AddRectFilled(la, ImVec2(la.x + 3, lb.y),
                                    angle_colour(i));
                draw->AddText(ImVec2(la.x + pad.x + 3, la.y + pad.y),
                              warn ? IM_COL32(255, 120, 110, 255)
                                   : IM_COL32(235, 235, 235, 255),
                              label.c_str());
            }
            ImGui::SetCursorPos(ImVec2(cur.x, cur.y + area.y));
        }

        // --- the cut track ----------------------------------------------
        {
            avail = ImGui::GetContentRegionAvail();
            const ImVec2 a = ImGui::GetCursorScreenPos();
            const ImVec2 b(a.x + avail.x, a.y + track_h);
            const float bar_top = a.y + ruler_h;
            ImGui::InvisibleButton("track", ImVec2(avail.x, track_h));
            const bool hovered = ImGui::IsItemHovered() && !modal;
            const bool held = ImGui::IsItemActive() && !modal;
            auto x_of = [&](double f) {
                return a.x + static_cast<float>((f - view0) /
                                                (view1 - view0)) *
                                 (b.x - a.x);
            };
            auto frame_at = [&](float x) {
                return static_cast<int>(std::lround(
                    view0 + (x - a.x) / (b.x - a.x) * (view1 - view0)));
            };

            // Zoom about the cursor; keep at least two seconds in view.
            float wheel = hovered ? io.MouseWheel : 0.0f;
            if (!modal && !io.WantTextInput && !io.KeyCtrl) {
                if (ImGui::IsKeyPressed(ImGuiKey_Equal, true) ||
                    ImGui::IsKeyPressed(ImGuiKey_KeypadAdd, true))
                    wheel += 1;
                if (ImGui::IsKeyPressed(ImGuiKey_Minus, true) ||
                    ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract, true))
                    wheel -= 1;
            }
            if (wheel != 0.0f) {
                const double centre =
                    hovered && io.MouseWheel != 0.0f
                        ? view0 + (io.MousePos.x - a.x) / (b.x - a.x) *
                                      (view1 - view0)
                        : frame;
                const double span = std::clamp(
                    (view1 - view0) * std::pow(0.8, wheel),
                    std::min(2.0 * second, static_cast<double>(total_frames)),
                    static_cast<double>(total_frames));
                const double t = (centre - view0) / (view1 - view0);
                view0 = std::clamp(centre - t * span, 0.0,
                                   total_frames - span);
                view1 = view0 + span;
            }
            // While playing, turn the page when the playhead leaves.
            if (!paused && (frame < view0 || frame >= view1)) {
                const double span = view1 - view0;
                view0 = std::clamp(static_cast<double>(frame), 0.0,
                                   total_frames - span);
                view1 = view0 + span;
            }

            // A cut within reach of the cursor can be dragged.
            int near_cut = -1;
            if (hovered && io.MousePos.y >= bar_top && paused)
                for (size_t c = 1; c < project.cuts.size(); c++)
                    if (std::abs(x_of(project.cuts[c].frame) -
                                 io.MousePos.x) <= 6.0f)
                        near_cut = static_cast<int>(c);
            if (near_cut >= 0 || drag_cut >= 0)
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (loaded && ImGui::IsItemActivated()) {
                drag_cut = near_cut;
                drag_recorded = false;
                if (drag_cut < 0)
                    pause();
            }
            if (loaded && held) {
                const int f = frame_at(io.MousePos.x);
                if (drag_cut >= 0) {
                    if (f != project.cuts[drag_cut].frame) {
                        // The whole drag is one undo step.
                        if (!drag_recorded) {
                            history.checkpoint(project);
                            drag_recorded = true;
                            dirty = true;
                        }
                        seek(move_cut(project, drag_cut, f));
                    }
                } else {
                    seek(f);
                }
            }
            if (!held)
                drag_cut = -1;

            // Right click on a segment: swap its camera, or drop its cut.
            if (loaded && hovered && io.MousePos.y >= bar_top &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                pause();
                menu_cut = cut_at(project, std::clamp(frame_at(io.MousePos.x),
                                                      0, total_frames - 1));
                ImGui::OpenPopup("segment");
            }
            if (ImGui::BeginPopup("segment")) {
                if (menu_cut < 0 ||
                    menu_cut >= static_cast<int>(project.cuts.size())) {
                    ImGui::CloseCurrentPopup();
                } else {
                    const int start = project.cuts[menu_cut].frame;
                    const std::string on_air = project.cuts[menu_cut].angle;
                    ImGui::TextDisabled("Use here:");
                    for (size_t i = 0; i < grid.devices.size(); i++) {
                        const std::string device = grid.devices[i];
                        const bool has = coverage(project, device, start);
                        const std::string item =
                            std::to_string(i + 1) + "  " + device +
                            (has ? "" : "  (no picture)");
                        if (ImGui::MenuItem(item.c_str(), nullptr,
                                            device == on_air,
                                            has && device != on_air)) {
                            const int index = menu_cut;
                            if (edit([&](Project &p) {
                                    return set_angle(p, index, device);
                                }))
                                say("Segment changed to " + device + ".");
                        }
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Remove this cut", "Delete", false,
                                        menu_cut > 0)) {
                        const int index = menu_cut;
                        if (edit([&](Project &p) {
                                return remove_cut(p, index);
                            }))
                            say("Cut removed.");
                    }
                }
                ImGui::EndPopup();
            }

            ImDrawList *draw = ImGui::GetWindowDrawList();
            const int active = cut_at(*shown, frame);
            draw->PushClipRect(a, b, true);
            draw->AddRectFilled(ImVec2(a.x, bar_top), b,
                                IM_COL32(30, 30, 34, 255));
            // Ruler.
            const double span_s = (view1 - view0) / fps;
            const double step =
                ruler_step(span_s, b.x - a.x,
                           ImGui::CalcTextSize("00:00:00").x);
            for (double t = std::floor(view0 / fps / step) * step;
                 t <= view1 / fps; t += step) {
                const float x = x_of(t * fps);
                draw->AddLine(ImVec2(x, a.y + ruler_h - 4),
                              ImVec2(x, bar_top), IM_COL32(120, 120, 130, 255));
                char buf[32];
                const int s = static_cast<int>(t);
                if (step < 1.0)
                    std::snprintf(buf, sizeof buf, "%02d:%02d:%04.1f",
                                  s / 3600, s / 60 % 60,
                                  std::fmod(t, 60.0));
                else
                    std::snprintf(buf, sizeof buf, "%02d:%02d:%02d",
                                  s / 3600, s / 60 % 60, s % 60);
                draw->AddText(ImVec2(x + 3, a.y), IM_COL32(150, 150, 160, 255),
                              buf);
            }
            // Segments, with the stretches that have no picture marked.
            for (size_t c = 0; c < shown->cuts.size(); c++) {
                const int from = shown->cuts[c].frame;
                const int to = c + 1 < shown->cuts.size()
                                   ? shown->cuts[c + 1].frame
                                   : total_frames;
                if (to < view0 || from > view1)
                    continue;
                const std::string &device = shown->cuts[c].angle;
                const size_t index =
                    std::find(grid.devices.begin(), grid.devices.end(),
                              device) -
                    grid.devices.begin();
                const ImVec2 sa(x_of(from), bar_top + 2);
                const ImVec2 sb(x_of(to) - 1, b.y - 2);
                draw->AddRectFilled(
                    sa, sb,
                    faded(angle_colour(index),
                          static_cast<int>(c) == active ? 235 : 150),
                    2.0f);
                int gap_from = from;
                auto mark_gap = [&](int g0, int g1) {
                    if (g0 < g1)
                        draw->AddRectFilled(
                            ImVec2(x_of(g0), bar_top + bar_h * 0.55f),
                            ImVec2(x_of(g1), b.y - 2),
                            IM_COL32(20, 20, 22, 235));
                };
                for (const auto &[first, last] :
                     covered_ranges(*shown, device)) {
                    mark_gap(gap_from, std::min(first, to));
                    gap_from = std::max(gap_from, last);
                }
                mark_gap(gap_from, to);
                if (sb.x - sa.x > 40) {
                    draw->PushClipRect(sa, sb, true);
                    draw->AddText(
                        ImVec2(std::max(sa.x, a.x) + 5, sa.y + 2),
                        IM_COL32(10, 10, 12, 255),
                        (std::to_string(index + 1) + " " + device).c_str());
                    draw->PopClipRect();
                }
            }
            // The marked range: a bar along the top of the track, with
            // an end left open while only one mark is set.
            if (mark_in >= 0 || mark_out >= 0) {
                const ImU32 mark = IM_COL32(255, 200, 60, 255);
                const float m0 = mark_in >= 0 ? x_of(mark_in) : a.x;
                const float m1 = mark_out >= 0 ? x_of(mark_out) : b.x;
                if (mark_in >= 0 && mark_out >= 0)
                    draw->AddRectFilled(ImVec2(m0, bar_top - 3),
                                        ImVec2(m1, bar_top + 1), mark);
                if (mark_in >= 0)
                    draw->AddRectFilled(ImVec2(m0, bar_top - 3),
                                        ImVec2(m0 + 2, b.y), mark);
                if (mark_out >= 0)
                    draw->AddRectFilled(ImVec2(m1 - 2, bar_top - 3),
                                        ImVec2(m1, b.y), mark);
            }
            const float px = x_of(frame);
            draw->AddLine(ImVec2(px, a.y), ImVec2(px, b.y),
                          IM_COL32(255, 255, 255, 255), 2.0f);
            draw->PopClipRect();
        }

        if (status_error)
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s",
                               status.c_str());
        else
            ImGui::TextUnformatted(status.c_str());
        ImGui::End();

        // --- sync review ------------------------------------------------
        if (show_sync) {
            ImGui::SetNextWindowSize(
                ImVec2(ImGui::GetFontSize() * 44, 0), ImGuiCond_Appearing);
            if (ImGui::Begin("Sync & settings", &show_sync,
                             ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoCollapse)) {
                ImGui::TextWrapped(
                    "Confidence under %.0f means the audio match is weak: "
                    "check that angle against the others and nudge it. A "
                    "positive nudge shows a later moment of that "
                    "recording. Video moves in frames, audio in "
                    "milliseconds.",
                    audiosync::MIN_CONFIDENCE);
                if (ImGui::BeginTable("sources", 6,
                                      ImGuiTableFlags_RowBg |
                                          ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("Source");
                    ImGui::TableSetupColumn("Device");
                    ImGui::TableSetupColumn("Confidence");
                    ImGui::TableSetupColumn("Drift");
                    ImGui::TableSetupColumn("Nudge");
                    ImGui::TableSetupColumn("Turn");
                    ImGui::TableHeadersRow();
                    for (size_t i = 0; i < project.sources.size(); i++) {
                        const Source &s = project.sources[i];
                        ImGui::PushID(static_cast<int>(i));
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(s.id.c_str());
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(s.device.c_str());
                        ImGui::TableNextColumn();
                        if (s.id == project.sync_reference)
                            ImGui::TextDisabled("reference");
                        else if (s.confidence < audiosync::MIN_CONFIDENCE)
                            ImGui::TextColored(
                                ImVec4(1.0f, 0.45f, 0.4f, 1.0f),
                                s.by_clock ? "%.1f  check (by clock)"
                                           : "%.1f  check",
                                s.confidence);
                        else
                            ImGui::Text("%.1f", s.confidence);
                        ImGui::TableNextColumn();
                        ImGui::Text("%+.0f ppm", (s.rate - 1.0) * 1e6);
                        ImGui::TableNextColumn();
                        // Video in frames, audio-only in milliseconds.
                        const double unit = s.has_video ? 1.0 / fps : 0.001;
                        double value = s.nudge / unit;
                        const double small = 1.0, big = s.has_video ? second
                                                                    : 10.0;
                        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
                        if (ImGui::InputScalar(
                                s.has_video ? "frames" : "ms",
                                ImGuiDataType_Double, &value, &small, &big,
                                "%.0f") &&
                            !busy) {
                            const double delta =
                                std::round(value) * unit - s.nudge;
                            if (delta != 0.0) {
                                pause();
                                const std::string id = s.id;
                                edit([&](Project &p) {
                                    return nudge_source(p, id, delta);
                                });
                                stale = true;
                            }
                        }
                        ImGui::TableNextColumn();
                        if (s.has_video) {
                            char label[16];
                            std::snprintf(label, sizeof label, "%d°",
                                          s.turn * 90);
                            if (ImGui::Button(label) && !busy) {
                                pause();
                                const std::string id = s.id;
                                edit([&](Project &p) {
                                    for (Source &o : p.sources)
                                        if (o.id == id)
                                            o.turn = (o.turn + 1) % 4;
                                    return true;
                                });
                                stale = true;
                            }
                            ImGui::SetItemTooltip(
                                "Turn this clip a quarter clockwise: for a "
                                "recording that plays sideways or upside "
                                "down. Its preview copy is made again.");
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                if (ImGui::Button("Add recordings..."))
                    picking_add = std::async(std::launch::async,
                                             pick_recordings, dir, dialogs);
                ImGui::SetItemTooltip(
                    "Footage that arrived later: it is lined up with the "
                    "rest by its sound. Nothing already here moves. A "
                    "file's camera is the folder it is in. The project is "
                    "saved and opened again.");
                ImGui::SeparatorText("Switching and replay");
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
                ImGui::SliderInt("reaction offset (frames)", &reaction, 0,
                                 second);
                ImGui::SetItemTooltip(
                    "Live switches are written this much earlier than "
                    "the key press.");
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
                ImGui::SliderFloat("replay before a cut (s)", &pre_roll,
                                   0.5f, 5.0f, "%.1f");
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
                ImGui::SliderFloat("replay after a cut (s)", &post_roll,
                                   0.5f, 5.0f, "%.1f");
            }
            ImGui::End();
        }

        // --- looks ------------------------------------------------------
        if (matching.valid() &&
            matching.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready) {
            const Matched m = matching.get();
            if (!m.error.empty()) {
                say(m.error, true);
            } else {
                edit([&](Project &p) {
                    if (m.look.neutral())
                        p.looks.erase(m.device);
                    else
                        p.looks[m.device] = m.look;
                    return true;
                });
                say(m.device + " matched. Adjust by eye from here.");
            }
        }
        if (show_look) {
            ImGui::SetNextWindowSize(
                ImVec2(ImGui::GetFontSize() * 30, 0), ImGuiCond_Appearing);
            if (ImGui::Begin("Look", &show_look,
                             ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoCollapse)) {
                ImGui::TextWrapped(
                    "Colour correction per camera. Nothing is written to "
                    "the recordings: the numbers are kept in the project "
                    "and applied in this preview and in the export.");
                // Only news when it would otherwise have been copied.
                if (!project.look(project.main_device).neutral() &&
                    copy_blocker.empty() && !finding_blocker.valid())
                    ImGui::TextColored(
                        ImVec4(1.0f, 0.75f, 0.35f, 1.0f),
                        "%s is the main camera: corrected, it is encoded "
                        "anew in the export instead of copied (slower, "
                        "no longer bit-exact).",
                        project.main_device.c_str());
                struct Control {
                    const char *label;
                    double Look::*field;
                    float lo, hi;
                    const char *tip;
                };
                static const Control controls[] = {
                    {"warmth", &Look::warmth, -1.0f, 1.0f,
                     "Left cooler (bluer), right warmer (yellower)."},
                    {"tint", &Look::tint, -1.0f, 1.0f,
                     "Left greener, right more magenta."},
                    {"brightness", &Look::brightness, -0.5f, 0.5f, ""},
                    {"contrast", &Look::contrast, 0.5f, 2.0f, ""},
                    {"saturation", &Look::saturation, 0.0f, 2.0f, ""},
                };
                for (size_t d = 0; d < grid.devices.size(); d++) {
                    const std::string &device = grid.devices[d];
                    ImGui::PushID(static_cast<int>(d));
                    ImGui::SeparatorText(
                        (std::to_string(d + 1) + "  " + device).c_str());
                    Look look = project.look(device);
                    for (const Control &c : controls) {
                        float v = static_cast<float>(look.*c.field);
                        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18);
                        if (ImGui::SliderFloat(c.label, &v, c.lo, c.hi,
                                               "%.2f")) {
                            // One undo step for the whole drag.
                            if (!look_recorded) {
                                history.checkpoint(project);
                                look_recorded = true;
                            }
                            // Two decimals: what the slider shows is
                            // what the project file says.
                            look.*c.field = std::round(v * 100.0) / 100.0;
                            if (look.neutral())
                                project.looks.erase(device);
                            else
                                project.looks[device] = look;
                            dirty = true;
                        }
                        if (ImGui::IsItemDeactivated())
                            look_recorded = false;
                        if (c.tip[0])
                            ImGui::SetItemTooltip("%s", c.tip);
                    }
                    // Match to another camera, from moments both shot.
                    std::vector<const char *> others;
                    for (const std::string &o : grid.devices)
                        if (o != device)
                            others.push_back(o.c_str());
                    if (!others.empty()) {
                        int &pick = match_target[device];
                        pick = std::clamp(pick, 0,
                                          static_cast<int>(others.size()) - 1);
                        ImGui::BeginDisabled(matching.valid() || busy);
                        if (ImGui::Button("Match to")) {
                            say("Comparing " + device + " with " +
                                others[pick] + "...");
                            matching = std::async(
                                std::launch::async,
                                [p = project, set = proxies, device,
                                 to = std::string(others[pick])] {
                                    Matched m{device, "", {}};
                                    try {
                                        m.look =
                                            match_devices(p, set, device, to);
                                    } catch (const std::exception &e) {
                                        m.error = e.what();
                                    }
                                    return m;
                                });
                        }
                        ImGui::SetItemTooltip(
                            "Set this camera's correction so that it "
                            "resembles the other one, measured at moments "
                            "both were recording. A starting point.");
                        ImGui::EndDisabled();
                        ImGui::SameLine();
                        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
                        ImGui::Combo("##to", &pick, others.data(),
                                     static_cast<int>(others.size()));
                        ImGui::SameLine();
                    }
                    ImGui::BeginDisabled(look.neutral());
                    if (ImGui::Button("Reset"))
                        edit([&](Project &p) {
                            return p.looks.erase(device) > 0;
                        });
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
            }
            ImGui::End();
        }
        // The preview follows the looks: the graph is set again, at most
        // a few times a second, and the frame shown is drawn afresh.
        if (loaded && !busy && project.looks != shown_looks &&
            std::chrono::steady_clock::now() - looks_shown_at >
                std::chrono::milliseconds(150)) {
            shown_looks = project.looks;
            looks_shown_at = std::chrono::steady_clock::now();
            view.set("lavfi-complex",
                     lavfi_graph(grid, !proxies.audio.empty(),
                                 project.looks));
            if (paused && target < 0)
                seek(frame);
        }

        if (show_help) {
            if (ImGui::Begin("Keys", &show_help,
                             ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoCollapse))
            {
                ImGui::PushFont(ui::mono_font(), 0.0f);
                ImGui::TextUnformatted(HELP);
                ImGui::PopFont();
            }
            ImGui::End();
        }

        // --- modals -----------------------------------------------------
        if (busy)
            build.draw("Preparing the preview");
        else if (exporting.running() && !ask_close)
            exporting.draw("Exporting");
        else if (adding.running())
            adding.draw("Adding recordings");
        // One question at a time: first the export, then the cuts.
        if (ask_close && exporting.running()) {
            ImGui::OpenPopup("Export running");
            ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always,
                                    ImVec2(0.5f, 0.5f));
            if (ImGui::BeginPopupModal("Export running", nullptr,
                                       ImGuiWindowFlags_AlwaysAutoResize |
                                           ImGuiWindowFlags_NoMove)) {
                ImGui::TextUnformatted(
                    "An export is running. Closing now cancels it.");
                if (ImGui::Button("Keep exporting")) {
                    ask_close = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel the export and close")) {
                    exporting.cancel = true;
                    ask_close = dirty;
                    window.set_should_close(!dirty);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        } else if (ask_close && !dirty) {
            // The export it was asked about has finished meanwhile.
            ask_close = false;
        } else if (ask_close) {
            ImGui::OpenPopup("Unsaved changes");
            ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always,
                                    ImVec2(0.5f, 0.5f));
            if (ImGui::BeginPopupModal("Unsaved changes", nullptr,
                                       ImGuiWindowFlags_AlwaysAutoResize |
                                           ImGuiWindowFlags_NoMove)) {
                ImGui::Text("Save the changes to %s?", name.c_str());
                if (ImGui::Button("Save")) {
                    try {
                        commit_pass(mpv_frame);
                        save(project, project_path);
                        dirty = false;
                        ask_close = false;
                        window.set_should_close(true);
                    } catch (const std::exception &e) {
                        say(e.what(), true);
                        ask_close = false;
                    }
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Discard")) {
                    dirty = false;
                    ask_close = false;
                    window.set_should_close(true);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) {
                    ask_close = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        }

        window.render();
        // Unscripted: three seconds of playback. Scripted: until the
        // script and whatever it set off (a rebuild, a seek) are done.
        const bool smoke_over =
            scripted ? script.done() && !busy && !working && !stale &&
                           target < 0 && !exporting.result.valid() &&
                           !build.result.valid()
                     : std::chrono::steady_clock::now() - smoke_started >
                           std::chrono::seconds(3);
        if (smoke && loaded && smoke_over) {
            window.save_ppm(smoke_ppm);
            std::printf("smoke: frame=%d of %d paused=%d cuts=%zu "
                        "dirty=%d status=%s\n",
                        mpv_frame, total_frames, paused,
                        project.cuts.size(), dirty, status.c_str());
            break;
        }
        window.swap();
    }

    // Don't leave ffmpeg running behind a closed window.
    build.cancel = true;
    if (build.result.valid())
        build.result.wait();
    exporting.cancel = true;
    if (exporting.result.valid())
        exporting.result.wait();
    if (picking.valid())
        picking.wait();
    if (picking_add.valid())
        picking_add.wait();
    adding.cancel = true;
    if (adding.result.valid())
        adding.result.wait();
    if (dialogs)
        NFD_Quit();
    // Closed with everything saved or deliberately discarded: nothing
    // to carry over. (Closed any other way, the autosave stays.)
    if (!dirty && autosave_exists) {
        std::error_code ec;
        fs::remove(autosave_path, ec);
    }
    return reopen ? REOPEN : 0;
}

}  // namespace multicam
