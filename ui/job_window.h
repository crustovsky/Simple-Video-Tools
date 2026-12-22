// The window for a background::Job: its label, a progress bar, Cancel.

#pragma once

#include <imgui.h>

#include "job.h"

namespace ui {

// A centred modal for a running job. Call every frame while it runs.
inline void draw_job(const char *title, background::Job &job) {
    ImGui::OpenPopup(title);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(title, nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize |
                                    ImGuiWindowFlags_NoMove))
        return;
    const int of = job.total();
    ImGui::TextUnformatted(job.label().c_str());
    ImGui::ProgressBar(of > 0 ? static_cast<float>(job.done()) / of : 0.0f,
                       ImVec2(ImGui::GetFontSize() * 22, 0));
    ImGui::BeginDisabled(job.cancel);
    if (ImGui::Button("Cancel"))
        job.cancel = true;
    ImGui::EndDisabled();
    ImGui::EndPopup();
}

}  // namespace ui
