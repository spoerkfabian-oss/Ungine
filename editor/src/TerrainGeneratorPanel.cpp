// Generator section of the Terrain window: the list of steps, the layer rules, the background run
// with its live preview on the terrain in the viewport, and the 2D map.
#include "Editor/Editor.h"
#include "Editor/ImGuiLayer.h"
#include "Editor/TerrainGeneration.h"
#include "Editor/UiTheme.h"

#include "Engine/Core/Log.h"
#include "Engine/Renderer/Vulkan/Upload.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Terrain/TerrainData.h"
#include "Engine/Terrain/TerrainGenerator.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <random>
#include <utility>

namespace Engine {

// --- Background run -------------------------------------------------------------------------------

void TerrainGeneration::Start(std::string path, TerrainGeneratorInput input)
{
    Cancel();
    if (!m_Jobs)
        m_Jobs = std::make_unique<ThreadPool>();
    auto job   = std::make_shared<Job>();
    job->path  = std::move(path);
    job->input = std::move(input);
    m_Result   = m_Jobs->Submit([job, jobs = m_Jobs.get()] {
        return GenerateTerrain(job->input, {.jobs = jobs, .cancel = &job->cancel, .progress = &job->progress});
    });
    m_Job     = std::move(job);
    m_Started = std::chrono::steady_clock::now();
}

void TerrainGeneration::Cancel()
{
    if (m_Job)
        m_Job->cancel = true;
    m_Job.reset();
    m_Result = {};
}

float TerrainGeneration::Seconds() const
{
    return m_Job ? std::chrono::duration<float>(std::chrono::steady_clock::now() - m_Started).count() : 0.0f;
}

std::optional<TerrainGeneration::Result> TerrainGeneration::Take()
{
    if (!m_Job || m_Result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return std::nullopt;
    const std::shared_ptr<Job>      job = std::exchange(m_Job, nullptr);
    std::optional<GeneratedTerrain> terrain;
    try {
        terrain = m_Result.get();
    } catch (const std::exception& e) { // out of memory
        ENGINE_ERROR("Terrain generator: {}", e.what());
    }
    if (!terrain)
        return std::nullopt;
    return Result{std::move(job->path), std::move(job->input), std::move(*terrain)};
}

// --- Map ------------------------------------------------------------------------------------------

std::vector<std::uint8_t> TerrainMapPixels(const TerrainData& t, TerrainMapMode mode)
{
    std::vector<float> moisture;
    std::uint32_t      moistureSize = 0;
    if (mode == TerrainMapMode::Moisture) { // of a smaller copy: large terrains would stall the window
        const std::uint32_t        step = std::max((t.resolution - 1) / 512, 1u);
        std::vector<std::uint16_t> heights;
        moistureSize = (t.resolution - 1) / step + 1;
        heights.reserve(static_cast<std::size_t>(moistureSize) * moistureSize);
        for (std::uint32_t z = 0; z < moistureSize; ++z)
            for (std::uint32_t x = 0; x < moistureSize; ++x)
                heights.push_back(t.heights[static_cast<std::size_t>(z) * step * t.resolution + static_cast<std::size_t>(x) * step]);
        moisture = TerrainMoisture(heights, moistureSize);
    }
    // About twelve contour lines over the used heights, at a round distance.
    const auto [low, high] = std::ranges::minmax(t.heights);
    const float raw   = std::max(static_cast<float>(high - low) / 65535.0f * t.heightScale / 12.0f, 1e-3f);
    const float power = std::pow(10.0f, std::floor(std::log10(raw)));
    const float lines = power * (raw / power < 2.0f ? 2.0f : raw / power < 5.0f ? 5.0f : 10.0f);

    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kTerrainMapSize) * kTerrainMapSize * 4, 255);
    const float               texel = t.size / static_cast<float>(kTerrainMapSize);
    for (std::uint32_t y = 0; y < kTerrainMapSize; ++y)
        for (std::uint32_t x = 0; x < kTerrainMapSize; ++x) {
            const glm::vec2 local  = (glm::vec2(x, y) + 0.5f) * texel;
            const float     height = TerrainHeight(t, local);
            const glm::vec3 normal = TerrainNormal(t, local);
            const float     shade  = 0.25f + 0.95f * std::max(glm::dot(normal, glm::normalize(glm::vec3(-1.0f, 1.2f, -1.0f))), 0.0f);
            glm::vec3       color(0.0f); // linear
            switch (mode) {
            case TerrainMapMode::Layers:
            case TerrainMapMode::Contours: {
                const auto sx = std::min(static_cast<std::uint32_t>(local.x / t.size * static_cast<float>(t.splatResolution)), t.splatResolution - 1);
                const auto sz = std::min(static_cast<std::uint32_t>(local.y / t.size * static_cast<float>(t.splatResolution)), t.splatResolution - 1);
                const std::uint8_t* w = &t.splat[(static_cast<std::size_t>(sz) * t.splatResolution + sx) * kMaxTerrainLayers];
                for (std::size_t l = 0; l < t.layers.size(); ++l)
                    color += t.layers[l].tint * (static_cast<float>(w[l]) / 255.0f);
                color *= shade;
                if (mode == TerrainMapMode::Contours && (std::floor(height / lines) != std::floor(TerrainHeight(t, local + glm::vec2(texel, 0.0f)) / lines) ||
                                                  std::floor(height / lines) != std::floor(TerrainHeight(t, local + glm::vec2(0.0f, texel)) / lines)))
                    color *= 0.12f;
                break;
            }
            case TerrainMapMode::Height: color = glm::vec3(std::pow(height / t.heightScale, 2.2f)); break;
            case TerrainMapMode::Slope: color = glm::vec3(std::pow(std::acos(std::clamp(normal.y, 0.0f, 1.0f)) * 0.63661977f, 1.5f)); break;
            case TerrainMapMode::Moisture: {
                const auto  at = glm::uvec2(local / t.size * static_cast<float>(moistureSize - 1) + 0.5f);
                const float m  = moisture[static_cast<std::size_t>(at.y) * moistureSize + at.x];
                color = glm::mix(glm::vec3(0.30f, 0.24f, 0.16f), glm::vec3(0.02f, 0.18f, 0.75f), m * m) * shade;
                break;
            }
            case TerrainMapMode::Count: break;
            }
            std::uint8_t* pixel = &pixels[(static_cast<std::size_t>(y) * kTerrainMapSize + x) * 4];
            for (int c = 0; c < 3; ++c)
                pixel[c] = static_cast<std::uint8_t>(std::pow(std::clamp(color[c], 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f + 0.5f);
        }
    return pixels;
}

// --- Editor ---------------------------------------------------------------------------------------

namespace {

// What a result depends on (without the heights).
TerrainGeneratorInput StartedWith(const TerrainData& t)
{
    return {.recipe          = t.generator,
            .resolution      = t.resolution,
            .size            = t.size,
            .heightScale     = t.heightScale,
            .splatResolution = t.splatResolution,
            .layers          = static_cast<std::uint32_t>(t.layers.size()),
            .current         = {}};
}

bool SameStart(const TerrainGeneratorInput& a, const TerrainGeneratorInput& b)
{
    return a.recipe == b.recipe && a.resolution == b.resolution && a.size == b.size && a.heightScale == b.heightScale &&
           a.splatResolution == b.splatResolution && a.layers == b.layers;
}

void Tip(const char* text)
{
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("%s", text);
}

bool SliderU32(const char* label, std::uint32_t& value, std::uint32_t low, std::uint32_t high, ImGuiSliderFlags flags = 0)
{
    return ImGui::SliderScalar(label, ImGuiDataType_U32, &value, &low, &high, "%u", flags | ImGuiSliderFlags_AlwaysClamp);
}

bool Slider(const char* label, float& value, float low, float high, const char* format = "%.2f", ImGuiSliderFlags flags = 0)
{
    return ImGui::SliderFloat(label, &value, low, high, format, flags | ImGuiSliderFlags_AlwaysClamp);
}

template <class E>
void Choice(const char* label, E& value)
{
    if (!ImGui::BeginCombo(label, ToString(value)))
        return;
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(E::Count); ++i)
        if (ImGui::Selectable(ToString(static_cast<E>(i)), value == static_cast<E>(i)))
            value = static_cast<E>(i);
    ImGui::EndCombo();
}

void DrawStep(TerrainStep& s, float size)
{
    const auto seed = [&] {
        ImGui::InputScalar("Seed", ImGuiDataType_U32, &s.seed);
        Tip("Another number: another shape of the same kind");
    };
    switch (s.type) {
    case TerrainStepType::Noise:
        Choice("Kind", s.noise);
        Choice("Blend", s.blend);
        Tip("How it joins the heights of the steps above");
        Slider("Height", s.amount, 0.0f, 1.0f);
        Slider("Hill size", s.scale, std::max(size * 0.01f, 0.1f), size * 4.0f, "%.1f m", ImGuiSliderFlags_Logarithmic);
        SliderU32("Detail", s.octaves, 1, 12);
        Slider("Roughness", s.gain, 0.0f, 1.0f);
        Slider("Fineness", s.lacunarity, 1.0f, 4.0f);
        Slider("Bend", s.warp, 0.0f, size * 0.5f, "%.1f m");
        seed();
        break;
    case TerrainStepType::Island:
        Slider("Strength", s.strength, 0.0f, 1.0f);
        Slider("Radius", s.radius, 0.05f, 2.0f);
        Slider("Shore width", s.falloff, 0.01f, 1.0f);
        break;
    case TerrainStepType::Levels:
        Slider("Strength", s.strength, 0.0f, 1.0f);
        Slider("Curve", s.power, 0.1f, 8.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        Tip("Uses the whole height range. Above 1: wide valleys, below 1: wide peaks");
        break;
    case TerrainStepType::Terraces:
        Slider("Strength", s.strength, 0.0f, 1.0f);
        SliderU32("Terraces", s.count, 1, 64);
        break;
    case TerrainStepType::Smooth:
        Slider("Strength", s.strength, 0.0f, 1.0f);
        SliderU32("Passes", s.count, 1, 100, ImGuiSliderFlags_Logarithmic);
        break;
    case TerrainStepType::Thermal:
        Slider("Strength", s.strength, 0.0f, 1.0f);
        SliderU32("Passes", s.count, 1, 500, ImGuiSliderFlags_Logarithmic);
        Slider("Steepest slope", s.angle, 1.0f, 85.0f, "%.0f deg");
        Tip("Loose ground slides down where it is steeper");
        break;
    case TerrainStepType::Hydraulic:
        Slider("Strength", s.strength, 0.0f, 1.0f);
        Slider("Rain", s.density, 0.01f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        Tip("More rain: deeper streams, takes longer");
        Slider("Carried ground", s.carry, 0.0f, 1.0f);
        seed();
        break;
    case TerrainStepType::Count: break;
    }
}

struct RowAction {
    int from = -1, to = -1; // to -1: remove
};

// Checkbox, name, up / down / remove of a list row. True: opened, call TreePop.
bool ListRow(int index, int count, bool& enabled, const char* name, ImU32 color, RowAction& action)
{
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::Checkbox("##on", &enabled);
    Tip("On / off");
    ImGui::SameLine();
    if (color) {
        ImGui::ColorButton("##color", ImGui::ColorConvertU32ToFloat4(color), ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
                           ImVec2(ImGui::GetFontSize(), ImGui::GetFrameHeight()));
        ImGui::SameLine();
    }
    const bool open = ImGui::TreeNodeEx("##row", ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_FramePadding | ImGuiTreeNodeFlags_SpanAvailWidth,
                                        "%s", name);
    const float button = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemInnerSpacing.x;
    ImGui::SameLine(right - 3.0f * button - 2.0f * gap);
    ImGui::BeginDisabled(index == 0);
    if (ImGui::ArrowButton("##up", ImGuiDir_Up))
        action = {index, index - 1};
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, gap);
    ImGui::BeginDisabled(index + 1 >= count);
    if (ImGui::ArrowButton("##down", ImGuiDir_Down))
        action = {index, index + 1};
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button("x", ImVec2(button, 0.0f)))
        action = {index, -1};
    Tip("Remove");
    return open;
}

template <class T>
void ApplyRowAction(std::vector<T>& list, const RowAction& action)
{
    if (action.from < 0)
        return;
    if (action.to < 0)
        list.erase(list.begin() + action.from);
    else
        std::swap(list[static_cast<std::size_t>(action.from)], list[static_cast<std::size_t>(action.to)]);
}

} // namespace

void Editor::MarkTerrainGenerated(const TerrainData& data)
{
    m_TerrainStarted = std::make_unique<TerrainGeneratorInput>(StartedWith(data));
}

void Editor::StartTerrainGeneration(const std::string& path, const TerrainData& data)
{
    if (m_PlayState != PlayState::Edit || data.generator.Empty())
        return;
    MarkTerrainGenerated(data);
    m_TerrainLivePath = path; // from now on its heights belong to the generator
    m_TerrainGeneration->Start(path, MakeGeneratorInput(data));
}

bool Editor::GenerateTerrainHeights()
{
    const Entity   e         = Selected();
    const Terrain* component = e != NullEntity ? m_Ctx.scene.GetRegistry().TryGet<Terrain>(e) : nullptr;
    const auto     data      = component ? TerrainStore::Instance().Get(component->data) : nullptr;
    if (!data || m_PlayState != PlayState::Edit || data->generator.Empty())
        return false;
    StartTerrainGeneration(component->data, *data);
    return true;
}

bool Editor::TerrainGenerationBusy() const { return m_TerrainGeneration->Busy(); }

// Live: the recipe changed since the last run, and the heights are the generator's (not sculpted since).
bool Editor::TerrainLivePending(const std::string& path, const TerrainData& data) const
{
    return m_TerrainLive && m_PlayState == PlayState::Edit && path == m_TerrainLivePath && !data.generator.fromCurrent &&
           !data.generator.Empty() && !(m_TerrainStarted && SameStart(*m_TerrainStarted, StartedWith(data)));
}

void Editor::UpdateTerrainGeneration(const std::string& path, TerrainData& data)
{
    if (m_PlayState != PlayState::Edit || m_TerrainStroke)
        return; // a finished run waits for the end of the game; a held brush owns the heights
    if (std::optional<TerrainGeneration::Result> result = m_TerrainGeneration->Take();
        result && result->path == path && result->terrain.heights.size() == data.heights.size()) {
        if (!m_TerrainGridBefore)
            m_TerrainGridBefore = CaptureTerrainGrid(data);
        std::uint32_t kinds = TerrainChangeHeights;
        data.heights        = std::move(result->terrain.heights);
        if (result->terrain.splat.size() == data.splat.size()) {
            data.splat = std::move(result->terrain.splat);
            kinds |= TerrainChangeSplat;
        }
        TerrainStore::Instance().MarkDirty(path, kinds);
        m_Status = result->terrain.clipped > 0.001f
                       ? std::format("Terrain generated; {:.1f} % is cut off at the lowest / highest height (add Levels)", result->terrain.clipped * 100.0f)
                       : "Terrain generated";
    }
    if (!TerrainLivePending(path, data))
        return;
    // A dragged slider: short runs finish (the preview follows), long ones start over.
    if (!m_TerrainGeneration->Busy() || m_TerrainGeneration->Seconds() > 0.5f)
        StartTerrainGeneration(path, data);
}

std::shared_ptr<Editor::TerrainGrid> Editor::CaptureTerrainGrid(const TerrainData& data)
{
    // The state after the last step is the one before the next: kept once.
    if (!m_TerrainUndoGrids.empty() && m_TerrainUndoGrids.back()->heights == data.heights && m_TerrainUndoGrids.back()->splat == data.splat)
        return m_TerrainUndoGrids.back();
    m_TerrainUndoGrids.push_back(std::make_shared<TerrainGrid>(TerrainGrid{data.heights, data.splat}));
    constexpr std::size_t kBudget = 1024u << 20;
    std::size_t           bytes   = 0;
    for (const auto& grid : m_TerrainUndoGrids)
        bytes += grid->heights.size() * 2 + grid->splat.size();
    while (bytes > kBudget && m_TerrainUndoGrids.size() > 3) {
        TerrainGrid& oldest = *m_TerrainUndoGrids.front();
        bytes -= oldest.heights.size() * 2 + oldest.splat.size();
        oldest = {}; // its undo steps still restore the settings
        m_TerrainUndoGrids.pop_front();
    }
    return m_TerrainUndoGrids.back();
}

void Editor::DrawTerrainGenerator(TerrainData& t, const std::string& path)
{
    if (!Ui::Header("Generator"))
        return;
    ImGui::PushID("generator");
    TerrainRecipe& recipe = t.generator;
    ImGui::BeginDisabled(m_PlayState != PlayState::Edit);

    if (ImGui::Button("Start from..."))
        ImGui::OpenPopup("presets");
    Tip("A ready-made landscape to change");
    if (ImGui::BeginPopup("presets")) {
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(TerrainPreset::Count); ++i)
            if (const auto preset = static_cast<TerrainPreset>(i); ImGui::MenuItem(ToString(preset))) {
                SetTerrainPreset(preset, t.size, recipe, t.layers);
                StartTerrainGeneration(path, t);
            }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Ui::Px(110.0f));
    ImGui::InputScalar("##seed", ImGuiDataType_U32, &recipe.seed);
    Tip("Seed: the same number gives the same landscape");
    ImGui::SameLine();
    if (ImGui::Button("Random"))
        recipe.seed = std::random_device{}() % 1000000u;
    Tip("Another landscape of the same kind");

    ImGui::BeginDisabled(recipe.Empty());
    if (ImGui::Button(recipe.fromCurrent ? "Apply to terrain" : "Generate"))
        StartTerrainGeneration(path, t);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(recipe.fromCurrent);
    ImGui::Checkbox("Live", &m_TerrainLive);
    ImGui::EndDisabled();
    Tip("Changes show at once in the viewport (after the first Generate, until you sculpt by hand)");
    ImGui::SameLine();
    ImGui::Checkbox("On top of the terrain", &recipe.fromCurrent);
    Tip("The steps change the heights as they are (sculpted or imported), e.g. only erosion.\nEvery click on Apply does it once more.");
    if (m_TerrainGeneration->Busy()) {
        ImGui::ProgressBar(m_TerrainGeneration->Progress(), ImVec2(Ui::Px(-80.0f), 0.0f));
        ImGui::SameLine();
        if (ImGui::Button("Cancel"))
            m_TerrainGeneration->Cancel();
    } else if (!recipe.Empty() && !recipe.fromCurrent && path != m_TerrainLivePath) {
        ImGui::TextDisabled("Generate replaces the heights (undo brings them back).");
    }

    // Steps, top to bottom.
    ImGui::SeparatorText("Steps (top to bottom)");
    RowAction action;
    for (std::size_t i = 0; i < recipe.steps.size(); ++i) {
        TerrainStep& s = recipe.steps[i];
        ImGui::PushID(static_cast<int>(i));
        const std::string name = s.type == TerrainStepType::Noise ? std::format("{} noise ({})", ToString(s.noise), ToString(s.blend)) : ToString(s.type);
        if (ListRow(static_cast<int>(i), static_cast<int>(recipe.steps.size()), s.enabled, name.c_str(), 0, action)) {
            DrawStep(s, t.size);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    ApplyRowAction(recipe.steps, action);
    ImGui::BeginDisabled(recipe.steps.size() >= kMaxTerrainSteps);
    if (ImGui::Button("+ Step"))
        ImGui::OpenPopup("add step");
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("add step")) {
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(TerrainStepType::Count); ++i)
            if (const auto type = static_cast<TerrainStepType>(i); ImGui::MenuItem(ToString(type))) {
                TerrainStep step{.type = type, .scale = t.size * 0.4f, .seed = static_cast<std::uint32_t>(recipe.steps.size())};
                if (type == TerrainStepType::Island || type == TerrainStepType::Levels)
                    step.strength = 1.0f;
                if (type == TerrainStepType::Smooth)
                    step.count = 2;
                if (type == TerrainStepType::Thermal)
                    step.count = 20;
                recipe.steps.push_back(step);
            }
        ImGui::EndPopup();
    }

    // Rules.
    ImGui::SeparatorText("Layer rules (the last one is on top)");
    action = {};
    for (std::size_t i = 0; i < recipe.rules.size(); ++i) {
        TerrainRule& r = recipe.rules[i];
        ImGui::PushID(1000 + static_cast<int>(i));
        const bool        known = r.layer < t.layers.size();
        const std::string name  = known ? t.layers[r.layer].name : "(layer missing)";
        const glm::vec3   tint  = known ? t.layers[r.layer].tint : glm::vec3(0.5f);
        const ImU32       color = ImGui::ColorConvertFloat4ToU32(ImVec4(tint.x, tint.y, tint.z, 1.0f));
        if (ListRow(static_cast<int>(i), static_cast<int>(recipe.rules.size()), r.enabled, name.c_str(), color, action)) {
            if (ImGui::BeginCombo("Layer", name.c_str())) {
                for (std::size_t l = 0; l < t.layers.size(); ++l) {
                    ImGui::PushID(static_cast<int>(l));
                    if (ImGui::Selectable(t.layers[l].name.c_str(), r.layer == l))
                        r.layer = static_cast<std::uint32_t>(l);
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            float low = r.minHeight * t.heightScale, high = r.maxHeight * t.heightScale; // shown in meters
            if (ImGui::DragFloatRange2("Height", &low, &high, t.heightScale * 0.002f, 0.0f, t.heightScale, "%.1f m", nullptr, ImGuiSliderFlags_AlwaysClamp)) {
                r.minHeight = low / t.heightScale;
                r.maxHeight = high / t.heightScale;
            }
            ImGui::DragFloatRange2("Slope", &r.minSlope, &r.maxSlope, 0.2f, 0.0f, 90.0f, "%.0f deg", nullptr, ImGuiSliderFlags_AlwaysClamp);
            ImGui::DragFloatRange2("Moisture", &r.minMoisture, &r.maxMoisture, 0.005f, 0.0f, 1.0f, "%.2f", nullptr, ImGuiSliderFlags_AlwaysClamp);
            Tip("0: ridges, 1: where rain water gathers (see the Moisture map)");
            Slider("Softness", r.softness, 0.0f, 1.0f);
            Slider("Strength", r.strength, 0.0f, 1.0f);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    ApplyRowAction(recipe.rules, action);
    ImGui::BeginDisabled(recipe.rules.size() >= kMaxTerrainRules);
    if (ImGui::Button("+ Rule"))
        recipe.rules.push_back({.layer = static_cast<std::uint32_t>(std::min(recipe.rules.size(), t.layers.size() - 1))});
    ImGui::EndDisabled();
    Tip("Paints a layer by height, slope and moisture. Without rules the painted layers stay.");
    ImGui::EndDisabled();
    ImGui::PopID();
}

void Editor::DrawTerrainMap(const TerrainData& t, const std::string& path)
{
    UploadQueue& uploader = m_Ctx.renderer.GetUploader();
    if (!Ui::Header("Map"))
        return;
    ImGui::SetNextItemWidth(Ui::Px(140.0f));
    ImGui::Combo("##map", &m_TerrainMap.mode, "Layers\0Contour lines\0Height\0Slope\0Moisture\0");
    const std::uint64_t revision = TerrainStore::Instance().Revision(path);
    const bool          outdated = m_TerrainMap.shownPath != path || m_TerrainMap.shownRevision != revision ||
                          m_TerrainMap.shownMode != m_TerrainMap.mode || m_TerrainMap.shownLayers != t.layers;
    if (outdated && !m_TerrainMap.pending && ImGui::GetTime() - m_TerrainMap.time > 0.15) { // a held brush: not every frame
        const std::vector<std::uint8_t> pixels = TerrainMapPixels(t, static_cast<TerrainMapMode>(m_TerrainMap.mode));
        m_TerrainMap.ticket        = 0;
        m_TerrainMap.pending       = uploader.CreateTexture2D({.pixels = pixels.data(), .width = kTerrainMapSize, .height = kTerrainMapSize, .debugName = "TerrainMap"},
                                                              m_TerrainMap.ticket);
        m_TerrainMap.time          = ImGui::GetTime();
        m_TerrainMap.shownPath     = path;
        m_TerrainMap.shownRevision = revision;
        m_TerrainMap.shownMode     = m_TerrainMap.mode;
        m_TerrainMap.shownLayers   = t.layers;
    }
    if (m_TerrainMap.pending && uploader.IsSettled(m_TerrainMap.ticket)) {
        const bool ready = uploader.IsReady(m_TerrainMap.ticket);
        if (ready) {
            if (m_TerrainMap.texture)
                m_ImGui->RemoveTexture(m_TerrainMap.texture);
            std::swap(m_TerrainMap.image, m_TerrainMap.pending);
            m_TerrainMap.texture = m_ImGui->AddTexture(m_TerrainMap.image.View(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        if (m_TerrainMap.pending)
            m_Ctx.renderer.DeferRelease(std::move(m_TerrainMap.pending));
        m_TerrainMap.pending = {};
    }
    if (!m_TerrainMap.texture)
        return;
    const float  side = std::clamp(ImGui::GetContentRegionAvail().x, Ui::Px(64.0f), Ui::Px(400.0f));
    const ImVec2 at   = ImGui::GetCursorScreenPos();
    ImGui::Image(m_TerrainMap.texture, ImVec2(side, side));
    if (ImGui::IsItemHovered()) {
        const ImVec2    mouse = ImGui::GetIO().MousePos;
        const glm::vec2 local = glm::clamp(glm::vec2(mouse.x - at.x, mouse.y - at.y) / side, 0.0f, 1.0f) * t.size;
        ImGui::SetTooltip("%.1f m high, %.0f deg steep", TerrainHeight(t, local),
                          glm::degrees(std::acos(std::clamp(TerrainNormal(t, local).y, 0.0f, 1.0f))));
    }
}

void Editor::ReleaseTerrainMap()
{
    if (m_TerrainMap.texture)
        m_ImGui->RemoveTexture(m_TerrainMap.texture);
    if (m_TerrainMap.pending) {
        m_Ctx.renderer.GetUploader().Flush(); // its copy may still be recorded
        m_Ctx.renderer.DeferRelease(std::move(m_TerrainMap.pending));
    }
    if (m_TerrainMap.image)
        m_Ctx.renderer.DeferRelease(std::move(m_TerrainMap.image));
    m_TerrainMap = {};
}

} // namespace Engine
