#pragma once

#include <imgui.h>
#include <imgui_internal.h>

namespace bazhen {

// 固定于项目使用的ImGui 1.91.9b：不把“输入框已激活”当成持续30fps的理由。
inline bool imgui_needs_followup_frames(bool foreground) {
    const ImGuiContext& context = *ImGui::GetCurrentContext();
    const auto& io = ImGui::GetIO();
    bool held_input = false;
    if (foreground) {
        for (const bool down : io.MouseDown) held_input |= down;
        for (const auto& key : io.KeysData) held_input |= key.Down;
    }
    const bool modal = ImGui::GetTopMostPopupModal() != nullptr;
    const bool fading = modal ? context.DimBgRatio < 1.0F : context.DimBgRatio > 0.0F;
    return held_input || context.InputEventsQueue.Size > 0 || fading ||
           context.NavHighlightActivatedTimer > 0.0F ||
           context.NavWindowingTargetAnim != nullptr;
}

}  // namespace bazhen
