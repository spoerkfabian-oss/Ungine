// Enemies: the behavior window (the indented list of a .ubehavior), the viewport overlay of what
// they see and know, and Add > Enemy.
#include "AssetWindow.h"
#include "Editor/Editor.h"
#include "Editor/UiTheme.h"
#include "ViewportProjector.h"

#include "Engine/AI/AiWorld.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Core/MathUtil.h"
#include "Engine/Core/Platform.h"
#include "Engine/Core/Project.h"
#include "Engine/Scene/Scene.h"
#include "Engine/Scene/SceneSerializer.h"

#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Engine {

namespace fs = std::filesystem;

namespace {

constexpr const char* kEntryPayload = "UNGINE_BEHAVIOR_ENTRY"; // its number in the list

struct KindText {
    const char* name;
    const char* help;
};
constexpr std::array<KindText, kBehaviorKindCount> kKindTexts{{
    {"First that works", "Runs the first entry below it, from the top, that can run. A higher entry interrupts a lower one"},
    {"One after another", "Runs the entries below it in their order; ends when one of them fails"},
    {"Random", "Runs one of the entries below it by chance"},
    {"Move", "Walks to the target, a noise, home or somewhere around home"},
    {"Patrol", "Walks from place to place, for ever"},
    {"Wait", "Stands still"},
    {"Look around", "Turns left and right; looks at the target when it sees it"},
    {"Attack", "Turns to the target and hits it"},
    {"Face the target", "Turns to the target"},
    {"Flee", "Walks away from the target"},
    {"Blueprint event", "Runs a custom event of the entity's Blueprint"},
    {"Remember a value", "Stores a number that conditions can ask for"},
}};
constexpr std::array<const char*, kBehaviorGoalCount>  kGoalTexts{"The target (or where it was last)", "The last noise", "Home (where it started)",
                                                                  "Somewhere around home"};
constexpr std::array<const char*, kBehaviorCheckCount> kCheckTexts{
    "Sees a target", "Knows of a target", "Heard a noise", "Was hit", "Target is near", "Health is low", "Remembered value", "By chance", "Pause since last time"};

const KindText& TextOf(BehaviorKind kind) { return kKindTexts[std::min(static_cast<std::size_t>(kind), kKindTexts.size() - 1)]; }

// 1.50 -> "1.5"
std::string Short(float value)
{
    std::string text = std::format("{:.2f}", value);
    text.erase(text.find_last_not_of('0') + 1);
    if (text.ends_with('.'))
        text.pop_back();
    return text;
}

std::string Describe(const BehaviorCondition& c)
{
    const std::string n = Short(c.number);
    switch (c.check) {
    case BehaviorCheck::SeesTarget: return c.negate ? "sees no target" : "sees a target";
    case BehaviorCheck::KnowsTarget: return c.negate ? "knows of no target" : "knows of a target";
    case BehaviorCheck::HeardNoise: return c.negate ? "heard nothing" : "heard a noise";
    case BehaviorCheck::WasHit: return (c.negate ? "was not hit for " : "was hit in the last ") + n + " s";
    case BehaviorCheck::TargetWithin: return (c.negate ? "target not within " : "target within ") + n + " m";
    case BehaviorCheck::HealthBelow: return (c.negate ? "health not below " : "health below ") + n + " %";
    case BehaviorCheck::Value: return (c.negate ? "not " : "") + (c.name.empty() ? std::string("(value)") : c.name) + " " + ToString(c.compare) + " " + n;
    case BehaviorCheck::Chance: return Short(c.negate ? 100.0f - c.number : c.number) + " % chance";
    case BehaviorCheck::Cooldown: return (c.negate ? "within " : "after a pause of ") + n + " s";
    }
    return {};
}

std::string Describe(const BehaviorNode& node)
{
    const auto  speed = node.speed > 0.0f ? ", " + Short(node.speed) + " m/s" : std::string();
    std::string text  = TextOf(node.kind).name;
    switch (node.kind) {
    case BehaviorKind::Move:
        switch (node.goal) {
        case BehaviorGoal::Target: text = "Go to the target"; break;
        case BehaviorGoal::Noise: text = "Go to the noise"; break;
        case BehaviorGoal::Home: text = "Go home"; break;
        case BehaviorGoal::Random: text = "Go somewhere within " + Short(node.distance) + " m of home"; break;
        }
        return text + speed;
    case BehaviorKind::Patrol:
        return (node.name.empty() ? "Patrol within " + Short(node.distance) + " m" : "Patrol along '" + node.name + "'") + speed;
    case BehaviorKind::Wait: return "Wait " + Short(node.seconds) + " s";
    case BehaviorKind::LookAround: return "Look around for " + Short(node.seconds) + " s";
    case BehaviorKind::Attack: return "Attack: " + Short(node.damage) + " damage within " + Short(node.distance) + " m";
    case BehaviorKind::Flee: return "Flee " + Short(node.distance) + " m away" + speed;
    case BehaviorKind::Event: return "Blueprint event '" + node.name + "'";
    case BehaviorKind::SetValue: return "Remember " + (node.name.empty() ? std::string("(value)") : node.name) + " = " + Short(node.number);
    default: return text;
    }
}

bool KindMenu(BehaviorKind& chosen)
{
    bool result = false;
    for (std::size_t i = 0; i < kBehaviorKindCount; ++i) {
        const auto kind = static_cast<BehaviorKind>(i);
        if (kind == BehaviorKind::Move)
            ImGui::Separator();
        if (ImGui::MenuItem(TextOf(kind).name)) {
            chosen = kind;
            result = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", TextOf(kind).help);
    }
    return result;
}

template <class E, std::size_t N>
bool EnumCombo(const char* label, E& value, const std::array<const char*, N>& names)
{
    bool changed = false;
    if (ImGui::BeginCombo(label, names[std::min(static_cast<std::size_t>(value), N - 1)])) {
        for (std::size_t i = 0; i < N; ++i)
            if (ImGui::Selectable(names[i], static_cast<std::size_t>(value) == i)) {
                value   = static_cast<E>(i);
                changed = true;
            }
        ImGui::EndCombo();
    }
    return changed;
}

} // namespace

bool Editor::SaveBehaviorWindow()
{
    std::string error;
    if (!SaveBehavior(m_Behavior.File(), m_Behavior.state, &error)) {
        m_Status = error;
        return false;
    }
    m_Behavior.MarkSaved();
    m_Status = "Saved " + PathToUtf8(m_Behavior.File().filename()); // running enemies reload it
    return true;
}

void Editor::AssignBehavior(Entity entity, const fs::path& behavior)
{
    Registry& r = m_Ctx.scene.GetRegistry();
    if (!r.Valid(entity) || IsStreamed(entity))
        return;
    std::error_code ec;
    std::string     before = SnapshotEntityState(m_Ctx.scene, entity);
    BehaviorTree    tree   = r.Has<BehaviorTree>(entity) ? r.Get<BehaviorTree>(entity) : BehaviorTree{};
    tree.file              = PathToUtf8(fs::absolute(behavior, ec).lexically_normal());
    r.EmplaceOrReplace<BehaviorTree>(entity, std::move(tree));
    if (!r.Has<AiSenses>(entity))
        r.Emplace<AiSenses>(entity);
    PushStateChange("Assign behavior", {StateEdit{UuidOf(entity), std::move(before)}});
}

bool Editor::DrawBehavior()
{
    ImGui::SetNextWindowSize(Ui::WindowSize(820.0f, 460.0f), ImGuiCond_FirstUseEver);
    const std::string title = "Behavior" + std::string(m_Behavior.Dirty() ? " *" : "") + "###behavior";
    if (!ImGui::Begin(title.c_str(), &m_ShowBehavior)) {
        ImGui::End();
        return false;
    }
    if (!m_Behavior.IsOpen()) {
        ImGui::TextDisabled("Open a behavior in the Content browser, or make one there: New > Behavior.");
        ImGui::End();
        return false;
    }

    // Whose run it shows: the selected entity, the last one, else the first with this behavior.
    std::vector<std::uint8_t> status;
    std::string               watched;
    if (m_Ctx.ai && m_PlayState != PlayState::Edit && !m_Behavior.Dirty()) {
        Registry&           r = m_Ctx.scene.GetRegistry();
        std::vector<Entity> users;
        r.ViewOf<BehaviorTree>().Each([&](Entity e, const BehaviorTree& tree) {
            if (PathFromUtf8(tree.file).lexically_normal() == m_Behavior.File() && m_Ctx.ai->Debug(e))
                users.push_back(e);
        });
        const auto uses = [&](Entity e) { return std::ranges::find(users, e) != users.end(); };
        if (uses(Selected()))
            m_BehaviorWatched = Selected();
        else if (!uses(m_BehaviorWatched))
            m_BehaviorWatched = users.empty() ? NullEntity : users.front();
        if (const AiDebug* debug = m_BehaviorWatched != NullEntity ? m_Ctx.ai->Debug(m_BehaviorWatched) : nullptr;
            debug && debug->status.size() == CountBehaviorNodes(m_Behavior.state.root)) {
            for (const BehaviorStatus s : debug->status)
                status.push_back(static_cast<std::uint8_t>(s));
            const auto name = [&](Entity e) { return r.Valid(e) ? r.Get<Name>(e).value : std::string("?"); };
            watched = name(m_BehaviorWatched) + (debug->target == NullEntity ? std::string(": no target")
                                                 : debug->sees               ? ": sees " + name(debug->target)
                                                                             : ": remembers " + name(debug->target));
        }
    }

    ImGui::BeginDisabled(!m_Behavior.Dirty());
    if (ImGui::Button("Save"))
        (void)SaveBehaviorWindow();
    ImGui::SameLine();
    if (ImGui::Button("Revert"))
        m_Behavior.Revert();
    ImGui::EndDisabled();
    ImGui::SameLine();
    UndoRedoButtons(m_Behavior);
    ImGui::SameLine();
    if (watched.empty())
        ImGui::TextDisabled("%s%s", PathToUtf8(m_Behavior.File().filename()).c_str(),
                            m_PlayState != PlayState::Edit && m_Behavior.Dirty() ? "   (save to see it running)" : "");
    else
        ImGui::TextUnformatted(watched.c_str());

    BehaviorNode& root = m_Behavior.state.root;
    while (!FindBehaviorNode(root, m_BehaviorEntry)) // undone, reverted
        m_BehaviorEntry.pop_back();
    if (ImGui::BeginChild("##list", ImVec2(ImGui::GetContentRegionAvail().x * 0.58f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX))
        DrawBehaviorList(status);
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("##entry", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders)) {
        if (BehaviorNode* node = FindBehaviorNode(root, m_BehaviorEntry))
            DrawBehaviorEntry(*node, m_BehaviorEntry.empty());
    }
    ImGui::EndChild();
    const bool focused = FinishAssetWindow(m_Behavior, [this] { return SaveBehaviorWindow(); });
    ImGui::End();
    return focused;
}

void Editor::DrawBehaviorList(const std::vector<std::uint8_t>& status)
{
    BehaviorNode& root = m_Behavior.state.root;

    // Changes of the list wait until it is drawn.
    enum class Change { None, Add, Move, Remove, Duplicate, Toggle } change = Change::None;
    BehaviorPath subject, group;
    std::size_t  index   = 0;
    BehaviorKind newKind = BehaviorKind::Wait;

    std::vector<BehaviorPath> rows; // in the order of the list, as AiDebug::status
    const auto collect = [&rows](const auto& self, const BehaviorNode& node, const BehaviorPath& path) -> void {
        rows.push_back(path);
        for (std::size_t i = 0; i < node.children.size(); ++i) {
            BehaviorPath child = path;
            child.push_back(i);
            self(self, node.children[i], child);
        }
    };
    collect(collect, root, {});
    // Where an entry added at `path` goes: into a group, behind anything else.
    const auto placeAt = [&](const BehaviorPath& path) {
        const BehaviorNode* node = FindBehaviorNode(root, path);
        if (path.empty() || (node && IsBehaviorGroup(node->kind))) {
            group = path;
            index = node ? node->children.size() : 0;
        } else {
            group = BehaviorPath(path.begin(), path.end() - 1);
            index = path.back() + 1;
        }
    };

    if (ImGui::Button(UNGINE_ICON_TEXT(Ui::Icon::Add, "Add").c_str()))
        ImGui::OpenPopup("add entry");
    if (ImGui::BeginPopup("add entry")) {
        if (KindMenu(newKind)) {
            change = Change::Add;
            placeAt(m_BehaviorEntry);
        }
        ImGui::EndPopup();
    }
    const bool entry = !m_BehaviorEntry.empty();
    ImGui::BeginDisabled(!entry);
    ImGui::SameLine();
    if (ImGui::ArrowButton("##up", ImGuiDir_Up) && entry) { // out of the group at its top
        change  = Change::Move;
        subject = m_BehaviorEntry;
        group   = BehaviorPath(subject.begin(), subject.end() - 1);
        index   = subject.back();
        if (index > 0) {
            --index;
        } else if (!group.empty()) {
            index = group.back();
            group.pop_back();
        } else {
            change = Change::None;
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Up: the higher entry goes first");
    ImGui::SameLine();
    if (ImGui::ArrowButton("##down", ImGuiDir_Down) && entry) {
        change  = Change::Move;
        subject = m_BehaviorEntry;
        group   = BehaviorPath(subject.begin(), subject.end() - 1);
        index   = subject.back() + 2; // behind the next one
        if (const BehaviorNode* parent = FindBehaviorNode(root, group); parent && subject.back() + 1 >= parent->children.size()) {
            if (group.empty()) {
                change = Change::None;
            } else {
                index = group.back() + 1;
                group.pop_back();
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete") && entry) {
        change  = Change::Remove;
        subject = m_BehaviorEntry;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("Right click for more, drag to move");
    ImGui::Separator();

    ImDrawList* draw = ImGui::GetWindowDrawList();
    for (std::size_t row = 0; row < rows.size(); ++row) {
        const BehaviorPath& path = rows[row];
        const BehaviorNode& node = *FindBehaviorNode(root, path);
        ImGui::PushID(static_cast<int>(row));
        const float  indent = Ui::Px(18.0f) * static_cast<float>(path.size());
        const float  line   = ImGui::GetTextLineHeight();
        const ImVec2 start  = ImGui::GetCursorScreenPos();

        std::string conditions;
        for (const BehaviorCondition& c : node.conditions)
            conditions += (conditions.empty() ? "If " : " and ") + Describe(c);
        const float height = line * (conditions.empty() ? 1.0f : 2.0f) + Ui::Px(8.0f);
        const float width  = std::max(ImGui::GetContentRegionAvail().x, Ui::Px(120.0f));
        if (ImGui::Selectable("##row", path == m_BehaviorEntry, ImGuiSelectableFlags_AllowOverlap, ImVec2(width, height)))
            m_BehaviorEntry = path;
        if (!path.empty() && ImGui::BeginDragDropSource()) {
            const int number = static_cast<int>(row);
            ImGui::SetDragDropPayload(kEntryPayload, &number, sizeof number);
            ImGui::TextUnformatted(Describe(node).c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            // Upper part: before it, lower part: behind it, middle of a group: into it.
            const float part   = (ImGui::GetIO().MousePos.y - start.y) / std::max(height, 1.0f);
            const bool  into   = path.empty() || (IsBehaviorGroup(node.kind) && part > 0.25f && part < 0.75f);
            const bool  before = part < 0.5f;
            const float y      = before ? start.y : start.y + height;
            if (into)
                draw->AddRect(start, ImVec2(start.x + width, start.y + height), ImGui::GetColorU32(ImGuiCol_DragDropTarget));
            else
                draw->AddLine(ImVec2(start.x + indent, y), ImVec2(start.x + width, y), ImGui::GetColorU32(ImGuiCol_DragDropTarget), 2.0f);
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kEntryPayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
                int number = 0;
                std::memcpy(&number, payload->Data, sizeof number);
                if (number > 0 && static_cast<std::size_t>(number) < rows.size()) {
                    change  = Change::Move;
                    subject = rows[static_cast<std::size_t>(number)];
                    if (into) {
                        group = path;
                        index = node.children.size();
                    } else {
                        group = BehaviorPath(path.begin(), path.end() - 1);
                        index = path.back() + (before ? 0u : 1u);
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::BeginPopupContextItem("entry")) {
            m_BehaviorEntry = path;
            if (ImGui::BeginMenu(IsBehaviorGroup(node.kind) ? "Add inside" : "Add below")) {
                if (KindMenu(newKind)) {
                    change = Change::Add;
                    placeAt(path);
                }
                ImGui::EndMenu();
            }
            ImGui::BeginDisabled(path.empty());
            if (ImGui::MenuItem("Duplicate")) {
                change  = Change::Duplicate;
                subject = path;
            }
            if (ImGui::MenuItem(node.enabled ? "Switch off" : "Switch on")) {
                change  = Change::Toggle;
                subject = path;
            }
            if (ImGui::MenuItem("Delete")) {
                change  = Change::Remove;
                subject = path;
            }
            ImGui::EndDisabled();
            ImGui::EndPopup();
        }

        // Lines down to the entries of a group.
        for (std::size_t level = 1; level <= path.size(); ++level) {
            const float x = start.x + Ui::Px(18.0f) * (static_cast<float>(level) - 0.5f);
            draw->AddLine(ImVec2(x, start.y - ImGui::GetStyle().ItemSpacing.y), ImVec2(x, start.y + height), Ui::Rgb(255, 255, 255, 36));
        }
        const auto   state = row < status.size() ? static_cast<BehaviorStatus>(status[row]) : BehaviorStatus::Idle;
        const ImU32  mark  = state == BehaviorStatus::Running ? Ui::Rgb(64, 200, 96)
                             : state == BehaviorStatus::Done  ? Ui::Rgb(80, 150, 230)
                                                              : 0;
        const ImVec2 text(start.x + indent + Ui::Px(8.0f), start.y + Ui::Px(4.0f));
        if (mark != 0) {
            draw->AddRectFilled(ImVec2(start.x + indent, start.y), ImVec2(start.x + indent + Ui::Px(3.0f), start.y + height), mark);
            if (state == BehaviorStatus::Running)
                draw->AddRectFilled(ImVec2(start.x + indent, start.y), ImVec2(start.x + width, start.y + height), Ui::Rgb(64, 200, 96, 28));
        }
        const bool  dim    = !node.enabled || (!status.empty() && state != BehaviorStatus::Running && state != BehaviorStatus::Done);
        const ImU32 normal = ImGui::GetColorU32(dim ? ImGuiCol_TextDisabled : ImGuiCol_Text);
        std::string what   = (node.label.empty() ? Describe(node) : node.label) + (node.enabled ? "" : "   (off)");
        float       top    = text.y;
        if (!conditions.empty()) {
            draw->AddText(ImVec2(text.x, top), dim ? normal : Ui::Rgb(230, 180, 90), conditions.c_str());
            top += line;
        }
        if (IsBehaviorGroup(node.kind))
            draw->AddText(Ui::BoldFont(), ImGui::GetFontSize(), ImVec2(text.x, top), normal, what.c_str());
        else
            draw->AddText(ImVec2(text.x, top), normal, what.c_str());
        ImGui::PopID();
    }
    if (root.children.empty())
        ImGui::TextDisabled("Add what the enemy can do. The highest entry whose conditions hold runs.");

    switch (change) {
    case Change::Add:
        if (const auto at = InsertBehaviorNode(root, group, index, MakeBehaviorNode(newKind)))
            m_BehaviorEntry = *at;
        break;
    case Change::Move:
        if (const auto at = MoveBehaviorNode(root, subject, group, index))
            m_BehaviorEntry = *at;
        break;
    case Change::Remove:
        if (RemoveBehaviorNode(root, subject))
            m_BehaviorEntry = BehaviorPath(subject.begin(), subject.end() - 1);
        break;
    case Change::Duplicate:
        if (const BehaviorNode* node = FindBehaviorNode(root, subject); node && !subject.empty())
            if (const auto at = InsertBehaviorNode(root, BehaviorPath(subject.begin(), subject.end() - 1), subject.back() + 1, BehaviorNode(*node)))
                m_BehaviorEntry = *at;
        break;
    case Change::Toggle:
        if (BehaviorNode* node = FindBehaviorNode(root, subject))
            node->enabled = !node->enabled;
        break;
    case Change::None: break;
    }
}

void Editor::DrawBehaviorEntry(BehaviorNode& node, bool root)
{
    ImGui::PushItemWidth(std::max(ImGui::GetContentRegionAvail().x * 0.55f, Ui::Px(110.0f)));
    if (ImGui::BeginCombo("Does", TextOf(node.kind).name)) {
        for (std::size_t i = 0; i < kBehaviorKindCount; ++i) {
            const auto kind = static_cast<BehaviorKind>(i);
            if (!IsBehaviorGroup(kind) && (root || !node.children.empty()))
                continue; // it has entries below it
            if (ImGui::Selectable(TextOf(kind).name, kind == node.kind) && kind != node.kind) {
                BehaviorNode next = MakeBehaviorNode(kind);
                next.label        = std::move(node.label);
                next.enabled      = node.enabled;
                next.conditions   = std::move(node.conditions);
                next.children     = std::move(node.children);
                node              = std::move(next);
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", TextOf(kind).help);
        }
        ImGui::EndCombo();
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", TextOf(node.kind).help);
    ImGui::PopTextWrapPos();
    ImGui::InputTextWithHint("Note", "your own words", &node.label);

    const BehaviorFields fields = BehaviorFieldsOf(node.kind);
    const auto           drag   = [](const char* label, float& value, float speed, float high, const char* format, const char* help) {
        ImGui::DragFloat(label, &value, speed, 0.0f, high, format, ImGuiSliderFlags_AlwaysClamp);
        if (help && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", help);
    };
    if (fields.goal)
        (void)EnumCombo("Where to", node.goal, kGoalTexts);
    if (fields.name) {
        const bool patrol = node.kind == BehaviorKind::Patrol;
        ImGui::InputTextWithHint(patrol ? "Path" : node.kind == BehaviorKind::Event ? "Event" : "Value", patrol ? "around home" : "name", &node.name);
        if (patrol && ImGui::IsItemHovered())
            ImGui::SetTooltip("Name of an entity whose children are the places, in their order. Empty: random places around home");
    }
    if (fields.distance && !(node.kind == BehaviorKind::Patrol && !node.name.empty()))
        drag(node.kind == BehaviorKind::Move && node.goal != BehaviorGoal::Random ? "Stops within"
             : node.kind == BehaviorKind::Attack                                 ? "Reach"
             : node.kind == BehaviorKind::Flee                                   ? "Distance"
                                                                                 : "Radius",
             node.distance, 0.05f, 10000.0f, "%.2f m", nullptr);
    if (fields.speed)
        drag("Speed", node.speed, 0.05f, 100.0f, node.speed > 0.0f ? "%.2f m/s" : "its own", "0: the Max speed of its Nav Agent");
    if (fields.damage)
        drag("Damage", node.damage, 0.5f, 1e6f, "%.1f", nullptr);
    if (fields.seconds)
        drag(node.kind == BehaviorKind::Attack ? "One attack takes" : node.kind == BehaviorKind::Patrol ? "Waits at a place" : "Time", node.seconds, 0.05f,
             3600.0f, "%.2f s", node.kind == BehaviorKind::Attack ? "The hit lands shortly after it began: until then the target can step back" : nullptr);
    if (fields.number)
        ImGui::DragFloat("Number", &node.number, 0.1f);

    ImGui::Spacing();
    ImGui::PushFont(Ui::BoldFont(), 0.0f);
    ImGui::TextUnformatted("Only if");
    ImGui::PopFont();
    std::optional<std::size_t> remove;
    for (std::size_t i = 0; i < node.conditions.size(); ++i) {
        BehaviorCondition& c = node.conditions[i];
        ImGui::PushID(static_cast<int>(i));
        if (i > 0)
            ImGui::TextDisabled("and");
        ImGui::Checkbox("not", &c.negate);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-Ui::Px(32.0f));
        if (EnumCombo("##check", c.check, kCheckTexts)) {
            static constexpr std::array<float, kBehaviorCheckCount> kFirst{0.0f, 0.0f, 0.0f, 3.0f, 5.0f, 30.0f, 1.0f, 50.0f, 5.0f};
            c.number = kFirst[static_cast<std::size_t>(c.check)];
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("x"))
            remove = i;
        if (c.check == BehaviorCheck::Value) {
            ImGui::SetNextItemWidth(Ui::Px(110.0f));
            ImGui::InputTextWithHint("##name", "name", &c.name);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(Ui::Px(60.0f));
            static constexpr std::array<const char*, kBehaviorCompareCount> kSigns{"<", "<=", "=", "not", ">=", ">"};
            (void)EnumCombo("##compare", c.compare, kSigns);
            ImGui::SameLine();
        }
        if (BehaviorCheckHasNumber(c.check)) {
            const bool  percent = c.check == BehaviorCheck::Chance || c.check == BehaviorCheck::HealthBelow;
            const char* format  = percent ? "%.0f %%" : c.check == BehaviorCheck::TargetWithin ? "%.2f m" : c.check == BehaviorCheck::Value ? "%.2f" : "%.1f s";
            ImGui::SetNextItemWidth(Ui::Px(90.0f));
            ImGui::DragFloat("##number", &c.number, percent ? 0.5f : 0.05f, c.check == BehaviorCheck::Value ? -1e6f : 0.0f, percent ? 100.0f : 1e6f, format,
                             ImGuiSliderFlags_AlwaysClamp);
        }
        ImGui::PopID();
    }
    if (remove)
        node.conditions.erase(node.conditions.begin() + static_cast<std::ptrdiff_t>(*remove));
    if (ImGui::Button("+ Condition"))
        node.conditions.push_back({});
    ImGui::PopItemWidth();
}

void Editor::DrawAiOverlay(float x, float y, float width, float height)
{
    Registry&               registry = m_Ctx.scene.GetRegistry();
    const CameraData        camera   = m_Ctx.camera.GetData(width / std::max(height, 1.0f));
    const ViewportProjector projector{camera.projection * camera.view, ImVec2(x, y), ImVec2(width, height)};
    ImDrawList*             list = ImGui::GetWindowDrawList();
    list->PushClipRect(ImVec2(x, y), ImVec2(x + width, y + height), true);
    const bool running = m_PlayState != PlayState::Edit && m_Ctx.ai;

    registry.ViewOf<AiSenses, WorldTransform>().Each([&](Entity e, const AiSenses& senses, const WorldTransform& world) {
        const AiDebug* debug = nullptr;
        if (running)
            m_Ctx.ai->ForEachBrain([&](const AiDebug& d) { debug = d.entity == e ? &d : debug; });
        if (!IsSelected(e))
            return;
        const glm::vec3 feet(world.matrix[3]);
        glm::vec3       forward = -glm::vec3(world.matrix[2]);
        forward.y               = 0.0f;
        if (!IsFinite(feet) || !(glm::length(forward) > 1e-4f))
            return;
        forward = glm::normalize(forward);
        const glm::vec3 center = feet + glm::vec3(0.0f, 0.05f, 0.0f);
        const float     half   = std::clamp(Finite(senses.sightAngle, 0.0f), 0.0f, glm::two_pi<float>()) * 0.5f;
        const float     range  = std::clamp(Finite(senses.sightRange, 0.0f), 0.0f, 10000.0f);
        const ImU32     color  = debug && debug->sees ? Ui::Rgb(255, 80, 64, 230) : Ui::Rgb(255, 200, 64, 220);
        const auto      at     = [&](float angle) {
            return center + glm::angleAxis(angle, glm::vec3(0.0f, 1.0f, 0.0f)) * forward * range;
        };
        constexpr int kSteps = 24;
        for (int i = 0; i < kSteps; ++i) {
            const float a = glm::mix(-half, half, static_cast<float>(i) / kSteps), b = glm::mix(-half, half, static_cast<float>(i + 1) / kSteps);
            projector.Triangle(list, center, at(a), at(b), Ui::Rgb(255, 200, 64, 22));
            projector.Line(list, at(a), at(b), color);
        }
        if (half < glm::pi<float>() - 1e-3f) {
            projector.Line(list, center, at(-half), color);
            projector.Line(list, center, at(half), color);
        }
        if (senses.proximity > 0.0f)
            projector.Circle(list, center, glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), std::min(senses.proximity, 1000.0f), Ui::Rgb(255, 200, 64, 140));
    });

    if (running)
        m_Ctx.ai->ForEachBrain([&](const AiDebug& d) {
            const auto cross = [&](const glm::vec3& p, ImU32 color) {
                projector.Line(list, p + glm::vec3(-0.25f, 0.05f, -0.25f), p + glm::vec3(0.25f, 0.05f, 0.25f), color);
                projector.Line(list, p + glm::vec3(-0.25f, 0.05f, 0.25f), p + glm::vec3(0.25f, 0.05f, -0.25f), color);
            };
            if (d.target != NullEntity) {
                const ImU32 color = d.sees ? Ui::Rgb(255, 80, 64, 230) : Ui::Rgb(255, 160, 64, 160);
                projector.Line(list, d.eye, d.targetPosition + glm::vec3(0.0f, d.sees ? 0.9f : 0.05f, 0.0f), color);
                cross(d.targetPosition, color);
            }
            if (d.heard) {
                cross(d.noise, Ui::Rgb(120, 180, 255, 220));
                projector.Circle(list, d.noise + glm::vec3(0.0f, 0.05f, 0.0f), glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), 0.5f, Ui::Rgb(120, 180, 255, 220));
            }
        });
    list->PopClipRect();
}

Entity Editor::CreateEnemyEntity()
{
    Registry& registry = m_Ctx.scene.GetRegistry();
    // One behavior for every enemy made here; its own copy: duplicate the file.
    const fs::path  file = ContentRoot() / "AI" / "Enemy.ubehavior";
    std::error_code ec;
    if (std::string error; !fs::exists(file, ec)) {
        if (!SaveBehavior(file, DefaultBehavior(), &error))
            m_Status = error;
        RefreshContent();
    }
    const CharacterController character{.rotation = CharacterRotation::Script};
    const Entity              enemy = m_Ctx.scene.CreateEntity("Enemy");
    m_Ctx.scene.EditTransform(enemy).position = PlacementPoint(std::max(m_Ctx.camera.moveSpeed, 1.0f) * 2.0f);
    registry.Emplace<CharacterController>(enemy, character);
    registry.Emplace<NavAgent>(enemy, NavAgent{.maxSpeed = 1.8f});
    registry.Emplace<Health>(enemy, Health{.team = kTeamEnemies, .removeAfter = 4.0f, .fallOver = true});
    registry.Emplace<AiSenses>(enemy);
    registry.Emplace<BehaviorTree>(enemy, BehaviorTree{.file = PathToUtf8(fs::absolute(file, ec).lexically_normal())});
    AddFigureBody(enemy, character, {0.75f, 0.2f, 0.18f, 1.0f}, {1.0f, 0.75f, 0.1f, 1.0f});

    // It walks around obstacles on a navmesh: the scene gets a volume for one.
    std::vector<Entity> roots{enemy};
    bool                bounds = false;
    registry.ViewOf<NavMeshBounds>().Each([&](Entity, const NavMeshBounds&) { bounds = true; });
    if (!bounds && m_Ctx.navigation) {
        const Entity volume = m_Ctx.scene.CreateEntity("Nav Mesh Bounds");
        m_Ctx.scene.EditTransform(volume).position = m_Ctx.scene.GetTransform(enemy).position;
        registry.Emplace<NavMeshBounds>(volume, NavMeshBounds{.halfExtents = {30.0f, 10.0f, 30.0f}});
        roots.push_back(volume);
    }
    PushCreated("Create enemy", roots);
    m_Status = "Play (Ctrl+P): the enemy patrols, and attacks the player's figure when it notices it";
    return enemy;
}

} // namespace Engine
