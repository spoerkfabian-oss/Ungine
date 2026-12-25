#pragma once
#include <imgui.h>

namespace Engine {

// End of a small asset window: undo / redo buttons, the undo step of finished edits and the
// shortcuts of the focused window. Returns whether it has the keyboard focus.
template <class Document, class Save>
bool FinishAssetWindow(Document& document, const Save& save)
{
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (ImGui::IsAnyItemActive())
        return focused;
    document.Commit();
    const ImGuiIO& io = ImGui::GetIO();
    if (focused && io.KeyCtrl && !io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false))
            (void)(io.KeyShift ? document.Redo() : document.Undo());
        if (ImGui::IsKeyPressed(ImGuiKey_Y, false))
            (void)document.Redo();
        if (ImGui::IsKeyPressed(ImGuiKey_S, false) && document.Dirty())
            (void)save();
    }
    return focused;
}

template <class Document>
void UndoRedoButtons(Document& document)
{
    ImGui::BeginDisabled(!document.CanUndo());
    if (ImGui::Button("Undo"))
        (void)document.Undo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!document.CanRedo());
    if (ImGui::Button("Redo"))
        (void)document.Redo();
    ImGui::EndDisabled();
}

} // namespace Engine
