#include "Editor/LoadWindow.h"
#include "Editor/UiTheme.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Platform.h"

#include <imgui_internal.h> // docked or not

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <utility>

namespace Engine {

namespace {

// The curve's area stays dark in every theme. The pair keeps its distance for color-blind eyes, too.
const auto ProcessorColor = [] { return Ui::Rgb(0x33, 0x8c, 0xed); };
const auto GraphicsColor  = [] { return Ui::Rgb(0xe7, 0x66, 0x24); };
const auto FrameColor     = [](int alpha) { return Ui::Rgb(0xb8, 0xb8, 0xb8, alpha); };
const auto GroundColor    = [] { return Ui::Rgb(0x19, 0x19, 0x19); };
const auto WaitColor      = [] { return Ui::Rgb(0x47, 0x47, 0x47); };
const auto InkColor       = [] { return Ui::Rgb(0xef, 0xef, 0xef); };
const auto SoftInkColor   = [] { return Ui::Rgb(0x9c, 0x9c, 0x9c); };

std::string Megabytes(std::uint64_t bytes) { return std::format("{:.0f} MB", static_cast<double>(bytes) / 1048576.0); }

void Tile(const char* label, const std::string& value, const char* tooltip)
{
    ImGui::TableNextColumn();
    ImGui::BeginGroup();
    ImGui::TextDisabled("%s", label);
    ImGui::PushFont(Ui::BoldFont(), ImGui::GetStyle().FontSizeBase * 1.35f);
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopFont();
    ImGui::EndGroup();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tooltip);
}

// The share of a whole behind a number that starts at the cursor.
void ShareBar(float part, ImU32 color)
{
    const ImVec2 at    = ImGui::GetCursorScreenPos();
    const float  text = Ui::Px(52.0f), room = ImGui::GetContentRegionAvail().x - text, height = ImGui::GetTextLineHeight();
    const float  length = room * std::clamp(part, 0.0f, 1.0f);
    if (room > Ui::Px(8.0f) && length >= 0.5f)
        ImGui::GetWindowDrawList()->AddRectFilled({at.x + text, at.y + 0.25f * height}, {at.x + text + std::max(length, 1.0f), at.y + 0.75f * height}, color,
                                                  Ui::Px(2.0f), ImDrawFlags_RoundCornersRight);
}

// Steps or passes as a tree with a bar for the share of `whole`.
void RowsTable(const char* id, const std::vector<LoadSummaryRow>& rows, float whole, bool single, ImU32 color)
{
    constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp;
    if (rows.empty()) {
        ImGui::TextDisabled("Nothing measured");
        return;
    }
    if (!ImGui::BeginTable(id, single ? 3 : 4, kFlags))
        return;
    ImGui::TableSetupColumn("Step", ImGuiTableColumnFlags_WidthStretch, 2.4f);
    ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthStretch, 1.6f);
    if (!single)
        ImGui::TableSetupColumn("Highest", ImGuiTableColumnFlags_WidthStretch, 0.8f);
    ImGui::TableSetupColumn("Times", ImGuiTableColumnFlags_WidthStretch, 0.6f);
    ImGui::TableHeadersRow();
    for (const LoadSummaryRow& row : rows) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const float indent = Ui::Px(12.0f) * static_cast<float>(row.depth);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
        if (row.wait)
            ImGui::TextDisabled("%s (waiting)", row.name);
        else
            ImGui::TextUnformatted(row.name);
        ImGui::TableNextColumn();
        ShareBar(whole > 0.0f ? row.average / whole : 0.0f, row.wait ? WaitColor() : color);
        ImGui::Text("%.3f", static_cast<double>(row.average));
        if (!single) {
            ImGui::TableNextColumn();
            ImGui::Text("%.3f", static_cast<double>(row.highest));
        }
        ImGui::TableNextColumn();
        ImGui::Text("%.*f", single || row.calls >= 9.95f ? 0 : 1, static_cast<double>(row.calls));
    }
    ImGui::EndTable();
}

void Legend(ImDrawList& list, ImVec2& at, ImU32 color, const std::string& text)
{
    const float height = ImGui::GetTextLineHeight();
    list.AddRectFilled({at.x, at.y + 0.5f * height - Ui::Px(1.5f)}, {at.x + Ui::Px(14.0f), at.y + 0.5f * height + Ui::Px(1.5f)}, color);
    at.x += Ui::Px(19.0f);
    list.AddText(at, InkColor(), text.c_str());
    at.x += ImGui::CalcTextSize(text.c_str()).x + Ui::Px(18.0f);
}

} // namespace

void LoadWindow::Refresh(const LoadMonitor& monitor)
{
    const double now = ImGui::GetTime();
    if (!m_Changed && now - m_Refreshed < 0.25 && now >= m_Refreshed)
        return;
    m_Refreshed = now;
    m_Changed   = false;
    const auto& frames = monitor.Frames();
    m_Count            = 0;
    for (std::size_t i = frames.size(); i-- > 0 && frames.back().seconds - frames[i].seconds <= static_cast<double>(m_Seconds);)
        ++m_Count;
    m_Frame = m_FrameHighest = m_Cpu = 0.0f;
    m_Gpu                            = -1.0f;
    m_Threads.clear();
    float       gpu       = 0.0f;
    std::size_t gpuFrames = 0;
    const auto  add       = [&](const LoadFrame& f) {
        m_Frame += f.frameMs;
        m_FrameHighest = std::max(m_FrameHighest, f.frameMs);
        m_Cpu += f.cpuMs;
        if (f.gpuMs >= 0.0f) {
            gpu += f.gpuMs;
            ++gpuFrames;
        }
        for (const LoadThread& t : f.threads) {
            auto row = std::ranges::find(m_Threads, t.name, &ThreadRow::name);
            if (row == m_Threads.end())
                row = m_Threads.insert(m_Threads.end(), ThreadRow{.name = t.name});
            row->average += t.busyMs;
            row->highest = std::max(row->highest, t.busyMs);
        }
    };
    if (m_Selected)
        add(*m_Selected);
    else
        for (std::size_t i = frames.size() - m_Count; i < frames.size(); ++i)
            add(frames[i]);
    const float count = m_Selected ? 1.0f : std::max(static_cast<float>(m_Count), 1.0f);
    m_Frame /= count;
    m_Cpu /= count;
    if (gpuFrames > 0)
        m_Gpu = gpu / static_cast<float>(gpuFrames);
    for (ThreadRow& row : m_Threads)
        row.average /= count;
    if (!m_Threads.empty() && std::ranges::find(m_Threads, m_Thread, &ThreadRow::name) == m_Threads.end())
        m_Thread = m_Threads.front().name;
    m_Steps  = m_Selected ? LoadMonitor::SummarizeThread(*m_Selected, m_Thread) : monitor.SummarizeThread(m_Thread, m_Count);
    m_Passes = m_Selected ? LoadMonitor::SummarizePasses(*m_Selected) : monitor.SummarizePasses(m_Count);
}

void LoadWindow::Tiles(const LoadMonitor& monitor) const
{
    const LoadFrame* last = m_Selected ? &*m_Selected : monitor.Frames().empty() ? nullptr : &monitor.Frames().back();
    if (!last || !ImGui::BeginTable("tiles", 6, ImGuiTableFlags_SizingStretchSame))
        return;
    if (m_Selected)
        Tile("This frame", std::format("{:.1f} ms", m_Frame), "From the end of the frame before to the end of this one");
    else
        Tile("Frame rate", std::format("{:.0f} FPS", m_Frame > 0.0f ? 1000.0f / m_Frame : 0.0f),
             std::format("{:.1f} ms per frame on average, {:.1f} ms the longest", m_Frame, m_FrameHighest).c_str());
    Tile("Processor", std::format("{:.1f} ms", m_Cpu), "Work of the main thread per frame, without waiting for the graphics card and the screen");
    Tile("Graphics card", m_Gpu < 0.0f ? std::string("-") : std::format("{:.1f} ms", m_Gpu), "Work of the graphics card per frame");
    Tile("All cores", std::format("{:.0f} %", last->cpuPercent), "What Ungine uses of the whole processor, with all its threads");
    Tile("Memory", Megabytes(last->memory), "Main memory that Ungine uses");
    Tile("Graphics memory", Megabytes(last->videoMemory), "Reserved by Ungine for pictures, models and buffers");
    ImGui::EndTable();
}

void LoadWindow::Curve(const LoadMonitor& monitor)
{
    const Ui::DarkArea dark;
    const auto&        frames = monitor.Frames();
    const ImVec2       size(std::max(ImGui::GetContentRegionAvail().x, 50.0f), Ui::Px(150.0f)), at = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("curve", size);
    const bool  hovered = ImGui::IsItemHovered(), clicked = ImGui::IsItemClicked();
    ImDrawList& list    = *ImGui::GetWindowDrawList();
    list.AddRectFilled(at, {at.x + size.x, at.y + size.y}, GroundColor(), Ui::Px(4.0f));
    const float  pad = Ui::Px(8.0f), axis = Ui::Px(34.0f), head = ImGui::GetTextLineHeight() + 1.5f * pad;
    const ImVec2 min(at.x + axis, at.y + head), max(at.x + size.x - pad, at.y + size.y - pad);
    if (frames.empty() || max.x <= min.x)
        return;
    const std::size_t first = frames.size() - std::min(std::max<std::size_t>(m_Count, 1), frames.size());
    const double      end   = frames.back().seconds, span = static_cast<double>(m_Seconds);
    const auto        x     = [&](double seconds) { return max.x - static_cast<float>((end - seconds) / span) * (max.x - min.x); };

    // The scale: round steps, always with the line of 60 FPS. One very long frame does not press everything flat.
    std::vector<float> lengths;
    for (std::size_t i = first; i < frames.size(); ++i)
        lengths.push_back(frames[i].frameMs);
    const auto high = lengths.begin() + static_cast<std::ptrdiff_t>((lengths.size() - 1) * 98 / 100);
    std::ranges::nth_element(lengths, high);
    const float top  = std::clamp(*high * 1.4f, 20.0f, 1000.0f);
    const float step = top <= 25.0f ? 5.0f : top <= 50.0f ? 10.0f : top <= 125.0f ? 25.0f : top <= 250.0f ? 50.0f : 200.0f;
    const auto  y    = [&](float ms) { return max.y - std::min(ms / top, 1.0f) * (max.y - min.y); };
    for (float ms = 0.0f; ms <= top; ms += step) {
        list.AddLine({min.x, y(ms)}, {max.x, y(ms)}, ms == 0.0f ? Ui::Rgb(0x47, 0x47, 0x47) : Ui::Rgb(0x30, 0x30, 0x30));
        const std::string text = std::format("{:.0f}", ms);
        list.AddText({min.x - Ui::Px(6.0f) - ImGui::CalcTextSize(text.c_str()).x, y(ms) - 0.5f * ImGui::GetTextLineHeight()}, SoftInkColor(), text.c_str());
    }
    constexpr float kSixty = 1000.0f / 60.0f;
    for (float px = min.x; px < max.x; px += Ui::Px(10.0f))
        list.AddLine({px, y(kSixty)}, {std::min(px + Ui::Px(6.0f), max.x), y(kSixty)}, SoftInkColor(), Ui::Px(1.5f));

    // One point per column of pixels at most: the highest value in it, so that no stutter gets lost.
    list.PushClipRect({min.x, min.y - Ui::Px(2.0f)}, {max.x, max.y + 1.0f}, true);
    const auto line = [&](auto value, ImU32 color, float width) {
        list.PathClear();
        float column = -1.0f, highest = -1.0f;
        const auto put = [&] {
            if (highest >= 0.0f)
                list.PathLineTo({column, y(highest)});
        };
        for (std::size_t i = first; i < frames.size(); ++i) {
            const float px = std::floor(x(frames[i].seconds)), v = value(frames[i]);
            if (v < 0.0f)
                continue;
            if (px != column) {
                put();
                column = px, highest = v;
            } else {
                highest = std::max(highest, v);
            }
        }
        put();
        list.PathStroke(color, width);
    };
    line([](const LoadFrame& f) { return f.frameMs; }, FrameColor(150), Ui::Px(1.5f));
    line([](const LoadFrame& f) { return f.gpuMs; }, GraphicsColor(), Ui::Px(2.0f));
    line([](const LoadFrame& f) { return f.cpuMs; }, ProcessorColor(), Ui::Px(2.0f));
    for (const LoadHitch& h : monitor.Hitches())
        if (h.frame.seconds >= frames[first].seconds) {
            const float px = x(h.frame.seconds), s = Ui::Px(4.0f);
            list.AddTriangleFilled({px - s, min.y}, {px + s, min.y}, {px, min.y + 1.6f * s}, InkColor());
        }
    if (m_Selected && m_Selected->seconds >= frames[first].seconds && m_Selected->seconds <= end)
        list.AddLine({x(m_Selected->seconds), min.y}, {x(m_Selected->seconds), max.y}, InkColor(), Ui::Px(1.5f));
    list.PopClipRect();

    ImVec2 text(min.x, at.y + 0.5f * pad);
    Legend(list, text, ProcessorColor(), "Processor");
    Legend(list, text, GraphicsColor(), "Graphics card");
    Legend(list, text, FrameColor(200), "Whole frame");
    const char* sixty = "- -  60 FPS: 16.7 ms";
    if (text.x + ImGui::CalcTextSize(sixty).x < max.x)
        list.AddText(text, SoftInkColor(), sixty);

    if (!hovered || ImGui::GetIO().MousePos.x < min.x)
        return;
    std::size_t nearest = first;
    for (std::size_t i = first; i < frames.size(); ++i)
        if (std::abs(x(frames[i].seconds) - ImGui::GetIO().MousePos.x) < std::abs(x(frames[nearest].seconds) - ImGui::GetIO().MousePos.x))
            nearest = i;
    const LoadFrame& frame = frames[nearest];
    list.AddLine({x(frame.seconds), min.y}, {x(frame.seconds), max.y}, SoftInkColor());
    ImGui::SetTooltip("%.1f s ago\nProcessor  %.2f ms\nGraphics card  %s\nWhole frame  %.2f ms\n\nClick: show this frame", end - frame.seconds,
                      static_cast<double>(frame.cpuMs), frame.gpuMs < 0.0f ? "-" : std::format("{:.2f} ms", frame.gpuMs).c_str(),
                      static_cast<double>(frame.frameMs));
    if (clicked)
        Select(frame);
}

void LoadWindow::Threads()
{
    if (!ImGui::BeginTable("threads", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
        return;
    ImGui::TableSetupColumn("Thread", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Busy, ms per frame", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Highest", ImGuiTableColumnFlags_WidthStretch, 0.8f);
    ImGui::TableHeadersRow();
    for (const ThreadRow& row : m_Threads) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::Selectable(row.name.c_str(), row.name == m_Thread, ImGuiSelectableFlags_SpanAllColumns)) {
            m_Thread  = row.name;
            m_Changed = true;
        }
        ImGui::TableNextColumn();
        ShareBar(m_Frame > 0.0f ? row.average / m_Frame : 0.0f, ProcessorColor());
        ImGui::Text("%.3f", static_cast<double>(row.average));
        ImGui::TableNextColumn();
        ImGui::Text("%.3f", static_cast<double>(row.highest));
    }
    ImGui::EndTable();
}

void LoadWindow::Hitches(LoadMonitor& monitor)
{
    const auto& hitches = monitor.Hitches();
    if (hitches.empty()) {
        ImGui::TextDisabled("None yet. A frame that takes clearly longer than the ones before it is kept here.");
        return;
    }
    if (ImGui::SmallButton("Clear the list")) {
        monitor.ClearHitches();
        return;
    }
    if (!ImGui::BeginTable("hitches", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY, ImVec2(0.0f, Ui::Px(150.0f))))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("When", ImGuiTableColumnFlags_WidthStretch, 0.9f);
    ImGui::TableSetupColumn("Took", ImGuiTableColumnFlags_WidthStretch, 0.8f);
    ImGui::TableSetupColumn("Usual", ImGuiTableColumnFlags_WidthStretch, 0.8f);
    ImGui::TableSetupColumn("What took so long", ImGuiTableColumnFlags_WidthStretch, 4.0f);
    ImGui::TableHeadersRow();
    const double now = monitor.Frames().empty() ? 0.0 : monitor.Frames().back().seconds;
    for (std::size_t i = hitches.size(); i-- > 0;) { // newest first
        const LoadHitch& h = hitches[i];
        ImGui::PushID(static_cast<int>(h.frame.number));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::Selectable(std::format("{:.0f} s ago", now - h.frame.seconds).c_str(), m_Selected && m_Selected->number == h.frame.number,
                              ImGuiSelectableFlags_SpanAllColumns))
            Select(h.frame);
        ImGui::TableNextColumn();
        ImGui::Text("%.1f ms", static_cast<double>(h.frame.frameMs));
        ImGui::TableNextColumn();
        ImGui::Text("%.1f ms", static_cast<double>(h.usualMs));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(h.cause.c_str());
        ImGui::PopID();
    }
    ImGui::EndTable();
}

// Every thread as a band, the steps inside a step one row lower.
void LoadWindow::Course(const LoadFrame& frame) const
{
    const Ui::DarkArea dark;
    const float        row = ImGui::GetTextLineHeight() + Ui::Px(4.0f), names = Ui::Px(110.0f), gap = Ui::Px(8.0f);
    const float        width = ImGui::GetContentRegionAvail().x;
    struct Bar {
        const char*   name;
        float         start, ms;
        std::uint16_t depth;
        bool          wait;
    };
    const auto band = [&](const std::string& name, const std::vector<Bar>& bars, bool graphics) {
        std::uint16_t deepest = 0;
        for (const Bar& b : bars)
            deepest = std::max(deepest, b.depth);
        const float  height = row * static_cast<float>(deepest + 1);
        const ImVec2 at     = ImGui::GetCursorScreenPos();
        ImGui::PushID(name.c_str());
        ImGui::InvisibleButton("band", {std::max(width, 1.0f), height + gap});
        ImGui::PopID();
        const bool  hovered = ImGui::IsItemHovered();
        ImDrawList& list    = *ImGui::GetWindowDrawList();
        list.AddRectFilled(at, {at.x + width, at.y + height + gap}, GroundColor());
        list.AddText({at.x + Ui::Px(6.0f), at.y + 0.5f * gap + Ui::Px(2.0f)}, SoftInkColor(), name.c_str());
        const float left = at.x + names, scale = (width - names - Ui::Px(6.0f)) / std::max(frame.frameMs, 0.001f);
        if (scale <= 0.0f)
            return;
        list.PushClipRect({left, at.y}, {at.x + width, at.y + height + gap}, true);
        for (const Bar& b : bars) {
            const ImVec2 min(left + b.start * scale, at.y + 0.5f * gap + row * static_cast<float>(b.depth));
            const ImVec2 max(std::max(min.x + b.ms * scale - 1.0f, min.x + 1.0f), min.y + row - 1.0f);
            // One hue, darker the deeper.
            const int   shade = std::min<int>(b.depth, 3);
            const ImU32 color = b.wait ? WaitColor()
                                : graphics ? std::array{Ui::Rgb(0xe7, 0x66, 0x24), Ui::Rgb(0xc4, 0x54, 0x1a), Ui::Rgb(0xa2, 0x43, 0x12), Ui::Rgb(0x86, 0x36, 0x0c)}[static_cast<std::size_t>(shade)]
                                           : std::array{Ui::Rgb(0x25, 0x7d, 0xe0), Ui::Rgb(0x23, 0x70, 0xcd), Ui::Rgb(0x1b, 0x64, 0xbe), Ui::Rgb(0x17, 0x57, 0xac)}[static_cast<std::size_t>(shade)];
            list.AddRectFilled(min, max, color, Ui::Px(2.0f));
            if (ImGui::CalcTextSize(b.name).x + Ui::Px(8.0f) < max.x - min.x)
                list.AddText({min.x + Ui::Px(4.0f), min.y + Ui::Px(1.5f)}, Ui::Rgb(255, 255, 255), b.name);
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            if (hovered && mouse.x >= min.x && mouse.x < std::max(max.x, min.x + Ui::Px(3.0f)) && mouse.y >= min.y && mouse.y < max.y)
                ImGui::SetTooltip("%s%s\n%.3f ms%s", b.name, b.wait ? " (waiting)" : "", static_cast<double>(b.ms),
                                  graphics ? "" : std::format(", {:.3f} ms after the frame began", b.start).c_str());
        }
        list.PopClipRect();
    };
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 1.0f));
    for (const LoadThread& t : frame.threads) {
        std::vector<Bar> bars;
        for (const LoadStep& s : t.steps)
            bars.push_back({s.name, s.start, s.ms, s.depth, s.wait});
        if (!bars.empty())
            band(t.name, bars, false);
    }
    // Only lengths are known of the passes: one after the other.
    std::vector<Bar>   bars;
    std::vector<float> next{0.0f};
    for (const LoadPass& p : frame.passes) {
        next.resize(std::min<std::size_t>(next.size(), std::size_t{p.depth} + 1));
        const float start = next.back();
        bars.push_back({p.name, start, p.ms, p.depth, false});
        next.back() += p.ms;
        next.push_back(start);
    }
    if (!bars.empty())
        band("Graphics card", bars, true);
    ImGui::PopStyleVar();
}

std::string LoadWindow::Draw(LoadMonitor& monitor, bool* open, const Options& options)
{
    std::string said;
    if (m_Leave && options.canLeave) { // the next monitor, or beside the middle of this one
        const ImGuiViewport* main   = ImGui::GetMainViewport();
        const ImVec2         middle = main->GetCenter();
        ImVec2               size = Ui::WindowSize(900.0f, 680.0f), place(middle.x - 0.5f * size.x, middle.y - 0.5f * size.y);
        for (const ImGuiPlatformMonitor& m : ImGui::GetPlatformIO().Monitors)
            if (middle.x < m.MainPos.x || middle.y < m.MainPos.y || middle.x >= m.MainPos.x + m.MainSize.x || middle.y >= m.MainPos.y + m.MainSize.y) {
                size  = {std::min(size.x, m.WorkSize.x), std::min(size.y, m.WorkSize.y)};
                place = {m.WorkPos.x + 0.5f * (m.WorkSize.x - size.x), m.WorkPos.y + 0.5f * (m.WorkSize.y - size.y)};
                break;
            }
        ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
        ImGui::SetNextWindowPos(place, ImGuiCond_Always);
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
        ImGui::SetNextWindowFocus();
        m_Own = true;
    } else {
        Ui::PlaceWindow(Ui::WindowSize(900.0f, 620.0f));
    }
    const bool leaving = std::exchange(m_Leave, false);
    if (m_Own) { // stays a window of its own over the main one, too
        ImGuiWindowClass own;
        own.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
        ImGui::SetNextWindowClass(&own);
    }
    monitor.SetRecording(!m_Paused);
    const bool visible = ImGui::Begin("Load", open);
    if (m_Own && !leaving && ImGui::IsWindowDocked())
        m_Own = false;
    if (!visible) {
        ImGui::End();
        return said;
    }

    if (ImGui::Button(m_Paused ? UNGINE_ICON_TEXT(Ui::Icon::Play, "Continue").c_str() : UNGINE_ICON_TEXT(Ui::Icon::Pause, "Pause").c_str())) {
        m_Paused = !m_Paused;
        if (!m_Paused)
            SelectNone();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Ui::Px(110.0f));
    if (ImGui::BeginCombo("##seconds", std::format("Last {} s", m_Seconds).c_str())) {
        for (const int seconds : {2, 5, 10, 20})
            if (ImGui::Selectable(std::format("Last {} s", seconds).c_str(), seconds == m_Seconds)) {
                m_Seconds = seconds;
                m_Changed = true;
            }
        ImGui::EndCombo();
    }
    if (!options.folder.empty()) {
        ImGui::SameLine();
        ImGui::BeginDisabled(monitor.Frames().empty());
        if (ImGui::Button(UNGINE_ICON_TEXT(Ui::Icon::Save, "Save as table").c_str())) {
            const std::time_t     now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
            std::tm               local{};
#ifdef _WIN32
            localtime_s(&local, &now);
#else
            localtime_r(&now, &local);
#endif
            char name[64];
            std::strftime(name, sizeof(name), "Load %Y-%m-%d %H-%M-%S.csv", &local);
            const std::filesystem::path file = options.folder / name;
            std::string                 error;
            std::error_code             ec;
            std::filesystem::create_directories(options.folder, ec);
            said = monitor.SaveCsv(file, &error) ? "Saved " + PathToUtf8(file) : "Could not save the table: " + error;
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("All values of the last %.0f s, one line per frame (CSV: opens in a spreadsheet)\n%s",
                              monitor.Frames().empty() ? 0.0 : monitor.Frames().back().seconds - monitor.Frames().front().seconds,
                              PathToUtf8(options.folder).c_str());
    }
    if (const ImGuiWindow* self = ImGui::GetCurrentWindow(); self->Viewport == ImGui::GetMainViewport()) {
        ImGui::SameLine();
        ImGui::BeginDisabled(!options.canLeave);
        if (ImGui::Button("Own window"))
            m_Leave = true;
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", options.canLeave ? "Opens it outside of Ungine, on the other monitor if there is one.\nEvery window can do that: drag its tab out of Ungine, and back in again."
                                                     : "Not possible here: switched off in the View menu, or the system does not allow it");
    }
    if (m_Selected) {
        ImGui::SameLine();
        if (ImGui::Button("Back to the average"))
            SelectNone();
    }

    if (m_Selected && m_Selected->gpuMs < 0.0f) // chosen before its times of the graphics card came
        for (const LoadFrame& f : monitor.Frames())
            if (f.number == m_Selected->number && f.gpuMs >= 0.0f) {
                Select(f);
                break;
            }
    Refresh(monitor);
    Tiles(monitor);
    Curve(monitor);
    if (ImGui::BeginChild("details")) {
        if (Ui::Header("Stutters", ImGuiTreeNodeFlags_DefaultOpen))
            Hitches(monitor);
        if (m_Selected && Ui::Header("Course of this frame", ImGuiTreeNodeFlags_DefaultOpen))
            Course(*m_Selected);
        const bool single = m_Selected.has_value();
        if (ImGui::BeginTable("halves", ImGui::GetContentRegionAvail().x > Ui::Px(640.0f) ? 2 : 1, ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextColumn();
            if (Ui::Header("Threads", ImGuiTreeNodeFlags_DefaultOpen))
                Threads();
            if (Ui::Header(("Steps of " + m_Thread + "###steps").c_str(), ImGuiTreeNodeFlags_DefaultOpen))
                RowsTable("steps", m_Steps, m_Frame, single, ProcessorColor());
            ImGui::TableNextColumn();
            if (Ui::Header("Graphics card", ImGuiTreeNodeFlags_DefaultOpen))
                RowsTable("passes", m_Passes, m_Gpu, single, GraphicsColor());
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();
    ImGui::End();
    return said;
}

} // namespace Engine
