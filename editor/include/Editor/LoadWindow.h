#pragma once
#include "Engine/Core/LoadMonitor.h"

#include <imgui.h>

#include <optional>
#include <string>
#include <vector>

namespace Engine {

// "Load": what Ungine spends its time on. A curve of the last seconds (processor, graphics card, whole frame), all steps
// of every thread and every pass on the graphics card with their times, memory, and the frames that took clearly longer
// than usual. A click on the curve or on one of those frames shows that single frame with its course in time.
class LoadWindow {
public:
    struct Options {
        bool                  canLeave = false; // windows may leave the main window
        std::filesystem::path folder;           // where the tables go (empty: no button)
    };
    /// Draws the window; `open` as for ImGui::Begin. Returns a text for the status bar when something is to be said.
    std::string Draw(LoadMonitor& monitor, bool* open, const Options& options);

    [[nodiscard]] bool Paused() const { return m_Paused; }
    void               Pause(bool paused) { m_Paused = paused; }
    /// A window of the system of its own, on another monitor if there is one. Until the user docks it again.
    void               LeaveMainWindow() { m_Leave = true; }
    /// Shows one frame: of the curve (by its number) or of the remembered stutters.
    void                     Select(const LoadFrame& frame) { m_Selected = frame, m_Changed = true; }
    void                     SelectNone() { m_Selected.reset(), m_Changed = true; }
    [[nodiscard]] const LoadFrame* Selected() const { return m_Selected ? &*m_Selected : nullptr; }

private:
    void Refresh(const LoadMonitor& monitor);
    void Tiles(const LoadMonitor& monitor) const;
    void Curve(const LoadMonitor& monitor);
    void Threads();
    void Hitches(LoadMonitor& monitor);
    void Course(const LoadFrame& frame) const;

    bool                     m_Paused = false, m_Leave = false, m_Own = false, m_Changed = true;
    int                      m_Seconds = 5; // shown on the curve and averaged in the tables
    std::string              m_Thread  = "Main";
    std::optional<LoadFrame> m_Selected;

    // Made new a few times a second: numbers that change with every frame cannot be read.
    struct ThreadRow {
        std::string name;
        float       average = 0.0f, highest = 0.0f;
    };
    double                      m_Refreshed = -1.0;
    std::size_t                 m_Count     = 0; // frames in m_Seconds
    float                       m_Frame = 0.0f, m_FrameHighest = 0.0f, m_Cpu = 0.0f, m_Gpu = -1.0f;
    std::vector<ThreadRow>      m_Threads;
    std::vector<LoadSummaryRow> m_Steps, m_Passes;
};

} // namespace Engine
