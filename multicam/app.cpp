#include "app.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <string>
#include <vector>

#include <epoxy/gl.h>
#include <GLFW/glfw3.h>

#include <imgui.h>

#include "cutter.h"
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

std::string timecode(int frame, double fps) {
    const int per = std::max(1, static_cast<int>(std::lround(fps)));
    const int s = frame / per;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02d:%02d:%02d:%02d", s / 3600,
                  s / 60 % 60, s % 60, frame % per);
    return buf;
}

// The proxy build, on a worker thread.
struct Build {
    std::future<std::string> result;  // error text; empty on success
    std::atomic<bool> cancel{false};
    std::atomic<int> done{0}, total{0};
    std::mutex mutex;
    std::string label;

    void start(const Project &p, const Grid &g, const ProxySet &set) {
        result = std::async(std::launch::async, [this, p, g, set] {
            try {
                build_proxies(
                    p, g, set,
                    [this](int d, int t, const std::string &l) {
                        done = d;
                        total = t;
                        std::lock_guard<std::mutex> lock(mutex);
                        label = l;
                    },
                    &cancel);
            } catch (const cutter::ExportCancelled &) {
                return std::string("Proxy build cancelled.");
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
};

void write_ppm(const std::string &path, GLFWwindow *win) {
    int w = 0, h = 0;
    glfwGetFramebufferSize(win, &w, &h);
    std::vector<unsigned char> rgba(static_cast<size_t>(w) * h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    std::ofstream f(path, std::ios::binary);
    f << "P6\n" << w << " " << h << "\n255\n";
    for (int y = h - 1; y >= 0; y--)
        for (int x = 0; x < w; x++)
            f.write(reinterpret_cast<const char *>(
                        &rgba[(static_cast<size_t>(y) * w + x) * 4]),
                    3);
}

}  // namespace

int run_app(const std::string &project_path, const std::string &smoke_ppm) {
    const bool smoke = !smoke_ppm.empty();
    Project project = load(project_path);
    const std::string dir =
        fs::absolute(project_path).lexically_normal().parent_path().string();
    const Grid grid = grid_for(project);
    const ProxySet proxies = proxy_paths(project, grid, dir);
    const double fps = project.fps();
    const int total_frames = std::max(1, programme_frames(project));

    const std::string name = fs::path(project_path).filename().string();
    ui::Window window("multicam", (name + " - multicam").c_str(), 1280, 800,
                      !smoke);
    // lavfi-complex takes CPU frames, so no hardware decoding; the
    // proxies are small enough not to need it.
    ui::MpvView view({{"pause", "yes"}, {"hwdec", "no"}});

    Build build;
    build.start(project, grid, proxies);
    bool loaded = false;
    std::string status = "Building proxies...";
    bool status_error = false;

    int target = -1;         // frame of a seek not yet landed, or -1
    bool want_seek = false;  // target still has to be sent to mpv
    int smoke_frames = 0;

    while (!window.should_close()) {
        window.begin_frame();
        if (!view.pump_events())
            break;

        if (!loaded && build.result.valid() && !build.running()) {
            const std::string error = build.result.get();
            if (!error.empty()) {
                status = error;
                status_error = true;
                if (smoke) {
                    std::fprintf(stderr, "multicam: %s\n", error.c_str());
                    return 1;
                }
            } else {
                view.set("lavfi-complex",
                         lavfi_graph(grid, !proxies.audio.empty()));
                view.command({"loadfile", proxies.edl});
                loaded = true;
                status = "";
                if (smoke)
                    view.set_flag("pause", false);
            }
        }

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
        } else if (!want_seek && !seeking && target == mpv_frame) {
            target = -1;
        }
        // The playhead as drawn: where the user put it, until mpv lands.
        const int frame = target >= 0 && paused ? target : mpv_frame;
        auto seek = [&](int f) {
            target = std::clamp(f, 0, total_frames - 1);
            want_seek = true;
        };

        ImGuiIO &io = ImGui::GetIO();
        const bool modal = build.running();
        if (loaded && !modal && !io.WantTextInput) {
            const int second = std::max(1, static_cast<int>(std::lround(fps)));
            const int step = io.KeyShift ? second : 1;
            if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
                target = -1;
                view.set_flag("pause", !paused);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
                view.set_flag("pause", true);
                seek(frame - step);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
                view.set_flag("pause", true);
                seek(frame + step);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Home, false))
                seek(0);
            if (ImGui::IsKeyPressed(ImGuiKey_End, false))
                seek(total_frames - 1);
        }

        const ImGuiViewport *vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("multicam", nullptr,
                     ImGuiWindowFlags_NoDecoration |
                         ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);
        const ImGuiStyle &style = ImGui::GetStyle();

        ImGui::BeginDisabled(!loaded);
        if (ImGui::Button(paused ? "Play" : "Pause")) {
            target = -1;
            view.set_flag("pause", !paused);
        }
        ImGui::SetItemTooltip("Space");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text("%s / %s", timecode(frame, fps).c_str(),
                    timecode(total_frames, fps).c_str());

        const float track_h = ImGui::GetFrameHeight() * 1.6f;
        const float bottom = track_h + ImGui::GetTextLineHeightWithSpacing() +
                             style.ItemSpacing.y * 2;
        ImVec2 avail = ImGui::GetContentRegionAvail();
        const ImVec2 area(avail.x, avail.y - bottom);
        const int active = cut_at(project, frame);

        // --- the grid ---------------------------------------------------
        if (area.x > 16 && area.y > 16) {
            const float aspect =
                static_cast<float>(grid.cols * grid.tile_w) /
                static_cast<float>(grid.rows * grid.tile_h);
            ImVec2 size(area.x, area.x / aspect);
            if (size.y > area.y)
                size = ImVec2(area.y * aspect, area.y);
            const ImVec2 cur = ImGui::GetCursorPos();
            ImGui::SetCursorPos(ImVec2(cur.x + (area.x - size.x) / 2,
                                       cur.y + (area.y - size.y) / 2));
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const float fb = window.framebuffer_scale();
            ImTextureID tex =
                view.texture(static_cast<int>(size.x * fb),
                             static_cast<int>(size.y * fb));
            if (loaded)
                ImGui::Image(tex, size);
            else
                ImGui::Dummy(size);

            ImDrawList *draw = ImGui::GetWindowDrawList();
            const ImVec2 tile(size.x / grid.cols, size.y / grid.rows);
            for (size_t i = 0; i < grid.devices.size(); i++) {
                const std::string &device = grid.devices[i];
                const ImVec2 a(origin.x + tile.x * (i % grid.cols),
                               origin.y + tile.y * (i / grid.cols));
                const ImVec2 b(a.x + tile.x, a.y + tile.y);
                const bool on = project.cuts[active].angle == device;
                if (on)
                    draw->AddRect(ImVec2(a.x + 1.5f, a.y + 1.5f),
                                  ImVec2(b.x - 1.5f, b.y - 1.5f),
                                  angle_colour(i), 0.0f, 0, 3.0f);
                // "1 camA", plus what is wrong with it if anything.
                std::string label = std::to_string(i + 1) + "  " + device;
                bool warn = false;
                if (!coverage(project, device, frame)) {
                    label += "  (no picture)";
                } else {
                    const Source *s = coverage(project, device, frame);
                    if (s->id != project.sync_reference &&
                        s->confidence < audiosync::MIN_CONFIDENCE) {
                        label += "  check sync";
                        warn = true;
                    }
                }
                const ImVec2 text = ImGui::CalcTextSize(label.c_str());
                const ImVec2 pad = style.FramePadding;
                const ImVec2 la(a.x + 6, a.y + 6);
                draw->AddRectFilled(
                    la,
                    ImVec2(la.x + text.x + pad.x * 2,
                           la.y + text.y + pad.y * 2),
                    IM_COL32(0, 0, 0, 170), 3.0f);
                draw->AddRectFilled(la,
                                    ImVec2(la.x + 3, la.y + text.y + pad.y * 2),
                                    angle_colour(i));
                draw->AddText(ImVec2(la.x + pad.x + 2, la.y + pad.y),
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
            ImGui::InvisibleButton("track", ImVec2(avail.x, track_h));
            auto x_of = [&](int f) {
                return a.x + (b.x - a.x) * static_cast<float>(f) /
                                 static_cast<float>(total_frames);
            };
            if (loaded && ImGui::IsItemActive()) {
                const float t = (io.MousePos.x - a.x) / (b.x - a.x);
                view.set_flag("pause", true);
                seek(static_cast<int>(t * static_cast<float>(total_frames)));
            }
            ImDrawList *draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(a, b, IM_COL32(30, 30, 34, 255));
            for (size_t c = 0; c < project.cuts.size(); c++) {
                const int from = project.cuts[c].frame;
                const int to = c + 1 < project.cuts.size()
                                   ? project.cuts[c + 1].frame
                                   : total_frames;
                const size_t device =
                    std::find(grid.devices.begin(), grid.devices.end(),
                              project.cuts[c].angle) -
                    grid.devices.begin();
                draw->AddRectFilled(
                    ImVec2(x_of(from), a.y + 2), ImVec2(x_of(to) - 1, b.y - 2),
                    faded(angle_colour(device),
                          static_cast<int>(c) == active ? 230 : 150),
                    2.0f);
            }
            const float px = x_of(frame);
            draw->AddLine(ImVec2(px, a.y - 2), ImVec2(px, b.y + 2),
                          IM_COL32(255, 255, 255, 255), 2.0f);
        }

        if (status_error)
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s",
                               status.c_str());
        else
            ImGui::TextUnformatted(status.c_str());
        ImGui::End();

        if (build.running()) {
            ImGui::OpenPopup("Building proxies");
            ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always,
                                    ImVec2(0.5f, 0.5f));
            if (ImGui::BeginPopupModal("Building proxies", nullptr,
                                       ImGuiWindowFlags_AlwaysAutoResize |
                                           ImGuiWindowFlags_NoMove)) {
                std::string label;
                {
                    std::lock_guard<std::mutex> lock(build.mutex);
                    label = build.label;
                }
                const int total = build.total;
                ImGui::TextUnformatted(label.c_str());
                ImGui::ProgressBar(
                    total > 0 ? static_cast<float>(build.done) / total : 0.0f,
                    ImVec2(ImGui::GetFontSize() * 22, 0));
                if (ImGui::Button("Cancel"))
                    build.cancel = true;
                ImGui::EndPopup();
            }
        }

        window.render();
        if (smoke && loaded && !view.get_flag("seeking") &&
            ++smoke_frames >= 90) {
            write_ppm(smoke_ppm, window.handle());
            std::printf("smoke: frame=%d of %d paused=%d\n", mpv_frame,
                        total_frames, paused);
            break;
        }
        window.swap();
    }

    // Don't leave ffmpeg running behind a closed window.
    build.cancel = true;
    if (build.result.valid())
        build.result.wait();
    return 0;
}

}  // namespace multicam
