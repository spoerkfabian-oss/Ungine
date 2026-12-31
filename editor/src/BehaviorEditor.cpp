#include "Editor/BehaviorEditor.h"
#include "Editor/UiTheme.h"
#include "Engine/Core/Platform.h"
#include "Engine/Scene/Components.h"
#include "Engine/Scene/Scene.h"

#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <format>
#include <memory>

namespace Engine {

namespace {

constexpr const char* kNodePayload = "UNGINE_BEHAVIOR_NODE";
constexpr ImVec4      kProblemColor{1.0f, 0.8f, 0.3f, 1.0f};

std::string Lower(std::string s)
{
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

ImU32 KindColor(BehaviorNodeKind kind, int alpha = 255)
{
    switch (kind) {
    case BehaviorNodeKind::Flow: return Ui::Rgb(110, 140, 190, alpha);
    case BehaviorNodeKind::Wrapper: return Ui::Rgb(165, 125, 205, alpha);
    case BehaviorNodeKind::Question: return Ui::Rgb(222, 170, 70, alpha);
    case BehaviorNodeKind::Action: return Ui::Rgb(95, 180, 115, alpha);
    }
    return Ui::Rgb(166, 166, 166, alpha);
}

const char* KindHeading(BehaviorNodeKind kind)
{
    switch (kind) {
    case BehaviorNodeKind::Flow: return "Flow: which children run";
    case BehaviorNodeKind::Wrapper: return "Wrappers: change one box";
    case BehaviorNodeKind::Question: return "Questions: ask the senses";
    case BehaviorNodeKind::Action: return "Actions: do something";
    }
    return "";
}

ImU32 StatusColor(BehaviorStatus status)
{
    switch (status) {
    case BehaviorStatus::Running: return Ui::Rgb(80, 170, 255);
    case BehaviorStatus::Success: return Ui::Rgb(90, 200, 110);
    case BehaviorStatus::Failure: return Ui::Rgb(205, 90, 80);
    case BehaviorStatus::Idle: break;
    }
    return Ui::Rgb(120, 120, 120);
}

const char* StatusText(BehaviorStatus status)
{
    switch (status) {
    case BehaviorStatus::Running: return "running";
    case BehaviorStatus::Success: return "worked";
    case BehaviorStatus::Failure: return "no";
    case BehaviorStatus::Idle: break;
    }
    return "not reached";
}

// Text cut to a width, with an ellipsis (never inside a UTF-8 character).
std::string Fit(std::string text, float width)
{
    if (ImGui::CalcTextSize(text.c_str()).x <= width)
        return text;
    while (!text.empty() && ImGui::CalcTextSize((text + "...").c_str()).x > width) {
        while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80)
            text.pop_back();
        if (!text.empty())
            text.pop_back();
    }
    return text + "...";
}

template <class F>
void ForEach(BehaviorNode& node, const F& visit)
{
    visit(node);
    for (BehaviorNode& child : node.children)
        ForEach(child, visit);
}

} // namespace

std::vector<BehaviorBox> LayoutBehaviorTree(const BehaviorTree& tree)
{
    constexpr float          kColumn = 44.0f, kRow = 8.0f, kGroup = 8.0f;
    std::vector<BehaviorBox> boxes;
    float                    next = 0.0f; // the next free row
    const auto place = [&](const auto& self, const BehaviorNode& node, std::uint32_t parent, std::size_t depth) -> float {
        const std::size_t index = boxes.size();
        boxes.push_back({node.id, parent, {static_cast<float>(depth) * (kBehaviorBoxSize.x + kColumn), 0.0f}});
        float y = next;
        if (node.children.empty()) {
            next += kBehaviorBoxSize.y + kRow;
        } else {
            float first = 0.0f, last = 0.0f;
            for (std::size_t i = 0; i < node.children.size(); ++i) {
                last = self(self, node.children[i], node.id, depth + 1);
                if (i == 0)
                    first = last;
            }
            y = 0.5f * (first + last);
            next += kGroup; // a gap below each group
        }
        boxes[index].position.y = y;
        return y;
    };
    (void)place(place, tree.root, 0, 0);
    return boxes;
}

// --- File ---------------------------------------------------------------------------------------

bool BehaviorEditor::Open(const std::filesystem::path& file, std::string* error)
{
    std::error_code             ec;
    const std::filesystem::path absolute = std::filesystem::absolute(file, ec).lexically_normal();
    auto                        tree     = LoadBehaviorTree(absolute, error);
    if (!tree)
        return false;
    Close();
    m_Document.Open(absolute, std::move(*tree));
    m_Status.clear();
    m_Selected = m_Document.state.root.id;
    m_Frame    = Frame::Readable;
    m_Checked  = {.values = {{"", false}}}; // no tree is like this: check again
    return true;
}

void BehaviorEditor::Close()
{
    if (m_IsProvided && m_Ctx.ai)
        m_Ctx.ai->Provide(PathToUtf8(m_Document.File()), nullptr); // back to the file
    m_IsProvided = false;
    m_Document.Close();
    m_Focused  = false;
    m_Dragging = 0;
    m_Watched  = NullEntity;
    m_Info.reset();
    m_States.clear();
    m_Pending.clear();
}

void BehaviorEditor::Relocate(const std::filesystem::path& file)
{
    if (!IsOpen())
        return;
    if (m_IsProvided && m_Ctx.ai)
        m_Ctx.ai->Provide(PathToUtf8(m_Document.File()), nullptr);
    m_IsProvided = false;
    std::error_code ec;
    m_Document.Relocate(std::filesystem::absolute(file, ec).lexically_normal(), [](BehaviorTree&) {}); // it stores no paths
    Provide();
}

bool BehaviorEditor::Write(std::string* error) const
{
    return SaveBehaviorTree(m_Document.File(), m_Document.state, error);
}

bool BehaviorEditor::Save(std::string* error)
{
    if (!IsOpen())
        return false;
    Commit();
    std::string why;
    if (!Write(&why)) {
        m_Status = why;
        if (error)
            *error = why;
        return false;
    }
    m_Document.MarkSaved();
    m_Status = "Saved";
    return true;
}

void BehaviorEditor::Revert()
{
    m_Document.Revert();
    Provide();
}

void BehaviorEditor::Provide()
{
    if (!m_Ctx.ai || !IsOpen() || (m_IsProvided ? m_Provided == m_Document.state : !Dirty()))
        return;
    m_Provided   = m_Document.state;
    m_IsProvided = true;
    m_Ctx.ai->Provide(PathToUtf8(m_Document.File()), std::make_shared<const BehaviorTree>(m_Provided));
}

void BehaviorEditor::Commit()
{
    m_Document.Commit();
    Provide();
}

bool BehaviorEditor::Undo()
{
    const bool done = m_Document.Undo();
    Provide();
    return done;
}

bool BehaviorEditor::Redo()
{
    const bool done = m_Document.Redo();
    Provide();
    return done;
}

// --- Edits --------------------------------------------------------------------------------------

std::uint32_t BehaviorEditor::AddBox(BehaviorNodeType type)
{
    BehaviorTree&       tree     = Tree();
    const BehaviorNode* selected = tree.Find(m_Selected);
    if (!selected)
        selected = &tree.root;
    std::uint32_t parent = selected->id;
    std::size_t   index  = SIZE_MAX;
    // Up to the first box that has room; the new one goes below the branch it comes from.
    while (true) {
        const BehaviorNode* node = tree.Find(parent);
        if (node->children.size() < MaxBehaviorChildren(Describe(node->type).kind))
            break;
        const BehaviorNode* above = tree.Parent(parent);
        if (!above)
            return 0;
        index  = static_cast<std::size_t>(std::ranges::find(above->children, parent, &BehaviorNode::id) - above->children.begin()) + 1;
        parent = above->id;
    }
    const std::uint32_t id = tree.Add(parent, type, index);
    if (id) {
        m_Selected = m_Reveal = id;
        Commit();
    } else {
        m_Status = "The tree is full or too deep here";
    }
    return id;
}

std::uint32_t BehaviorEditor::Duplicate(std::uint32_t node)
{
    BehaviorTree&       tree   = Tree();
    const BehaviorNode* source = tree.Find(node);
    const BehaviorNode* parent = tree.Parent(node);
    if (!source || !parent)
        return 0;
    const auto          index = static_cast<std::size_t>(std::ranges::find(parent->children, node, &BehaviorNode::id) - parent->children.begin());
    const std::uint32_t id    = tree.Insert(parent->id, BehaviorNode(*source), index + 1);
    if (id) {
        m_Selected = m_Reveal = id;
        Commit();
    } else {
        m_Status = "There is no room for another box here";
    }
    return id;
}

bool BehaviorEditor::Remove(std::uint32_t node)
{
    const BehaviorNode* parent = Tree().Parent(node);
    if (!parent)
        return false;
    const std::uint32_t above = parent->id;
    if (!Tree().Remove(node))
        return false;
    if (!Tree().Find(m_Selected))
        m_Selected = above;
    Commit();
    return true;
}

bool BehaviorEditor::CanDrop(std::uint32_t node, std::uint32_t target, Drop where) const
{
    if (node == target)
        return false;
    BehaviorTree trial = m_Document.state; // small, and only while dragging
    if (where == Drop::Into)
        return trial.Move(node, target, SIZE_MAX);
    const BehaviorNode* parent = trial.Parent(target);
    if (!parent)
        return false;
    const auto index = static_cast<std::size_t>(std::ranges::find(parent->children, target, &BehaviorNode::id) - parent->children.begin());
    return trial.Move(node, parent->id, index + (where == Drop::After ? 1 : 0));
}

bool BehaviorEditor::MoveBox(std::uint32_t node, std::uint32_t target, Drop where)
{
    if (!CanDrop(node, target, where))
        return false;
    BehaviorTree& tree = Tree();
    bool          done = false;
    if (where == Drop::Into) {
        done = tree.Move(node, target, SIZE_MAX);
    } else {
        const BehaviorNode* parent = tree.Parent(target);
        const auto index = static_cast<std::size_t>(std::ranges::find(parent->children, target, &BehaviorNode::id) - parent->children.begin());
        done             = tree.Move(node, parent->id, index + (where == Drop::After ? 1 : 0));
    }
    m_Selected = node;
    Commit();
    return done;
}

BehaviorEditor::Drop BehaviorEditor::DropAt(const BehaviorNode& target, float part) const
{
    if (&target == &m_Document.state.root)
        return Drop::Into;
    if (MaxBehaviorChildren(Describe(target.type).kind) == 0)
        return part < 0.5f ? Drop::Before : Drop::After;
    return part < 0.3f ? Drop::Before : part > 0.7f ? Drop::After : Drop::Into;
}

bool BehaviorEditor::RenameValue(std::size_t index, const std::string& name)
{
    BehaviorTree& tree = Tree();
    if (index >= tree.values.size() || name.empty() || tree.FindValue(name))
        return false;
    const std::string before = std::exchange(tree.values[index].name, name);
    ForEach(tree.root, [&](BehaviorNode& node) {
        for (const BehaviorSettingDesc& s : Describe(node.type).settings)
            if (s.kind == BehaviorSettingDesc::Kind::ValueName && node.Text(s.key) == before)
                node.Set(s.key, name);
    });
    return true;
}

// --- Live state ---------------------------------------------------------------------------------

void BehaviorEditor::FindWatched(Entity selected)
{
    m_Watched = NullEntity;
    m_Info.reset();
    m_States.clear();
    if (!m_Ctx.ai || !m_Ctx.scene)
        return;
    const std::string file = PathToUtf8(m_Document.File());
    const auto        take = [&](Entity e) {
        auto info = m_Ctx.ai->Inspect(e);
        if (!info || info->behavior != file)
            return;
        m_Watched = e;
        m_Info    = std::move(info);
    };
    Registry& registry = m_Ctx.scene->GetRegistry();
    if (selected != NullEntity && registry.Valid(selected))
        take(selected);
    if (m_Watched == NullEntity)
        registry.ViewOf<AiController>().Each([&](Entity e, AiController& controller) {
            if (m_Watched == NullEntity && controller.behavior == file)
                take(e);
        });
    if (m_Info)
        m_States.insert(m_Info->nodes.begin(), m_Info->nodes.end());
}

BehaviorStatus BehaviorEditor::StatusOf(std::uint32_t node) const
{
    const auto it = m_States.find(node);
    return it == m_States.end() ? BehaviorStatus::Idle : it->second;
}

const std::string* BehaviorEditor::ProblemOf(std::uint32_t node) const
{
    const auto it = std::ranges::find(m_Problems, node, &BehaviorProblem::node);
    return it == m_Problems.end() ? nullptr : &it->message;
}

std::optional<glm::vec2> BehaviorEditor::BoxOnScreen(std::uint32_t node) const
{
    const auto it = m_OnScreen.find(node);
    return it == m_OnScreen.end() ? std::nullopt : std::optional(it->second);
}

// --- Window -------------------------------------------------------------------------------------

void BehaviorEditor::Draw(Entity watched)
{
    m_Focused = false;
    if (!IsOpen())
        return;
    if (m_Checked != m_Document.state) {
        m_Checked  = m_Document.state;
        m_Problems = ValidateBehaviorTree(m_Checked);
    }
    if (!Tree().Find(m_Selected))
        m_Selected = Tree().root.id;
    FindWatched(watched);

    ImGui::SetNextWindowSize(Ui::WindowSize(1180.0f, 680.0f), ImGuiCond_FirstUseEver);
    const std::string title = "Behavior - " + PathToUtf8(File().filename()) + (Dirty() ? " *" : "") + "###behavioreditor";
    bool              open  = true;
    if (!ImGui::Begin(title.c_str(), &open)) {
        ImGui::End();
        if (!open && Dirty())
            m_Status = "Save or revert first"; // stays open
        else if (!open)
            Close();
        return;
    }
    DrawToolbar();
    const float available = ImGui::GetContentRegionAvail().x;
    const float details   = std::min(Ui::Px(310.0f), available * 0.4f);
    const float spacing   = ImGui::GetStyle().ItemSpacing.x;
    const float left      = available - details - spacing;
    const float list      = m_ShowBoxes ? std::min(Ui::Px(320.0f), left * 0.45f) : left;
    if (m_ShowList) {
        ImGui::BeginChild("list", ImVec2(list, 0.0f), ImGuiChildFlags_Borders);
        DrawList();
        ImGui::EndChild();
        ImGui::SameLine();
    }
    if (m_ShowBoxes) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, Ui::Rgb(34, 34, 34)); // dark in every theme
        ImGui::BeginChild("boxes", ImVec2(m_ShowList ? left - list - spacing : left, 0.0f), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleColor();
        {
            const Ui::DarkArea dark;
            DrawBoxes();
        }
        ImGui::EndChild();
        ImGui::SameLine();
    }
    ImGui::BeginChild("details", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    DrawLive();
    DrawDetails();
    DrawValues();
    ImGui::EndChild();

    m_Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (m_Focused && !ImGui::GetIO().WantTextInput) {
        const bool ctrl = ImGui::GetIO().KeyCtrl;
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Z, false))
            m_Pending.emplace_back([this, redo = ImGui::GetIO().KeyShift] { redo ? Redo() : Undo(); });
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Y, false))
            m_Pending.emplace_back([this] { Redo(); });
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
            m_Pending.emplace_back([this] { Save(); });
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_D, false))
            m_Pending.emplace_back([this] { Duplicate(m_Selected); });
        if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
            m_Pending.emplace_back([this] { Remove(m_Selected); });
        if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_F, false))
            ShowAllBoxes();
    }
    ImGui::End();
    for (const auto& edit : std::exchange(m_Pending, {}))
        edit();
    if (!ImGui::IsAnyItemActive()) // a drag or typing is one step
        Commit();
    if (!open && Dirty())
        m_Status = "Save or revert first";
    else if (!open)
        Close();
}

void BehaviorEditor::DrawToolbar()
{
    if (ImGui::Button("Save"))
        m_Pending.emplace_back([this] { Save(); });
    ImGui::SameLine();
    ImGui::BeginDisabled(!Dirty());
    if (ImGui::Button("Revert"))
        m_Pending.emplace_back([this] { Revert(); });
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_Document.CanUndo());
    if (ImGui::Button("Undo"))
        m_Pending.emplace_back([this] { Undo(); });
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!m_Document.CanRedo());
    if (ImGui::Button("Redo"))
        m_Pending.emplace_back([this] { Redo(); });
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, Ui::Px(18.0f));
    if (ImGui::Button("+ Add box"))
        ImGui::OpenPopup("addbox");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Inside the selected box, or after it when it takes no boxes inside");
    if (ImGui::BeginPopup("addbox")) {
        (void)DrawTypeMenu(0);
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Ready-made"))
        ImGui::OpenPopup("ready");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Replace everything by a ready-made behavior (Undo brings yours back)");
    if (ImGui::BeginPopup("ready")) {
        for (std::size_t i = 0; i < static_cast<std::size_t>(BehaviorPreset::Count); ++i)
            if (const auto preset = static_cast<BehaviorPreset>(i); ImGui::MenuItem(ToString(preset)))
                m_Pending.emplace_back([this, preset] {
                    Tree()     = MakeBehaviorTree(preset);
                    m_Selected = Tree().root.id;
                    m_Frame    = Frame::Readable;
                    Commit();
                });
        ImGui::EndPopup();
    }
    ImGui::SameLine(0.0f, Ui::Px(18.0f));
    // At least one view stays.
    if (bool list = m_ShowList; ImGui::Checkbox("List", &list))
        m_ShowList = list, m_ShowBoxes = m_ShowBoxes || !list;
    ImGui::SameLine();
    if (bool boxes = m_ShowBoxes; ImGui::Checkbox("Boxes", &boxes))
        m_ShowBoxes = boxes, m_ShowList = m_ShowList || !boxes;
    if (m_ShowBoxes) {
        ImGui::SameLine();
        if (Ui::IconButton(Ui::Icon::Frame, "fit", "Show all boxes (F)"))
            ShowAllBoxes();
    }
    if (!m_Status.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", m_Status.c_str());
    }
}

bool BehaviorEditor::DrawTypeMenu(std::uint32_t wrap)
{
    if (!wrap) {
        if (ImGui::IsWindowAppearing()) {
            m_Search.clear();
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(Ui::Px(240.0f));
        ImGui::InputTextWithHint("##search", "Search", &m_Search);
        ImGui::BeginChild("types", ImVec2(Ui::Px(260.0f), Ui::Px(380.0f)));
    }
    const std::string search = wrap ? std::string() : Lower(m_Search);
    bool              picked = false;
    for (const BehaviorNodeKind kind : {BehaviorNodeKind::Flow, BehaviorNodeKind::Wrapper, BehaviorNodeKind::Question, BehaviorNodeKind::Action}) {
        if (wrap && MaxBehaviorChildren(kind) == 0)
            continue;
        bool heading = false;
        for (const BehaviorNodeDesc& type : BehaviorNodeTypes()) {
            if (type.kind != kind || (!search.empty() && Lower(type.title + ' ' + type.tooltip).find(search) == std::string::npos))
                continue;
            if (!std::exchange(heading, true))
                ImGui::SeparatorText(KindHeading(kind));
            ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(KindColor(kind)));
            ImGui::Bullet();
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (ImGui::MenuItem(type.title.c_str())) {
                picked = true;
                m_Pending.emplace_back([this, wrap, chosen = type.type] {
                    if (!wrap) {
                        (void)AddBox(chosen);
                    } else if (Tree().Wrap(wrap, chosen)) {
                        m_Selected = Tree().Parent(wrap)->id;
                        Commit();
                    }
                });
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", type.tooltip.c_str());
        }
    }
    if (!wrap)
        ImGui::EndChild();
    if (picked)
        ImGui::CloseCurrentPopup();
    return picked;
}

void BehaviorEditor::DrawNodeMenu(const BehaviorNode& node)
{
    const std::uint32_t id   = node.id;
    const bool          root = &node == &m_Document.state.root;
    if (ImGui::BeginMenu("Add box")) {
        if (DrawTypeMenu(0))
            ImGui::CloseCurrentPopup();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Put inside", !root)) {
        (void)DrawTypeMenu(id);
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, !root))
        m_Pending.emplace_back([this, id] { Duplicate(id); });
    if (ImGui::MenuItem(node.enabled ? "Switch off" : "Switch on", nullptr, false, !root))
        m_Pending.emplace_back([this, id] {
            if (BehaviorNode* n = Tree().Find(id))
                n->enabled = !n->enabled;
        });
    ImGui::Separator();
    if (ImGui::MenuItem("Delete", "Del", false, !root))
        m_Pending.emplace_back([this, id] { Remove(id); });
}

// --- List ---------------------------------------------------------------------------------------

void BehaviorEditor::DrawList()
{
    DrawListRow(m_Document.state.root, true);
    m_Reveal = 0;
    if (!m_Problems.empty()) {
        ImGui::SeparatorText("Problems");
        for (std::size_t i = 0; i < m_Problems.size(); ++i) {
            const BehaviorProblem& problem = m_Problems[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(kProblemColor));
            ImGui::TextWrapped("%s", problem.message.c_str());
            ImGui::PopStyleColor();
            if (problem.node && ImGui::IsItemClicked())
                m_Selected = problem.node;
            ImGui::PopID();
        }
    }
}

void BehaviorEditor::DrawListRow(const BehaviorNode& node, bool parentEnabled)
{
    const BehaviorNodeDesc& desc    = Describe(node.type);
    const bool              enabled = node.enabled && parentEnabled;
    const std::string*      problem = ProblemOf(node.id);
    ImGui::PushID(static_cast<int>(node.id));
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth |
                               ImGuiTreeNodeFlags_AllowOverlap | (node.id == m_Selected ? ImGuiTreeNodeFlags_Selected : 0);
    if (node.children.empty())
        flags |= ImGuiTreeNodeFlags_Leaf;
    const bool   open = ImGui::TreeNodeEx("##node", flags);
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    if (node.id == m_Reveal && !ImGui::IsItemVisible())
        ImGui::SetScrollHereY();
    if ((ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) || ImGui::IsItemClicked(ImGuiMouseButton_Right))
        m_Selected = node.id;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("%s%s%s", desc.tooltip.c_str(), problem ? "\n\n" : "", problem ? problem->c_str() : "");
    if (&node != &m_Document.state.root && ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload(kNodePayload, &node.id, sizeof(node.id));
        ImGui::TextUnformatted(node.Title().c_str());
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget()) {
        const float height = std::max(max.y - min.y, 1.0f);
        const Drop  where  = DropAt(node, (ImGui::GetIO().MousePos.y - min.y) / height);
        if (const ImGuiPayload* peek = ImGui::GetDragDropPayload(); peek && peek->IsDataType(kNodePayload)) {
            const auto dragged = *static_cast<const std::uint32_t*>(peek->Data);
            if (CanDrop(dragged, node.id, where)) {
                const float y = where == Drop::Before ? min.y : max.y;
                if (where == Drop::Into)
                    ImGui::GetWindowDrawList()->AddRect(min, max, Ui::Rgb(80, 170, 255), 3.0f, 2.0f);
                else
                    ImGui::GetWindowDrawList()->AddLine(ImVec2(min.x, y), ImVec2(max.x, y), Ui::Rgb(80, 170, 255), 2.0f);
                if (ImGui::AcceptDragDropPayload(kNodePayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
                    m_Pending.emplace_back([this, dragged, target = node.id, where] { MoveBox(dragged, target, where); });
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopupContextItem("menu")) {
        DrawNodeMenu(node);
        ImGui::EndPopup();
    }

    // The row: a dot (its kind, or what it does while playing), the title, the settings in grey.
    ImDrawList*       draw  = ImGui::GetWindowDrawList();
    const float       line  = ImGui::GetTextLineHeight();
    const float       y     = min.y + 0.5f * (max.y - min.y - line);
    float             x     = ImGui::GetItemRectMin().x + ImGui::GetTreeNodeToLabelSpacing();
    const int         alpha = enabled ? 255 : 110;
    draw->AddCircleFilled(ImVec2(x + 0.3f * line, y + 0.5f * line), 0.26f * line,
                          m_Info && enabled ? StatusColor(StatusOf(node.id)) : KindColor(desc.kind, alpha));
    x += 0.9f * line;
    const std::string title = node.Title();
    draw->AddText(ImVec2(x, y), problem ? ImGui::GetColorU32(kProblemColor) : ImGui::GetColorU32(enabled ? ImGuiCol_Text : ImGuiCol_TextDisabled), title.c_str());
    x += ImGui::CalcTextSize(title.c_str()).x + 0.6f * line;
    if (const std::string summary = node.Summary(); !summary.empty() && x < max.x)
        draw->AddText(ImVec2(x, y), ImGui::GetColorU32(ImGuiCol_TextDisabled), Fit(summary, max.x - x).c_str());
    if (open) {
        for (const BehaviorNode& child : node.children)
            DrawListRow(child, enabled);
        ImGui::TreePop();
    }
    ImGui::PopID();
}

// --- Boxes --------------------------------------------------------------------------------------

void BehaviorEditor::DrawBoxes()
{
    const std::vector<BehaviorBox> boxes  = LayoutBehaviorTree(m_Document.state);
    const ImVec2                   origin = ImGui::GetCursorScreenPos();
    const ImVec2                   size   = ImGui::GetContentRegionAvail();
    if (size.x < 1.0f || size.y < 1.0f)
        return;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImGuiIO&    io   = ImGui::GetIO();
    ImGui::InvisibleButton("canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();

    const float px = Ui::Px(1.0f);
    if (const Frame frame = std::exchange(m_Frame, Frame::No); frame != Frame::No) {
        glm::vec2 far(0.0f);
        for (const BehaviorBox& box : boxes)
            far = glm::max(far, box.position + kBehaviorBoxSize);
        const glm::vec2 room = glm::max(glm::vec2(size.x, size.y) - 32.0f, 16.0f);
        m_Zoom               = std::clamp(std::min(room.x / (far.x * px), room.y / (far.y * px)), frame == Frame::All ? 0.3f : 0.7f, 1.0f);
        m_Pan                = glm::vec2(16.0f);
        if (far.y * px * m_Zoom < room.y)
            m_Pan.y = 0.5f * (size.y - far.y * px * m_Zoom);
    }
    const glm::vec2 mouse(io.MousePos.x - origin.x, io.MousePos.y - origin.y);
    if (hovered && io.MouseWheel != 0.0f) { // zoom around the cursor
        const float before = m_Zoom;
        m_Zoom             = std::clamp(m_Zoom * std::pow(1.15f, io.MouseWheel), 0.3f, 2.0f);
        m_Pan              = mouse - (mouse - m_Pan) * (m_Zoom / before);
    }
    if (ImGui::IsItemActive() && !m_Dragging &&
        (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Left)))
        m_Pan += glm::vec2(io.MouseDelta.x, io.MouseDelta.y);

    const float     scale  = m_Zoom * px;
    const glm::vec2 extent = kBehaviorBoxSize * scale;
    const auto      corner = [&](const BehaviorBox& box) {
        return ImVec2(origin.x + m_Pan.x + box.position.x * scale, origin.y + m_Pan.y + box.position.y * scale);
    };
    const BehaviorBox* over = nullptr;
    std::unordered_map<std::uint32_t, const BehaviorBox*> byId;
    m_OnScreen.clear();
    for (const BehaviorBox& box : boxes) {
        byId.emplace(box.id, &box);
        const ImVec2 at = corner(box);
        m_OnScreen.emplace(box.id, glm::vec2(at.x, at.y) + 0.5f * extent);
        if (hovered && io.MousePos.x >= at.x && io.MousePos.x < at.x + extent.x && io.MousePos.y >= at.y && io.MousePos.y < at.y + extent.y)
            over = &box;
    }

    draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    // Lines first; the running path is thick.
    for (const BehaviorBox& box : boxes) {
        const auto parent = byId.find(box.parent);
        if (parent == byId.end())
            continue;
        const ImVec2 a = corner(*parent->second), b = corner(box);
        const ImVec2 from(a.x + extent.x, a.y + 0.5f * extent.y), to(b.x, b.y + 0.5f * extent.y);
        const float  bend    = 0.5f * (to.x - from.x);
        const bool   running = StatusOf(box.id) == BehaviorStatus::Running;
        draw->AddBezierCubic(from, ImVec2(from.x + bend, from.y), ImVec2(to.x - bend, to.y), to,
                             running ? StatusColor(BehaviorStatus::Running) : Ui::Rgb(105, 105, 110), (running ? 3.0f : 1.5f) * scale);
    }
    ImFont*     font = ImGui::GetFont();
    const float text = ImGui::GetFontSize() * m_Zoom;
    const auto  drawNode = [&](const auto& self, const BehaviorNode& node, bool parentEnabled) -> void {
        const BehaviorNodeDesc& desc    = Describe(node.type);
        const bool              enabled = node.enabled && parentEnabled;
        const ImVec2            min     = corner(*byId.at(node.id));
        const ImVec2            max(min.x + extent.x, min.y + extent.y);
        const float             round = 5.0f * scale;
        const int               alpha = enabled ? 255 : 90;
        const BehaviorStatus    state = StatusOf(node.id);
        draw->AddRectFilled(min, max, Ui::Rgb(48, 50, 55, enabled ? 255 : 150), round);
        draw->AddRectFilled(min, ImVec2(min.x + 6.0f * scale, max.y), KindColor(desc.kind, alpha), round, ImDrawFlags_RoundCornersLeft);
        const bool selected = node.id == m_Selected;
        draw->AddRect(min, max, selected ? Ui::Rgb(255, 255, 255) : state != BehaviorStatus::Idle && enabled ? StatusColor(state) : Ui::Rgb(85, 87, 94),
                      round, (selected || state == BehaviorStatus::Running ? 2.5f : 1.2f) * scale);
        const std::string* problem = ProblemOf(node.id);
        const float        width   = (kBehaviorBoxSize.x - 22.0f) * px;
        const std::string  title = Fit(node.Title(), width), summary = Fit(node.note.empty() ? node.Summary() : desc.title, width);
        const bool         two = !summary.empty();
        const float        top = min.y + (two ? 5.0f * scale : 0.5f * (extent.y - text));
        draw->AddText(font, text, ImVec2(min.x + 14.0f * scale, top),
                      problem ? ImGui::GetColorU32(kProblemColor) : ImGui::GetColorU32(enabled ? ImGuiCol_Text : ImGuiCol_TextDisabled), title.c_str());
        if (two)
            draw->AddText(font, text * 0.88f, ImVec2(min.x + 14.0f * scale, max.y - 5.0f * scale - text * 0.88f),
                          ImGui::GetColorU32(ImGuiCol_TextDisabled), summary.c_str());
        for (const BehaviorNode& child : node.children)
            self(self, child, enabled);
    };
    drawNode(drawNode, m_Document.state.root, true);

    // Select, drag into / before / after another box, menu.
    if (over && (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right)))
        m_Selected = m_Reveal = over->id;
    if (over && ImGui::IsItemClicked(ImGuiMouseButton_Left) && over->parent)
        m_Dragging = over->id;
    if (over && hovered && !m_Dragging && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        const std::string* problem = ProblemOf(over->id);
        const BehaviorNode* node   = m_Document.state.Find(over->id);
        ImGui::SetTooltip("%s%s%s", Describe(node->type).tooltip.c_str(), problem ? "\n\n" : "", problem ? problem->c_str() : "");
    }
    if (m_Dragging && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const std::string name = Tree().Find(m_Dragging) ? Tree().Find(m_Dragging)->Title() : std::string();
        draw->AddText(ImVec2(io.MousePos.x + 14.0f, io.MousePos.y + 6.0f), ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
        if (over && over->id != m_Dragging) {
            const ImVec2 min   = corner(*over);
            const Drop   where = DropAt(*m_Document.state.Find(over->id), (io.MousePos.y - min.y) / extent.y);
            if (CanDrop(m_Dragging, over->id, where)) {
                const float y = where == Drop::Before ? min.y - 4.0f * scale : min.y + extent.y + 4.0f * scale;
                if (where == Drop::Into)
                    draw->AddRect(min, ImVec2(min.x + extent.x, min.y + extent.y), Ui::Rgb(80, 170, 255), 5.0f * scale, 3.0f);
                else
                    draw->AddLine(ImVec2(min.x, y), ImVec2(min.x + extent.x, y), Ui::Rgb(80, 170, 255), 3.0f);
            }
        }
    }
    // (IsMouseDragging is false in the frame of the release.)
    if (m_Dragging && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        const ImVec2 moved = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
        if (over && over->id != m_Dragging && std::hypot(moved.x, moved.y) >= io.MouseDragThreshold) {
            const Drop where = DropAt(*m_Document.state.Find(over->id), (io.MousePos.y - corner(*over).y) / extent.y);
            m_Pending.emplace_back([this, dragged = m_Dragging, target = over->id, where] { MoveBox(dragged, target, where); });
        }
        m_Dragging = 0;
    } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        m_Dragging = 0;
    }
    draw->PopClipRect();
    const ImVec2 right = ImGui::GetMouseDragDelta(ImGuiMouseButton_Right, 0.0f);
    if (over && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && std::hypot(right.x, right.y) < io.MouseDragThreshold)
        ImGui::OpenPopup("boxmenu");
    if (ImGui::BeginPopup("boxmenu")) {
        if (const BehaviorNode* node = m_Document.state.Find(m_Selected))
            DrawNodeMenu(*node);
        ImGui::EndPopup();
    }
}

// --- Details ------------------------------------------------------------------------------------

void BehaviorEditor::DrawLive()
{
    if (!m_Info || !Ui::Header("Right now", ImGuiTreeNodeFlags_DefaultOpen))
        return;
    const Registry& registry = m_Ctx.scene->GetRegistry();
    const auto      name     = [&](Entity e) { return registry.Valid(e) && registry.Has<Name>(e) ? registry.Get<Name>(e).value : std::string("nobody"); };
    ImGui::Text("%s: %s", name(m_Watched).c_str(), m_Info->action.c_str());
    ImGui::ProgressBar(m_Info->awareness, ImVec2(-FLT_MIN, 0.0f), m_Info->sees ? "sees it" : m_Info->knows ? "remembers it" : "notices");
    if (m_Info->knows)
        ImGui::Text("Target: %s (%s)", name(m_Info->target).c_str(), ToString(m_Info->sense));
    if (m_Info->heard)
        ImGui::TextUnformatted("It has heard a noise");
    if (!m_Info->problem.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(kProblemColor));
        ImGui::TextWrapped("%s", m_Info->problem.c_str());
        ImGui::PopStyleColor();
    }
    for (const BehaviorStatus status : {BehaviorStatus::Running, BehaviorStatus::Success, BehaviorStatus::Failure, BehaviorStatus::Idle}) {
        if (status != BehaviorStatus::Running)
            ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(StatusColor(status)));
        ImGui::TextUnformatted(StatusText(status));
        ImGui::PopStyleColor();
    }
}

void BehaviorEditor::DrawDetails()
{
    BehaviorNode* node = Tree().Find(m_Selected);
    if (!node || !Ui::Header("Box", ImGuiTreeNodeFlags_DefaultOpen))
        return;
    const BehaviorNodeDesc& desc = Describe(node->type);
    const bool              root = node == &Tree().root;
    ImGui::PushID(static_cast<int>(node->id));
    ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(KindColor(desc.kind)));
    ImGui::TextUnformatted(desc.title.c_str());
    ImGui::PopStyleColor();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", desc.tooltip.c_str());
    ImGui::PopStyleColor();
    if (const std::string* problem = ProblemOf(node->id)) {
        ImGui::PushStyleColor(ImGuiCol_Text, Ui::Readable(kProblemColor));
        ImGui::TextWrapped("%s", problem->c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
    ImGui::InputTextWithHint("Name", desc.title.c_str(), &node->note);
    if (!root)
        ImGui::Checkbox("Switched on", &node->enabled);
    if (MaxBehaviorChildren(desc.kind) > 0 && ImGui::BeginCombo("Kind", desc.title.c_str())) { // same kind: the children stay
        for (const BehaviorNodeDesc& other : BehaviorNodeTypes())
            if (other.kind == desc.kind && ImGui::Selectable(other.title.c_str(), other.type == node->type) && other.type != node->type)
                m_Pending.emplace_back([this, id = node->id, type = other.type] {
                    if (BehaviorNode* n = Tree().Find(id))
                        n->type = type, n->settings.clear();
                });
        ImGui::EndCombo();
    }
    for (const BehaviorSettingDesc& s : desc.settings) {
        ImGui::PushID(s.key.c_str());
        switch (s.kind) {
        case BehaviorSettingDesc::Kind::Bool:
            if (bool v = node->Flag(s.key); ImGui::Checkbox(s.label.c_str(), &v))
                node->Set(s.key, v);
            break;
        case BehaviorSettingDesc::Kind::Number: {
            float             v      = node->Number(s.key);
            const std::string unit   = s.unit == "%" ? "%%" : s.unit;
            const std::string format = "%.2f" + (unit.empty() ? "" : " " + unit);
            if (ImGui::DragFloat(s.label.c_str(), &v, std::clamp((s.max - s.min) * 0.001f, 0.01f, 0.1f), s.min, s.max, format.c_str(), ImGuiSliderFlags_AlwaysClamp))
                node->Set(s.key, v);
            break;
        }
        case BehaviorSettingDesc::Kind::Text:
            if (std::string v = node->Text(s.key); ImGui::InputText(s.label.c_str(), &v))
                node->Set(s.key, std::move(v));
            break;
        case BehaviorSettingDesc::Kind::Choice: {
            const std::string current = node->Text(s.key);
            const auto        chosen  = std::ranges::find(s.choices, current, &std::pair<std::string, std::string>::first);
            if (ImGui::BeginCombo(s.label.c_str(), chosen == s.choices.end() ? current.c_str() : chosen->second.c_str())) {
                for (const auto& [stored, label] : s.choices)
                    if (ImGui::Selectable(label.c_str(), stored == current))
                        node->Set(s.key, stored);
                ImGui::EndCombo();
            }
            break;
        }
        case BehaviorSettingDesc::Kind::ValueName: {
            const std::string current = node->Text(s.key);
            if (ImGui::BeginCombo(s.label.c_str(), current.empty() ? "(none)" : current.c_str())) {
                if (ImGui::Selectable("(none)", current.empty()))
                    node->Set(s.key, std::string());
                for (const BehaviorValue& value : Tree().values)
                    if (ImGui::Selectable(value.name.c_str(), value.name == current))
                        node->Set(s.key, value.name);
                if (Tree().values.empty())
                    ImGui::TextDisabled("Add one under Values below");
                ImGui::EndCombo();
            }
            break;
        }
        }
        if (!s.tooltip.empty() && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", s.tooltip.c_str());
        ImGui::PopID();
    }
    ImGui::PopItemWidth();
    ImGui::PopID();
}

void BehaviorEditor::DrawValues()
{
    const bool open = Ui::Header("Values");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("What this behavior remembers besides its senses (ammunition, a place, a mood).\nBoxes and blueprints read and change them; here is what they start with.");
    if (!open)
        return;
    std::vector<BehaviorValue>& values = Tree().values;
    for (std::size_t i = 0; i < values.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const float width = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth(width * 0.38f);
        if (std::string name = values[i].name; ImGui::InputText("##name", &name))
            (void)RenameValue(i, name); // empty or taken: keeps the last good one
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width * 0.24f);
        const AiValueType type = TypeOf(values[i].value);
        if (ImGui::BeginCombo("##type", ToString(type))) {
            for (std::size_t t = 0; t < static_cast<std::size_t>(AiValueType::Count); ++t)
                if (const auto other = static_cast<AiValueType>(t); ImGui::Selectable(ToString(other), other == type) && other != type)
                    values[i].value = DefaultAiValue(other);
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (Ui::IconButton(Ui::Icon::Close, "remove", "Remove this value"))
            m_Pending.emplace_back([this, i] {
                if (i < Tree().values.size())
                    Tree().values.erase(Tree().values.begin() + static_cast<std::ptrdiff_t>(i));
            });
        ImGui::SetNextItemWidth(width * 0.64f);
        AiValue& value = values[i].value;
        if (auto* b = std::get_if<bool>(&value))
            ImGui::Checkbox("true at the start", b);
        else if (auto* number = std::get_if<float>(&value))
            ImGui::DragFloat("##value", number, 0.05f, -1e6f, 1e6f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        else if (auto* s = std::get_if<std::string>(&value))
            ImGui::InputText("##value", s);
        else if (auto* place = std::get_if<glm::vec3>(&value))
            ImGui::DragFloat3("##value", &place->x, 0.05f, -1e6f, 1e6f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        else
            ImGui::TextDisabled("nobody at the start");
        if (m_Info)
            if (const auto now = std::ranges::find(m_Info->values, values[i].name, &BehaviorValue::name); now != m_Info->values.end())
                ImGui::TextDisabled("now: %s", AiValueText(now->value).c_str());
        ImGui::Separator();
        ImGui::PopID();
    }
    if (ImGui::SmallButton("+ Value"))
        m_Pending.emplace_back([this] {
            std::string name = "Value";
            for (int n = 2; Tree().FindValue(name); ++n)
                name = std::format("Value{}", n);
            Tree().values.push_back({.name = name, .value = 0.0f});
        });
}

} // namespace Engine
