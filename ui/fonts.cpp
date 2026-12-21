#include "fonts.h"

#include <cstdio>
#include <string>

#include <fontconfig/fontconfig.h>

namespace ui {

namespace {

ImFont *g_mono = nullptr;

struct Match {
    std::string file;
    int index = 0;
};

// The file fontconfig resolves `family` to, when ImGui's loader can read
// it: TrueType or OpenType outlines, not a bitmap font.
Match match(const char *family) {
    Match found;
    FcPattern *want = FcPatternCreate();
    if (!want)
        return found;
    FcPatternAddString(want, FC_FAMILY,
                       reinterpret_cast<const FcChar8 *>(family));
    FcPatternAddBool(want, FC_SCALABLE, FcTrue);
    FcConfigSubstitute(nullptr, want, FcMatchPattern);
    FcDefaultSubstitute(want);
    FcResult result = FcResultNoMatch;
    FcPattern *got = FcFontMatch(nullptr, want, &result);
    FcPatternDestroy(want);
    if (!got)
        return found;
    FcChar8 *file = nullptr;
    FcChar8 *format = nullptr;
    FcBool scalable = FcFalse;
    int index = 0;
    FcPatternGetBool(got, FC_SCALABLE, 0, &scalable);
    FcPatternGetString(got, FC_FONTFORMAT, 0, &format);
    FcPatternGetInteger(got, FC_INDEX, 0, &index);
    const std::string fmt = format ? reinterpret_cast<const char *>(format) : "";
    // The low 16 bits are the face within a collection; the high bits
    // name a variable font's instance, which the loader cannot select.
    if (scalable && (fmt == "TrueType" || fmt == "CFF") &&
        FcPatternGetString(got, FC_FILE, 0, &file) == FcResultMatch && file) {
        found.file = reinterpret_cast<const char *>(file);
        found.index = index & 0xFFFF;
    }
    FcPatternDestroy(got);
    return found;
}

ImFont *add(const Match &m, float size) {
    if (m.file.empty() || m.index > 127)
        return nullptr;
    ImFontConfig cfg;
    cfg.FontNo = static_cast<ImS8>(m.index);
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(m.file.c_str(), size, &cfg);
}

}  // namespace

void load_fonts() {
    ImGuiIO &io = ImGui::GetIO();
    ImFont *sans = nullptr;
    if (FcInit()) {
        // The default font is the first one added.
        sans = add(match("sans-serif"), 15.0f);
        if (sans)
            g_mono = add(match("monospace"), 14.0f);
    }
    if (!sans) {
        std::fprintf(stderr, "ui: no usable system font, using the built-in one\n");
        sans = io.Fonts->AddFontDefault();
    }
    if (!g_mono)
        g_mono = sans;
    io.FontDefault = sans;
}

ImFont *mono_font() {
    return g_mono;
}

}  // namespace ui
