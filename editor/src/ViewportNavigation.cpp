// Moving in the viewport: the editor camera, and the figure that Play controls.
#include "Editor/Editor.h"

#include "Editor/FileDialog.h"

#include "Engine/Core/Input.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/SceneRenderer.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Script/ScriptNodes.h"
#include "Engine/Script/ScriptSystem.h"
#include "Editor/UiTheme.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <array>
#include <string>
#include <string_view>

namespace Engine {

namespace {
constexpr float kHintPractice = 20.0f;   // seconds of moving after which the hint hides itself
constexpr float kGroundSearch = 1000.0f; // below the camera, for the temporary figure
constexpr float kGroundRetry  = 10.0f;   // seconds: streamed levels bring their ground after Play
constexpr const char* kNoGroundForOwn = "no solid ground below the camera: the figure starts at its usual place";
constexpr float kFallLimit    = 100.0f;  // below its start: the temporary figure is put back

bool AltDown(const Input& input) { return input.IsKeyDown(Key::LeftAlt) || input.IsKeyDown(Key::RightAlt); }
bool CtrlDown(const Input& input) { return input.IsKeyDown(Key::LeftControl) || input.IsKeyDown(Key::RightControl); }

bool AnyMoveKey(const Input& input)
{
    using enum Keys::Command;
    for (int key : {Key::W, Key::A, Key::S, Key::D, Key::C, Key::Up, Key::Down, Key::Left, Key::Right}) // the figure's, too
        if (input.IsKeyDown(key))
            return true;
    return std::ranges::any_of(std::array{MoveForward, MoveBack, MoveLeft, MoveRight, MoveUp, MoveDown}, [&](Keys::Command c) { return Keys::Held(c, input); });
}
} // namespace

void Editor::RegisterViewportSettings(ViewportOptions& options)
{
    ImGuiSettingsHandler handler;
    handler.TypeName   = "Viewport";
    handler.TypeHash   = ImHashStr("Viewport");
    handler.UserData   = &options;
    handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler* h, const char*) { return h->UserData; };
    handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line) {
        ViewportOptions&       o = *static_cast<ViewportOptions*>(entry);
        const std::string_view text(line);
        const auto             equals = text.find('=');
        if (equals == std::string_view::npos)
            return;
        const std::string_view key   = text.substr(0, equals);
        const float            value = std::strtof(line + equals + 1, nullptr);
        if (!std::isfinite(value))
            return;
        if (key == "Hint")
            o.hint = value != 0.0f;
        else if (key == "PlayFigure")
            o.figure = value != 0.0f;
        else if (key == "Practice")
            o.practice = std::clamp(value, 0.0f, kHintPractice);
    };
    handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* out) {
        const ViewportOptions& o = *static_cast<const ViewportOptions*>(h->UserData);
        out->appendf("[%s][Controls]\nHint=%d\nPlayFigure=%d\nPractice=%.0f\n\n", h->TypeName, o.hint ? 1 : 0, o.figure ? 1 : 0,
                     static_cast<double>(o.practice));
    };
    ImGui::AddSettingsHandler(&handler);
}

glm::vec3 Editor::NavigationPivot(bool selection) const
{
    if (const Entity primary = Selected(); selection && primary != NullEntity && m_Ctx.scene.GetRegistry().Valid(primary)) {
        if (const std::optional<Aabb> bounds = SelectionBounds())
            return (bounds->min + bounds->max) * 0.5f;
        return m_Ctx.scene.GetRegistry().Get<WorldTransform>(primary).matrix[3];
    }
    const glm::vec3 origin  = m_Ctx.camera.position;
    const glm::vec3 forward = m_Ctx.camera.Forward();
    if (m_Ctx.camera.viewHeight > 0.0f) // these cameras stand far away from what they show
        return DropPoint({origin, forward}, true);
    const auto      hit     = m_Ctx.sceneRenderer.Spatial().Raycast(origin, forward, 10000.0f);
    return origin + forward * (hit ? std::max(hit->distance, 0.1f) : std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f);
}

void Editor::UpdateCamera(Input& input, float dt)
{
    ChooseCameraKey(input);
    const bool ctrl = CtrlDown(input);
    if (ctrl)
        m_NavKeysBlocked = true; // Ctrl+D is Duplicate, not a step to the right - also when Ctrl is let go first
    else if (!AnyMoveKey(input))
        m_NavKeysBlocked = false;

    if (UpdateFigure(input, dt))
        return;

    using Drag             = CameraNavigation::Drag;
    FlyCamera&       camera  = m_Ctx.camera;
    const ImGuiIO&   io      = ImGui::GetIO();
    const bool       playing = m_PlayState == PlayState::Playing;
    CameraNavigation nav;

    const int button = m_NavDrag == Drag::Look ? MouseButton::Right : m_NavDrag == Drag::Pan ? m_NavPanButton : MouseButton::Left;
    if (m_NavDrag != Drag::None && !input.IsMouseDown(button))
        m_NavDrag = Drag::None;
    if (m_NavDrag != Drag::None) {
        nav.mouse = input.MouseDelta();
    } else if (m_ViewportHovered) { // a drag starts over the viewport and then goes on anywhere
        if (input.WasMousePressed(MouseButton::Right) && input.IsMouseDown(MouseButton::Right))
            m_NavDrag = Drag::Look;
        else if (input.WasMousePressed(MouseButton::Middle) && input.IsMouseDown(MouseButton::Middle))
            m_NavDrag = Drag::Pan;
        else if (AltDown(input) && !playing && input.WasMousePressed(MouseButton::Left) && input.IsMouseDown(MouseButton::Left))
            m_NavDrag = Drag::Orbit;
        if (m_NavDrag != Drag::None) {
            if (m_NavDrag == Drag::Look && camera.viewHeight > 0.0f) {
                m_NavDrag = Drag::Pan; // nothing to look around for; Alt + drag still turns the view
                m_NavPanButton = MouseButton::Right;
            } else {
                m_NavPanButton = MouseButton::Middle;
            }
            m_NavPivot      = NavigationPivot(m_NavDrag == Drag::Orbit);
            m_FocusViewport = 1; // the keys work from now on, too
        }
    }
    camera.SetCaptured(input, m_Ctx.window, m_NavDrag != Drag::None);
    nav.drag           = m_NavDrag;
    nav.pivot          = m_NavPivot;
    nav.viewportHeight = m_ViewportRect.w;
    if (m_ViewportHovered || m_NavDrag != Drag::None)
        nav.wheel = input.ScrollDelta();

    // Keys: with the viewport focused, or while looking around. A playing scene keeps them.
    const bool typing = io.WantTextInput || ImGui::IsAnyItemActive() || m_FileDialog->IsOpen();
    const bool looking = m_NavDrag == Drag::Look || (m_NavDrag == Drag::Pan && m_NavPanButton == MouseButton::Right && !playing); // right button
    if ((looking || (m_ViewportFocused && !typing && !playing)) && !m_NavKeysBlocked && !AltDown(input)) {
        using enum Keys::Command;
        const auto axis = [&](int positive, int negative) {
            return (input.IsKeyDown(positive) ? 1.0f : 0.0f) - (input.IsKeyDown(negative) ? 1.0f : 0.0f);
        };
        const auto held = [&](Keys::Command positive, Keys::Command negative) {
            return (Keys::Held(positive, input) ? 1.0f : 0.0f) - (Keys::Held(negative, input) ? 1.0f : 0.0f);
        };
        if (looking || !Keys::MoveOnlyWithMouse())
            nav.move = {held(MoveRight, MoveLeft), held(MoveUp, MoveDown), held(MoveForward, MoveBack)};
        const glm::vec2 arrows{axis(Key::Right, Key::Left), axis(Key::Up, Key::Down)};
        if (!playing && camera.viewHeight > 0.0f) // 2D: they move, too
            nav.move += glm::vec3(arrows, 0.0f);
        else if (!playing)
            nav.turn = arrows;
        nav.fast = input.IsKeyDown(Key::LeftShift) || input.IsKeyDown(Key::RightShift);
    }
    const glm::vec3 before = camera.position;
    camera.Navigate(nav, dt);
    if (m_ViewportOptions.hint && camera.position != before) {
        m_ViewportOptions.practice += std::clamp(dt, 0.0f, 0.1f);
        if (m_ViewportOptions.practice >= kHintPractice) { // learned: Show > Controls brings it back
            m_ViewportOptions.hint = false;
            ImGui::MarkIniSettingsDirty();
        }
    }
}

bool Editor::UpdateFigure(Input& input, float dt)
{
    const bool running = m_Ctx.physics && m_PlayState == PlayState::Playing && !(m_Ctx.scripts && m_Ctx.scripts->DebugPaused());
    if (running && m_FigureHome) {
        WaitForGround(dt);
    } else if (running && !m_FigureProblem.empty() && m_FigureRetry > 0.0f) {
        m_FigureRetry -= dt;
        SpawnPlayFigure();
    }
    if (running && m_PlayFigure != NullEntity && m_Player.Camera() != NullEntity && m_Ctx.scene.FindPrimaryCamera() != m_Player.Camera())
        DropPlayFigureIfNotNeeded(); // a blueprint shows its own view: the game has a camera
    const Entity figure = running ? PlayerControl::Find(m_Ctx.scene, m_Player.Figure()) : NullEntity;
    if (figure == NullEntity) {
        if (m_FigureActive) { // paused, stopped at a breakpoint or destroyed: the editor camera is free from here
            if (running)
                (void)m_Player.Update(m_Ctx.scene, *m_Ctx.physics, {}, dt); // gone for good: what it showed goes, too
            else
                m_Player.Halt(*m_Ctx.physics);
            m_FigureActive = false;
        }
        return false;
    }
    const bool blocked = m_UiSystem.HasInteractive(m_Ctx.scene); // a game menu needs the cursor
    bool       captured = m_Ctx.camera.IsCaptured();
    if (!m_FigureActive) {
        m_FigureActive  = true;
        m_NavDrag       = CameraNavigation::Drag::None;
        m_FocusViewport = 1;
        if (!m_EditCamera)
            m_EditCamera = m_Ctx.camera;
        captured = true;
    } else if (!captured && m_ViewportHovered &&
               (input.WasMousePressed(MouseButton::Left) || input.WasMousePressed(MouseButton::Right))) {
        captured        = true;
        m_FocusViewport = 1;
    }
    if (blocked || input.WasKeyPressed(Key::Escape) || !PlayerControl::UsesMouse(m_Ctx.scene, figure))
        captured = false;
    const bool look = captured && m_Ctx.camera.IsCaptured(); // the first frame's motion still moved the cursor
    m_Ctx.camera.SetCaptured(input, m_Ctx.window, captured);

    const ImGuiIO& io       = ImGui::GetIO();
    // Captured: Ctrl is a key like any other (only Play is a shortcut then).
    const bool     keyboard = captured || (m_ViewportFocused && !io.WantTextInput && !ImGui::IsAnyItemActive() && !m_NavKeysBlocked);
    const bool     buttons  = look || (!blocked && m_ViewportHovered && !PlayerControl::UsesMouse(m_Ctx.scene, figure));
    const float    sensitivity = m_Ctx.scene.GetRegistry().Get<PlayerController>(figure).mouseSensitivity;
    const PlayerInput wish     = PlayerControl::Read(input, sensitivity, {.mouse = look, .buttons = buttons, .keyboard = keyboard, .menu = blocked}, dt, &m_PlayInput);
    (void)m_Player.Update(m_Ctx.scene, *m_Ctx.physics, wish, dt, m_Ctx.ai);

    if (figure == m_PlayFigure) {
        const glm::vec3 position = m_Ctx.scene.GetTransform(figure).position;
        const auto      state    = m_Ctx.physics->GetCharacterState(figure);
        if (position.y < m_PlayFigureSpawn.y - kFallLimit && !(state && state->onGround) &&
            !m_Ctx.physics->Raycast(position, glm::vec3(0.0f, -1.0f, 0.0f), kGroundSearch)) // walked off the edge of the world
            m_Ctx.scene.EditTransform(figure).position = m_PlayFigureSpawn;
    }
    if (m_ViewportOptions.hint && glm::length(wish.move) > 0.0f)
        m_ViewportOptions.practice = std::min(m_ViewportOptions.practice + std::clamp(dt, 0.0f, 0.1f), kHintPractice);
    return true;
}

bool Editor::SceneMovesItself()
{
    const Registry& registry = m_Ctx.scene.GetRegistry();
    bool            scripts = false, characters = false, camera = false;
    m_Ctx.scene.GetRegistry().ViewOf<ScriptComponent>().Each([&](Entity, const ScriptComponent&) { scripts = true; });
    if (!scripts)
        return false;
    m_Ctx.scene.GetRegistry().ViewOf<CharacterController>().Each([&](Entity e, const CharacterController&) {
        const NavAgent* agent = registry.TryGet<NavAgent>(e); // walks by itself: not the player
        characters |= e != m_PlayFigure && !(agent && agent->driveCharacter);
    });
    m_Ctx.scene.GetRegistry().ViewOf<CameraComponent>().Each([&](Entity e, const CameraComponent&) {
        for (; e != NullEntity; e = registry.Get<Hierarchy>(e).parent) // carried by something scripted
            camera |= registry.Has<ScriptComponent>(e);
    });
    return characters || camera;
}

void Editor::BeginFigure(const FlyCamera& from)
{
    m_PlayFigure = NullEntity;
    m_FigureProblem.clear();
    m_FigureFrom  = from;
    m_FigureRetry = kGroundRetry;
    if (!m_Ctx.physics)
        return;
    m_FigureHome.reset();
    if (const Entity own = PlayerControl::Find(m_Ctx.scene); m_PlayStart == PlayStart::Camera && own != NullEntity && !PlaceFigureBelow(from)) {
        bool streams = false;
        m_Ctx.scene.GetRegistry().ViewOf<LevelStreamingVolume>().Each([&](Entity, const LevelStreamingVolume&) { streams = true; });
        if (streams && m_Ctx.streaming) {
            m_FigureHome = m_Ctx.scene.GetTransform(own);
            WaitForGround(0.0f);
        } else {
            m_FigureProblem = kNoGroundForOwn;
            m_FigureRetry   = 0.0f;
        }
    }
    m_Player.Begin(m_Ctx.scene, *m_Ctx.physics);
    if (m_Player.Figure() == NullEntity) {
        SpawnPlayFigure();
    } else if (m_PlayStart == PlayStart::Camera && (m_FigureProblem.empty() || m_FigureHome)) {
        m_Player.SetView(from.yaw, from.pitch);
        m_Player.UpdateView(m_Ctx.scene, *m_Ctx.physics);
    }
}

void Editor::WaitForGround(float dt)
{
    const Entity figure = PlayerControl::Find(m_Ctx.scene, m_Player.Figure());
    m_FigureRetry -= dt;
    if (figure == NullEntity || PlaceFigureBelow(m_FigureFrom)) {
        m_FigureHome.reset();
        m_FigureProblem.clear();
        m_Status = "Playing";
        return;
    }
    Transform& t = m_Ctx.scene.EditTransform(figure);
    if (m_FigureRetry <= 0.0f) {
        t = *std::exchange(m_FigureHome, std::nullopt);
        m_FigureProblem = kNoGroundForOwn;
        m_Status        = std::string("Playing - ") + kNoGroundForOwn;
    } else { // held at the camera: the levels around it are loaded then
        const Entity parent = m_Ctx.scene.GetRegistry().Get<Hierarchy>(figure).parent;
        t.position = parent != NullEntity ? glm::vec3(glm::inverse(m_Ctx.scene.GetRegistry().Get<WorldTransform>(parent).matrix) * glm::vec4(m_FigureFrom.position, 1.0f))
                                          : m_FigureFrom.position;
        m_FigureProblem = "waiting for the ground below the camera";
    }
    m_Ctx.scene.UpdateTransforms();
    m_Ctx.physics->Sync(m_Ctx.scene);
}

bool Editor::PlaceFigureBelow(const FlyCamera& from)
{
    const Entity figure = PlayerControl::Find(m_Ctx.scene, m_Player.Figure());
    if (figure == NullEntity)
        return false;
    Registry&       registry = m_Ctx.scene.GetRegistry();
    const glm::mat4 world    = registry.Get<WorldTransform>(figure).matrix;
    glm::vec3       at       = from.position;
    if (from.viewHeight > 0.0f && from.Forward().y > -0.9f) // these stand far away: the middle of the image
        at = ViewFocus(m_Ctx.scene, from.GetData(1.0f));
    if (registry.Get<PlayerController>(figure).view == PlayerView::Side)
        at.z = world[3].z; // its plane
    const auto ground = m_Ctx.physics->Raycast(at, glm::vec3(0.0f, -1.0f, 0.0f), kGroundSearch, figure);
    if (!ground)
        return false;
    const Entity    parent = registry.Get<Hierarchy>(figure).parent;
    const glm::vec3 place  = ground->point + glm::vec3(0.0f, 0.02f, 0.0f);
    Transform&      t      = m_Ctx.scene.EditTransform(figure);
    t.position = parent != NullEntity ? glm::vec3(glm::inverse(registry.Get<WorldTransform>(parent).matrix) * glm::vec4(place, 1.0f)) : place;
    if (parent == NullEntity)
        t.rotation = glm::angleAxis(-from.yaw, glm::vec3(0.0f, 1.0f, 0.0f));
    m_Ctx.scene.UpdateTransforms();
    m_Ctx.physics->Sync(m_Ctx.scene);
    return true;
}

void Editor::SpawnPlayFigure()
{
    m_FigureProblem.clear();
    if (!(m_ViewportOptions.figure || m_PlayStart == PlayStart::Camera) || PlayerControl::Find(m_Ctx.scene) != NullEntity || SceneMovesItself())
        return;
    glm::vec3 from = m_FigureFrom.position;
    if (m_FigureFrom.viewHeight > 0.0f && m_FigureFrom.Forward().y > -0.9f) // these stand far away: from the upper edge of the image
        from = ViewFocus(m_Ctx.scene, m_FigureFrom.GetData(1.0f)) + glm::vec3(0.0f, 0.5f * m_FigureFrom.viewHeight, 0.0f);
    const auto ground = m_Ctx.physics->Raycast(from, glm::vec3(0.0f, -1.0f, 0.0f), kGroundSearch);
    if (!ground) {
        m_FigureProblem = "no solid ground below the camera to walk on (give the floor a collider: Add component > Static body)";
        return;
    }
    Registry& registry = m_Ctx.scene.GetRegistry();
    m_PlayFigure       = m_Ctx.scene.CreateEntity("Player (this Play only)");
    m_PlayFigureSpawn  = ground->point + glm::vec3(0.0f, 0.02f, 0.0f);
    Transform& t       = m_Ctx.scene.EditTransform(m_PlayFigure);
    t.position         = m_PlayFigureSpawn;
    t.rotation         = glm::angleAxis(-m_FigureFrom.yaw, glm::vec3(0.0f, 1.0f, 0.0f));
    CharacterController& character = registry.Emplace<CharacterController>(m_PlayFigure);
    PlayerController&    player    = registry.Emplace<PlayerController>(m_PlayFigure);
    player.attackDamage            = kFigureAttack;
    registry.Emplace<Health>(m_PlayFigure, Health{.respawnAfter = 3.0f}); // enemies can be tried out at once
    if (const auto view = ViewOf(m_FigureFrom); m_FigureFrom.viewHeight > 0.0f && view) { // a 2D view: seen like that
        player.view           = *view == EditorView::Side ? PlayerView::Side : *view == EditorView::Above ? PlayerView::Above : PlayerView::Isometric;
        player.viewHeight     = m_FigureFrom.viewHeight;
        character.keepInPlane = *view == EditorView::Side;
    }
    m_Ctx.scene.UpdateTransforms();
    m_Ctx.physics->Sync(m_Ctx.scene);
    (void)m_Player.Update(m_Ctx.scene, *m_Ctx.physics, {}, 0.0f);
    m_Player.SetView(m_FigureFrom.yaw, m_FigureFrom.pitch); // goes on looking where the camera looked
    m_Player.UpdateView(m_Ctx.scene, *m_Ctx.physics);
}

void Editor::DropPlayFigureIfNotNeeded()
{
    Registry& registry = m_Ctx.scene.GetRegistry();
    if (m_PlayFigure == NullEntity || !registry.Valid(m_PlayFigure))
        return;
    const bool otherView = m_Player.Figure() == m_PlayFigure && m_Ctx.scene.FindPrimaryCamera() != m_Player.Camera();
    int figures = 0;
    registry.ViewOf<PlayerController>().Each([&](Entity, const PlayerController&) { ++figures; });
    if (!otherView && figures < 2 && !SceneMovesItself())
        return;
    m_Player.Leave(m_Ctx.scene, *m_Ctx.physics);
    m_Ctx.scene.DestroyEntity(std::exchange(m_PlayFigure, NullEntity));
    m_FigureRetry = 0.0f;
}

void Editor::FollowGameCamera()
{
    const Entity e = m_Ctx.scene.FindPrimaryCamera();
    if (e == NullEntity)
        return;
    const glm::mat4&       world = m_Ctx.scene.GetRegistry().Get<WorldTransform>(e).matrix;
    const CameraComponent& view  = m_Ctx.scene.GetRegistry().Get<CameraComponent>(e);
    const glm::vec3        back(world[2]);
    if (glm::length(back) > 1e-6f)
        m_Ctx.camera.LookAt(m_Ctx.camera.position - back);
    m_Ctx.camera.position  = world[3];
    m_Ctx.camera.fovY      = view.fovY;
    m_Ctx.camera.nearPlane = view.nearPlane;
    m_Ctx.camera.viewHeight = view.parallel ? view.viewHeight : 0.0f;
}

void Editor::DrawControlsHint(float x, float y, float width, float height)
{
    const bool playing = m_PlayState == PlayState::Playing;
    if (!m_ViewportOptions.hint || (playing && m_Ctx.scripts && m_Ctx.scripts->DebugPaused()))
        return;
    using enum Keys::Command;
    const auto  label = [](Keys::Command c) { return std::string(Keys::Label(c)); };
    const auto  keys  = [&](std::initializer_list<Keys::Command> commands) {
        std::string out;
        for (const Keys::Command c : commands)
            if (const std::string key = label(c); !key.empty())
                out += (out.empty() ? "" : " ") + key;
        return out;
    };
    const std::string stop = "     " + label(Keys::Command::Play) + "  stop", move = keys({MoveForward, MoveLeft, MoveBack, MoveRight});
    std::string text;
    if (m_FigureActive) {
        const auto figure = [&](const char* action) { // the first key of the keyboard or mouse
            const InputActionBinding* binding = m_PlayInput.FindAction(action);
            if (!binding)
                binding = &*std::ranges::find(FigureActions(), action, &InputActionBinding::name);
            for (const std::string& key : binding->keys)
                if (!IsGamepadKey(key))
                    return key == "LeftShift" ? std::string("Shift") : KeyLabel(key);
            return std::string("-");
        };
        const std::string sides = figure("Figure Left") + " " + figure("Figure Right"), run = "     " + figure("Figure Run") + "  run     ";
        const std::string walk  = figure("Figure Forward") + " " + figure("Figure Left") + " " + figure("Figure Back") + " " + figure("Figure Right") + "  walk     " +
                                 figure("Figure Jump") + "  jump" + run + figure("Figure Crouch") + "  crouch";
        const auto* player = m_Ctx.scene.GetRegistry().Valid(m_Player.Figure()) ? m_Ctx.scene.GetRegistry().TryGet<PlayerController>(m_Player.Figure()) : nullptr;
        const std::string attack = player && player->attackDamage > 0.0f ? "     " + figure("Figure Attack") + "  attack" : "";
        text = walk + attack + "     " + (m_Ctx.camera.IsCaptured() ? "Mouse  look     Esc  free the mouse" : "Click  look with the mouse     Arrow keys  look") + stop;
        if (player && player->view == PlayerView::Side)
            text = sides + "  walk     " + figure("Figure Jump") + " or " + figure("Figure Forward") + "  jump" + run + figure("Figure Back") + "  crouch" + attack + stop;
        else if (player && player->view != PlayerView::ThreeD)
            text = walk + attack + stop;
    } else if (playing) {
        text = "Right mouse button + " + move + "  fly" + stop;
        if (!m_FigureProblem.empty())
            text = "No figure: " + m_FigureProblem + "\n" + text;
    } else {
        const std::string only  = Keys::MoveOnlyWithMouse() ? "Right mouse button + " : "";
        const std::string tools = keys({ToolMove, ToolRotate, ToolScale}) + "  tools", focus = label(Focus) + "  focus     ";
        text = only + move + "  move     " + keys({MoveDown, MoveUp}) + "  down / up     Shift  faster     Right mouse button or arrow keys  look     Wheel  forward / back"
               "     Middle button  pan     Alt + left button  orbit     " + focus + tools;
        if (m_Ctx.camera.viewHeight > 0.0f)
            text = (Keys::MoveOnlyWithMouse() ? std::string("Right mouse button  move     Wheel  zoom     ") : move + " or right mouse button  move     Wheel  zoom     ") + focus +
                   tools + "     Pictures: drag them from Content into the view";
        if (TileToolActive())
            text = "Left mouse button  paint     Ctrl + left  erase     Right mouse button  move     Wheel  zoom     Esc  stop painting";
        if (!m_ViewportFocused && !m_Ctx.camera.IsCaptured())
            text = "Click into the view to move:  " + text;
    }
    const float  pad  = Ui::Px(8.0f);
    const float  wrap = std::max(width - 6.0f * pad, 1.0f);
    const ImVec2 size = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrap);
    if (size.y + 6.0f * pad > 0.4f * height)
        return; // a small viewport shows the scene
    ImDrawList*  list = ImGui::GetWindowDrawList();
    const ImVec2 at(x + (width - size.x) * 0.5f, y + height - size.y - 3.0f * pad);
    list->AddRectFilled(ImVec2(at.x - 1.5f * pad, at.y - pad), ImVec2(at.x + size.x + 1.5f * pad, at.y + size.y + pad),
                        IM_COL32(18, 18, 18, 190), pad);
    list->AddText(ImGui::GetFont(), ImGui::GetFontSize(), at, IM_COL32(205, 205, 205, 255), text.c_str(), nullptr, wrap);
}

} // namespace Engine
