#pragma once

#include "imgui.h"

#include <string>

namespace le::gui
{
    /// @brief `text` as a read-only field with no background, so it can be
    /// drag-selected and copied with Ctrl+C. It fills the available width,
    /// and `id` (e.g. "##value") must be unique in the current ID scope.
    inline void selectable_text(const char *id, const std::string &text)
    {
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        // A read-only InputText never writes to its buffer, so the string's
        // own (null-terminated) storage serves without a copy.
        ImGui::InputText(id, const_cast<char *>(text.c_str()), text.size() + 1, ImGuiInputTextFlags_ReadOnly);
        ImGui::PopStyleColor(3);
    }
}
