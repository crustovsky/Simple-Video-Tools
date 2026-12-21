// libmpv drawing into a texture: one mpv handle, its render context and
// the offscreen target, shown with ImGui::Image.

#pragma once

#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

struct mpv_handle;
struct mpv_render_context;

namespace ui {

class MpvView {
public:
    // Options are set before mpv initializes, on top of vo=libmpv (without
    // it mpv opens a window of its own) and keep-open. Needs a current GL
    // context. Throws std::runtime_error when mpv refuses.
    explicit MpvView(
        const std::vector<std::pair<std::string, std::string>> &options);
    // Frees the render context before the handle; mpv requires the order.
    ~MpvView();
    MpvView(const MpvView &) = delete;
    MpvView &operator=(const MpvView &) = delete;

    mpv_handle *mpv() const { return mpv_; }

    // The video at this size in framebuffer pixels, re-rendered only when
    // mpv has a new frame or the size changed.
    ImTextureID texture(int width, int height);

    // Print queued log messages; false once mpv has shut itself down.
    bool pump_events();
    // What mpv said when a file last failed to load or play, once; empty
    // when nothing has failed since the last call.
    std::string take_error();

    // Shorthands over the client API.
    void command(std::vector<std::string> args);
    void set(const char *name, const std::string &value);
    void set_flag(const char *name, bool value);
    double get_double(const char *name, double fallback = 0.0) const;
    bool get_flag(const char *name) const;

private:
    mpv_handle *mpv_ = nullptr;
    mpv_render_context *render_ = nullptr;
    unsigned fbo_ = 0, tex_ = 0;
    int w_ = 0, h_ = 0;
    std::string error_;
};

}  // namespace ui
