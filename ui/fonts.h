// The UI fonts: the desktop's own sans and monospace, found through
// fontconfig. ImGui's built-in font is a 13 px pixel font, which turns
// fuzzy at any scale that is not a whole number (1.25, 1.5, ...).

#pragma once

#include <imgui.h>

namespace ui {

// Call once, after ImGui::CreateContext(). Makes the desktop's sans font
// the default. Where fontconfig finds nothing usable the built-in font
// stays, and mono_font() returns it.
void load_fonts();

// For text that lines up in columns. Push with ImGui::PushFont(f, 0).
ImFont *mono_font();

}  // namespace ui
