#include "window.h"

#include "fonts.h"

#include <atomic>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <vector>
#include <stdexcept>

#include <epoxy/gl.h>
#include <GLFW/glfw3.h>

#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

namespace ui {

namespace {
std::atomic<float> g_content_scale{1.0f};
}

Window::Window(const char *app_id, const char *title, int width, int height,
               bool visible)
    : visible_(visible) {
    glfwSetErrorCallback([](int err, const char *desc) {
        std::fprintf(stderr, "glfw: error %d: %s\n", err, desc);
    });
    if (!glfwInit())
        throw std::runtime_error("glfwInit failed");
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
    glfwWindowHint(GLFW_VISIBLE, visible ? GLFW_TRUE : GLFW_FALSE);
    // Wayland compositors ignore window-set icons; the icon comes from
    // the installed .desktop entry matched by app id. The hints exist
    // since GLFW 3.4, so guard for older build machines.
#ifdef GLFW_WAYLAND_APP_ID
    glfwWindowHintString(GLFW_WAYLAND_APP_ID, app_id);
#endif
#ifdef GLFW_X11_CLASS_NAME
    glfwWindowHintString(GLFW_X11_CLASS_NAME, app_id);
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, app_id);
#endif
    win_ = glfwCreateWindow(width, height, title, nullptr, nullptr);
    if (!win_) {
        glfwTerminate();
        throw std::runtime_error("glfwCreateWindow failed");
    }
    glfwSetWindowSizeLimits(win_, 640, 480, GLFW_DONT_CARE, GLFW_DONT_CARE);
    glfwMakeContextCurrent(win_);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::StyleColorsDark();
    load_fonts();
    float sx = 1.0f, sy = 1.0f;
    glfwGetWindowContentScale(win_, &sx, &sy);
    g_content_scale = sx;
    glfwSetWindowContentScaleCallback(
        win_, [](GLFWwindow *, float nsx, float) { g_content_scale = nsx; });
    base_style_ = ImGui::GetStyle();
    ImGui_ImplGlfw_InitForOpenGL(win_, true);
    ImGui_ImplOpenGL3_Init("#version 330");
}

Window::~Window() {
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(win_);
    glfwTerminate();
}

bool Window::should_close() const {
    return glfwWindowShouldClose(win_);
}

void Window::set_should_close(bool close) {
    glfwSetWindowShouldClose(win_, close ? GLFW_TRUE : GLFW_FALSE);
}

void Window::set_title(const std::string &title) {
    glfwSetWindowTitle(win_, title.c_str());
}

void Window::begin_frame() {
    glfwPollEvents();
    // Effective UI scale: content scale over framebuffer scale. On
    // Wayland the framebuffer is already monitor-scaled (ratio 1, nothing
    // to do) and scaling fonts by the content scale too would apply it
    // twice; on X11 the framebuffer is 1:1 and the content scale is
    // applied here. Quantized so integer rounding of the pixel sizes
    // can't jitter it during resizes.
    int lw = 0, lh = 0, pw = 0, ph = 0;
    glfwGetWindowSize(win_, &lw, &lh);
    glfwGetFramebufferSize(win_, &pw, &ph);
    const float fb_ratio = lw > 0 ? static_cast<float>(pw) / lw : 1.0f;
    const float scale =
        std::round(g_content_scale / fb_ratio * 20.0f) / 20.0f;
    ImGuiStyle &style = ImGui::GetStyle();
    if (scale != applied_scale_) {
        // Rescale from the pristine style, not the current one: repeated
        // in-place ScaleAllSizes calls compound rounding.
        const float dpi = style.FontScaleDpi;
        style = base_style_;
        style.ScaleAllSizes(scale);
        style.FontScaleDpi = dpi;
        applied_scale_ = scale;
    }
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    style.FontScaleDpi = scale;
}

void Window::render() {
    ImGui::Render();
    int w = 0, h = 0;
    glfwGetFramebufferSize(win_, &w, &h);
    glViewport(0, 0, w, h);
    glClearColor(0.06f, 0.06f, 0.07f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

void Window::save_ppm(const std::string &path) const {
    int w = 0, h = 0;
    glfwGetFramebufferSize(win_, &w, &h);
    std::vector<unsigned char> rgba(static_cast<size_t>(w) * h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    std::ofstream f(path, std::ios::binary);
    f << "P6\n" << w << " " << h << "\n255\n";
    for (int y = h - 1; y >= 0; y--)  // GL rows run bottom to top
        for (int x = 0; x < w; x++)
            f.write(reinterpret_cast<const char *>(
                        &rgba[(static_cast<size_t>(y) * w + x) * 4]),
                    3);
}

void Window::swap() {
    // A hidden Wayland surface never gets a frame callback, so a swap
    // would block for good, and with it any child being forked (the
    // kernel waits for the GPU queue on the DRM fd the child inherits).
    if (visible_)
        glfwSwapBuffers(win_);
    else {
        glFinish();
        // Nothing paces a hidden window; don't spin a core.
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
}

float Window::framebuffer_scale() const {
    return ImGui::GetIO().DisplayFramebufferScale.x;
}

float Window::content_scale() const {
    return g_content_scale;
}

}  // namespace ui
