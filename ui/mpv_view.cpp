#include "mpv_view.h"

#include <utility>

#include <atomic>
#include <cstdio>
#include <stdexcept>

#include <epoxy/gl.h>
#include <GLFW/glfw3.h>

#include <mpv/client.h>
#include <mpv/render_gl.h>

namespace ui {

namespace {

std::atomic<bool> g_redraw{true};

void check(int status, const char *what) {
    if (status < 0)
        throw std::runtime_error(std::string("mpv: ") + what + ": " +
                                 mpv_error_string(status));
}

void *gl_proc(void *, const char *name) {
    return reinterpret_cast<void *>(glfwGetProcAddress(name));
}

}  // namespace

MpvView::MpvView(
    const std::vector<std::pair<std::string, std::string>> &options) {
    mpv_ = mpv_create();
    if (!mpv_)
        throw std::runtime_error("mpv_create failed");
    try {
        check(mpv_set_option_string(mpv_, "vo", "libmpv"), "vo");
        check(mpv_set_option_string(mpv_, "keep-open", "yes"), "keep-open");
        for (const auto &[name, value] : options)
            check(mpv_set_option_string(mpv_, name.c_str(), value.c_str()),
                  name.c_str());
        mpv_request_log_messages(mpv_, "warn");
        check(mpv_initialize(mpv_), "initialize");

        mpv_opengl_init_params gl_init{gl_proc, nullptr};
        mpv_render_param params[] = {
            {MPV_RENDER_PARAM_API_TYPE,
             const_cast<char *>(MPV_RENDER_API_TYPE_OPENGL)},
            {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl_init},
            {MPV_RENDER_PARAM_INVALID, nullptr},
        };
        check(mpv_render_context_create(&render_, mpv_, params),
              "render context");
    } catch (...) {
        mpv_terminate_destroy(mpv_);
        throw;
    }
    mpv_render_context_set_update_callback(
        render_,
        [](void *) {
            g_redraw = true;
            glfwPostEmptyEvent();
        },
        nullptr);
}

MpvView::~MpvView() {
    mpv_render_context_free(render_);
    mpv_terminate_destroy(mpv_);
    if (fbo_)
        glDeleteFramebuffers(1, &fbo_);
    if (tex_)
        glDeleteTextures(1, &tex_);
}

ImTextureID MpvView::texture(int width, int height) {
    // A zero-size attachment makes the framebuffer incomplete.
    width = width < 1 ? 1 : width;
    height = height < 1 ? 1 : height;
    bool resized = false;
    if (width != w_ || height != h_ || !fbo_) {
        if (fbo_)
            glDeleteFramebuffers(1, &fbo_);
        if (tex_)
            glDeleteTextures(1, &tex_);
        w_ = width;
        h_ = height;
        glGenTextures(1, &tex_);
        glBindTexture(GL_TEXTURE_2D, tex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w_, h_, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        // Without clamping, linear filtering at the bottom edge blends
        // in the top row of the picture.
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &fbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, tex_, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) !=
            GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("video framebuffer incomplete");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        resized = true;
    }
    if (g_redraw.exchange(false) || resized) {
        mpv_opengl_fbo fbo{static_cast<int>(fbo_), w_, h_, 0};
        // No flip: mpv's GL orientation puts the image's top row at V=0,
        // where ImGui::Image's default UVs sample the top of the quad.
        int flip_y = 0;
        mpv_render_param params[] = {
            {MPV_RENDER_PARAM_OPENGL_FBO, &fbo},
            {MPV_RENDER_PARAM_FLIP_Y, &flip_y},
            {MPV_RENDER_PARAM_INVALID, nullptr},
        };
        mpv_render_context_render(render_, params);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    return static_cast<ImTextureID>(tex_);
}

bool MpvView::pump_events() {
    for (;;) {
        mpv_event *ev = mpv_wait_event(mpv_, 0);
        if (ev->event_id == MPV_EVENT_NONE)
            return true;
        if (ev->event_id == MPV_EVENT_LOG_MESSAGE) {
            auto *m = static_cast<mpv_event_log_message *>(ev->data);
            std::fprintf(stderr, "mpv: [%s] %s", m->prefix, m->text);
        } else if (ev->event_id == MPV_EVENT_END_FILE) {
            auto *end = static_cast<mpv_event_end_file *>(ev->data);
            if (end->reason == MPV_END_FILE_REASON_ERROR)
                error_ = mpv_error_string(end->error);
        } else if (ev->event_id == MPV_EVENT_SHUTDOWN) {
            return false;
        }
    }
}

std::string MpvView::take_error() {
    return std::exchange(error_, std::string());
}

void MpvView::command(std::vector<std::string> args) {
    std::vector<const char *> argv;
    for (const std::string &a : args)
        argv.push_back(a.c_str());
    argv.push_back(nullptr);
    mpv_command_async(mpv_, 0, argv.data());
}

void MpvView::set(const char *name, const std::string &value) {
    mpv_set_property_string(mpv_, name, value.c_str());
}

void MpvView::set_flag(const char *name, bool value) {
    int flag = value;
    mpv_set_property(mpv_, name, MPV_FORMAT_FLAG, &flag);
}

double MpvView::get_double(const char *name, double fallback) const {
    double v = fallback;
    mpv_get_property(mpv_, name, MPV_FORMAT_DOUBLE, &v);
    return v;
}

bool MpvView::get_flag(const char *name) const {
    int v = 0;
    mpv_get_property(mpv_, name, MPV_FORMAT_FLAG, &v);
    return v != 0;
}

}  // namespace ui
