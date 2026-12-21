// The window every tool opens: GLFW + OpenGL 3.3 core + Dear ImGui, with
// the fractional-scaling handling worked out for Wayland and X11.

#pragma once

#include <string>

#include <imgui.h>

struct GLFWwindow;

namespace ui {

class Window {
public:
    // `app_id` is also the X11 class: the desktop icon resolves through
    // it from the installed .desktop entry. A hidden window still has a
    // GL context (for smoke runs that only read pixels back).
    Window(const char *app_id, const char *title, int width, int height,
           bool visible = true);
    ~Window();
    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;

    GLFWwindow *handle() const { return win_; }
    bool should_close() const;
    void set_should_close(bool close);
    void set_title(const std::string &title);

    // Poll events and start an ImGui frame at the right UI scale.
    void begin_frame();
    // Render the ImGui frame. Swapping is separate so a caller can read
    // the finished frame back first.
    void render();
    void swap();
    // The frame just rendered, as a PPM. Call between render() and
    // swap(); this is how the tools' scripted runs are checked.
    void save_ppm(const std::string &path) const;

    // Framebuffer pixels per ImGui unit, for sizing render targets.
    float framebuffer_scale() const;
    // The monitor's scale as the desktop reports it (1.5 at 150%).
    float content_scale() const;

private:
    GLFWwindow *win_ = nullptr;
    bool visible_ = true;
    ImGuiStyle base_style_;
    float applied_scale_ = 1.0f;
};

}  // namespace ui
