// Edit > Appearance (theme, accent color, text size) and View > Window layout.
#include "Editor/Editor.h"
#include "Editor/ImGuiLayer.h"
#include "Editor/UiTheme.h"

#include "Engine/Core/FileSystem.h"
#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Window.h"

#include <imgui.h>
#include <imgui_internal.h> // DockBuilder
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <utility>

namespace Engine {

namespace fs = std::filesystem;
using Json   = nlohmann::json;

namespace {
constexpr std::size_t kLongestName = 64, kLargestLayout = 1u << 20;

// Only where windows are: the layout file also holds this editor's other choices.
std::string WindowSections(std::string_view ini)
{
    std::string out;
    bool        wanted = false;
    while (!ini.empty()) {
        const std::size_t      end  = std::min(ini.find('\n'), ini.size() - 1) + 1;
        const std::string_view line = ini.substr(0, end);
        ini.remove_prefix(end);
        if (line.starts_with('['))
            wanted = line.starts_with("[Window]") || line.starts_with("[Docking]");
        if (wanted)
            out += line;
    }
    return out;
}

std::string Trimmed(const std::string& text)
{
    const auto first = text.find_first_not_of(" \t"), last = text.find_last_not_of(" \t");
    return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
}
} // namespace

// The windows a layout shows or hides.
std::vector<std::pair<const char*, bool*>> Editor::LayoutWindows()
{
    return {{"Hierarchy", &m_ShowHierarchy}, {"Inspector", &m_ShowInspector},   {"Renderer", &m_ShowRenderer}, {"Stats", &m_ShowStats},
            {"Assets", &m_ShowAssets},       {"Content", &m_ShowContent},       {"Blueprint", &m_ShowBlueprint}, {"Levels", &m_ShowLevels},
            {"Navigation", &m_ShowNavigation}, {"Terrain", &m_ShowTerrain}};
}

// --- Layouts ------------------------------------------------------------------------------------

void Editor::SetLayout(WindowLayout layout)
{
    const auto show = [&](std::initializer_list<std::string_view> names) {
        for (const auto& [name, shown] : LayoutWindows())
            *shown = names.size() == 0 || std::ranges::find(names, std::string_view(name)) != names.end();
    };
    switch (layout) {
    case WindowLayout::TwoD: show({"Hierarchy", "Inspector", "Content", "Blueprint", "Levels"}); break;
    case WindowLayout::Blueprint: show({"Hierarchy", "Inspector", "Content", "Blueprint"}); break;
    case WindowLayout::Landscape: show({"Hierarchy", "Inspector", "Renderer", "Content", "Terrain"}); break;
    default: show({}); break;
    }
    m_BuildLayout = layout; // in the next frame
    m_LoadLayout.clear();
}

void Editor::BuildLayout(ImGuiID dockspace, WindowLayout layout)
{
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::DockBuilderRemoveNode(dockspace);
    ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace, viewport->WorkSize);

    ImGuiID    center = dockspace;
    const auto split  = [](ImGuiID& from, ImGuiDir side, float part) { return ImGui::DockBuilderSplitNode(from, side, part, nullptr, &from); };
    const auto dock   = [](ImGuiID node, std::initializer_list<const char*> windows) {
        for (const char* window : windows)
            ImGui::DockBuilderDockWindow(window, node);
        // The first one is the visible tab, as if the layout file said so (no focus is taken from anyone).
        ImGui::DockBuilderGetNode(node)->SelectedTabId = ImHashStr("#TAB", 0, ImHashStr(*windows.begin()));
    };
    m_FocusViewport = 2; // gets the keys
    if (layout == WindowLayout::TwoD) {
        // The tiles of a map are chosen in the Inspector: room for them.
        const ImGuiID left   = split(center, ImGuiDir_Left, 0.15f);
        const ImGuiID right  = split(center, ImGuiDir_Right, 0.3f);
        const ImGuiID bottom = split(center, ImGuiDir_Down, 0.24f);
        dock(bottom, {"Content", "Stats", "Assets"});
        dock(center, {"Viewport", "Blueprint"});
        dock(left, {"Hierarchy", "Levels"});
        dock(right, {"Inspector", "Renderer", "Navigation", "Terrain"});
    } else if (layout == WindowLayout::Blueprint) {
        ImGuiID       right      = split(center, ImGuiDir_Right, 0.3f);
        const ImGuiID rightLow   = split(right, ImGuiDir_Down, 0.3f);
        const ImGuiID rightInner = split(right, ImGuiDir_Down, 0.5f);
        dock(center, {"Blueprint"});
        dock(right, {"Viewport"});
        dock(rightInner, {"Inspector", "Renderer", "Navigation", "Terrain"});
        dock(rightLow, {"Content", "Hierarchy", "Levels", "Stats", "Assets"});
    } else if (layout == WindowLayout::Landscape) {
        const ImGuiID right  = split(center, ImGuiDir_Right, 0.3f);
        const ImGuiID left   = split(center, ImGuiDir_Left, 0.17f);
        const ImGuiID bottom = split(center, ImGuiDir_Down, 0.22f);
        dock(bottom, {"Content", "Stats", "Assets"});
        dock(center, {"Viewport", "Blueprint"});
        dock(left, {"Hierarchy", "Levels"});
        dock(right, {"Terrain", "Inspector", "Renderer", "Navigation"});
    } else {
        const ImGuiID left        = split(center, ImGuiDir_Left, 0.18f);
        ImGuiID       right       = split(center, ImGuiDir_Right, 0.26f);
        const ImGuiID bottom      = split(center, ImGuiDir_Down, 0.28f);
        const ImGuiID rightTop    = split(right, ImGuiDir_Up, 0.45f);
        dock(bottom, {"Content", "Stats", "Assets"});
        dock(center, {"Viewport", "Blueprint"});
        dock(left, {"Hierarchy", "Levels"});
        dock(rightTop, {"Inspector"});
        dock(right, {"Renderer", "Navigation", "Terrain"});
    }
    ImGui::DockBuilderFinish(dockspace);
    ImGui::MarkIniSettingsDirty();
}

// <configuration folder>/layouts.json: {"version", "layouts": {name: {"windows": [...], "ini": "..."}}}
static Json ReadLayouts(const fs::path& file)
{
    const std::optional<std::string> text = Vfs::ReadText(file);
    Json                             j    = text ? Json::parse(*text, nullptr, false) : Json();
    if (!j.is_object() || !j.contains("layouts") || !j["layouts"].is_object())
        j = Json{{"version", 1}, {"layouts", Json::object()}};
    return j;
}

std::vector<std::string> Editor::SavedLayouts() const
{
    std::vector<std::string> names;
    if (!m_Ctx.remoteControl.empty()) {
        const Json file = ReadLayouts(m_Ctx.remoteControl / "layouts.json");
        for (const auto& [name, layout] : file["layouts"].items())
            names.push_back(name);
    }
    return names;
}

bool Editor::SaveLayout(const std::string& typed)
{
    const std::string name = Trimmed(typed);
    if (m_Ctx.remoteControl.empty() || name.empty() || name.size() > kLongestName)
        return false;
    Json windows = Json::array();
    for (const auto& [title, shown] : LayoutWindows())
        if (*shown)
            windows.push_back(title);
    const fs::path file = m_Ctx.remoteControl / "layouts.json";
    std::string    error;
    try {
        std::error_code ec;
        const auto      text = Vfs::ReadText(file);
        const Json      old  = text ? Json::parse(*text, nullptr, false) : Json();
        if (fs::exists(file, ec) && (!old.is_object() || !old.contains("layouts") || !old["layouts"].is_object())) {
            const fs::path kept = m_Ctx.remoteControl / "layouts.damaged.json"; // may still hold layouts someone wants
            fs::rename(file, kept);
            ENGINE_WARN("The window layouts could not be read; the file is kept as '{}'", PathToUtf8(kept));
        }
        Json j             = ReadLayouts(file);
        j["layouts"][name] = {{"windows", std::move(windows)}, {"ini", WindowSections(ImGui::SaveIniSettingsToMemory())}};
        if (WriteFileAtomic(file, j.dump(2) + '\n', &error)) {
            m_Layouts = SavedLayouts();
            m_Status  = std::format("Window layout '{}' saved", name);
            return true;
        }
    } catch (const std::exception& e) { // a name that is not text
        error = e.what();
    }
    ENGINE_WARN("Window layout '{}' could not be saved: {}", name, error);
    m_Status = "The window layout could not be saved (see log)";
    return false;
}

bool Editor::LoadLayout(const std::string& name)
{
    if (m_Ctx.remoteControl.empty())
        return false;
    const Json file   = ReadLayouts(m_Ctx.remoteControl / "layouts.json");
    const auto layout = file["layouts"].find(name);
    if (layout == file["layouts"].end() || !layout->is_object() || !layout->contains("ini") || !(*layout)["ini"].is_string())
        return false;
    std::string ini = WindowSections((*layout)["ini"].get<std::string>());
    if (ini.empty() || ini.size() > kLargestLayout)
        return false;
    if (const auto windows = layout->find("windows"); windows != layout->end() && windows->is_array())
        for (const auto& [title, shown] : LayoutWindows())
            *shown = std::ranges::find(*windows, Json(title)) != windows->end();
    m_LoadLayout = std::move(ini); // before the next frame
    m_BuildLayout.reset();
    m_Status = std::format("Window layout '{}'", name);
    return true;
}

bool Editor::DeleteLayout(const std::string& name)
{
    if (m_Ctx.remoteControl.empty())
        return false;
    const fs::path file = m_Ctx.remoteControl / "layouts.json";
    Json           j    = ReadLayouts(file);
    if (j["layouts"].erase(name) == 0 || !WriteFileAtomic(file, j.dump(2) + '\n'))
        return false;
    m_Layouts = SavedLayouts();
    return true;
}

void Editor::ApplyLoadedLayout()
{
    if (m_LoadLayout.empty())
        return;
    const std::string ini = std::exchange(m_LoadLayout, {});
    ImGui::LoadIniSettingsFromMemory(ini.data(), ini.size());
    ImGui::MarkIniSettingsDirty();
}

void Editor::DrawLayoutMenu()
{
    if (!ImGui::BeginMenu("Window layout"))
        return;
    if (ImGui::IsWindowAppearing())
        m_Layouts = SavedLayouts();
    constexpr std::array<std::pair<const char*, WindowLayout>, 4> kReady{{{"Standard", WindowLayout::Standard},
                                                                          {"2D", WindowLayout::TwoD},
                                                                          {"Blueprint##layout", WindowLayout::Blueprint},
                                                                          {"Landscape", WindowLayout::Landscape}}};
    for (const auto& [title, layout] : kReady)
        if (ImGui::MenuItem(title))
            SetLayout(layout);
    if (!m_Ctx.remoteControl.empty()) {
        ImGui::Separator();
        std::string load, remove;
        for (const std::string& name : m_Layouts) {
            ImGui::PushID(name.c_str());
            if (ImGui::MenuItem((name + "##own").c_str()))
                load = name;
            ImGui::PopID();
        }
        if (ImGui::MenuItem("Save as..."))
            m_AskLayoutName = true;
        if (ImGui::BeginMenu("Delete", !m_Layouts.empty())) {
            for (const std::string& name : m_Layouts) {
                ImGui::PushID(name.c_str());
                if (ImGui::MenuItem((name + "##delete").c_str()))
                    remove = name;
                ImGui::PopID();
            }
            ImGui::EndMenu();
        }
        if (!load.empty() && !LoadLayout(load))
            m_Status = std::format("Window layout '{}' cannot be read", load);
        if (!remove.empty())
            m_Status = DeleteLayout(remove) ? std::format("Window layout '{}' deleted", remove) : "The window layout could not be deleted";
    }
    ImGui::EndMenu();
}

// --- Appearance ---------------------------------------------------------------------------------

void Editor::ChangeLook(const Ui::Look& look)
{
    if (look == Ui::CurrentLook())
        return;
    Ui::SetLook(look);
    if (!m_Ctx.remoteControl.empty() && !Ui::SaveLook(m_Ctx.remoteControl, Ui::CurrentLook()))
        m_Status = "The appearance could not be saved (see log)";
}

void Editor::DrawAppearance()
{
    if (std::exchange(m_AskLayoutName, false)) {
        m_LayoutName.clear();
        ImGui::OpenPopup("Save window layout");
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Save window layout", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        std::array<char, kLongestName + 1> text{};
        std::copy_n(m_LayoutName.data(), std::min(m_LayoutName.size(), text.size() - 1), text.data());
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(Ui::Px(280.0f));
        const bool enter = ImGui::InputTextWithHint("##name", "Name", text.data(), text.size(), ImGuiInputTextFlags_EnterReturnsTrue);
        m_LayoutName     = text.data();
        const bool taken = std::ranges::find(m_Layouts, Trimmed(m_LayoutName)) != m_Layouts.end();
        ImGui::TextDisabled("%s", taken ? "Replaces the one with this name." : "For all your projects.");
        ImGui::BeginDisabled(Trimmed(m_LayoutName).empty());
        if (ImGui::Button(taken ? "Replace" : "Save", Ui::Px(ImVec2(130.0f, 0.0f))) || (enter && !Trimmed(m_LayoutName).empty())) {
            (void)SaveLayout(m_LayoutName);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", Ui::Px(ImVec2(130.0f, 0.0f))))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (!m_ShowAppearance)
        return;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    if (ImGui::Begin("Appearance", &m_ShowAppearance, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        Ui::Look look = Ui::CurrentLook();
        ImGui::SeparatorText("Colors");
        for (std::size_t i = 0; i < Ui::kThemeNames.size(); ++i) {
            if (i > 0)
                ImGui::SameLine();
            if (Ui::RadioButton(Ui::kThemeNames[i], look.theme == static_cast<Ui::Theme>(i)))
                look.theme = static_cast<Ui::Theme>(i);
        }
        ImGui::Spacing();
        ImGui::TextUnformatted("Your color for buttons and selection");
        constexpr std::array<std::uint32_t, 8> kSwatches{0x0070E0, 0x00A0A0, 0x2E9E46, 0xE0A000, 0xE06A00, 0xD03A3A, 0xC0409A, 0x7A50D8};
        const auto rgb = [](std::uint32_t hex) {
            return std::array{static_cast<float>((hex >> 16) & 0xFF) / 255.0f, static_cast<float>((hex >> 8) & 0xFF) / 255.0f, static_cast<float>(hex & 0xFF) / 255.0f};
        };
        for (const std::uint32_t color : kSwatches) {
            ImGui::PushID(static_cast<int>(color));
            const ImU32 shown = Ui::Rgb(static_cast<int>(color >> 16), static_cast<int>((color >> 8) & 0xFF), static_cast<int>(color & 0xFF));
            if (ImGui::ColorButton(std::format("#{:06X}", color).c_str(), ImGui::ColorConvertU32ToFloat4(shown), ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
                                   Ui::Px(ImVec2(28.0f, 28.0f))))
                look.accent = color;
            ImGui::PopID();
            ImGui::SameLine();
        }
        ImGui::NewLine();
        const auto pack = [](const std::array<float, 3>& c) {
            const auto channel = [](float v) { return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
            return channel(c[0]) << 16 | channel(c[1]) << 8 | channel(c[2]);
        };
        const std::uint32_t before = m_AccentEdit.value_or(look.accent);
        auto                own    = rgb(before);
        // The number is the usual sRGB one; what is drawn (button, picker) is linear like every color of this window.
        std::array linear{Ui::SrgbToLinear(own[0]), Ui::SrgbToLinear(own[1]), Ui::SrgbToLinear(own[2])};
        if (ImGui::ColorButton("Own color##button", ImVec4(linear[0], linear[1], linear[2], 1.0f), ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop, Ui::Px(ImVec2(28.0f, 28.0f))))
            ImGui::OpenPopup("own color");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(Ui::Px(110.0f));
        std::optional<std::uint32_t> chosen;
        if (ImGui::ColorEdit3("Own color", own.data(), ImGuiColorEditFlags_DisplayHex | ImGuiColorEditFlags_NoPicker | ImGuiColorEditFlags_NoSmallPreview | ImGuiColorEditFlags_NoOptions))
            chosen = pack(own);
        if (ImGui::BeginPopup("own color")) {
            ImGui::SetNextItemWidth(Ui::Px(220.0f));
            if (ImGui::ColorPicker3("##picker", linear.data(), ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_NoOptions))
                chosen = pack({Ui::LinearToSrgb(linear[0]), Ui::LinearToSrgb(linear[1]), Ui::LinearToSrgb(linear[2])});
            ImGui::EndPopup();
        }
        if (chosen) { // while dragging: shown, not written every frame
            m_AccentEdit     = chosen;
            Ui::Look preview = look;
            preview.accent   = *chosen;
            Ui::SetLook(preview);
        } else if (m_AccentEdit && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            look.accent = *std::exchange(m_AccentEdit, std::nullopt);
            if (!m_Ctx.remoteControl.empty() && !Ui::SaveLook(m_Ctx.remoteControl, look))
                m_Status = "The appearance could not be saved (see log)";
        }
        ImGui::SeparatorText("Text size");
        constexpr std::array<int, 8> kSizes{12, 14, 16, 18, 20, 24, 28, 32};
        ImGui::SetNextItemWidth(Ui::Px(220.0f));
        const auto sizeName = [](int size) { return size == 16 ? std::string("16 (normal)") : std::to_string(size); };
        if (ImGui::BeginCombo("Size", sizeName(static_cast<int>(std::lround(look.fontSize))).c_str())) {
            for (const int size : kSizes)
                if (ImGui::Selectable(sizeName(size).c_str(), std::lround(look.fontSize) == size))
                    look.fontSize = static_cast<float>(size);
            ImGui::EndCombo();
        }
        ImGui::TextDisabled("Buttons and windows grow with it.");
        if (m_Ctx.ownFrame && m_Ctx.window.CanDrawOwnFrame()) {
            ImGui::SeparatorText("Title bar");
            if (Ui::RadioButton("In the menu row", look.ownTitleBar))
                look.ownTitleBar = true;
            ImGui::SameLine();
            if (Ui::RadioButton("Of the system", !look.ownTitleBar))
                look.ownTitleBar = false;
        }
        ImGui::Spacing();
        if (ImGui::Button("Back to the standard look")) {
            look = {};
            m_AccentEdit.reset();
        }
        if (!m_AccentEdit)
            ChangeLook(look);
    }
    ImGui::End();
}

} // namespace Engine
