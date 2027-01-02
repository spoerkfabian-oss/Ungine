// Bounced light in the editor: settings, computing it beforehand, the file next to the scene.
#include "Editor/Editor.h"
#include "Editor/UiTheme.h"

#include "Engine/Core/Log.h"
#include "Engine/Core/Platform.h"
#include "Engine/Renderer/Gi.h"
#include "Engine/Renderer/SceneRenderer.h"

#include <imgui.h>

#include <array>
#include <cfloat>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <utility>

namespace Engine {

void Editor::LoadBouncedLight(const std::filesystem::path& scene)
{
    m_Ctx.sceneRenderer.CancelGiBake();
    std::string error;
    m_BakedGi     = scene.empty() ? nullptr : LoadBakedGi(GiFileFor(scene), &error);
    m_BakedGiFile = m_BakedGi ? GiFileFor(scene) : std::filesystem::path{};
    if (!error.empty())
        ENGINE_WARN("Bounced light of '{}': {}", PathToUtf8(scene.filename()), error);
    m_Ctx.sceneRenderer.SetBakedGi(m_BakedGi);
}

void Editor::SaveBouncedLight(const std::filesystem::path& scene)
{
    const std::filesystem::path file = GiFileFor(scene);
    if (!m_BakedGi || file == m_BakedGiFile)
        return;
    std::string error;
    if (SaveBakedGi(file, *m_BakedGi, &error))
        m_BakedGiFile = file;
    else
        ENGINE_WARN("Bounced light: cannot save '{}': {}", PathToUtf8(file), error);
}

void Editor::UpdateBouncedLight()
{
    SceneRenderer& sr = m_Ctx.sceneRenderer;
    if (std::optional<BakedGi> baked = sr.TakeGiBake()) {
        m_BakedGi = std::make_shared<const BakedGi>(std::move(*baked));
        m_BakedGiFile.clear();
        sr.SetBakedGi(m_BakedGi);
        m_Status = "Bounced light computed (save the scene to keep it)";
        if (!m_ScenePath.empty()) {
            SaveBouncedLight(m_ScenePath);
            m_Status = m_BakedGiFile.empty() ? "Bounced light computed, but not saved (see log)" : "Bounced light computed: " + PathToUtf8(m_BakedGiFile.filename());
        }
    }
}

void Editor::DrawBouncedLightSettings()
{
    if (!Ui::Header("Bounced light", ImGuiTreeNodeFlags_DefaultOpen))
        return;
    SceneRenderer& sr = m_Ctx.sceneRenderer;
    GiSettings&    gi = sr.gi;
    struct Choice {
        GiMethod    method;
        const char *name, *help;
    };
    static constexpr std::array<Choice, 4> kChoices{{{GiMethod::Off, "Off", "Every place gets the same light from the sky."},
                                                     {GiMethod::Live, "Live, every PC", "Follows moving lights and things at once. Works on every graphics card."},
                                                     {GiMethod::RayTracing, "Live, with ray tracing", "Finer and quicker, on graphics cards with ray tracing. Others show \"Live, every PC\"."},
                                                     {GiMethod::Baked, "Computed beforehand", "Costs next to nothing in the game. Does not follow moving lights and things."}}};
    const auto row = [](const char* label) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-FLT_MIN);
    };
    const auto tip = [](const char* text) {
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", text);
    };
    const Choice& now = kChoices[static_cast<std::size_t>(gi.method)];
    if (!ImGui::BeginTable("bouncedLight", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_BordersInnerV))
        return;
    ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch, 0.4f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.6f);
    row("Method");
    if (ImGui::BeginCombo("##giMethod", now.name)) {
        for (const Choice& c : kChoices) {
            if (ImGui::Selectable(c.name, c.method == gi.method))
                gi.method = c.method;
            tip(c.help);
        }
        ImGui::EndCombo();
    }
    tip(now.help);
    if (gi.method != GiMethod::Off) {
        row("Strength");
        ImGui::SliderFloat("##giStrength", &gi.intensity, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        tip("1 is how light behaves; more is a style.");
        row("Distance of points");
        ImGui::SliderFloat("##giSpacing", &gi.spacing, 0.25f, 8.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
        tip("Light is measured at points in a grid. Closer together: finer, but more work. Good: about the thickness of a small room's doors, 1 to 2 m.");
    }
    if (gi.method == GiMethod::Live || gi.method == GiMethod::RayTracing) {
        row("Reach");
        ImGui::SliderFloat("##giReach", &gi.distance, 4.0f, 100.0f, "%.0f m", ImGuiSliderFlags_AlwaysClamp);
        tip("So far around the camera. Farther away only the sky lights.");
        row("Work per picture");
        int probes = static_cast<int>(gi.probesPerFrame);
        if (ImGui::SliderInt("##giWork", &probes, 64, 4096, "%d points", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic))
            gi.probesPerFrame = static_cast<std::uint32_t>(probes);
        tip("More: follows changes faster, costs more time.");
    }
    ImGui::EndTable();

    if (gi.method == GiMethod::RayTracing && !sr.SupportsRayTracing())
        Ui::Hint("This graphics card has no ray tracing: shown like \"Live, every PC\".");
    if (gi.method == GiMethod::Baked || sr.GiBaking()) {
        if (sr.GiBaking()) {
            const float done = sr.GiBakeProgress();
            ImGui::ProgressBar(done, ImVec2(-FLT_MIN, 0.0f), done > 0.0f ? std::format("{:.0f} %", 100.0 * static_cast<double>(done)).c_str() : "Preparing");
            if (ImGui::Button("Cancel##gi"))
                sr.CancelGiBake();
        } else {
            ImGui::BeginDisabled(m_PlayState != PlayState::Edit);
            if (ImGui::Button(m_BakedGi ? "Compute again" : "Compute now"))
                sr.StartGiBake();
            ImGui::EndDisabled();
            if (!sr.GiBakeError().empty())
                Ui::Hint(("Not computed: " + sr.GiBakeError()).c_str());
            else if (!m_BakedGi)
                Ui::Hint("Nothing computed yet: only the sky lights.");
            else
                Ui::Hint("Compute again after you changed lights or moved walls.");
        }
    }
    if (gi.method != GiMethod::Off && sr.Stats().gi.probes > 0)
        ImGui::TextDisabled("%u points, %u updated, %u things, %u triangles", sr.Stats().gi.probes, sr.Stats().gi.updated, sr.Stats().gi.instances,
                            sr.Stats().gi.triangles);
}

} // namespace Engine
