// The window shown when multicam starts without a project: make one from
// a set of recordings, or open one.

#include "app.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <future>
#include <mutex>
#include <string>
#include <vector>

#include <epoxy/gl.h>
#include <GLFW/glfw3.h>

#include <imgui.h>
#include <nfd.h>

#include "cutter.h"
#include "project.h"
#include "window.h"

namespace multicam {

namespace fs = std::filesystem;

namespace {

// What a dialog came back with. Dialogs block, so they run off the UI
// thread; `error` is set when one could not be shown at all.
struct Picked {
    std::vector<std::string> paths;
    std::string error;
};

Picked pick_recordings() {
    Picked out;
    const nfdpathset_t *set = nullptr;
    const nfdfilteritem_t filter[] = {
        {"Recordings", "mp4,mov,mkv,mxf,mts,m4v,avi,wav,flac,mp3,m4a,aac"}};
    const nfdresult_t res = NFD_OpenDialogMultiple(&set, filter, 1, nullptr);
    if (res == NFD_ERROR)
        out.error = NFD_GetError();
    if (res != NFD_OKAY)
        return out;
    nfdpathsetsize_t count = 0;
    NFD_PathSet_GetCount(set, &count);
    for (nfdpathsetsize_t i = 0; i < count; i++) {
        nfdchar_t *path = nullptr;
        if (NFD_PathSet_GetPath(set, i, &path) == NFD_OKAY) {
            out.paths.push_back(path);
            NFD_PathSet_FreePath(path);
        }
    }
    NFD_PathSet_Free(set);
    return out;
}

Picked pick_project(bool save, const std::string &dir,
                    const std::string &name) {
    Picked out;
    nfdchar_t *path = nullptr;
    const nfdfilteritem_t filter[] = {{"Multicam project", "json"}};
    const nfdresult_t res =
        save ? NFD_SaveDialog(&path, filter, 1, dir.c_str(), name.c_str())
             : NFD_OpenDialog(&path, filter, 1, nullptr);
    if (res == NFD_ERROR)
        out.error = NFD_GetError();
    if (res == NFD_OKAY) {
        out.paths.push_back(path);
        NFD_FreePath(path);
    }
    return out;
}

// The folder every recording lives under, for a default project place.
fs::path common_folder(const std::vector<std::string> &paths) {
    fs::path common = fs::path(paths.front()).parent_path();
    for (const std::string &p : paths) {
        fs::path next;
        auto a = common.begin();
        const fs::path parent = fs::path(p).parent_path();
        for (auto b = parent.begin();
             a != common.end() && b != parent.end() && *a == *b; ++a, ++b)
            next /= *a;
        common = next;
    }
    return common;
}

bool ready(const std::future<Picked> &f) {
    return f.valid() && f.wait_for(std::chrono::seconds(0)) ==
                            std::future_status::ready;
}

}  // namespace

std::string run_launcher(const std::string &smoke_ppm) {
    const bool smoke = !smoke_ppm.empty();
    ui::Window window("multicam", "multicam", 720, 420, !smoke);
    const bool dialogs = !smoke && NFD_Init() == NFD_OKAY;

    enum class Step { Idle, PickFiles, PickSave, PickOpen, Working };
    Step step = Step::Idle;
    std::future<Picked> picking;
    std::vector<std::string> recordings;
    std::string project_path, error, result;

    std::atomic<bool> cancel{false};
    std::atomic<int> done{0}, total{0};
    std::mutex mutex;
    std::string label;
    // After what its worker uses, so that it is destroyed (and waited
    // for) before them if this function is left by an exception.
    std::future<std::string> work;  // error text; empty on success

    int frames = 0;
    while (!window.should_close() && result.empty()) {
        window.begin_frame();
        const ImGuiViewport *vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("launcher", nullptr,
                     ImGuiWindowFlags_NoDecoration |
                         ImGuiWindowFlags_NoSavedSettings);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(
            "Simple Multicam Editor\n\n"
            "A new project starts from every recording of the event: each "
            "camera's and phone's clips and, if there is one, the separate "
            "audio recording. They are lined up by their sound.\n\n"
            "Keep each camera's clips in a folder of their own: the folder "
            "is the camera. Files picked from a single folder each count "
            "as a camera of their own.\n");
        ImGui::PopTextWrapPos();
        ImGui::Spacing();

        ImGui::BeginDisabled(step != Step::Idle || !dialogs);
        if (ImGui::Button("New project...")) {
            error.clear();
            step = Step::PickFiles;
            picking = std::async(std::launch::async, pick_recordings);
        }
        ImGui::SameLine();
        if (ImGui::Button("Open project...")) {
            error.clear();
            step = Step::PickOpen;
            picking = std::async(std::launch::async, pick_project, false,
                                 std::string(), std::string());
        }
        ImGui::EndDisabled();
        if (!dialogs && !smoke)
            ImGui::TextWrapped(
                "No file dialog is available on this desktop (it needs "
                "xdg-desktop-portal). Use the command line instead:\n"
                "  multicam import PROJECT.multicam.json FILES...\n"
                "  multicam PROJECT.multicam.json");

        if (ready(picking)) {
            const Picked got = picking.get();
            if (!got.error.empty())
                error = got.error;
            if (got.paths.empty()) {
                step = Step::Idle;
            } else if (step == Step::PickOpen) {
                result = got.paths.front();
            } else if (step == Step::PickFiles) {
                recordings = got.paths;
                const fs::path dir = common_folder(recordings);
                step = Step::PickSave;
                picking = std::async(
                    std::launch::async, pick_project, true, dir.string(),
                    dir.filename().string() + ".multicam.json");
            } else {
                project_path = got.paths.front();
                if (fs::path(project_path).extension() != ".json")
                    project_path += ".multicam.json";
                step = Step::Working;
                cancel = false;
                done = total = 0;
                work = std::async(std::launch::async, [&] {
                    try {
                        std::vector<std::pair<std::string, std::string>>
                            inputs;
                        for (const std::string &r : recordings)
                            inputs.emplace_back("", r);
                        create_project(
                            inputs, project_path,
                            [&](int d, int t, const std::string &l) {
                                done = d;
                                total = t;
                                std::lock_guard<std::mutex> lock(mutex);
                                label = l;
                            },
                            &cancel, true /* the dialog asked */);
                    } catch (const std::exception &e) {
                        // Sync and probing report a cancel as an error
                        // of their own; say it the same way for all.
                        return cancel ? std::string("Cancelled.")
                                      : std::string(e.what());
                    }
                    return std::string();
                });
            }
        }
        if (step == Step::Working) {
            std::string text;
            {
                std::lock_guard<std::mutex> lock(mutex);
                text = label;
            }
            const int of = total;
            ImGui::Spacing();
            ImGui::Text("Lining up %zu recordings: %s", recordings.size(),
                        text.c_str());
            ImGui::ProgressBar(of > 0 ? static_cast<float>(done) / of : 0.0f,
                               ImVec2(-1, 0));
            if (ImGui::Button("Cancel"))
                cancel = true;
            if (work.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready) {
                error = work.get();
                step = Step::Idle;
                if (error.empty())
                    result = project_path;
            }
        }
        if (!error.empty()) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
            ImGui::TextWrapped("%s", error.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::End();
        window.render();
        if (smoke && ++frames >= 5) {
            write_ppm(smoke_ppm, window.handle());
            break;
        }
        window.swap();
    }
    cancel = true;
    if (work.valid())
        work.wait();
    // A dialog still open keeps its thread; wait for the user to close it.
    if (picking.valid())
        picking.wait();
    if (dialogs)
        NFD_Quit();
    return result;
}

void show_error(const std::string &text) {
    ui::Window window("multicam", "multicam", 640, 240);
    while (!window.should_close()) {
        window.begin_frame();
        const ImGuiViewport *vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("error", nullptr,
                     ImGuiWindowFlags_NoDecoration |
                         ImGuiWindowFlags_NoSavedSettings);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (ImGui::Button("Close"))
            window.set_should_close(true);
        ImGui::End();
        window.render();
        window.swap();
    }
}

}  // namespace multicam
