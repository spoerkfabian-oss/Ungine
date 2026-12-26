// The editor's 2D side: views without perspective, placing pictures, picking and outlining them.
#include "Editor/Editor.h"

#include "Engine/Assets/AssetManager.h"
#include "Engine/Core/Platform.h"
#include "Engine/ECS/Registry.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/Camera.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Sprites/Sprite.h"

#include <glm/gtc/constants.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>

namespace Engine {

namespace {
constexpr float kDefaultViewHeight = 12.0f;
constexpr float kViewDistance      = 100.0f; // of views without perspective: nothing in front is cut off
} // namespace

std::optional<EditorView> Editor::CurrentView() const
{
    const FlyCamera& camera = m_Ctx.camera;
    if (camera.viewHeight <= 0.0f)
        return EditorView::Perspective;
    const auto near = [](float a, float b) { return std::abs(std::remainder(a - b, glm::two_pi<float>())) < 0.01f; };
    if (camera.pitch < -glm::radians(85.0f))
        return EditorView::Above;
    if (near(camera.yaw, 0.0f) && near(camera.pitch, 0.0f))
        return EditorView::Side;
    if (near(camera.yaw, glm::radians(45.0f)) && near(camera.pitch, glm::radians(-30.0f)))
        return EditorView::Isometric;
    return std::nullopt; // turned by hand
}

void Editor::SetView(EditorView view)
{
    if (CurrentView() == view)
        return;
    FlyCamera&       camera = m_Ctx.camera;
    const CameraPose before = CaptureCameraPose();
    const glm::vec3  pivot  = NavigationPivot(true); // stays in the middle of the image
    const float      away   = std::max(glm::distance(pivot, camera.position), 1.0f);
    const float      seen   = 2.0f * std::tan(camera.fovY * 0.5f) * away; // at the pivot, with perspective
    float            distance = kViewDistance;
    switch (view) {
    case EditorView::Perspective:
        distance          = std::clamp(camera.viewHeight / (2.0f * std::tan(camera.fovY * 0.5f)), 1.0f, 1000.0f);
        camera.viewHeight = 0.0f;
        break;
    case EditorView::Side: camera.yaw = camera.pitch = 0.0f; break;
    case EditorView::Above:
        camera.yaw   = 0.0f;
        camera.pitch = -glm::half_pi<float>(); // Navigate keeps it a little below that
        break;
    case EditorView::Isometric:
        camera.yaw   = glm::radians(45.0f);
        camera.pitch = glm::radians(-30.0f);
        break;
    }
    if (view != EditorView::Perspective && camera.viewHeight <= 0.0f)
        camera.viewHeight = std::isfinite(seen) ? std::clamp(seen, 1.0f, 1000.0f) : kDefaultViewHeight;
    camera.ClampPitch();
    camera.position = pivot - camera.Forward() * distance;
    PushCameraJump("Change the view", before);
}

Entity Editor::CreateSpriteEntity(const std::filesystem::path& image, const glm::vec3& position)
{
    const std::string name   = image.empty() ? std::string("Sprite") : PathToUtf8(image.stem());
    const Entity      entity = m_Ctx.scene.CreateEntity(name);
    Transform&        t      = m_Ctx.scene.EditTransform(entity);
    t.position               = position;
    Sprite sprite;
    if (!image.empty())
        sprite.image = PathToUtf8(image.lexically_normal());
    // As it is seen now: standing in the view from the side, lying in the one from above, else facing the viewer.
    const auto view = CurrentView();
    if (view == EditorView::Above)
        t.rotation = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
    else if (view != EditorView::Side)
        sprite.facing = SpriteFacing::Upright;
    if (view != EditorView::Side && view != EditorView::Above)
        sprite.pivot = {0.5f, 0.0f}; // stands on the ground
    m_Ctx.scene.GetRegistry().Emplace<Sprite>(entity, std::move(sprite));
    const Entity roots[] = {entity};
    PushCreated("Create sprite", roots);
    Select(entity);
    return entity;
}

std::optional<Entity> Editor::PickSprite(const ViewRay& ray) const
{
    // The frontmost one as drawn, unless something solid stands before it.
    const auto quads = m_Ctx.sceneRenderer.Sprites();
    for (std::size_t i = quads.size(); i-- > 0;) {
        const Registry& registry = m_Ctx.scene.GetRegistry();
        if (!registry.Valid(quads[i].entity) || !registry.Has<Sprite>(quads[i].entity))
            continue;
        const auto hit = RaycastSprite(quads[i], ray);
        if (!hit)
            continue;
        const auto mesh = m_Ctx.sceneRenderer.Spatial().Raycast(ray.origin, ray.direction, hit->distance);
        if (!mesh || mesh->distance >= hit->distance)
            return quads[i].entity;
    }
    return std::nullopt;
}

void Editor::DrawSpriteOverlay(float x, float y, float width, float height)
{
    const CameraData camera   = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const glm::mat4  viewProj = camera.projection * camera.view;
    ImDrawList*      list     = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);
    for (const SpriteQuad& quad : m_Ctx.sceneRenderer.Sprites()) {
        if (!IsSelected(quad.entity))
            continue;
        ImVec2 corners[4];
        bool   visible = true;
        const auto points = quad.Corners();
        for (int i = 0; i < 4; ++i) {
            const glm::vec4 clip = viewProj * glm::vec4(points[static_cast<std::size_t>(i)], 1.0f);
            visible &= clip.w > 1e-4f;
            if (visible)
                corners[i] = ImVec2(x + (clip.x / clip.w * 0.5f + 0.5f) * width, y + (0.5f - clip.y / clip.w * 0.5f) * height);
        }
        if (visible)
            list->AddPolyline(corners, 4, IM_COL32(255, 160, 40, 255), 2.0f, ImDrawFlags_Closed);
    }
    list->PopClipRect();
}

} // namespace Engine
